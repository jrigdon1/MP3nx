#include "encoding.hpp"

#include "frame.hpp"
#include "depth_peek.hpp"

#include "clear.hpp"
#include "pipeline_cache.hpp"
#include "readback/gpu.hpp"
#include "tex_copy_conv.hpp"
#include "tex_palette_conv.hpp"
#include "../gx/gx.hpp"
#include "../gx/pipeline.hpp"
#ifdef AURORA_ENABLE_RMLUI
#include "../rmlui/pipeline.hpp"
#endif
#include "../webgpu/gpu.hpp"
#include "../webgpu/gpu_prof.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <tracy/Tracy.hpp>

extern "C" int kartpad_opt(const char* key, int fallback); // perf.cfg

#if defined(_WIN32)
void ExactPixelQueries(); // runtime, trilogy_handover.cpp
#endif
namespace aurora::gfx {
using namespace detail;
using webgpu::g_device;
using webgpu::g_queue;

#if !defined(__SWITCH__)
void finish_pixel_count(wgpu::CommandEncoder& cmd); // PRIME_PIXELS
#endif
DrawEncoder gx_draw_encoder(); // recording.cpp

namespace {
constexpr Module Log{"aurora::gfx"};
WGPURenderPipeline g_currentPipeline = nullptr;

void apply_viewport(const wgpu::RenderPassEncoder& pass, const Viewport& vp) {
  const float minDepth = gx::UseReversedZ ? 1.f - vp.zfar : vp.znear;
  const float maxDepth = gx::UseReversedZ ? 1.f - vp.znear : vp.zfar;
  pass.SetViewport(vp.left, vp.top, vp.width, vp.height, std::clamp(minDepth, 0.f, 1.f), std::clamp(maxDepth, 0.f, 1.f));
}

void apply_scissor(const wgpu::RenderPassEncoder& pass, const ClipRect& sc, const wgpu::Extent3D& size) {
  // Clamp in signed space: a negative origin must shrink the rectangle, not wrap around.
  const int64_t width = size.width;
  const int64_t height = size.height;
  const int64_t left = std::clamp<int64_t>(sc.x, 0, width);
  const int64_t top = std::clamp<int64_t>(sc.y, 0, height);
  const int64_t right = std::clamp<int64_t>(static_cast<int64_t>(sc.x) + sc.width, left, width);
  const int64_t bottom = std::clamp<int64_t>(static_cast<int64_t>(sc.y) + sc.height, top, height);
  pass.SetScissorRect(static_cast<uint32_t>(left), static_cast<uint32_t>(top), static_cast<uint32_t>(right - left),
                      static_cast<uint32_t>(bottom - top));
}

DrawContext make_draw_context(const RenderPass& passInfo) {
  auto& res = resources();
  return {
      .device = g_device,
      .queue = g_queue,
      .vertexBuffer = res.vertexBuffer,
      .indexBuffer = res.indexBuffer,
      .uniformBuffer = res.uniformBuffer,
      .storageBuffer = res.storageBuffer,
      .layout = passInfo.target_layout(),
  };
}

void render_custom_draw(const CustomDrawCommand& draw, const wgpu::RenderPassEncoder& pass,
                        const RenderPass& passInfo) {
  const auto drawType = find_runtime_draw_type(draw.type);
  if (!drawType) {
    // Unregistered between record and replay; the command is a no-op.
    return;
  }

  const auto context = make_draw_context(passInfo);
  drawType->draw(context, pass, draw.payload.data(), draw.payloadSize, drawType->userdata);
}

void execute_encoder_task(wgpu::CommandEncoder& cmd, FramePacket& frame, const EncoderTask& task) {
  const auto taskType = find_runtime_encoder_task_type(task.type);
  if (!taskType) {
    // Unregistered between record and encode; the task is a no-op.
    return;
  }

  auto& res = resources();
  const EncoderTaskContext context{
      .device = g_device,
      .queue = g_queue,
      .vertexBuffer = res.vertexBuffer,
      .indexBuffer = res.indexBuffer,
      .uniformBuffer = res.uniformBuffer,
      .storageBuffer = res.storageBuffer,
  };
  taskType->callback(context, cmd, task.payload.data(), task.payloadSize, taskType->userdata);
  if (taskType->afterSubmit != nullptr) {
    const auto payload = task.payload;
    const auto payloadSize = task.payloadSize;
    const auto callback = taskType->afterSubmit;
    const auto userdata = taskType->userdata;
    frame.afterSubmitCallbacks.emplace_back([payload, payloadSize, callback, userdata] {
      const EncoderTaskCompletionContext completionContext{
          .device = g_device,
          .queue = g_queue,
      };
      callback(completionContext, payload.data(), payloadSize, userdata);
    });
  }
}

#if !defined(__SWITCH__)
// Test aid, PC only: PRIME_PIXELS=n counts, in every n-th picture, the pixels each draw really wrote ([pixels] lines, as times the whole target).
struct PixelCount {
  struct Entry { uint32_t pass, pipeline, indices; float target; };
  std::vector<Entry> entries;
  wgpu::QuerySet set;
  wgpu::Buffer resolve, read;
  uint32_t frame = 0;
};
constexpr uint32_t PixelQueries = 4096;
std::shared_ptr<PixelCount> g_pixels; // the picture being counted

void pixels_report(const std::shared_ptr<PixelCount>& c) {
  const auto* v = static_cast<const uint64_t*>(c->read.GetConstMappedRange(0, c->entries.size() * 8));
  if (v == nullptr) return;
  struct Sum { double screens = 0, biggest = 0; uint32_t draws = 0, indices = 0; };
  std::map<std::pair<uint32_t, uint32_t>, Sum> by;
  std::map<uint32_t, double> passes;
  for (size_t i = 0; i < c->entries.size(); ++i) {
    const auto& e = c->entries[i];
    const double s = static_cast<double>(v[i]) / e.target;
    auto& m = by[{e.pass, e.pipeline}];
    m.screens += s; m.biggest = std::max(m.biggest, s); ++m.draws; m.indices += e.indices; passes[e.pass] += s;
  }
  std::vector<std::pair<std::pair<uint32_t, uint32_t>, Sum>> order(by.begin(), by.end());
  std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.second.screens > b.second.screens; });
  std::string line = fmt::format("[pixels] picture {}: {} draws;", c->frame, c->entries.size());
  for (const auto& [pass, s] : passes) if (s > 0.05) line += fmt::format(" pass {} {:.2f}x", pass, s);
  for (size_t i = 0; i < order.size() && i < 10; ++i)
    line += fmt::format("\n[pixels]   pass {} pipe {:08x} {:.2f}x in {} draws, biggest {:.2f}x, {} triangles", order[i].first.first, order[i].first.second,
                        order[i].second.screens, order[i].second.draws, order[i].second.biggest, order[i].second.indices / 3);
  std::printf("%s\n", line.c_str());
  std::fflush(stdout);
  c->read.Unmap();
}

void pixels_begin(FramePacket& frame) {
  static const uint32_t every = [] { const char* e = std::getenv("PRIME_PIXELS"); return e != nullptr ? static_cast<uint32_t>(std::atoi(e)) : 0u; }();
  static uint32_t count = 0;
  g_pixels.reset();
  if (every == 0 || ++count % every != 0) return;
#if defined(_WIN32)
  ::ExactPixelQueries();
#endif
  auto c = std::make_shared<PixelCount>();
  c->frame = count;
  const wgpu::QuerySetDescriptor qs{.label = "Pixel count", .type = wgpu::QueryType::Occlusion, .count = PixelQueries};
  c->set = g_device.CreateQuerySet(&qs);
  const wgpu::BufferDescriptor rs{.label = "Pixel count", .usage = wgpu::BufferUsage::QueryResolve | wgpu::BufferUsage::CopySrc, .size = PixelQueries * 8};
  const wgpu::BufferDescriptor rd{.label = "Pixel count read", .usage = wgpu::BufferUsage::MapRead | wgpu::BufferUsage::CopyDst, .size = PixelQueries * 8};
  c->resolve = g_device.CreateBuffer(&rs);
  c->read = g_device.CreateBuffer(&rd);
  g_pixels = c;
  frame.afterSubmitCallbacks.emplace_back([c] {
    if (c->entries.empty()) return;
    c->read.MapAsync(wgpu::MapMode::Read, 0, c->entries.size() * 8, wgpu::CallbackMode::AllowSpontaneous,
                     [c](wgpu::MapAsyncStatus status, wgpu::StringView) { if (status == wgpu::MapAsyncStatus::Success) pixels_report(c); });
  });
}

void pixels_end(wgpu::CommandEncoder& cmd) {
  if (!g_pixels || g_pixels->entries.empty()) return;
  const auto n = static_cast<uint32_t>(g_pixels->entries.size());
  cmd.ResolveQuerySet(g_pixels->set, 0, n, g_pixels->resolve, 0);
  cmd.CopyBufferToBuffer(g_pixels->resolve, 0, g_pixels->read, 0, n * 8);
}
#endif

// Rows of small objects (Rundas' ice spikes, Prime 3) are drawn one by one, each as solid part, see-through part, glow, and every step changes the
// material. Runs of at least kMinRepeats such objects that start with the same solid material are drawn as all solid parts, then the rest: solid parts
// test and write depth, so the picture stays the same but for see-through parts that stick out of their own solid part (those now blend over what lies
// behind them). Mode 2 also sorts see-through parts and glows, in the order the objects themselves have; a row ends where that order changes.
// perf.cfg `group` (PC: PRIME_GROUP): 0 off, 1 solid parts first, 2 (default) also see-through and glow apart, 3 off and 2 by turns, half a second each (test).
int group_mode() {
#if defined(__SWITCH__)
  static const int mode = kartpad_opt("group", 2);
#else
  static const int mode = [] { const char* e = std::getenv("PRIME_GROUP"); return e != nullptr ? std::atoi(e) : 2; }();
#endif
  return mode;
}

struct GroupStats {
  uint32_t pictures = 0, objects = 0, before = 0, after = 0, most = 0, told = 0;
};
GroupStats g_groupStats;

// The order to encode the commands in; empty: as recorded.
const std::vector<uint32_t>& grouped_order(const CommandList& commands, int mode) {
  constexpr uint32_t kMinRepeats = 8;
  static std::vector<uint32_t> order;
  order.clear();
  if (mode <= 0 || commands.size() < kMinRepeats * 2) return order;
  const auto n = static_cast<uint32_t>(commands.size());
  const auto draw = [&](uint32_t i) -> const gx::DrawData* {
    const auto& c = commands[i];
    if (c.type != CommandType::Draw || c.data.draw.encoder != gx_draw_encoder()) return nullptr;
    const auto* d = reinterpret_cast<const gx::DrawData*>(c.data.draw.payload.data());
    return d->groupKind != 0 ? d : nullptr;
  };
  const auto pipe = [&](uint32_t i) { return draw(i)->pipeline; };
  uint32_t objects = 0, before = 0, after = 0;
  for (uint32_t i = 0; i < n;) {
    const auto* first = draw(i);
    if (first == nullptr || first->groupKind != 1) { ++i; continue; }
    // One object: the solid material once or more, then one to four see-through draws.
    uint32_t end = i, repeats = 0;
    uint32_t orderOf = 0; // the kind that comes first in these objects: 2 see-through, 3 glow, 0 only one of them so far
    for (;;) {
      uint32_t j = end;
      const gx::DrawData* d;
      while (j < n && (d = draw(j)) != nullptr && d->groupKind == 1 && d->pipeline == first->pipeline) ++j;
      if (j == end) break;
      const uint32_t rest = j;
      uint32_t kindFirst = 0;
      bool both = false, mixed = false;
      while (j < n && j - rest < 4 && (d = draw(j)) != nullptr && d->groupKind != 1) {
        if (kindFirst == 0) kindFirst = d->groupKind;
        else if (d->groupKind != kindFirst) both = true;
        else if (both) mixed = true;
        ++j;
      }
      if (j == rest) break; // its solid part belongs to whatever follows
      if (mode == 2 && (mixed || (both && orderOf != 0 && orderOf != kindFirst))) {
        if (repeats == 0) end = j; // on its own
        break;
      }
      if (both) orderOf = kindFirst;
      end = j;
      ++repeats;
    }
    if (repeats < kMinRepeats) { i = end > i ? end : i + 1; continue; }
    if (order.empty()) { order.resize(n); for (uint32_t k = 0; k < n; ++k) order[k] = k; }
    uint32_t at = i;
    for (uint32_t k = i; k < end; ++k) if (draw(k)->groupKind == 1) order[at++] = k;
    if (mode == 2) {
      const uint32_t a = orderOf == 3 ? 3 : 2;
      for (uint32_t k = i; k < end; ++k) if (draw(k)->groupKind == a) order[at++] = k;
      for (uint32_t k = i; k < end; ++k) if (draw(k)->groupKind == 5 - a) order[at++] = k;
    } else {
      for (uint32_t k = i; k < end; ++k) if (draw(k)->groupKind != 1) order[at++] = k;
    }
    for (uint32_t k = i + 1; k < end; ++k) {
      before += pipe(k) != pipe(k - 1);
      after += pipe(order[k]) != pipe(order[k - 1]);
    }
    objects += repeats;
    if (static int shown = 0; shown < 3 && after * 3 > before) { // still many: what the row looks like (kind:material)
      ++shown;
      std::string row;
      for (uint32_t k = i; k < end && k < i + 24; ++k) row += fmt::format(" {}:{:04x}", draw(k)->groupKind, static_cast<uint32_t>(pipe(k)) & 0xffffu);
      std::printf("[group] a row of %u keeps %u of %u changes:%s\n", repeats, after, before, row.c_str());
    }
    i = end;
  }
  if (objects != 0) {
    auto& s = g_groupStats;
    ++s.pictures;
    s.objects += objects; s.before += before; s.after += after;
    s.most = std::max(s.most, objects);
    if (s.pictures == 120) {
      if (s.told++ < 40)
        std::printf("[group] 120 pictures with rows of small objects: %u each (at most %u), material changes %u -> %u\n", s.objects / 120, s.most, s.before / 120, s.after / 120);
      const uint32_t told = s.told;
      s = {};
      s.told = told;
    }
  }
  return order;
}

int group_mode_now(uint64_t frameId) {
  int mode = group_mode();
  if (mode == 3) {
    mode = (frameId / 30) % 2 != 0 ? 2 : 0;
#if !defined(__SWITCH__)
    if (static int was = -1; was != mode) {
      was = mode;
      std::printf("[group] %.3f mode %d\n", std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count(), mode);
      std::fflush(stdout);
    }
#endif
  }
  return mode;
}

#if !defined(__SWITCH__)
// PRIME_GROUP_TEST=1: rows made up of kinds and materials, "S T G" = solid, see-through, glow; the order that must come out.
void group_test() {
  struct Case { const char* row; int times; const char* tail; int mode; const char* want; };
  const Case cases[] = {
      {"STG", 9, "", 1, "SSSSSSSSSTGTGTGTGTGTGTGTGTG"}, {"STG", 9, "", 2, "SSSSSSSSSTTTTTTTTTGGGGGGGGG"}, {"SGT", 8, "", 2, "SSSSSSSSGGGGGGGGTTTTTTTT"},
      {"STG", 7, "", 2, "STGSTGSTGSTGSTGSTGSTG"},          {"ST", 8, "SX", 2, "SSSSSSSSTTTTTTTTSX"},          {"STG", 8, "SGTSTG", 2, "SSSSSSSSTTTTTTTTGGGGGGGGSGTSTG"},
      {"SSTG", 8, "", 2, "SSSSSSSSSSSSSSSSTTTTTTTTGGGGGGGG"}, {"STGT", 9, "", 2, "STGTSTGTSTGTSTGTSTGTSTGTSTGTSTGTSTGT"}, {"SX", 9, "", 2, "SXSXSXSXSXSXSXSXSX"}, {"SU", 9, "", 2, "SUSUSUSUSUSUSUSUSU"},
  };
  int bad = 0;
  for (const auto& c : cases) {
    std::string in;
    for (int i = 0; i < c.times; ++i) in += c.row;
    in += c.tail;
    CommandList list;
    for (const char k : in) {
      Command cmd{.type = k == 'X' ? CommandType::SetScissor : CommandType::Draw};
      if (k != 'X') {
        gx::DrawData d{};
        d.pipeline = static_cast<PipelineRef>(k);
        d.groupKind = k == 'S' || k == 'U' ? 1 : k == 'T' ? 2 : 3;
        cmd.data.draw = DrawCommand{.encoder = gx_draw_encoder()};
        std::memcpy(cmd.data.draw.payload.data(), &d, sizeof(d));
      }
      list.push_back(cmd);
    }
    const auto& order = grouped_order(list, c.mode);
    std::string out;
    std::vector<uint32_t> last(256, 0);
    bool stable = true;
    for (size_t i = 0; i < in.size(); ++i) {
      const uint32_t k = order.empty() ? static_cast<uint32_t>(i) : order[i];
      out += in[k];
      auto& l = last[static_cast<uint8_t>(in[k])];
      stable &= l < k + 1;
      l = k + 1;
    }
    const bool ok = stable && out == c.want;
    bad += !ok;
    std::printf("[group] test %s x%d %s mode %d: %s%s%s\n", c.row, c.times, c.tail, c.mode, ok ? "ok" : "WRONG ", ok ? "" : out.c_str(), stable ? "" : " (order within a kind)");
  }
  std::printf("[group] test: %d wrong\n", bad);
  std::fflush(stdout);
}
#endif

void render_pass(const wgpu::RenderPassEncoder& pass, FramePacket& frame, RenderPass& passInfo, uint32_t passIndex) {
  ZoneScoped;
  g_currentPipeline = nullptr;
  gx::reset_encode_state();
  // Renderers skip state their previous draw set, so switching renderers forgets it.
  DrawEncoder lastEncoder = nullptr;
  const RequireReadyPipelinesScope requireReady{passInfo.requireReadyPipelines};
#ifdef AURORA_GFX_DEBUG_GROUPS
  std::vector<std::string> lastDebugGroupStack;
#endif
  Viewport currentViewport{};
  ClipRect currentScissor{};
  bool hasViewport = false;
  bool hasScissor = false;

  // Bind bind group for the whole pass
  pass.SetBindGroup(0, resources().staticBindGroup);
  pass.SetBindGroup(2, gx::g_emptyTextureBindGroup);

#if !defined(__SWITCH__)
  if (static bool tested = std::getenv("PRIME_GROUP_TEST") == nullptr; !tested) {
    tested = true;
    group_test();
  }
#endif
  const auto& order = grouped_order(passInfo.commands, group_mode_now(frame.frameId));
  for (size_t at = 0; at < passInfo.commands.size(); ++at) {
    auto& cmd = passInfo.commands[order.empty() ? at : order[at]];
#ifdef AURORA_GFX_DEBUG_GROUPS
    {
      size_t firstDiff = lastDebugGroupStack.size();
      for (size_t i = 0; i < lastDebugGroupStack.size(); ++i) {
        if (i >= cmd.debugGroupStack.size() || cmd.debugGroupStack[i] != lastDebugGroupStack[i]) {
          firstDiff = i;
          break;
        }
      }
      for (size_t i = firstDiff; i < lastDebugGroupStack.size(); ++i) {
        pass.PopDebugGroup();
      }
      for (size_t i = firstDiff; i < cmd.debugGroupStack.size(); ++i) {
        pass.PushDebugGroup(cmd.debugGroupStack[i].c_str());
      }
      lastDebugGroupStack = cmd.debugGroupStack;
    }
#endif
    switch (cmd.type) {
    case CommandType::SetViewport: {
      const auto& vp = cmd.data.setViewport;
      apply_viewport(pass, vp);
      currentViewport = vp;
      hasViewport = true;
    } break;
    case CommandType::SetScissor: {
      const auto& sc = cmd.data.setScissor;
      apply_scissor(pass, sc, passInfo.colorAttachments[SceneColorAttachmentIndex].size);
      currentScissor = sc;
      hasScissor = true;
    } break;
    case CommandType::Draw: {
      auto& draw = cmd.data.draw;
      if (draw.encoder != nullptr) {
        if (draw.encoder != lastEncoder) {
          gx::reset_encode_state();
          lastEncoder = draw.encoder;
        }
#if !defined(__SWITCH__)
        const bool counted = g_pixels && g_pixels->entries.size() < PixelQueries;
        if (counted) {
          const auto& d = *reinterpret_cast<const gx::DrawData*>(draw.payload.data());
          const auto& size = passInfo.colorAttachments[SceneColorAttachmentIndex].size;
          pass.BeginOcclusionQuery(static_cast<uint32_t>(g_pixels->entries.size()));
          g_pixels->entries.push_back({passIndex, static_cast<uint32_t>(d.pipeline), d.indexCount, static_cast<float>(size.width) * size.height});
        }
#endif
        draw.encoder(draw.payload.data(), pass, passInfo);
#if !defined(__SWITCH__)
        if (counted) pass.EndOcclusionQuery();
#endif
      }
    } break;
    case CommandType::CustomDraw: {
      render_custom_draw(cmd.data.customDraw, pass, passInfo);
      g_currentPipeline = nullptr;
      gx::reset_encode_state();
      lastEncoder = nullptr;
      pass.SetBindGroup(0, resources().staticBindGroup);
      pass.SetBindGroup(2, gx::g_emptyTextureBindGroup);
      if (hasViewport) {
        apply_viewport(pass, currentViewport);
      }
      if (hasScissor) {
        apply_scissor(pass, currentScissor, passInfo.colorAttachments[SceneColorAttachmentIndex].size);
      }
    } break;
    case CommandType::DebugMarker: {
#if defined(AURORA_GFX_DEBUG_GROUPS)
      pass.InsertDebugMarker(wgpu::StringView(frame.debugMarkers[cmd.data.debugMarkerIndex]));
#endif
    } break;
    }
  }

#ifdef AURORA_GFX_DEBUG_GROUPS
  for (size_t i = 0; i < lastDebugGroupStack.size(); ++i) {
    pass.PopDebugGroup();
  }
#endif
  // Releases the cached pipeline references along with the pass.
  gx::reset_encode_state();
}

void render(wgpu::CommandEncoder& cmd, FramePacket& frame, RenderPass& passInfo, uint32_t passIndex) {
  ZoneScoped;
#if !defined(__SWITCH__)
  if (static uint64_t seen = ~0ull; frame.frameId != seen) {
    seen = frame.frameId;
    pixels_begin(frame);
  }
#endif
  if (!passInfo.sealed) {
    return;
  }

  for (const auto& conv : passInfo.paletteConvs) {
    tex_palette_conv::run(cmd, conv);
  }
  if (passInfo.discardable) {
    // This pass has no effect and can be safely discarded (e.g. an empty EFB segment between two back-to-back pass
    // breaks, or an unresolved offscreen pass).
    return;
  }

  std::array<wgpu::RenderPassColorAttachment, MaxColorAttachments> attachments{};
  for (uint32_t i = 0; i < passInfo.colorAttachmentCount; ++i) {
    const auto& source = passInfo.colorAttachments[i];
    attachments[i] = {
        .view = source.view,
        .resolveTarget = source.resolveView,
        .loadOp = source.loadOp != wgpu::LoadOp::Undefined ? source.loadOp
                                                           : (source.clear ? wgpu::LoadOp::Clear : wgpu::LoadOp::Load),
        .storeOp = source.storeOp,
        .clearValue =
            {
                .r = source.clearValue.x(),
                .g = source.clearValue.y(),
                .b = source.clearValue.z(),
                .a = source.clearValue.w(),
            },
    };
  }
  wgpu::RenderPassDepthStencilAttachment depthStencilAttachment{};
  const wgpu::RenderPassDepthStencilAttachment* depthStencilAttachmentPtr = nullptr;
  if (passInfo.depthStencilView) {
    depthStencilAttachment = {
        .view = passInfo.depthStencilView,
        .depthLoadOp = passInfo.hasDepth ? (passInfo.depthLoadOp != wgpu::LoadOp::Undefined
                                                ? passInfo.depthLoadOp
                                                : (passInfo.clearDepth ? wgpu::LoadOp::Clear : wgpu::LoadOp::Load))
                                         : wgpu::LoadOp::Undefined,
        .depthStoreOp = passInfo.hasDepth ? passInfo.depthStoreOp : wgpu::StoreOp::Undefined,
        .depthClearValue = passInfo.clearDepthValue,
        .stencilLoadOp = passInfo.hasStencil ? passInfo.stencilLoadOp : wgpu::LoadOp::Undefined,
        .stencilStoreOp = passInfo.hasStencil ? passInfo.stencilStoreOp : wgpu::StoreOp::Undefined,
        .stencilClearValue = passInfo.stencilClearValue,
    };
    depthStencilAttachmentPtr = &depthStencilAttachment;
  }
  const auto label = passInfo.label.empty() ? fmt::format("Render pass {}", passIndex)
                                            : fmt::format("{} {}", passInfo.label, passIndex);
  const wgpu::RenderPassDescriptor renderPassDescriptor{
      .label = label.c_str(),
      .colorAttachmentCount = passInfo.colorAttachmentCount,
      .colorAttachments = attachments.data(),
      .depthStencilAttachment = depthStencilAttachmentPtr,
#if !defined(__SWITCH__)
      .occlusionQuerySet = g_pixels ? g_pixels->set : nullptr,
#endif
      .timestampWrites = webgpu::gpu_prof::pass_writes(label),
  };

  auto pass = cmd.BeginRenderPass(&renderPassDescriptor);
  render_pass(pass, frame, passInfo, passIndex);
  pass.End();

  if (passInfo.captureDepthSnapshot) {
    depth_peek::encode_frame_snapshot(cmd, passInfo.copySourceDepthView,
        passInfo.colorAttachments[SceneColorAttachmentIndex].size, passInfo.msaaSamples);
  }

  if (passInfo.resolveTarget) {
    const auto& dstSize = passInfo.resolveTarget->size;
    const bool needsConversion = tex_copy_conv::needs_conversion(passInfo.resolveFormat);
    const bool needsScaling = dstSize.width != static_cast<uint32_t>(passInfo.resolveRect.width) ||
                              dstSize.height != static_cast<uint32_t>(passInfo.resolveRect.height);
    // Padding columns can lie past the edge of the source, where only a shader read is clamped.
    const auto& srcSize = passInfo.colorAttachments[SceneColorAttachmentIndex].size;
    const bool pastEdge = passInfo.resolveRect.x + passInfo.resolveRect.width > static_cast<int32_t>(srcSize.width) ||
                          passInfo.resolveRect.y + passInfo.resolveRect.height > static_cast<int32_t>(srcSize.height);
    const bool isDepth = gx::is_depth_format(passInfo.resolveFormat);
    if (isDepth && passInfo.msaaSamples > 1) {
      Log.fatal("Depth tex copies from multisampled EFB targets are not supported");
    }
    const tex_copy_conv::ConvRequest convReq{
        .fmt = passInfo.resolveFormat,
        .srcFmt = passInfo.resolveSourceFormat,
        .srcView = isDepth ? passInfo.copySourceDepthView : passInfo.copySourceView,
        .uniformRange = passInfo.resolveUniformRange,
        .dst = passInfo.resolveTarget,
        // Filter taps must land on exact source rows.
        .sampleFilter = needsScaling && !passInfo.resolveCopyFilterActive ? tex_copy_conv::SampleFilter::Linear
                                                                           : tex_copy_conv::SampleFilter::Nearest,
    };
    const bool needsOpaqueAlpha = !isDepth && !gx::efb_has_alpha(convReq.srcFmt);
    const bool sameFormat =
        passInfo.resolveTarget->format == passInfo.colorAttachments[SceneColorAttachmentIndex].format;
    if (needsConversion) {
      tex_copy_conv::run(cmd, convReq);
    } else if (needsScaling || pastEdge || needsOpaqueAlpha || !sameFormat || passInfo.resolveCopyFilterActive) {
      tex_copy_conv::blit(cmd, convReq);
    } else {
      const webgpu::gpu_prof::Zone zone{cmd, "EFB copy"};
      const wgpu::TexelCopyTextureInfo src{
          .texture = passInfo.copySourceTexture,
          .origin =
              wgpu::Origin3D{
                  .x = static_cast<uint32_t>(passInfo.resolveRect.x),
                  .y = static_cast<uint32_t>(passInfo.resolveRect.y),
              },
      };
      const wgpu::TexelCopyTextureInfo dst{
          .texture = passInfo.resolveTarget->texture,
      };
      const wgpu::Extent3D size{
          .width = static_cast<uint32_t>(passInfo.resolveRect.width),
          .height = static_cast<uint32_t>(passInfo.resolveRect.height),
          .depthOrArrayLayers = 1,
      };
      cmd.CopyTextureToTexture(&src, &dst, &size);
    }
  }

  if (passInfo.snapshotColorDst) {
    const webgpu::gpu_prof::Zone zone{cmd, "Pass snapshot"};
    const wgpu::TexelCopyTextureInfo src{
        .texture = passInfo.copySourceTexture,
    };
    const wgpu::TexelCopyTextureInfo dst{
        .texture = passInfo.snapshotColorDst,
    };
    const wgpu::Extent3D size{
        .width = passInfo.colorAttachments[SceneColorAttachmentIndex].size.width,
        .height = passInfo.colorAttachments[SceneColorAttachmentIndex].size.height,
        .depthOrArrayLayers = 1,
    };
    cmd.CopyTextureToTexture(&src, &dst, &size);
  }
  if (passInfo.snapshotDepthDst) {
    tex_copy_conv::snapshot_depth(cmd, passInfo.copySourceDepthView, passInfo.msaaSamples, passInfo.snapshotDepthDst);
  }
  if (passInfo.snapshotNormalDst) {
    const webgpu::gpu_prof::Zone zone{cmd, "Normal snapshot"};
    const wgpu::TexelCopyTextureInfo src{
        .texture = passInfo.copySourceNormalTexture,
    };
    const wgpu::TexelCopyTextureInfo dst{
        .texture = passInfo.snapshotNormalDst,
    };
    const wgpu::Extent3D size{
        .width = passInfo.colorAttachments[SceneColorAttachmentIndex].size.width,
        .height = passInfo.colorAttachments[SceneColorAttachmentIndex].size.height,
        .depthOrArrayLayers = 1,
    };
    cmd.CopyTextureToTexture(&src, &dst, &size);
  }
}

constexpr uint64_t VertexStagingOffset = 0;
constexpr uint64_t UniformStagingOffset = VertexStagingOffset + VertexBufferSize;
constexpr uint64_t IndexStagingOffset = UniformStagingOffset + UniformBufferSize;
constexpr uint64_t StorageStagingOffset = IndexStagingOffset + IndexBufferSize;
constexpr uint64_t TextureUploadStagingOffset = StorageStagingOffset + StorageBufferSize;

constexpr uint32_t align_down_copy_offset(uint32_t value) noexcept { return value & ~3u; }

void copy_staging_buffer_range(wgpu::CommandEncoder& cmd, const FramePacket& frame, uint32_t& copied,
                               uint32_t highWater, uint64_t stagingOffset, const wgpu::Buffer& dst) {
  if (highWater <= copied) {
    return;
  }
  const uint32_t copyStart = align_down_copy_offset(copied);
  const uint32_t copyEnd = AURORA_ALIGN(highWater, 4);
  cmd.CopyBufferToBuffer(staging_buffer(frame.stagingBuffer), stagingOffset + copyStart, dst, copyStart,
                         copyEnd - copyStart);
  copied = highWater;
}

bool needs_staging_copy(const FramePacket& frame, const FrameOp& op) {
  const auto& highWater = op.highWater;
  if (highWater.verts > frame.copied.verts || highWater.uniforms > frame.copied.uniforms ||
      highWater.indices > frame.copied.indices || highWater.storage > frame.copied.storage) {
    return true;
  }
  if constexpr (UseTextureBuffer) {
    return op.textureUploads.size() > frame.copied.textureUploadCount;
  }
  return false;
}

void copy_staging_to_high_water(wgpu::CommandEncoder& cmd, FramePacket& frame, const FrameOp& op) {
  if (!needs_staging_copy(frame, op)) {
    return;
  }
  const webgpu::gpu_prof::Zone zone{cmd, "Staging copies"};
  const auto& highWater = op.highWater;
  auto& res = resources();
  copy_staging_buffer_range(cmd, frame, frame.copied.verts, highWater.verts, VertexStagingOffset, res.vertexBuffer);
  copy_staging_buffer_range(cmd, frame, frame.copied.uniforms, highWater.uniforms, UniformStagingOffset,
                            res.uniformBuffer);
  copy_staging_buffer_range(cmd, frame, frame.copied.indices, highWater.indices, IndexStagingOffset, res.indexBuffer);
  copy_staging_buffer_range(cmd, frame, frame.copied.storage, highWater.storage, StorageStagingOffset,
                            res.storageBuffer);
  for (const auto& kept : op.keptCopies) {
    cmd.CopyBufferToBuffer(staging_buffer(frame.stagingBuffer), StorageStagingOffset + kept.source, res.storageBuffer,
                           StorageBufferSize + kept.destination, AURORA_ALIGN(kept.size, 4));
    kept.done->store(true, std::memory_order_release);
  }

  if constexpr (UseTextureBuffer) {
    for (size_t i = frame.copied.textureUploadCount; i < op.textureUploads.size(); ++i) {
      const auto& item = *op.textureUploads[i];
      const wgpu::TexelCopyBufferInfo buf{
          .layout =
              wgpu::TexelCopyBufferLayout{
                  .offset = item.buffer ? item.layout.offset : item.layout.offset + TextureUploadStagingOffset,
                  .bytesPerRow = AURORA_ALIGN(item.layout.bytesPerRow, 256),
                  .rowsPerImage = item.layout.rowsPerImage,
              },
          .buffer = item.buffer ? item.buffer : staging_buffer(frame.stagingBuffer),
      };
      cmd.CopyBufferToTexture(&buf, &item.tex, &item.size);
    }
    frame.copied.textureUpload = highWater.textureUpload;
    frame.copied.textureUploadCount = op.textureUploads.size();
  }
}
} // namespace

namespace detail {
// Copies everything the frame staged into the device buffers, independent of what the
// incrementally encoded native frame has copied so far.
void encode_full_staging_copy(wgpu::CommandEncoder& cmd, FramePacket& frame) {
  if (frame.ops.empty()) {
    return;
  }
  FrameOp op = frame.ops.back();
  op.highWater = {
      .verts = static_cast<uint32_t>(frame.verts.size()),
      .uniforms = static_cast<uint32_t>(frame.uniforms.size()),
      .indices = static_cast<uint32_t>(frame.indices.size()),
      .storage = static_cast<uint32_t>(frame.storage.size()),
      .textureUpload = static_cast<uint32_t>(frame.textureUpload.size()),
      .textureUploadCount = frame.textureUploads.size(),
  };
  op.textureUploads.clear();
  for (const auto& upload : frame.textureUploads) {
    op.textureUploads.push_back(&upload);
  }
  auto copied = frame.copied;
  frame.copied = {};
  copy_staging_to_high_water(cmd, frame, op);
  frame.copied = copied;
}

// Re-encodes an op for an interpolated slot: render passes and texture copies only, so
// readbacks and guest-visible tasks run once, with the native frame.
void encode_replay_op(wgpu::CommandEncoder& cmd, FramePacket& frame, const FrameOp& op) {
  switch (op.type) {
  case FrameOpType::RenderPass:
    if (op.renderPass != nullptr) {
      render(cmd, frame, *op.renderPass, op.index);
    }
    break;
  case FrameOpType::TextureCopy:
    if (op.textureCopy != nullptr) {
      cmd.CopyTextureToTexture(&op.textureCopy->src, &op.textureCopy->dst, &op.textureCopy->size);
    }
    break;
  default:
    break;
  }
}

void encode_op(wgpu::CommandEncoder& cmd, FramePacket& frame, const FrameOp& op) {
  copy_staging_to_high_water(cmd, frame, op);
  switch (op.type) {
  case FrameOpType::RenderPass:
    if (op.renderPass != nullptr) {
      render(cmd, frame, *op.renderPass, op.index);
    }
    break;
  case FrameOpType::TextureCopy:
    if (op.textureCopy != nullptr) {
      const webgpu::gpu_prof::Zone zone{cmd, "Texture copy"};
      cmd.CopyTextureToTexture(&op.textureCopy->src, &op.textureCopy->dst, &op.textureCopy->size);
    }
    break;
  case FrameOpType::EncoderTask:
    if (op.encoderTask != nullptr) {
      execute_encoder_task(cmd, frame, *op.encoderTask);
    }
    break;
  case FrameOpType::Readback:
    if (op.readbackTask != nullptr) {
      readback::gpu::encode_job(cmd, frame, op.readbackTask->job);
    }
    break;
  }
}
} // namespace detail

void bind_pipeline(const wgpu::RenderPipeline& pipeline, const wgpu::RenderPassEncoder& pass) {
  if (pipeline.Get() == g_currentPipeline) {
    return;
  }
  pass.SetPipeline(pipeline);
  g_currentPipeline = pipeline.Get();
}

bool bind_pipeline(PipelineRef ref, const wgpu::RenderPassEncoder& pass) {
  CompiledPipeline pipeline;
  if (!get_pipeline(ref, pipeline)) {
    return false;
  }
  AURORA_ASSERT(!pipeline.prepass, "Prepass pipelines require individual binding");
  bind_pipeline(pipeline.main, pass);
  return true;
}
} // namespace aurora::gfx

#if !defined(__SWITCH__)
void aurora::gfx::finish_pixel_count(wgpu::CommandEncoder& cmd) { pixels_end(cmd); }
#endif
