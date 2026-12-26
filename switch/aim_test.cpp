// aim_test: a made-up Joy-Con, held in many ways, turns right and up; Aim must say so, also when the sensor counts the other way round.
#include "../wiicompiled/runtime/include/lever_motion.h"
#include <cstdio>
using V = float[3];
static void Rot(float (&m)[3][3], const float* w, float dt) { // world-from-device, turned by w (device frame)
    float a = std::sqrt(w[0]*w[0]+w[1]*w[1]+w[2]*w[2]); if (a == 0) return; float k[3]={w[0]/a,w[1]/a,w[2]/a}, c=std::cos(a*dt), s=std::sin(a*dt), r[3][3], n[3][3];
    for (int i=0;i<3;++i) for (int j=0;j<3;++j) r[i][j]=k[i]*k[j]*(1-c)+(i==j?c:0);
    r[0][1]-=k[2]*s; r[0][2]+=k[1]*s; r[1][0]+=k[2]*s; r[1][2]-=k[0]*s; r[2][0]-=k[1]*s; r[2][1]+=k[0]*s;
    for (int i=0;i<3;++i) for (int j=0;j<3;++j) n[i][j]=m[i][0]*r[0][j]+m[i][1]*r[1][j]+m[i][2]*r[2][j];
    std::copy(&n[0][0],&n[0][0]+9,&m[0][0]);
}
int main() {
    int bad = 0, n = 0;
    for (float sign : {1.0f, -1.0f}) for (float pitch : {-40.f, 0.f, 30.f, 60.f}) for (float roll : {-80.f, -30.f, 0.f, 45.f, 90.f}) {
        float m[3][3] = {{1,0,0},{0,1,0},{0,0,1}}; const float p[3]={pitch/57.2958f,0,0}, q[3]={0,roll/57.2958f,0}; Rot(m,p,1); Rot(m,q,1);
        LeverMotion::Aim aim; float right = 0, up = 0; const float dt = 1/60.f; float yaw = 0, tilt = 0;
        for (int i = 0; i < 600; ++i) { // first wave about so the direction can be told, then measure: right 40 degrees, up 20
            const bool measure = i >= 480; const float wr = measure ? 0.35f : 0.8f*std::sin(i*0.05f), wu = measure ? 0.17f : 0.8f*std::cos(i*0.07f);
            // world: x right, y forward, z up. Turning right: about -z; up: about the level axis to the right of where it points.
            float fx=m[0][1], fy=m[1][1], fl=std::hypot(fx,fy); const float ax[3]={fy/fl*wu, -fx/fl*wu, -wr}; float w[3];
            for (int j=0;j<3;++j) w[j]=m[0][j]*ax[0]+m[1][j]*ax[1]+m[2][j]*ax[2];
            LeverMotion::Reading r; r.kind=LeverMotion::Kind::Remote; r.x=-m[2][0]; r.y=-m[2][1]; r.z=-m[2][2]; r.wx=sign*w[0]/6.28319f; r.wy=sign*w[1]/6.28319f; r.wz=sign*w[2]/6.28319f;
            r.spin=std::sqrt(w[0]*w[0]+w[1]*w[1]+w[2]*w[2])/6.28319f; const auto o = aim.Update(r, dt); if (measure) { right+=o.right*dt; up+=o.up*dt; yaw+=wr*dt; tilt+=wu*dt; } Rot(m,w,dt); }
        ++n; if (std::fabs(right-yaw) > 0.06f || std::fabs(up-tilt) > 0.06f) { ++bad; std::printf("sign %+.0f pitch %.0f roll %.0f: right %.2f of %.2f, up %.2f of %.2f\n", sign, pitch, roll, right, yaw, up, tilt); }
    }
    std::printf("%d ways of holding, %d wrong\n", n, bad); return bad != 0;
}
