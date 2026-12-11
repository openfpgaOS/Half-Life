"""Keep hot visual vectors in float and hoist invariant precise time math."""
def apply(source, overlay, renderer):
    def patch(name, replacements):
        original = (source / name).read_text()
        changed = overlay.files[name].read_text() if name in overlay.files else original
        for old, new in replacements:
            if old not in changed:
                raise ValueError("Review float math overlay: " + name + ": " + old)
            changed = changed.replace(old, new)
        overlay.patch(name, [(original, changed)])

    patch("engine/client/dll_int/cl_pmove.c", [
        ("double\t\tf = 1.0;", "float\t\tf = 1.0f;"),
    ])
    patch("engine/client/cl_frame.c", [
        ("double\tfrac;", "float\tfrac;"),
        ("double frac = (t - t1) / (t2 - t1);", "float frac = (t - t1) / (t2 - t1);"),
        ("frac = bound( 0.0, frac, 1.2 );", "frac = bound( 0.0f, frac, 1.2f );"),
    ])
    patch("engine/client/cl_efx.c", [
        ('#include "common.h"', '#include "common.h"\n#include "clock_math.h"'),
        ("static qboolean CL_BeamAttemptToDie( BEAM *pBeam )",
         "static qboolean CL_BeamAttemptToDie( BEAM *pBeam, float deadline )"),
        ("pBeam->die > cl.time", "pBeam->die > deadline"),
        ("static void CL_FreeDeadBeams( void )\n{",
         "static void CL_FreeDeadBeams( void )\n{\n"
         "    if(!cl_active_beams)return;\n"
         "    const float deadline=HLP_ClockBounds(cl.time)->before;"),
        ("CL_BeamAttemptToDie( pBeam )", "CL_BeamAttemptToDie( pBeam, deadline )"),
        ("void R_FreeDeadParticles( particle_t **ppparticles )\n{",
         'void R_FreeDeadParticles( particle_t **ppparticles )\n{\n'
         "    const float deadline=HLP_ClockBounds(cl.time)->after;"),
        ("kill->die < cl.time", "kill->die < deadline"),
        # Keep this exported interface intact; particle vectors are float.
        ("void CL_ThinkParticle( double frametime, particle_t *p )\n{",
         "void CL_ThinkParticle( double precise_step, particle_t *p )\n{\n"
         "    float frametime=(float)precise_step;"),
    ])
    patch("engine/server/sv_game.c", [
        ('#include "common.h"', '#include "common.h"\n#include "clock_math.h"'),
        ("\tdelta = ( sv.time - sv.lastchecktime );",
         "\tdelta = HLP_ClockDifference(sv.time,sv.lastchecktime);"),
        ("\tyaw = DEG2RAD( yaw );\n\tvec3_t move = { cos( yaw ) * dist, sin( yaw ) * dist, 0.0f };",
         "\tfloat sy,cy;HLP_DegSinCos(yaw,&sy,&cy);\n"
         "\tvec3_t move = { cy * dist, sy * dist, 0.0f };"),
    ])
    patch("public/xash3d_mathlib.h", [
        (f"SinCos( DEG2RAD( angles[{axis}] ) * 0.5f, &s{letter}, &c{letter} );",
         f"HLP_DegSinCos( angles[{axis}] * 0.5f, &s{letter}, &c{letter} );")
        for axis,letter in (("YAW","y"),("PITCH","p"),("ROLL","r"))
    ])
    patch("engine/common/net_encode.c", [
        (f"Q_rint( val_{letter} * 100.0 )", f"HLP_RoundFloatProduct(val_{letter},100.0f)")
        for letter in ("a","b")
    ])
    patch("engine/client/cl_view.c", [
        ("\tfloat x = width / tan( DEG2RAD( *fov_x ) * 0.5f );", """
    static struct { float key[3],result; int valid; } cache[4];
    static unsigned next;
    float key[3]={*fov_x,width,height};
    for(unsigned i=0;i<4;i++)
        if(cache[i].valid&&!memcmp(cache[i].key,key,sizeof key))return cache[i].result;
\tfloat x = width / tan( DEG2RAD( *fov_x ) * 0.5f );"""),
        ("\treturn RAD2DEG( half_fov_y ) * 2;", """
    float result=RAD2DEG( half_fov_y ) * 2;
    unsigned slot=next++&3;
    memcpy(cache[slot].key,key,sizeof key);
    cache[slot].result=result;cache[slot].valid=1;
    return result;"""),
    ])
    if renderer != "gpu":
        return
    patch("ref/gl/gl_frustum.c", [
        ("SinCos( DEG2RAD( flFovX ) * 0.5f, &xs, &xc );",
         "HLP_DegSinCos( flFovX * 0.5f, &xs, &xc );"),
        ("SinCos( DEG2RAD( flFovY ) * 0.5f, &xs, &xc );",
         "HLP_DegSinCos( flFovY * 0.5f, &xs, &xc );"),
    ])
    patch("ref/gl/gl_rmain.c", [
        ("\tGLfloat zFar = Q_max( 256.0f, RI.farClip );", """
\tGLfloat zFar = Q_max( 256.0f, RI.farClip );
    static struct { float key[4]; matrix4x4 matrix; int valid; } cache[2];
    static unsigned next;
    float key[4]={RI.rvp.fov_x,RI.rvp.fov_y,zFar,(float)(tr.rotation&1)};
    for(unsigned i=0;i<2;i++)
        if(cache[i].valid&&!memcmp(cache[i].key,key,sizeof key)){
            memcpy(m,cache[i].matrix,sizeof(matrix4x4));return;
        }"""),
        ("\t\tMatrix4x4_CreateProjection( m, xMax, xMin, yMax, yMin, zNear, zFar );\n\t}",
         """\t\tMatrix4x4_CreateProjection( m, xMax, xMin, yMax, yMin, zNear, zFar );
\t}
    unsigned slot=next++&1;
    memcpy(cache[slot].key,key,sizeof key);
    memcpy(cache[slot].matrix,m,sizeof(matrix4x4));cache[slot].valid=1;"""),
    ])
    patch("ref/gl/gl_beams.c", [
        ("void CL_DrawBeams( int fTrans, BEAM *active_beams )\n{",
         "void CL_DrawBeams( int fTrans, BEAM *active_beams )\n{\n"
         "    const float frame_step=gp_cl->time-gp_cl->oldtime;"),
        ("R_BeamDraw( pBeam, gp_cl->time -   gp_cl->oldtime );", "R_BeamDraw( pBeam, frame_step );"),
    ])
    patch("ref/gl/gl_studio.c", [
        ("double\tdfdt, f;", "float\tdfdt, f;"),
        ("(time - e->curstate.animtime) * e->curstate.framerate * pseqdesc->fps",
         "(float)(time - e->curstate.animtime) * e->curstate.framerate * pseqdesc->fps"),
        ("pseqdesc->numframes - 1.001", "pseqdesc->numframes - 1.001f"),
        ("( g_studio.time - e->curstate.animtime ) / 0.1f",
         "(float)( g_studio.time - e->curstate.animtime ) / 0.1f"),
    ])
    patch("ref/gl/gl_rsurf.c", [
        ('#include "gl_local.h"', '#include "gl_local.h"\n#include "pocket_texture_time.h"'),
        ("(int)(gp_cl->time * speed)", "HLP_TextureTick(gp_cl->time,speed)"),
    ])
