#!/usr/bin/env python3
"""Cross-compile upstream Half-Life client/server into isolated static modules.

The vendor checkout is never changed. A force-included build.h overlay adds
openfpgaOS to upstream platform detection. Source lists come from upstream CMake.
Relocatable linking followed by symbol renaming provides DLL namespace isolation
without an on-device dynamic linker. Compiler dependency files support rebuilds.
"""
import argparse
import difflib
import hashlib
import json
from pathlib import Path
import os
import re
import shlex
import subprocess
import sdk_modules
import unused_work_overlay
from entity_index import instrument as instrument_entity_stores

ROOT = Path(__file__).resolve().parents[1]


SIZE_FLAGS = ["-Os", "-falign-functions=2", "-falign-loops=1", "-falign-jumps=1", "-falign-labels=1"]
_cold = None


def pgo_arguments(parser):
    """Options of a profile-guided build (src/halflife/port.mk PGO=generate|use)."""
    parser.add_argument("--pgo-flags", default="", help="compiler flags of the PGO mode")
    parser.add_argument("--pgo-modules", default="", help="modules that get --pgo-flags")
    parser.add_argument("--pgo-renderer-flags", default="", help="further flags for the renderer module")
    parser.add_argument("--file-prefix-as", help="record __FILE__ under the output as this directory")


def pgo_options(args):
    return {"flags": shlex.split(args.pgo_flags), "modules": set(args.pgo_modules.split()),
            "extra": {"renderer": shlex.split(args.pgo_renderer_flags)}, "prefix_as": args.file_prefix_as}


def prefix_flags(output, pgo):
    """Keep __FILE__ strings of overlay sources independent of the output directory."""
    return [f"-ffile-prefix-map={output}/={pgo['prefix_as']}/"] if pgo and pgo.get("prefix_as") else []


def module_pgo_flags(pgo, module):
    """Flags of a profile-guided build. In a training build the modules that are
    not instrumented are compiled for size: their speed does not matter there,
    the memory they leave to the instrumented one does (tools/pgo.py)."""
    if not pgo:
        return []
    if module not in pgo["modules"]:
        return list(SIZE_FLAGS) if any(f.startswith("-fprofile-generate") for f in pgo["flags"]) else []
    return list(pgo["flags"]) + pgo["extra"].get(module, [])


def size_flags(unit):
    """Flags that compile a cold source file (src/halflife/cold_units.txt) for size."""
    global _cold
    if _cold is None:
        _cold = {line.strip() for line in (ROOT / "src/halflife/cold_units.txt").read_text().splitlines()
                 if line.strip() and line[0] != "#"}
    parts = Path(unit).resolve().with_suffix("").parts
    return list(SIZE_FLAGS) if any("/".join(parts[i:]) in _cold for i in range(len(parts))) else []


def run(command, **kwargs):
    result = subprocess.run([str(v) for v in command], text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, **kwargs)
    if result.returncode:
        raise RuntimeError(f"Command failed ({result.returncode}): {shlex.join(map(str, command))}\n{result.stdout}")
    return result.stdout


def write_changed(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    if not path.exists() or path.read_text() != text:
        path.write_text(text)


def repository_info(source):
    """Use checkout provenance, or the recorded state in a source distribution."""
    source = Path(source)
    if (source / ".git").exists():
        return {"commit": run(["git", "-C", source, "rev-parse", "HEAD"]).strip(),
                "date": run(["git", "-C", source, "log", "-1", "--format=%cs"]).strip(),
                "dirty": run(["git", "-C", source, "status", "--porcelain"]).splitlines(),
                "submodules": run(["git", "-C", source, "submodule", "status", "--recursive"]).splitlines()}
    return json.loads((source / ".pocket-source.json").read_text())


def source_lists(source):
    result = {}
    for module, directory, variable in (("server", "dlls", "SVDLL_SOURCES"),
                                         ("client", "cl_dll", "CLDLL_SOURCES")):
        cmake = (source / directory / "CMakeLists.txt").read_text()
        blocks = re.findall(r"(?:set\s*\(\s*|list\(APPEND\s+)" + variable + r"\s+([^)]*)\)", cmake)
        # Only literal source blocks: conditional BSD strlcpy/strlcat fallbacks
        # are unnecessary because the Pocket musl supplies both functions.
        units = []
        for block in blocks:
            for name in block.split():
                if name.endswith((".c", ".cpp")) and "external/openbsd" not in name:
                    units.append((source / directory / name).resolve())
        units.append(source / "game_shared/vcs_info.c")
        if module == "client":
            for pattern in ("*.cpp", "controls/*.cpp", "platform/common/*.cpp",
                            "platform/posix/*.cpp", "platform/xash3d-fwgs/*.cpp"):
                units.extend((source / "freevgui").glob(pattern))
        units = sorted(set(units))
        if len(units) < 70 or any(not unit.is_file() for unit in units):
            raise ValueError(f"Incomplete {module} source list or missing FreeVGUI submodule")
        result[module] = units
    return result


def build_header(source, output):
    original = (source / "public/build.h").read_text()
    needle = "\t#if defined __linux__\n"
    if original.count(needle) != 1:
        raise ValueError("Review the build.h platform overlay for this upstream revision")
    overlay = original.replace(needle, "\t#if defined __OPENFPGAOS__\n\t\t#define XASH_OPENFPGAOS 1\n\t#elif defined __linux__\n")
    write_changed(output / "include/build.h", overlay)


def source_overlay(source, output):
    original = (source / "cl_dll/ammo.cpp").read_text()
    before = "\t\t\t\t\tgpActiveSel = wsp;\n\t\t\t\t\treturn;"
    if original.count(before) != 2:
        raise ValueError("Review Pocket next/previous weapon fast-switch overlay")
    changed = original.replace(before, """                    gpActiveSel = wsp;
                    // Pocket's weapon-cycle button selects without a second
                    // attack-button press, matching slot-key fast switching.
                    if( CVAR_GET_FLOAT( "hud_fastswitch" ) != 0 )
                    {
                        ServerCmd( wsp->szName );
                        g_weaponselect = wsp->iId;
                        gpLastSel = wsp;
                        gpActiveSel = NULL;
                        PlaySound( "common/wpn_select.wav", 1 );
                    }
                    return;""")
    path = output / "overlay/cl_dll/ammo.cpp"
    write_changed(path, changed)
    patches = list(difflib.unified_diff(original.splitlines(True), changed.splitlines(True),
                                      "a/cl_dll/ammo.cpp", "b/cl_dll/ammo.cpp"))
    overlays = {source / "cl_dll/ammo.cpp": path}
    # A graph that fails to load must not leave node counts without arrays.
    name = "dlls/nodes.cpp"
    original = (source / name).read_text()
    failed = "ShortFile:\nNoMemory:\n\tFREE_FILE( aMemFile );\n\treturn FALSE;"
    if original.count(failed) != 1:
        raise ValueError("Review Pocket navigation graph failure overlay")
    changed = original.replace(failed, "ShortFile:\nNoMemory:\n\tFREE_FILE( aMemFile );\n\tInitGraph();\n\treturn FALSE;")
    path = output / "overlay" / name
    write_changed(path, changed)
    patches += difflib.unified_diff(original.splitlines(True), changed.splitlines(True), "a/" + name, "b/" + name)
    overlays[source / name] = path
    name = "dlls/util.cpp"
    original = (source / name).read_text()
    loop = "for( int i = 1; i < gpGlobals->maxEntities; i++, pEdict++ )"
    if original.count(loop) != 2:
        raise ValueError("Review Pocket entity-query bounds for this HLSDK revision")
    changed = 'extern "C" int HLP_ServerEntityLimit(void);\n' + original.replace(
        loop, "const int entityLimit = HLP_ServerEntityLimit();\n\tfor( int i = 1; i < entityLimit; i++, pEdict++ )")
    start=changed.index('int UTIL_EntitiesInBox(')
    end=changed.index('int UTIL_MonstersInSphere(',start)
    box=changed[start:end].replace('const int entityLimit = HLP_ServerEntityLimit();',
        'edict_t *base=pEdict-1;\n    unsigned short ids[512];\n    int indexed=HLP_EntityBoxQuery(&mins.x,&maxs.x,flagMask,ids,512);\n    const int entityLimit = HLP_ServerEntityLimit();')
    box=box.replace('for( int i = 1; i < entityLimit; i++, pEdict++ )\n\t{',
        'for( int cursor=0,i=1; indexed>=0 ? cursor<indexed : i<entityLimit; cursor++,i++ )\n\t{\n        pEdict=base+(indexed>=0?ids[cursor]:i);')
    changed=changed[:start]+box+changed[end:]
    # EntvarsKeyvalue: the first gEntvarsDescription entry whose name equals the
    # key under stricmp, found through an ASCII case-folded hash of the
    # constant table instead of a scan of every field per keyvalue.
    kv_loop = '''	for( i = 0; i < (int)ENTVARS_COUNT; i++ )
	{
		pField = &gEntvarsDescription[i];

		if( !stricmp( pField->fieldName, pkvd->szKeyName ) )
		{'''
    if changed.count(kv_loop) != 1:
        raise ValueError("Review EntvarsKeyvalue lookup for this HLSDK revision")
    changed = changed.replace(kv_loop, '''	for( i = HLP_EntvarsFieldIndex( pkvd->szKeyName ); i >= 0; i = -1 )
	{
		pField = &gEntvarsDescription[i];

		{''')
    kv_fn = "void EntvarsKeyvalue( entvars_t *pev, KeyValueData *pkvd )\n{"
    changed = changed.replace(kv_fn, '''static unsigned HLP_EntvarsHash( const char *s )
{
	unsigned h = 2166136261u;
	for( ; *s; s++ )
	{
		unsigned char c = (unsigned char)*s;
		if( c >= 'A' && c <= 'Z' ) c += 'a' - 'A';
		h = ( h ^ c ) * 16777619u;
	}
	return h ^ ( h >> 15 );
}
static int HLP_EntvarsFieldIndex( const char *key )
{
	static short table[512];	/* index + 1; 0 = empty */
	static int built;
	if( !built )
	{
		for( int i = 0; i < (int)ENTVARS_COUNT; i++ )
		{
			unsigned h = HLP_EntvarsHash( gEntvarsDescription[i].fieldName );
			int dup = 0;
			for( ; table[h & 511]; h++ )
				if( !stricmp( gEntvarsDescription[table[h & 511] - 1].fieldName, gEntvarsDescription[i].fieldName )) { dup = 1; break; }
			if( !dup ) table[h & 511] = (short)( i + 1 );	/* keep the first of equal names */
		}
		built = 1;
	}
	for( unsigned h = HLP_EntvarsHash( key ); table[h & 511]; h++ )
		if( !stricmp( gEntvarsDescription[table[h & 511] - 1].fieldName, key ))
			return table[h & 511] - 1;
	return -1;
}
''' + kv_fn)
    path = output / "overlay" / name
    write_changed(path, changed)
    overlays[source / name] = path
    patches += difflib.unified_diff(original.splitlines(True), changed.splitlines(True),
                                   "a/" + name, "b/" + name)
    name = "cl_dll/studio_util.cpp"
    original = (source / name).read_text()
    changed = original.replace('#include "studio_util.h"', '#include "studio_util.h"\n#include "render_math.h"')
    # Outputs never overlap inputs here (callers write another bone's matrix);
    # saying so lets the products overlap instead of reloading after each store.
    for before,after in (("void ConcatTransforms( float in1[3][4], float in2[3][4], float out[3][4] )",
                          "void ConcatTransforms( float (*__restrict in1)[4], float (*__restrict in2)[4], float (*__restrict out)[4] )"),
                         ("void QuaternionMatrix( vec4_t quaternion, float (*matrix)[4] )",
                          "void QuaternionMatrix( float *__restrict quaternion, float (*__restrict matrix)[4] )")):
        if changed.count(before)!=1:raise ValueError("Review "+before)
        changed=changed.replace(before,after)
    changed = re.sub(r"\bsin\(", "hlp_render_sin(", changed)
    changed = re.sub(r"\bcos\(", "hlp_render_cos(", changed)
    # Share range reduction and both polynomials for angle/quaternion pairs.
    changed = re.sub(r"(s[ypra]) = hlp_render_sin\( angle \);\s*(c[ypra]) = hlp_render_cos\( angle \);",
                     r"hlp_render_sincos( angle, &\1, &\2 );", changed)
    # Same values: the slerp angle pair is memoized by cosom (render_slerp.h).
    before="\t\t\tomega = acos( cosom );\n\t\t\tsinom = hlp_render_sin( omega );\n"
    if changed.count(before)!=1:raise ValueError("Review client slerp angle memo")
    changed = changed.replace(before, "\t\t\tHLP_RenderSlerpAngle( cosom, &omega, &sinom );\n")
    changed = changed.replace('#include "render_math.h"', '#include "render_math.h"\n#include "render_slerp.h"', 1)
    before="void AngleQuaternion( float *angles, vec4_t quaternion )\n{"
    if changed.count(before)!=1:raise ValueError("Review client quaternion memo")
    changed = changed.replace(before, '''static void __attribute__((noinline)) HLP_AngleQuaternion( float *angles, vec4_t quaternion );
void AngleQuaternion( float *angles, vec4_t quaternion )
{
\tint hit;
\tfloat *cached = HLP_RenderQuatSlot( angles, &hit );
\tif( !cached ) { HLP_AngleQuaternion( angles, quaternion ); return; }
\tif( !hit ) HLP_AngleQuaternion( angles, cached );
\t/* word copies: a memcpy of unknown alignment is a library call on RV32 */
\tfor( int k = 0; k < 4; k++ ) ((uint32_t *)quaternion)[k] = ((const uint32_t *)cached)[k];
}
static void HLP_AngleQuaternion( float *angles, vec4_t quaternion )
{''')
    # The same 48 bytes without a library call (an unknown-alignment memcpy is
    # one on RV32): about 650 a frame with soldiers in view.
    before="void MatrixCopy( float in[3][4], float out[3][4] )\n{\n\tmemcpy( out, in, sizeof( float ) * 3 * 4 );\n}"
    if changed.count(before)!=1:raise ValueError("Review MatrixCopy")
    changed = changed.replace(before, "void MatrixCopy( float in[3][4], float out[3][4] )\n{\n\tfor( int k = 0; k < 12; k++ ) ((uint32_t *)out)[k] = ((const uint32_t *)in)[k];\n}")
    path = output / "overlay" / name
    write_changed(path, changed)
    overlays[source / name] = path
    patches += difflib.unified_diff(original.splitlines(True), changed.splitlines(True), "a/"+name, "b/"+name)
    name="pm_shared/pm_math.c"
    original=(source/name).read_text()
    changed,count=re.subn(r'(s[ypra]) = sin\( angle \);\s*(c[ypra]) = cos\( angle \);',
        r'HLP_GameSinCos( angle, &\1, &\2 );',original)
    if count!=12:raise ValueError("Review shared game angle cache")
    changed='extern void HLP_GameSinCos(float,float *,float *);\n'+changed
    changed=re.sub(r'\bsqrt\(', 'sqrtf(', changed)
    path=output/'overlay'/name;write_changed(path,changed);overlays[source/name]=path
    patches+=difflib.unified_diff(original.splitlines(True),changed.splitlines(True),'a/'+name,'b/'+name)
    name="pm_shared/pm_shared.c"
    original=(source/name).read_text()
    changed=re.sub(r'\bsqrt\(', 'sqrtf(', original)
    path=output/'overlay'/name;write_changed(path,changed);overlays[source/name]=path
    patches+=difflib.unified_diff(original.splitlines(True),changed.splitlines(True),'a/'+name,'b/'+name)
    name="cl_dll/StudioModelRenderer.cpp"
    original=(source/name).read_text()
    # The hardware renderer keeps both transforms equal: the root is copied,
    # and a child of equal parents is the same product. Copy it then; a
    # render effect that moved only the bone transform keeps the product.
    child='\t\t\t\tConcatTransforms( (*m_plighttransform)[pbones[i].parent], bonematrix, (*m_plighttransform)[i] );'
    child2='\t\t\tConcatTransforms( (*m_plighttransform)[pbones[i].parent], bonematrix, (*m_plighttransform)[i] );'
    if original.count(child)!=1 or original.count(child2)!=2:raise ValueError("Review light transform products")
    same='if( !memcmp( (*m_pbonetransform)[pbones[i].parent], (*m_plighttransform)[pbones[i].parent], sizeof( float[3][4] ))) MatrixCopy( (*m_pbonetransform)[i], (*m_plighttransform)[i] ); else '
    original=original.replace(child,'\t\t\t\t'+same+child.strip()).replace(child2,'\t\t\t'+same.replace('if( ','if( hlp_same || ',1)+child2.strip())
    changed=original.replace('engine_studio_api_t IEngineStudio;',
        'engine_studio_api_t IEngineStudio;\n#include "pocket_visual_pose.inc"\n#include "pocket_rigid_pose.inc"\n#include "pocket_rotation_memo.inc"')
    begin=changed.index('void CStudioModelRenderer::StudioCalcRotations(')
    end=changed.index('\n/*',begin)
    body=changed[begin:end]
    rotation_loop='\tfor( i = 0; i < m_pStudioHeader->numbones; i++, pbone++, panim++ )\n'
    rotation_tail='\tif( pseqdesc->motiontype & STUDIO_X )\n'
    if body.count(rotation_loop)!=1 or body.count(rotation_tail)!=1:raise ValueError("Review rotation memo")
    body=body.replace(rotation_loop,'''    uint32_t hlp_key[HLP_POSE_MEMO_WORDS];int hlp_hit;
    hlp_pose_tag_t *hlp_tag=HLP_RotationMemo(hlp_key,m_pStudioHeader,panim,frame,s,adj,&hlp_hit);
    if(hlp_hit)HLP_RotationCopy(hlp_tag,m_pStudioHeader->numbones,pos,q,0);
    else
'''+rotation_loop,1).replace(rotation_tail,'''    if(hlp_tag&&!hlp_hit){
        HLP_RotationCopy(hlp_tag,m_pStudioHeader->numbones,pos,q,1);
        HLP_PoseMemoStore(hlp_tag,hlp_key,m_pStudioHeader->numbones);
    }
'''+rotation_tail,1)
    changed=changed[:begin]+body+changed[end:]
    changed=changed.replace('double dfdt, f;', 'float dfdt, f;').replace('double f;', 'float f;')
    changed=changed.replace('( m_clTime - m_pCurrentEntity->curstate.animtime )',
        '(float)( m_clTime - m_pCurrentEntity->curstate.animtime )')
    changed=changed.replace('( m_clTime - ent->curstate.animtime )',
        '(float)( m_clTime - ent->curstate.animtime )')
    changed=changed.replace('/ 256.0;', '/ 256.0f;').replace('pseqdesc->numframes - 1.001',
        'pseqdesc->numframes - 1.001f')
    changed=changed.replace('void CStudioModelRenderer::Init( void )\n{',
        'void CStudioModelRenderer::Init( void )\n{\n    hlp_anim_lod=gEngfuncs.pfnRegisterVariable("cl_pocket_animlod","1",0);\n    hlp_rigid_cv=gEngfuncs.pfnRegisterVariable("cl_pocket_rigid","1",0);\n    HLP_VisualPoseReset();')
    begin=changed.index('void CStudioModelRenderer::StudioSetupBones( void )')
    end=changed.index('\n/*',begin)
    body=changed[begin:end]
    body=body.replace('\tpanim = StudioGetAnim( m_pRenderModel, pseqdesc );', '''
    hlp_visual_pose *cached_pose=NULL;
    double interval=(m_pPlayerInfo||!m_fDoInterp)?0:HLP_VisualPoseInterval(m_pCurrentEntity,m_pStudioHeader,m_vRenderOrigin,m_vNormal,m_clTime);
    if(interval){
        hlp_visual_pose_key key={};
        key.entity=m_pCurrentEntity;key.header=m_pStudioHeader;
        key.sequence=m_pCurrentEntity->curstate.sequence;key.bones=m_pStudioHeader->numbones;
        memcpy(&key.rate,&m_pCurrentEntity->curstate.framerate,4);
        memcpy(key.controller,m_pCurrentEntity->curstate.controller,4);
        memcpy(key.controller+4,m_pCurrentEntity->latched.prevcontroller,4);
        memcpy(key.blending,m_pCurrentEntity->curstate.blending,2);
        memcpy(key.blending+2,m_pCurrentEntity->latched.prevblending,2);
        key.mouth=m_pCurrentEntity->mouth.mouthopen;
        cached_pose=HLP_VisualPoseGet(&key,m_clTime,f,interval);
        if(cached_pose&&cached_pose->ready){
            memcpy(pos,cached_pose->pos,key.bones*sizeof(pos[0]));
            memcpy(q,cached_pose->q,key.bones*sizeof(q[0]));
            m_pCurrentEntity->latched.prevframe=f;
            goto hlp_pose_ready;
        }
    }
\tpanim = StudioGetAnim( m_pRenderModel, pseqdesc );''',1)
    marker='\tpbones = (mstudiobone_t *)( (byte *)m_pStudioHeader + m_pStudioHeader->boneindex );'
    if body.count(marker)!=1:raise ValueError("Review visual pose save point")
    # Without an effect that moves only the bone transform (StudioFxTransform)
    # both transforms of every bone are equal: no need to compare the parents.
    bone_loop='\n\n\tfor( i = 0; i < m_pStudioHeader->numbones; i++ )\n\t{\n\t\tQuaternionMatrix( q[i], bonematrix );\n'
    if body.count(bone_loop)!=1:raise ValueError("Review equal bone transforms")
    body=body.replace(bone_loop,'''
\tconst int hlp_fx = m_pCurrentEntity->curstate.renderfx;
\tconst bool hlp_same = IEngineStudio.IsHardware() && hlp_fx != kRenderFxDistort && hlp_fx != kRenderFxHologram && hlp_fx != kRenderFxExplode;'''+bone_loop[1:])
    body=body.replace(marker,'''    if(cached_pose){
        memcpy(cached_pose->pos,pos,m_pStudioHeader->numbones*sizeof(pos[0]));
        memcpy(cached_pose->q,q,m_pStudioHeader->numbones*sizeof(q[0]));
        cached_pose->ready=1;
    }
hlp_pose_ready:
'''+marker)
    changed=changed[:begin]+body+changed[end:]
    # The view model is posed twice per frame with the same state: once for its
    # events and attachments, once to be drawn. Keep the first result.
    begin=changed.index('int CStudioModelRenderer::StudioDrawModel( int flags )')
    end=changed.index('\tStudioSaveBones();',begin)
    body=changed[begin:end]
    if body.count('\t\tStudioSetupBones();')!=1:raise ValueError("Review view model pose reuse")
    body=body.replace('\t\tStudioSetupBones();','''\t\tstatic struct
\t\t{
\t\t\tdouble time;
\t\t\tstudiohdr_t *header;
\t\t\tentity_state_t state;
\t\t\tfloat rotation[3][4];
\t\t\tint bones;
\t\t\tfloat (*pose)[3][4]; // both transforms: the hardware renderer keeps them equal
\t\t} weapon;
\t\tconst bool view = m_pCurrentEntity == gEngfuncs.GetViewModel();
\t\tif( view && weapon.header == m_pStudioHeader && weapon.time == m_clTime && weapon.bones == m_pStudioHeader->numbones &&
\t\t\t!memcmp( weapon.rotation, *m_protationmatrix, sizeof( weapon.rotation )) &&
\t\t\t!memcmp( &weapon.state, &m_pCurrentEntity->curstate, sizeof( weapon.state )))
\t\t{
\t\t\tmemcpy( *m_pbonetransform, weapon.pose, weapon.bones * sizeof( weapon.pose[0] ));
\t\t\tmemcpy( *m_plighttransform, weapon.pose, weapon.bones * sizeof( weapon.pose[0] ));
\t\t\tweapon.header = NULL; // one use: the next frame poses again
\t\t}
\t\telse
\t\t{
\t\t\tStudioSetupBones();
\t\t\tif( view && !weapon.pose ) weapon.pose = (float (*)[3][4])malloc( MAXSTUDIOBONES * sizeof( weapon.pose[0] ));
\t\t\tif( view && weapon.pose && IEngineStudio.IsHardware() )
\t\t\t{
\t\t\t\tweapon.time = m_clTime;
\t\t\t\tweapon.header = m_pStudioHeader;
\t\t\t\tweapon.state = m_pCurrentEntity->curstate;
\t\t\t\tweapon.bones = m_pStudioHeader->numbones;
\t\t\t\tmemcpy( weapon.rotation, *m_protationmatrix, sizeof( weapon.rotation ));
\t\t\t\tmemcpy( weapon.pose, *m_pbonetransform, weapon.bones * sizeof( weapon.pose[0] ));
\t\t\t}
\t\t}''')
    # Debris and casings never move against themselves (pocket_rigid_pose.inc).
    # Saved bones serve models that follow this one, which pose it without
    # STUDIO_RENDER first, so a rigid draw has nothing to save.
    marker='\tif( m_pCurrentEntity->curstate.movetype == MOVETYPE_FOLLOW )\n\t{\n\t\tStudioMergeBones( m_pRenderModel );\n\t}\n\telse\n'
    if body.count(marker)!=1:raise ValueError("Review rigid model pose site")
    body=body.replace(marker,'\tconst bool rigid = ( flags & STUDIO_RENDER ) && HLP_RigidPose( this, m_pCurrentEntity, m_pStudioHeader );\n'+marker[:-1]+' if( !rigid )\n')
    changed=changed[:begin]+body+changed[end:].replace('\tStudioSaveBones();','\t// Nothing follows the view model either.\n\tif( !rigid && m_pCurrentEntity != gEngfuncs.GetViewModel() )\n\t\tStudioSaveBones();',1)
    path=output/'overlay'/name;write_changed(path,changed);overlays[source/name]=path
    patches+=difflib.unified_diff(original.splitlines(True),changed.splitlines(True),'a/'+name,'b/'+name)
    # Temporary entities hold float state; the double time arguments made every
    # piece of debris pay for soft double arithmetic several times a frame.
    name="cl_dll/entity.cpp"
    original=(source/name).read_text()
    begin=original.index('void DLLEXPORT HUD_TempEntUpdate (')
    end=original.index('\n}\n',begin)
    head,tail=original[begin:end].split('\tpprev = NULL;\n',1)
    for before,after,count in (('(float)frametime','step',11),('(float)client_time','now',1),
        ('curstate.frame += frametime * 10;','curstate.frame += step * 10.0f;',1),
        ('VectorScale( pTemp->entity.angles, 0.9, ','VectorScale( pTemp->entity.angles, 0.9f, ',1)):
        if tail.count(before)!=count:raise ValueError("Review temporary entity update: %s (%d)"%(before,tail.count(before)))
        tail=tail.replace(before,after)
    marker='\tpTemp = *ppTempEntActive;\n'
    if head.count(marker)!=1:raise ValueError("Review temporary entity update start")
    # A flying entity's world collision: the engine's pfnSetTraceHull and
    # pfnPlayerTrace in one direct call with the same result
    # (src/halflife/xash/pocket_tent_trace.inc).
    world_trace=('\t\t\t\t\tgEngfuncs.pEventAPI->EV_SetTraceHull( 2 );\n\n'
        '\t\t\t\t\tgEngfuncs.pEventAPI->EV_PlayerTrace( pTemp->entity.prevstate.origin, pTemp->entity.origin, PM_STUDIO_BOX | PM_WORLD_ONLY, -1, &pmtrace );\n')
    if tail.count(world_trace)!=1:raise ValueError("Review temporary entity world collision")
    tail=tail.replace(world_trace,'\t\t\t\t\tHLP_TempEntTrace( 2, pTemp->entity.prevstate.origin, pTemp->entity.origin, PM_STUDIO_BOX | PM_WORLD_ONLY, &pmtrace );\n')
    # Those at rest go to the scene in runs (renderer/pocket_tent_rest.inc). The
    # floor stops an entity for good at one place in the update; the next time
    # nothing about it changes any more.
    for before,after in (
        ('\twhile( pTemp )\n\t{\n\t\tint active;\n',
         '\tint resting;\t// (the goto above passes over this)\n\tresting = !g_iUser1 && HLP_TentRestBegin();\n\n'
         '\twhile( pTemp )\n\t{\n\t\tint active;\n\n'
         '\t\tif( ( pTemp->flags & HLP_TENT_REST ) && resting )\n\t\t{\n'
         '\t\t\tTEMPENTITY *const first = pTemp;\n'
         '\t\t\tpTemp = HLP_TentRestRun( pTemp, now, &pprev );\n'
         '\t\t\tif( pTemp != first )\n\t\t\t\tcontinue;\n\t\t}\n'),
        ('pTemp->flags &= ~( FTENT_ROTATE | FTENT_GRAVITY | FTENT_SLOWGRAVITY | FTENT_COLLIDEWORLD | FTENT_SMOKETRAIL);\n',
         'pTemp->flags &= ~( FTENT_ROTATE | FTENT_GRAVITY | FTENT_SLOWGRAVITY | FTENT_COLLIDEWORLD | FTENT_SMOKETRAIL);\n'
         '\t\t\t\t\t\t\t\tpTemp->flags |= HLP_TENT_STOPPED;\n'),
        ("\t\t\t\t\t\tpTemp->flags &= ~FTENT_FADEOUT;\t// Don't fade out, just die\n\t\t\t\t\t}\n\t\t\t\t}\n",
         "\t\t\t\t\t\tpTemp->flags &= ~FTENT_FADEOUT;\t// Don't fade out, just die\n\t\t\t\t\t}\n\t\t\t\t}\n"
         "\t\t\t\telse if( ( pTemp->flags & HLP_TENT_STOPPED ) && life >= 0 &&\n"
         "\t\t\t\t\t!( pTemp->flags & ~( FTENT_FADEOUT | FTENT_PERSIST | FTENT_HITSOUND | HLP_TENT_STOPPED ) ) )\n"
         "\t\t\t\t\tHLP_TentRestMake( pTemp );\n")):
        if tail.count(before)!=1:raise ValueError("Review temporary entities at rest: "+before)
        tail=tail.replace(before,after)
    body=head.replace(marker,'\tconst float step = (float)frametime, now = (float)client_time;\n'+marker)+'\tpprev = NULL;\n'+tail
    changed=(original[:begin]+'extern "C" void HLP_TempEntTrace( int hull, float *start, float *end, int traceFlags, pmtrace_t *tr );\n'
        '#define HLP_TENT_STOPPED ( 1 << 29 )\n#define HLP_TENT_REST ( 1 << 30 )\nextern "C" int HLP_TentRestBegin( void );\n'
        'extern "C" TEMPENTITY *HLP_TentRestRun( TEMPENTITY *t, float now, TEMPENTITY **prev );\nextern "C" void HLP_TentRestMake( TEMPENTITY *t );\n\n'
        +body+original[end:])
    path=output/'overlay'/name;write_changed(path,changed);overlays[source/name]=path
    patches+=difflib.unified_diff(original.splitlines(True),changed.splitlines(True),'a/'+name,'b/'+name)
    # Auto-aim looks at every slot twice per shot and once per frame with a gun;
    # the slots above the highest one ever used are free.
    name="dlls/player.cpp"
    original=(source/name).read_text()
    if original.count(loop)!=1:raise ValueError("Review auto-aim entity loop")
    changed='extern "C" int HLP_ServerEntityLimit(void);\nextern "C" int HLP_AimNext(int,int);\n'+original.replace(loop,
        "const int entityLimit = HLP_ServerEntityLimit();\n\tedict_t *const hlp_first = pEdict;\n"
        "\tfor( int i = HLP_AimNext( 0, entityLimit ); i < entityLimit && ( pEdict = hlp_first + ( i - 1 ), true ); i = HLP_AimNext( i, entityLimit ))")
    path=output/'overlay'/name;write_changed(path,changed);overlays[source/name]=path
    patches+=difflib.unified_diff(original.splitlines(True),changed.splitlines(True),'a/'+name,'b/'+name)
    # A monster whose way is blocked tries eight ever wider detours, walking
    # each in 16-unit steps, and one that looks for cover does so for every
    # place it considers: over 1,500 steps and 300 ms in one frame. Detours of
    # all monsters share a number of steps per frame; a search that runs out
    # fails (the routes over the node graph are tried next, as after any failed
    # detour) and goes on with the next detour when it is asked again.
    name="dlls/monsters.cpp"
    original=(source/name).read_text()
    changed=original
    for before,after in (
        ("int CBaseMonster::CheckLocalMove( const Vector &vecStart,",
         'extern "C" int HLP_PlanSteps(void);\n'
         "static struct { int steps,spent; float time; struct { int entity,next; float time; Vector goal; } search[16]; } hlp_plan;\n"
         "static int HLP_PlanSpent( void )\n{\n"
         "\tconst int budget = HLP_PlanSteps();\n"
         "\tif( hlp_plan.time != gpGlobals->time )\n\t{\n\t\thlp_plan.time = gpGlobals->time;\n\t\thlp_plan.spent = 0;\n\t}\n"
         "\treturn budget > 0 && hlp_plan.spent >= budget;\n}\n\n"
         "int HLP_PlanUnfinished;\n"
         "/* A task that failed because its search ran out of steps goes on at the next think. */\n"
         "int HLP_PlanAgain( int entity )\n{\n"
         "\tstatic struct { int entity,tries; float time; } again[16];\n"
         "\tauto &a = again[entity & 15];\n"
         "\tif( a.entity != entity || a.time > gpGlobals->time || gpGlobals->time - a.time > 0.5f )\n\t{\n\t\ta.entity = entity;\n\t\ta.tries = 0;\n\t}\n"
         "\ta.time = gpGlobals->time;\n"
         "\tif( ++a.tries <= 3 )\n\t\treturn 1;\n\ta.entity = 0;\n\treturn 0;\n}\n\n"
         "int CBaseMonster::CheckLocalMove( const Vector &vecStart,"),
        ("\t\tif( !WALK_MOVE( ENT( pev ), flYaw, stepSize, WALKMOVE_CHECKONLY ) )",
         "\t\thlp_plan.steps++;\n\t\tif( !WALK_MOVE( ENT( pev ), flYaw, stepSize, WALKMOVE_CHECKONLY ) )"),
        ("\tfor( i = 0; i < 8; i++ )\n\t{\n// Debug, Draw the triangulation",
         "\tint hlp_first = 0;\n"
         "\tauto &hlp_search = hlp_plan.search[entindex() & 15];\n"
         "\tif( hlp_search.entity == entindex() && hlp_search.time <= gpGlobals->time && gpGlobals->time - hlp_search.time < 4.0f &&\n"
         "\t\t( hlp_search.goal - vecFarSide ).Length() < 64.0f )\n"
         "\t\thlp_first = hlp_search.next;\n"
         "\thlp_search.entity = 0;\n"
         "\tconst Vector hlp_right = vecRight, hlp_left = vecLeft, hlp_top = vecTop, hlp_bottom = vecBottom;\n"
         "\tfor( int hlp_turn = 0; hlp_turn < 8; hlp_turn++ )\n\t{\n"
         "\t\ti = ( hlp_first + hlp_turn ) & 7;\n"
         "\t\tif( HLP_PlanSpent() )\n\t\t{\n"
         "\t\t\thlp_search.entity = entindex();\n\t\t\thlp_search.next = i;\n\t\t\thlp_search.time = gpGlobals->time;\n\t\t\thlp_search.goal = vecFarSide;\n"
         "\t\t\tHLP_PlanUnfinished = 1;\n\t\t\treturn FALSE;\n\t\t}\n"
         "\t\tif( i == 0 )\n\t\t{\n\t\t\tvecRight = hlp_right;\n\t\t\tvecLeft = hlp_left;\n\t\t\tvecTop = hlp_top;\n\t\t\tvecBottom = hlp_bottom;\n\t\t}\n"
         "\t\telse if( hlp_turn == 0 )\n\t\t{\n"
         "\t\t\tfor( int k = 0; k < i; k++ )\n\t\t\t{\n\t\t\t\tvecRight = vecRight + vecDir;\n\t\t\t\tvecLeft = vecLeft - vecDir;\n"
         "\t\t\t\tif( pev->movetype == MOVETYPE_FLY )\n\t\t\t\t{\n\t\t\t\t\tvecTop = vecTop + vecDirUp;\n\t\t\t\t\tvecBottom = vecBottom - vecDirUp;\n\t\t\t\t}\n\t\t\t}\n\t\t}\n"
         "\t\tstruct HLP_PlanCount { int at = hlp_plan.steps; ~HLP_PlanCount() { hlp_plan.spent += hlp_plan.steps - at; } } hlp_count;\n"
         "// Debug, Draw the triangulation"),
        ("\tVector\t\tvecTop;//","\tVector\t\tvecTop = g_vecZero;//"),
        ("\tVector\t\tvecBottom;//","\tVector\t\tvecBottom = g_vecZero;//")):
        if changed.count(before)!=1:raise ValueError("Review monster detour search: "+before)
        changed=changed.replace(before,after)
    path=output/'overlay'/name;write_changed(path,changed);overlays[source/name]=path
    patches+=difflib.unified_diff(original.splitlines(True),changed.splitlines(True),'a/'+name,'b/'+name)
    name="dlls/schedule.cpp"
    original=(source/name).read_text()
    start="\t\t\tTaskBegin();\n\t\t\tStartTask( pTask );\n"
    entry="void CBaseMonster::MaintainSchedule( void )\n"
    if original.count(start)!=1 or original.count(entry)!=1:raise ValueError("Review monster task start")
    changed=original.replace(entry,"extern int HLP_PlanUnfinished;\nint HLP_PlanAgain( int entity );\n"+entry).replace(start,
        "\t\t\tTaskBegin();\n\t\t\tconst BOOL hlp_failed = HasConditions( bits_COND_TASK_FAILED );\n"
        "\t\t\tHLP_PlanUnfinished = 0;\n\t\t\tStartTask( pTask );\n"
        "\t\t\tif( HLP_PlanUnfinished && !hlp_failed && HasConditions( bits_COND_TASK_FAILED ) && HLP_PlanAgain( entindex() ) )\n\t\t\t{\n"
        "\t\t\t\tClearConditions( bits_COND_TASK_FAILED );\n\t\t\t\tm_iTaskStatus = TASKSTATUS_NEW;\n"
        "\t\t\t\tif( m_Activity != m_IdealActivity )\n\t\t\t\t\tSetActivity( m_IdealActivity );\n\t\t\t\treturn;\n\t\t\t}\n")
    path=output/'overlay'/name;write_changed(path,changed);overlays[source/name]=path
    patches+=difflib.unified_diff(original.splitlines(True),changed.splitlines(True),'a/'+name,'b/'+name)
    # Work whose result nobody uses in a single-player game.
    unused_work_overlay.game(source, output, overlays, patches, write_changed)
    # Direct entvars stores and generic restore/keyvalue writes must all
    # invalidate the engine index, including writes between two searches.
    for unit in sorted((source/"dlls").glob("*")):
        if unit.suffix not in ('.cpp','.h'):continue
        original=(overlays.get(unit,unit)).read_text()
        changed=instrument_entity_stores(original)
        if unit.name=="util.cpp":
            for signature in (
                "void EntvarsKeyvalue( entvars_t *pev, KeyValueData *pkvd )",
                "int CRestore::ReadFields( const char *pname, void *pBaseData, TYPEDESCRIPTION *pFields, int fieldCount )"):
                old=signature+"\n{"
                if original.count(old)!=1:raise ValueError("Review bulk entity store hook: "+signature)
                changed=changed.replace(old,old+"\n    HLP_EntityIndexBulk index_bulk;")
        if unit.name=="triggers.cpp":
            bulk="memcpy( pMulti->pev, pev, sizeof(*pev) );"
            if original.count(bulk)!=1:raise ValueError("Review trigger entvars copy")
            changed=changed.replace(bulk,bulk+"\n    HLP_EntityIndexInvalidate();")
        if changed!=original or unit.suffix in ('.cpp','.h'):
            changed='#include "entity_index.h"\n'+changed
            path=output/"overlay"/unit.relative_to(source)
            write_changed(path,changed);overlays[unit]=path
            patches+=difflib.unified_diff(original.splitlines(True),changed.splitlines(True),
                "a/"+str(unit.relative_to(source)),"b/"+str(unit.relative_to(source)))
    write_changed(output / "pocket.patch", "".join(patches))
    return overlays


def cxx_header_flags(cross):
    # Use the compiler's matching, multilib-selected C++ headers for cmath and
    # initializer_list, but retain the Pocket musl C ABI. Do not add the
    # toolchain's newlib C include directory or link libstdc++.
    output = run([cross + "g++", "-march=rv32imafc", "-mabi=ilp32f",
                  "-E", "-x", "c++", "-v", "/dev/null"])
    paths = []
    inside = False
    for line in output.splitlines():
        if line == "#include <...> search starts here:":
            inside = True
        elif line == "End of search list.":
            inside = False
        elif inside and "/c++/" in line:
            paths.append(Path(line.strip()).resolve())
    if not any((p / "cmath").is_file() for p in paths):
        raise ValueError("The RISC-V toolchain must supply matching C++ headers")
    return [flag for path in paths for flag in ("-isystem", str(path))]


GAME_MODULES = ("server", "client", "menu")
GAME_ALLOCATOR = {"malloc": "hlp_game_malloc", "calloc": "hlp_game_calloc", "realloc": "hlp_game_realloc",
                  "free": "hlp_game_free",
                  # objcopy wants distinct targets for new, new[], delete and delete[].
                  "_Znwj": "hlp_game_new", "_Znaj": "hlp_game_new_array",
                  "_ZdlPv": "hlp_game_delete", "_ZdaPv": "hlp_game_delete_array"}


def namespace_module(cross, output, module, prefix=None):
    raw = output / f"{module}.raw.o"
    symbols = []
    for line in run([cross + "nm", "--extern-only", "--defined-only", "--format=posix", raw]).splitlines():
        fields = line.split()
        if len(fields) >= 2:
            symbols.append((fields[0], fields[1]))
    prefix = prefix or ("hlp_sv_" if module == "server" else "hlp_cl_")
    mapping = output / f"{module}.symbols"
    renames = "".join(f"{name} {prefix}{name}\n" for name, _ in sorted(symbols))
    # A COMDAT group is named by its signature symbol, which for C++ ctor and
    # dtor groups (C5/D5) is local and so missed above. Left alone, the final
    # link keeps one module's group and drops the other's, along with the
    # prefixed symbols the dropped one defined (seen once profiling
    # instrumentation stopped those constructors from being inlined).
    defined = {name for name, _ in symbols}
    signatures = set(re.findall(r"^COMDAT group section \[\s*\d+\] `\.group' \[(.+)\] contains",
                                run([cross + "readelf", "-g", "-W", raw]), re.M))
    renames += "".join(f"{name} {prefix}{name}\n" for name in sorted(signatures - defined))
    if module in GAME_MODULES:
        # Game and menu memory (navigation graphs, HUD lists, menu pages)
        # comes from the engine's page pool. Left to libc it competes with the pool for the last OS
        # pages, and the game writes through some failed allocations.
        # The client module defines its own new/delete on top of malloc.
        renames += "".join(f"{name} {target}\n" for name, target in GAME_ALLOCATOR.items() if name not in defined)
    write_changed(mapping, renames)
    target = output / f"{module}.o"
    if not target.exists() or target.stat().st_mtime_ns < max(raw.stat().st_mtime_ns, mapping.stat().st_mtime_ns):
        run([cross + "objcopy", "--redefine-syms=" + str(mapping), raw, target])
    exports = sorted(name for name, kind in symbols if kind in ("T", "W"))
    lines = ['/* Generated from actual linked symbols; do not edit. */', '#include "modules.h"']
    for index, name in enumerate(exports):
        lines.append(f'extern void symbol_{index}(void) __asm__({json.dumps(prefix + name)});')
    lines.append("static const hlp_export exports[] = {")
    for index, name in enumerate(exports):
        lines.append(f"    {{{json.dumps(name)}, symbol_{index}}},")
    lines += ["};", f"const hlp_module hlp_{module}_module = {{exports, sizeof(exports) / sizeof(exports[0])}};", ""]
    write_changed(output / f"{module}_exports.c", "\n".join(lines))
    return {"defined_globals": len(symbols), "function_exports": len(exports), "prefix": prefix}


def build(source, output, cross, jobs, pgo=None):
    source, output = source.resolve(), output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    provenance = repository_info(source)
    commit = provenance["commit"]
    build_header(source, output)
    sources = source_lists(source)
    overlays = source_overlay(source, output)
    cxx_headers = cxx_header_flags(cross)
    sdk = ROOT / "src/sdk"
    flags = ["-O3", f"-ffile-prefix-map={ROOT}/=",
             "-fno-strict-aliasing", "-fwrapv", "-fno-asynchronous-unwind-tables", "-fno-unwind-tables",
             "-falign-functions=16", "-falign-loops=8", "-fno-tree-loop-distribute-patterns",
             "-MMD", "-MP",
             "-D__OPENFPGAOS__=1", "-DHAVE_STRLCPY=1", "-DHAVE_STRLCAT=1",
             "-D_LINUX=1", "-DLINUX=1", "-Dstricmp=strcasecmp", "-Dstrnicmp=strncasecmp",
             "-D_snprintf=snprintf", "-D_vsnprintf=vsnprintf", "-include", str(output / "include/build.h"),
             f'-DXASH_BUILD_COMMIT="{commit}"', '-DXASH_BUILD_BRANCH="pocket"'] + prefix_flags(output, pgo)
    for line in (source / "mod_options.txt").read_text().splitlines():
        match = re.match(r"([A-Z_0-9]+)=ON\b", line)
        if match:
            flags.append("-D" + match[1])
    if os.environ.get("HLP_CHECK_WORK"):
        flags.append("-DHLP_CHECK_WORK=1")
    includes = ["common", "engine", "pm_shared", "game_shared", "public", "utils/vgui/include",
                "dlls", "dlls/wpn_shared", "cl_dll", "cl_dll/hl"]
    flags += ["-I" + str(source / path) for path in includes]
    flags.insert(0,"-I"+str(output/'overlay/dlls'))
    flags += ["-I" + str(ROOT / "src/halflife/platform")]
    module_options, objects = {}, {}
    # Make paths are absolute and quoted in recipes; this build expects no
    # whitespace in source/output paths because dependency files use Make syntax.
    if any(any(c.isspace() or c in "#$:" for c in str(p)) for p in (source, output, ROOT)):
        raise ValueError("Use source and build paths without whitespace or Make metacharacters")
    for module, units in sources.items():
        objects[module] = []
        module_options[module] = []
        for unit in units:
            unit = overlays.get(unit, unit)
            obj = sdk_modules.object_path(output, module, unit)
            objects[module].append(obj)
            unit_flags = list(flags) + size_flags(unit) + module_pgo_flags(pgo, module)
            if module == "client":
                unit_flags += ["-DCLIENT_DLL=1", "-DINTERNAL_VGUI_SUPPORT=1", "-I" + str(ROOT / "src/halflife/platform")]
            if source / "freevgui" in unit.parents:
                unit_flags += ["-I" + str(source / "freevgui")]
            if unit.suffix == ".cpp":
                compiler = cross + "g++"
                unit_flags = cxx_headers + unit_flags
                # FreeVGUI uses checked dynamic_cast. Its derived HUD classes
                # also need RTTI; the final executable links libsupc++'s RTTI
                # objects with the SDK's allocation/guard runtime and musl.
                unit_flags += ["-std=gnu++11", "-fno-exceptions", "-frtti" if module == "client" else "-fno-rtti",
                               "-fno-threadsafe-statics", "-Wno-invalid-offsetof"]
            else:
                compiler = cross + "gcc"
                unit_flags += ["-std=gnu99"]
            module_options[module].append((unit, unit_flags))
    sdk_modules.generate(output, module_options, cross)
    commands = sdk_modules.compile_commands(output, cross)
    write_changed(output / "compile-flags.json", json.dumps(commands, indent=2) + "\n")
    process = subprocess.run(["make", "-f", str(output / "Makefile"), f"-j{jobs}"], cwd=ROOT,
                             text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    (output / "compile.log").write_text(process.stdout)
    if process.returncode:
        print(process.stdout[-16000:])
        raise RuntimeError(f"HLSDK compilation failed; see {output / 'compile.log'}")
    counts = {module: namespace_module(cross, output, module) for module in sources}
    dependencies = set()
    for module_objects in objects.values():
        for obj in module_objects:
            # Our paths exclude Make metacharacters/whitespace; -MP's extra
            # phony rules follow the first logical dependency line.
            first = obj.with_suffix(".d").read_text().replace("\\\n", " ").splitlines()[0]
            dependencies.update((ROOT / p).resolve() for p in first.split(":", 1)[1].split())
    receipt = {"hlsdk_commit": commit, "freevgui_commit": repository_info(source / "freevgui")["commit"],
               "upstream_dirty": bool(provenance["dirty"]),
               "compiler": run([cross + "gcc", "--version"]).splitlines()[0],
               "architecture": "rv32imafc/ilp32f", "modules": counts,
               "build_system": "src/sdk/sdk.mk", "sdk_make_sha256": hashlib.sha256((sdk / "sdk.mk").read_bytes()).hexdigest(),
               "translation_units": {m: len(v) for m, v in sources.items()},
               "source_sha256": {str(p.relative_to(source)): hashlib.sha256(p.read_bytes()).hexdigest()
                                  for p in sorted(set(p for v in sources.values() for p in v))},
               "compile_input_sha256": {str(p): hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(dependencies)},
               "module_sha256": {m: hashlib.sha256((output / f"{m}.o").read_bytes()).hexdigest() for m in sources},
               "playable": False}
    (output / "build.json").write_text(json.dumps(receipt, indent=2) + "\n")
    print(json.dumps({"translation_units": receipt["translation_units"], "modules": counts}, indent=2))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, default=ROOT / "src/halflife/vendor/hlsdk")
    parser.add_argument("--output", type=Path, default=ROOT / "build/hlsdk")
    parser.add_argument("--cross", default="riscv64-elf-")
    parser.add_argument("--jobs", type=int, default=4)
    pgo_arguments(parser)
    args = parser.parse_args()
    try:
        build(args.source, args.output, args.cross, args.jobs, pgo_options(args))
    except (OSError, ValueError, RuntimeError) as error:
        raise SystemExit(str(error))


if __name__ == "__main__":
    main()
