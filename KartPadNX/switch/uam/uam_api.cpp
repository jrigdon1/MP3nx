// uam_api.h on top of uam's DekoCompiler (one thread only, see the header)
#include "source/uam_timing.h"
extern "C" { uint64_t uam_phase_ns[UAM_T_COUNT]; void glsl_frontend_set_conservative(bool on); }
#include "uam_api.h"

#include "compiler_iface.h"
#include "uam_log.h"

namespace uam {
namespace {

void append_log(const char* msg, void* user) {
    static_cast<std::string*>(user)->append(msg);
}

pipeline_stage to_pipeline_stage(Stage s) {
    switch (s) {
        case Stage::Vertex: return pipeline_stage_vertex;
        case Stage::TessCtrl: return pipeline_stage_tess_ctrl;
        case Stage::TessEval: return pipeline_stage_tess_eval;
        case Stage::Geometry: return pipeline_stage_geometry;
        case Stage::Fragment: return pipeline_stage_fragment;
        case Stage::Compute: return pipeline_stage_compute;
    }
    return pipeline_stage_fragment;
}

bool g_resident = false;

}  // namespace

void init(bool resident_frontend) {
    glsl_frontend_init();
    g_resident = resident_frontend;
    DekoCompiler::SetFrontendResident(resident_frontend);
}

void shutdown() {
    if (g_resident) glsl_frontend_exit();
    g_resident = false;
    DekoCompiler::SetFrontendResident(false);
}

const uint64_t* phase_ns() { return uam_phase_ns; }

void set_conservative(bool on) { glsl_frontend_set_conservative(on); }

Result compile(Stage stage, const char* glsl) {
    const uint64_t t0 = uam_now_ns();
    struct Total { uint64_t t0; ~Total() { uam_phase_ns[UAM_T_TOTAL] += uam_now_ns() - t0; } } total{t0};
    Result r;
    uam_set_log_callback(append_log, &r.log);
    {
        DekoCompiler c(to_pipeline_stage(stage), 3);
        r.ok = glsl && c.CompileGlsl(glsl);
        if (r.ok) c.WriteDksh(r.dksh);
    }
    uam_set_log_callback(nullptr, nullptr);
    return r;
}

}  // namespace uam
