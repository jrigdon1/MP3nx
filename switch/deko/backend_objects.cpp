// Native deko3d adapter, part 1: object registries. Buffers keep their GPU memory in
// generations so a mapped write never changes bytes an already recorded copy will read; upload
// memory is pooled and retired by fence. See backend_internal.h for the whole adapter.
#include "backend_internal.h"

namespace kd {
std::recursive_mutex mutex;  // no parser, translator or compiler wait may own it
std::mutex compilerMutex;
std::string str(WGPUStringView s) {
  return s.data ? std::string(s.data, s.length == WGPU_STRLEN ? strlen(s.data) : s.length) : "";
}
std::shared_ptr<Allocation> allocation(uint32_t bytes, const char *label) {
  auto a = std::make_shared<Allocation>();
  a->mem = block_create(bytes, label);
  return a;
}
std::vector<std::shared_ptr<Allocation>> uploadPool;
uint64_t uploadPoolBytes = 0;
// Uploads outside the pool. used() records &fence in the frame's command
// buffer and deko3d fills it in at the next submit, so the Allocation must
// outlive that submit and the GPU copy. Dropping it with the caller's
// temporary let deko3d write the fence into freed heap memory: the Retro WFC
// heap corruption (docs/RETRO-WFC-HEAP-GUARD-RR6133-2026-10-17.md).
std::vector<std::shared_ptr<Allocation>> uploadsInFlight;
void retire_uploads() {
  std::erase_if(uploadsInFlight, [](const std::shared_ptr<Allocation> &a) {
    return a.use_count() == 1 && a->ready();  // still held: not copied yet
  });
}
std::shared_ptr<Allocation> upload_allocation(uint32_t bytes) {
  std::shared_ptr<Allocation> *best = nullptr;
  for (auto &a : uploadPool)
    if (a.use_count() == 1 && a->mem.size >= bytes && (!best || a->mem.size < (*best)->mem.size) && a->ready())
      best = &a;
  if (best)
    return *best;
  // A burst of new textures (an area loading) found every pooled upload still in use and made a
  // memory block for each one: several system calls apiece, 0.3-0.5 s pauses on the console. Small
  // uploads now come in power-of-two slices, many to a block.
  if (bytes <= (1u << 20)) {
    uint32_t cls = 1024;
    while (cls < bytes) cls <<= 1;
    const uint32_t chunkBytes = std::clamp<uint32_t>(cls * 32, 256u << 10, 4u << 20);
    if (uploadPoolBytes + chunkBytes <= (64u << 20)) {
      struct Chunk {
        Block mem;
        ~Chunk() { block_free_deferred(mem.block); }
      };
      auto chunk = std::make_shared<Chunk>();
      chunk->mem = block_create(chunkBytes, "queue upload slices");
      if (chunk->mem) {
        uploadPoolBytes += chunkBytes;
        std::shared_ptr<Allocation> first;
        for (uint32_t off = 0; off + cls <= chunkBytes; off += cls) {
          auto a = std::make_shared<Allocation>();
          a->chunk = chunk;
          a->mem = chunk->mem;
          a->mem.cpu += off;
          a->mem.gpu += off;
          a->mem.size = cls;
          uploadPool.push_back(a);
          if (!first) first = a;
        }
        return first;
      }
    }
  }
  auto a = allocation(bytes, "queue upload");
  // Retain ordinary uploads for subsequent frames; very large, unusual uploads
  // are released once their fence has signalled instead of permanently
  // increasing the pool's budget.
  if (a->mem.size <= (8u << 20) && uploadPoolBytes + a->mem.size <= (64u << 20)) {
    uploadPoolBytes += a->mem.size;
    uploadPool.push_back(a);
  } else {
    retire_uploads();
    uploadsInFlight.push_back(a);
  }
  return a;
}
std::unordered_map<WGPUBuffer, std::shared_ptr<Buffer>> buffers;
struct PendingMap {
  std::shared_ptr<Buffer> buffer;
  DkFence fence{};
  WGPUBufferMapCallbackInfo callback{};
  std::atomic<bool> notified{false};
  WGPUMapAsyncStatus status = WGPUMapAsyncStatus_Aborted;
  std::string message;
};
std::vector<std::shared_ptr<PendingMap>> pendingMaps;
struct Layout {
  std::vector<uint32_t> dynamic;
  int refs = 1;
};
std::unordered_map<WGPUBindGroupLayout, Layout> layouts;
std::unordered_map<WGPUBindGroup, std::shared_ptr<Group>> groups;
uint64_t groupGeneration = 1;
} // namespace kd

// Object creation, external references and native queue operations share an
// order. In particular, Dawn may return an interned handle from a concurrent
// Create call.
std::recursive_mutex &kartpad_deko_object_mutex() { return kd::mutex; }

constexpr uint64_t kTokenSize = 256;

extern "C" {
WGPUBuffer __wrap_wgpuDeviceCreateBuffer(WGPUDevice d, const WGPUBufferDescriptor *desc) {
  // The Null device allocates (and never uses) as much heap as the buffer is large. Buffers that are only mapped
  // and copied are never checked against their size there, so a token one will do.
  WGPUBufferDescriptor token = *desc;
  if (!(desc->usage & ~(WGPUBufferUsage_MapRead | WGPUBufferUsage_MapWrite | WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst)) &&
      !desc->mappedAtCreation)
    token.size = std::min<uint64_t>(desc->size, kTokenSize);
  auto h = __real_wgpuDeviceCreateBuffer(d, &token);
  kd::Lock l(kd::mutex);
  auto b = std::make_shared<kd::Buffer>();
  b->size = desc->size;
  b->usage = desc->usage;
  // Pixels on their way to a texture (one buffer for each of its sizes): written once, in full, copied and dropped.
  // Loading an area makes hundreds, and a block of their own each meant as many pauses; the pool keeps them.
  const bool passing = desc->mappedAtCreation && !(desc->usage & ~(WGPUBufferUsage_MapWrite | WGPUBufferUsage_CopySrc));
  b->active = passing ? kd::upload_allocation(std::max<uint64_t>(256, desc->size))
                      : kd::allocation(std::max<uint64_t>(256, desc->size), "Aurora buffer");
  b->mem = b->active->mem;
  if (!b->mem)
    swdk::fatal("Buffer allocation failed: %llu", (unsigned long long)desc->size);
  if (!passing)
    memset(b->mem.cpu, 0, desc->size);
  kd::buffers[h] = b;
  return h;
}
void __wrap_wgpuBufferAddRef(WGPUBuffer h) {
  kd::Lock l(kd::mutex);
  if (kd::buffers.count(h))
    ++kd::buffers[h]->refs;
  __real_wgpuBufferAddRef(h);
}
void __wrap_wgpuBufferRelease(WGPUBuffer h) {
  kd::Lock l(kd::mutex);
  auto it = kd::buffers.find(h);
  if (it != kd::buffers.end() && !--it->second->refs)
    kd::buffers.erase(it);
  __real_wgpuBufferRelease(h);
}
void *__wrap_wgpuBufferGetMappedRange(WGPUBuffer h, size_t off, size_t n) {
  kd::Lock l(kd::mutex);
  return kd::required(kd::buffers, h, __func__)->mem.cpu + off;
}
const void *__wrap_wgpuBufferGetConstMappedRange(WGPUBuffer h, size_t off, size_t n) {
  kd::Lock l(kd::mutex);
  return kd::required(kd::buffers, h, __func__)->mem.cpu + off;
}
WGPUFuture __wrap_wgpuBufferMapAsync(WGPUBuffer h, WGPUMapMode mode, size_t off, size_t n,
                                     WGPUBufferMapCallbackInfo info) {
  std::unique_lock l(kd::mutex);
  const size_t wanted = off + n;
  if (n != WGPU_WHOLE_MAP_SIZE && wanted > kd::required(kd::buffers, h, __func__)->size)
    swdk::fatal("Mapping past the end of a buffer");
  off = 0;
  n = std::min<size_t>(n, kTokenSize);
  if (!(mode & WGPUMapMode_Read)) {
    if (mode & WGPUMapMode_Write) {
      const std::shared_ptr<kd::Buffer> buffer = kd::required(kd::buffers, h, __func__);
      buffer->prepare_map(l);
    }
    return __real_wgpuBufferMapAsync(h, mode, off, n, info);
  }
  if (info.mode == WGPUCallbackMode_WaitAnyOnly) {
    kd::idle();
    return __real_wgpuBufferMapAsync(h, mode, off, n, info);
  }
  auto p = std::make_shared<kd::PendingMap>();
  p->buffer = kd::required(kd::buffers, h, __func__);
  p->callback = info;
  kd::open();
  kd::barrier();
  dkCmdBufSignalFence(swdk::R.cmd, &p->fence, true);
  swdk::submit_readback("asynchronous readback fence");
  kd::pendingMaps.push_back(p);
  info.userdata1 = p.get();
  info.userdata2 = nullptr;
  info.callback = [](WGPUMapAsyncStatus status, WGPUStringView message, void *user, void *) {
    auto *p = static_cast<kd::PendingMap *>(user);
    p->status = status;
    p->message = kd::str(message);
    p->notified.store(true, std::memory_order_release);
  };
  return __real_wgpuBufferMapAsync(h, mode, off, n, info);
}
void __wrap_wgpuInstanceProcessEvents(WGPUInstance instance) {
  __real_wgpuInstanceProcessEvents(instance);
  std::vector<std::shared_ptr<kd::PendingMap>> ready;
  {
    kd::Lock l(kd::mutex);
    for (auto it = kd::pendingMaps.begin(); it != kd::pendingMaps.end();) {
      auto &p = *it;
      if (p->notified.load(std::memory_order_acquire) &&
          (p->status != WGPUMapAsyncStatus_Success ||
           dkFenceWait(&p->fence, 0) == DkResult_Success)) {
        ready.push_back(p);
        it = kd::pendingMaps.erase(it);
      } else
        ++it;
    }
  }
  // Client callbacks may take GX locks. Never invoke one while holding the
  // native queue lock.
  for (auto &p : ready) {
    WGPUStringView msg{p->message.data(), p->message.size()};
    p->callback.callback(p->status, msg, p->callback.userdata1, p->callback.userdata2);
  }
}
WGPUBindGroupLayout
__wrap_wgpuDeviceCreateBindGroupLayout(WGPUDevice d, const WGPUBindGroupLayoutDescriptor *desc) {
  kd::Lock l(kd::mutex);
  auto h = __real_wgpuDeviceCreateBindGroupLayout(d, desc);
  if (auto it = kd::layouts.find(h); it != kd::layouts.end()) {
    ++it->second.refs;
    return h;
  }
  auto &out = kd::layouts[h].dynamic;
  for (size_t i = 0; i < desc->entryCount; ++i)
    if (desc->entries[i].buffer.hasDynamicOffset)
      out.push_back(desc->entries[i].binding);
  std::sort(out.begin(), out.end());
  return h;
}
void __wrap_wgpuBindGroupLayoutAddRef(WGPUBindGroupLayout h) {
  kd::Lock l(kd::mutex);
  if (auto it = kd::layouts.find(h); it != kd::layouts.end())
    ++it->second.refs;
  __real_wgpuBindGroupLayoutAddRef(h);
}
void __wrap_wgpuBindGroupLayoutRelease(WGPUBindGroupLayout h) {
  kd::Lock l(kd::mutex);
  auto it = kd::layouts.find(h);
  if (it != kd::layouts.end() && !--it->second.refs)
    kd::layouts.erase(it);
  __real_wgpuBindGroupLayoutRelease(h);
}

// Called by dk_objects.cpp's bind-group lifetime wrappers.
void kartpad_deko_group_create(WGPUBindGroup h, const WGPUBindGroupDescriptor *d) {
  kd::Lock l(kd::mutex);
  auto g = std::make_shared<kd::Group>();
  auto dyn = kd::layouts[d->layout].dynamic;
  for (size_t i = 0; i < d->entryCount; ++i) {
    const auto &e = d->entries[i];
    kd::Binding b{};
    b.binding = e.binding;
    if (e.buffer) {
      b.buffer = kd::required(kd::buffers, e.buffer, __func__);
      b.offset = e.offset;
      b.size = e.size == WGPU_WHOLE_SIZE ? b.buffer->size - e.offset : e.size;
      auto it = std::find(dyn.begin(), dyn.end(), e.binding);
      if (it != dyn.end())
        b.dynamic = it - dyn.begin();
    }
    if (e.textureView)
      b.view = kd::keep(e.textureView);
    if (e.sampler)
      b.sampler = kd::keep(e.sampler);
    g->entries.push_back(std::move(b));
  }
  kd::groups[h] = g;
  ++kd::groupGeneration;
}
void kartpad_deko_group_ref(WGPUBindGroup h, int n) {
  kd::Lock l(kd::mutex);
  auto it = kd::groups.find(h);
  if (it != kd::groups.end() && (it->second->refs += n) == 0) {
    kd::groups.erase(it);
    ++kd::groupGeneration;
  }
}
}
