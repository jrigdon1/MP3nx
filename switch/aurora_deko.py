# Joins aurora to switch/deko (deko3d). Every change is inside `#if defined(AURORA_GFX_DEKO3D)`, which only the Switch
# build sets. Modelled on KartPadNX/builder/integrate-deko.py (GPL-3.0). Safe to run again.
A='D:/mp3recomp/wiicompiled/aurora-main/lib/';n=0
def edit(f,old,new):
    global n
    raw=open(A+f,newline='').read();crlf='\r\n' in raw;s=raw.replace('\r\n','\n')
    if new in s: return
    assert s.count(old)==1,(f,s.count(old),old[:90])
    s=s.replace(old,new);open(A+f,'w',newline='').write(s.replace('\n','\r\n') if crlf else s);n+=1
D='#if defined(AURORA_GFX_DEKO3D)\n'
def either(f,old,new): edit(f,old,D+new+'#else\n'+old+'#endif\n')
g='webgpu/gpu.cpp'
edit(g,'#include "gpu.hpp"\n','#include "gpu.hpp"\n'+D+'#include "dk_aurora.h"\n#include "../gx/pipeline.hpp"\n#endif\n')
edit(g,'static bool create_surface() {\n','static bool create_surface() {\n'+D+'  return true; // the deko3d layer owns the window\n#endif\n')
either(g,'  const wgpu::BackendType backend = to_wgpu_backend(auroraBackend);\n','  const wgpu::BackendType backend = wgpu::BackendType::Null; // objects only; deko3d does the drawing\n')
edit(g,'''    wgpu::DawnTogglesDescriptor togglesDescriptor(wgpu::DawnTogglesDescriptor::Init{
        .nextInChain = &cacheDescriptor,''','''    wgpu::DawnTogglesDescriptor togglesDescriptor(wgpu::DawnTogglesDescriptor::Init{
'''+D+'''        .nextInChain = nullptr, // the Null device has nothing to cache
#else
        .nextInChain = &cacheDescriptor,
#endif''')
edit(g,'  const wgpu::Status status = g_surface.GetCapabilities(g_adapter, &g_surfaceCapabilities);\n',D+'''  aurora_switch_dk_init(gx::GXPipelineConfigVersion);
  const auto surfaceFormat = wgpu::TextureFormat::RGBA8Unorm;
  const auto presentMode = wgpu::PresentMode::Fifo;
  g_vsyncEnabled.store(g_config.vsync, std::memory_order_release);
#else
  const wgpu::Status status = g_surface.GetCapabilities(g_adapter, &g_surfaceCapabilities);
''')
edit(g,'  auto presentMode = select_present_mode(g_surfaceCapabilities);\n  Log.info','  auto presentMode = select_present_mode(g_surfaceCapabilities);\n#endif\n  Log.info')
edit(g,'  g_queue = {};\n  g_surface = {};\n  g_device = {};\n','  g_queue = {};\n  g_surface = {};\n'+D+'  aurora_switch_dk_shutdown();\n#endif\n  g_device = {};\n')
either(g,'  if (!g_surface || !g_device || width == 0 || height == 0 || nativeHeight == 0 || nativeWidth == 0) {\n','  if (!g_device || width == 0 || height == 0 || nativeHeight == 0 || nativeWidth == 0) {\n')
edit(g,'  if (const auto presentMode = select_present_mode(g_surfaceCapabilities);\n','#if !defined(AURORA_GFX_DEKO3D)\n  if (const auto presentMode = select_present_mode(g_surfaceCapabilities);\n')
edit(g,'''    g_surface.Configure(&surfaceConfiguration);
  }
''','''    g_surface.Configure(&surfaceConfiguration);
  }
#endif
''')
a='aurora.cpp'
edit(a,'#include <aurora/aurora.h>\n','#include <aurora/aurora.h>\n'+D+'#include "kartpad_backend.h"\n#endif\n')
either(a,'  if (webgpu::g_backendType == wgpu::BackendType::Null) {\n','  if (false) { // deko3d draws, so the Null device is a working one\n')
edit(a,'    if (!g_surface) {\n      webgpu::refresh_surface(true);\n','#if !defined(AURORA_GFX_DEKO3D)\n    if (!g_surface) {\n      webgpu::refresh_surface(true);\n')
edit(a,'''      if (!g_surface) {
        return false;
      }
    }
''','''      if (!g_surface) {
        return false;
      }
    }
#endif
''')
# The frame is composed into an ordinary texture of the window's size; the layer shows that one.
edit(a,'''        if (window::is_presentable() && g_surface) {
          ZoneScopedN("Acquire texture");
''',D+'''        static wgpu::Texture screen;
        const auto& surface = webgpu::g_graphicsConfig.surfaceConfiguration;
        if (!screen || screen.GetWidth() != surface.width || screen.GetHeight() != surface.height) {
          const wgpu::TextureDescriptor screenDescriptor{
              .label = "Screen",
              .usage = wgpu::TextureUsage::RenderAttachment | wgpu::TextureUsage::TextureBinding,
              .size = {surface.width, surface.height, 1},
              .format = surface.format,
          };
          screen = g_device.CreateTexture(&screenDescriptor);
        }
        currentTexture = screen;
        currentView = currentTexture.CreateView();
        surfaceStatus = wgpu::SurfaceGetCurrentTextureStatus::SuccessOptimal;
#else
        if (window::is_presentable() && g_surface) {
          ZoneScopedN("Acquire texture");
''')
edit(a,'''            currentView = currentTexture.CreateView();
          }
        }
      }
''','''            currentView = currentTexture.CreateView();
          }
        }
#endif
      }
''')
either(a,'      if (canPresent && g_surface) {\n','      if (canPresent) {\n')
either(a,'            status = g_surface.Present();\n','''            kartpad_deko_present(currentTexture.Get(), webgpu::g_graphicsConfig.surfaceConfiguration.width,
                                 webgpu::g_graphicsConfig.surfaceConfiguration.height);
            status = true;
''')
edit('gfx/depth_peek.cpp','void initialize() {\n','void initialize() {\n'+D+'  return; // needs a compute shader; Prime 3 reads its depth through small copies (readback/gpu.cpp) instead\n#endif\n')
p='gfx/pipeline_cache.cpp'
edit(p,'  auto ret = sqlite3_open(path.c_str(), &g_pipelineCacheDb);\n',D+'''  // Horizon has no file locks and only this program uses the file.
  auto ret = sqlite3_open_v2(path.c_str(), &g_pipelineCacheDb, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, "unix-none");
#else
  auto ret = sqlite3_open(path.c_str(), &g_pipelineCacheDb);
#endif
''')
either(p,'  ret = sqlite::exec(g_pipelineCacheDb, "PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL;");\n','  ret = sqlite::exec(g_pipelineCacheDb, "PRAGMA journal_mode=MEMORY; PRAGMA synchronous=OFF;");\n')
either('webgpu/gpu_cache.cpp','static bool cache_broken;\n','static bool cache_broken = true; // nothing to cache for the Null device\n')
# Copies read back into guest memory: the PC packs them with a compute shader, here the processor does it.
edit('gfx/readback/readback.hpp','  Range params;\n  uint32_t wordCount = 0;\n};','  Range params;\n  uint32_t wordCount = 0;\n'+D+'  CopyPackParams values;\n  uint64_t offset = 0; // in the staging buffer\n  uint32_t stride = 0;\n#endif\n};')
edit('gx/readback.cpp','        .wordCount = params.wordCount,\n','        .wordCount = params.wordCount,\n'+D+'        .values = params,\n#endif\n')
r='gfx/readback/gpu.cpp'
edit(r,'void on_mapped(Job& job,',D+open('D:/mp3recomp/switch/cpu_pack.inc').read()+'#endif\n\nvoid on_mapped(Job& job,')
edit(r,'  if (data != nullptr) {\n    complete_job(job, {data, job.outputBytes});\n',D+'''  if (data != nullptr) {
    complete_job(job, pack_copies(job, data));
#else
  if (data != nullptr) {
    complete_job(job, {data, job.outputBytes});
#endif
''')
edit(r,'void initialize() {\n  if (!webgpu::g_hasCoreFeatures) {','void initialize() {\n'+D+'  set_supported(true);\n  return;\n#endif\n  if (!webgpu::g_hasCoreFeatures) {')
edit(r,'''  const auto& scratch = ensure_scratch(job->outputBytes);
''',D+'''  if (job->kind != JobKind::Copy) {
    fail_job(*job, "only copies can be read back on the Switch");
    return;
  }
  uint64_t bytes = 0;
  for (auto& source : job->copies) {
    source.offset = bytes;
    source.stride = AURORA_ALIGN(source.texture->size.width * copy_pixel_bytes(source.texture->format), 256);
    bytes += uint64_t{source.stride} * source.texture->size.height;
  }
  job->bufferBytes = staging_bucket(bytes);
  job->buffer = acquire_buffer(job->bufferBytes);
  for (const auto& source : job->copies) {
    const wgpu::TexelCopyTextureInfo from{.texture = source.texture->texture};
    const wgpu::TexelCopyBufferInfo to{
        .layout = {.offset = source.offset, .bytesPerRow = source.stride, .rowsPerImage = source.texture->size.height},
        .buffer = job->buffer,
    };
    cmd.CopyTextureToBuffer(&from, &to, &source.texture->size);
  }
  frame.afterSubmitCallbacks.emplace_back([job] { map_job(job); });
  return;
#endif
  const auto& scratch = ensure_scratch(job->outputBytes);
''')
either(r,'  const auto* data = static_cast<const uint8_t*>(buffer.GetConstMappedRange(0, job.outputBytes));\n','  const auto* data = static_cast<const uint8_t*>(buffer.GetConstMappedRange(0, job.bufferBytes));\n')
either(r,'  buffer.MapAsync(wgpu::MapMode::Read, 0, job->outputBytes, wgpu::CallbackMode::AllowSpontaneous,\n','  buffer.MapAsync(wgpu::MapMode::Read, 0, job->bufferBytes, wgpu::CallbackMode::AllowSpontaneous,\n')
either(a,'        wgpu::ConvertibleStatus status = wgpu::Status::Error;\n','        bool status = false;\n')
either('gfx/frame.hpp','inline constexpr size_t StagingBufferCount = FrameSlotCount + 3;\n','inline constexpr size_t StagingBufferCount = FrameSlotCount + 1; // 79 MiB each\n')
# n / 3 for n < 64, without a 32-bit multiply (slow on the Switch's GPU, and emulators lack it)
either('gx/shader.cpp','    return fmt::format("((raw_fetch_u8_1(&{}, {}) & 0x3fu) / 3u)", buf, offs);\n','    return fmt::format("(((raw_fetch_u8_1(&{}, {}) & 0x3fu) * 43u) >> 7u)", buf, offs);\n')
print('edits made:',n)
