"""Prime 3's changes to switch/deko (a copy of KartPadNX/switch/deko): folder names and WebGPU immediates."""
import glob,re
D='D:/mp3recomp/switch/deko/'
for f in glob.glob(D+'**/*.*',recursive=True):
    if not f.endswith(('.cpp','.h','.hpp','.inc')): continue
    s=open(f,encoding='utf8',newline='').read();t=s.replace('/switch/kartpad','/switch/prime3')
    if t!=s: open(f,'w',encoding='utf8',newline='').write(t);print('paths',f[len(D):])
def edit(name,old,new):
    s=open(D+name,encoding='utf8',newline='').read()
    if new in s: return
    assert s.count(old)==1,(name,old,s.count(old))
    open(D+name,'w',encoding='utf8',newline='').write(s.replace(old,new));print('edit',name)
edit('backend_internal.h','  Pipeline *boundPipeline = nullptr;\n','''  // The immediates block (Prime 3: Aurora's DrawImmediateData), bound at kImmediatesUboSlot of the stages that use it.
  std::array<uint32_t, 16> immediates{};
  bool immediatesDirty = true;
  uint32_t immediatesGeneration = 0;
  Pipeline *boundPipeline = nullptr;
''')
edit('backend_internal.h','  std::vector<VtxDummy>','') if False else None
edit('backend_commands.cpp','''  if (state.dirtyGroups != 0) {
    bind_stage(p->vs, DkStage_Vertex);
    bind_stage(p->fs, DkStage_Fragment);
    state.dirtyGroups = 0;
  }
''','''  if (state.dirtyGroups != 0) {
    bind_stage(p->vs, DkStage_Vertex);
    bind_stage(p->fs, DkStage_Fragment);
    state.dirtyGroups = 0;
  }
  if (p->immediateStages != 0 &&
      (state.immediatesDirty || state.immediatesGeneration != state.bindings.generation)) {
    // Uniform memory is read in place by the GPU, so every change gets its own block of this frame's stream.
    constexpr uint32_t kBytes = (sizeof state.immediates + DK_UNIFORM_BUF_ALIGNMENT - 1) & ~(DK_UNIFORM_BUF_ALIGNMENT - 1);
    if (state.immediatesDirty || !state.immediatesBlock) {
      state.immediatesBlock = stream_alloc(kBytes, DK_UNIFORM_BUF_ALIGNMENT);
      if (!state.immediatesBlock)
        return false;
      std::memcpy(state.immediatesBlock.cpu, state.immediates.data(), sizeof state.immediates);
    }
    if (p->immediateStages & 1)
      dkCmdBufBindUniformBuffer(R.cmd, DkStage_Vertex, kImmediatesUboSlot, state.immediatesBlock.gpu, kBytes);
    if (p->immediateStages & 2)
      dkCmdBufBindUniformBuffer(R.cmd, DkStage_Fragment, kImmediatesUboSlot, state.immediatesBlock.gpu, kBytes);
    state.immediatesDirty = false;
    state.immediatesGeneration = state.bindings.generation;
  }
''')
edit('backend_internal.h','  bool immediatesDirty = true;\n','  StreamAlloc immediatesBlock{};  // where this pass last wrote them (valid: a pass never outlives its frame)\n  bool immediatesDirty = true;\n')
edit('backend_internal.h','  int refs = 1;\n};\nextern std::unordered_map<WGPURenderPipeline,','  uint8_t immediateStages = 0;  // bit 0: the vertex stage reads the immediates, bit 1: the fragment stage\n  int refs = 1;\n};\nextern std::unordered_map<WGPURenderPipeline,')
edit('backend_pipelines.cpp','  const uint64_t stagesUs = kd::micros_since(stagesStart);\n','''  const uint64_t stagesUs = kd::micros_since(stagesStart);
  for (const auto &slot : p->vs.slots)
    if (slot.kind == swdk::SlotBinding::Kind::Immediates) p->immediateStages |= 1;
  for (const auto &slot : p->fs.slots)
    if (slot.kind == swdk::SlotBinding::Kind::Immediates) p->immediateStages |= 2;
''')
edit('backend_commands.cpp','  GpuCheckpoint checkpoint(indexed ? "indexed draw" : "draw", count, instances, first);\n  bind_pipeline();\n','  GpuCheckpoint checkpoint(indexed ? "indexed draw" : "draw", count, instances, first);\n  if (!bind_pipeline())\n    return;  // this frame\'s stream memory is full (logged)\n')
s=open(D+'backend_commands.cpp',encoding='utf8',newline='').read()
if '__wrap_wgpuRenderPassEncoderSetImmediates' not in s:
    i=s.index('void __wrap_wgpuRenderPassEncoderEnd(')
    s=s[:i]+'''void __wrap_wgpuRenderPassEncoderSetImmediates(WGPURenderPassEncoder p, uint32_t offset, const void *data,
                                               size_t size) {
  std::array<uint32_t, 16> words{};
  if (offset % 4 || size % 4 || offset + size > sizeof words)
    swdk::fatal("Unsupported immediates: %u bytes at %u", unsigned(size), unsigned(offset));
  std::memcpy(words.data(), data, size);
  kd::record_pass(p, [words, first = offset / 4, n = uint32_t(size / 4)] {
    std::copy_n(words.begin(), n, kd::state.immediates.begin() + first);
    kd::state.immediatesDirty = true;
  });
}
'''+s[i:]
    open(D+'backend_commands.cpp','w',encoding='utf8',newline='').write(s);print('immediates wrapper')
sy=set()
for f in glob.glob(D+'backend_*.cpp')+[D+'aurora/dk_objects.cpp']: sy|=set(re.findall(r'__wrap_(wgpu\w+)\(',open(f,encoding='utf8').read()))
open(D+'wrap-symbols.txt','w',newline='\n').write('\n'.join(sorted(sy))+'\n');print(len(sy),'wrapped')
