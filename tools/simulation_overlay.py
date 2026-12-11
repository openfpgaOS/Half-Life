"""Simulation-cost trade-offs for the pinned engine (server tick, local client).

Every change here is behind a console variable registered at init; each
description names the value that restores the previous behaviour exactly.
Applied after the other overlays, on the already patched text.

  sv_fps 0 (pocket default, vfs.c): one step per rendered frame, at most
                         sv_pocket_maxticks * 40 ms long
  sv_pocket_bigtick 1    with sv_fps set: the server ticks due in a frame run
                         as one longer physics step (0: separate ticks)
  sv_pocket_movesplit 100  player moves longer than this are halved (50: engine)
  cl_pocket_nopredict 1  single player: no second player move on the client
                         (0: predict)
  cl_pocket_idealpitch 0 skip the six floor probes for the slope pitch the
                         bundled client never reads (1: compute)
"""
from physics_overlay import replace_once

MOVE_SPLIT = """extern convar_t sv_pocket_movesplit;
static inline int HLP_MoveSplit( void )
{
	int split = (int)sv_pocket_movesplit.value;
	return split < 50 ? 50 : split > 255 ? 255 : split;
}
"""

# One step of n ticks: the same game time, residual and tick cap as n separate
# ticks (the accumulation below is the original loop without its body), but
# entities move, think and relink once. HLP_BigTickPlan is unit tested against
# the loop it replaces.
BIG_TICK_PLAN = """static int HLP_BigTickPlan( double fps, int maxticks, double *residual, double *now )
{
	int ticks = 0;
	while( *residual >= fps )
	{
		if( maxticks >= 1 && ticks >= maxticks )
		{
			*residual = fmod( *residual, fps );
			break;
		}
		*residual -= fps;
		*now += fps;
		ticks++;
	}
	return ticks;
}
"""

BIG_TICK = """\t\textern unsigned hlp_server_ticks;
		if( sv_pocket_bigtick.value != 0.0f && sv.time_residual >= fps )
		{
			double residual = sv.time_residual, now = sv.time;
			HLP_BigTickPlan( fps, sv_pocket_maxticks.value >= 1.0f ? (int)sv_pocket_maxticks.value : 0, &residual, &now );
			hlp_server_ticks++;
			sv.frametime = now - sv.time;
			svgame.globals->frametime = sv.frametime;
			SV_Physics();
			sv.time_residual = residual;
			sv.time = now;
			sv.frametime = fps;
			return true;
		}
		while( sv.time_residual >= fps )
"""


def apply(source, overlay):
    def edit(name, transform):
        original = (source / name).read_text()
        text = overlay.files.get(name, source / name).read_text()
        overlay.patch(name, [(original, transform(text))])

    def server_main(text):
        text = replace_once(text,
            'static CVAR_DEFINE_AUTO( sv_pocket_maxticks, "3", 0, "most server ticks per frame; 0 catches up fully" );',
            'static CVAR_DEFINE_AUTO( sv_pocket_maxticks, "3", 0, "most server ticks per frame; 0 catches up fully" );\n'
            'static CVAR_DEFINE_AUTO( sv_pocket_bigtick, "1", 0, "run the server ticks due in a frame as one longer physics step (0: separate ticks)" );\n'
            'CVAR_DEFINE_AUTO( sv_pocket_movesplit, "100", 0, "player moves longer than this many ms are halved (50: engine default)" );')
        text = replace_once(text, "\tCvar_RegisterVariable( &sv_pocket_maxticks );",
            "\tCvar_RegisterVariable( &sv_pocket_maxticks );\n\tCvar_RegisterVariable( &sv_pocket_bigtick );\n"
            "\tCvar_RegisterVariable( &sv_pocket_movesplit );")
        text = replace_once(text, "static qboolean SV_RunGameFrame( void )\n{",
            BIG_TICK_PLAN + "static qboolean SV_RunGameFrame( void )\n{")
        # sv_fps 0: the step is the frame. A very slow frame keeps the limit the
        # fixed ticks had (the game then runs slower than real time) instead of
        # moving everything by up to MAX_FRAMETIME (0.25 s) at once.
        text = replace_once(text, "\tif( sv_fps.value == 0.0f )\n\t\tsv.frametime = host.frametime;\n",
            "\tif( sv_fps.value == 0.0f )\n\t{\n\t\tsv.frametime = host.frametime;\n"
            "\t\tif( sv_pocket_maxticks.value >= 1.0f && sv.frametime > 0.04 * (int)sv_pocket_maxticks.value )\n"
            "\t\t\tsv.frametime = 0.04 * (int)sv_pocket_maxticks.value;\n\t}\n")
        text = replace_once(text, "\t\tSV_Physics();\n\t\tsv.time += sv.frametime;\n",
            "\t\textern unsigned hlp_server_ticks;\n\t\thlp_server_ticks++;\n\t\tSV_Physics();\n\t\tsv.time += sv.frametime;\n")
        return replace_once(text, "\t\textern unsigned hlp_server_ticks;\n\t\twhile( sv.time_residual >= fps )\n", BIG_TICK)
    edit("engine/server/sv_main.c", server_main)

    def server_move(text):
        text = replace_once(text, "void SV_RunCmd( sv_client_t *cl, usercmd_t *ucmd, int random_seed )\n{",
            MOVE_SPLIT + "void SV_RunCmd( sv_client_t *cl, usercmd_t *ucmd, int random_seed )\n{")
        return replace_once(text, "\t// chop up very long commands\n\tif( cmd.msec > 50 )",
            "\t// chop up very long commands\n\tif( cmd.msec > HLP_MoveSplit( ))")
    edit("engine/server/sv_pmove.c", server_move)

    def server_game(text):
        # Without local prediction the step, jump and fall sounds of the
        # player move must reach the local client from the server.
        return replace_once(text,
            "\t\tif( filter && cl == sv.current_client && FBitSet( sv.current_client->flags, FCL_PREDICT_MOVEMENT ))",
            "\t\textern int HLP_LocalNoPredict( void );\n"
            "\t\tif( filter && cl == sv.current_client && FBitSet( sv.current_client->flags, FCL_PREDICT_MOVEMENT ) && !HLP_LocalNoPredict( ))")
    edit("engine/server/sv_game.c", server_game)

    def client_main(text):
        text = replace_once(text,
            'CVAR_DEFINE_AUTO( cl_nopred, "0", FCVAR_USERINFO, "disable client movement prediction" );',
            'CVAR_DEFINE_AUTO( cl_nopred, "0", FCVAR_USERINFO, "disable client movement prediction" );\n'
            'CVAR_DEFINE_AUTO( cl_pocket_nopredict, "1", 0, "single player: take the player move from the local server instead of predicting it again (0: predict)" );\n'
            'CVAR_DEFINE_AUTO( cl_pocket_idealpitch, "0", 0, "probe the floor ahead for the slope pitch every frame (the bundled client does not read it; 1: engine default)" );')
        return replace_once(text, "\tCvar_RegisterVariable( &cl_nopred );",
            "\tCvar_RegisterVariable( &cl_nopred );\n\tCvar_RegisterVariable( &cl_pocket_nopredict );\n"
            "\tCvar_RegisterVariable( &cl_pocket_idealpitch );")
    edit("engine/client/cl_main.c", client_main)

    def client_move(text):
        # The local server runs this frame's command before the client reads
        # its reply, so the reply already holds the move the prediction would
        # compute; weapon prediction (pfnPostRunCmd) still runs.
        text = replace_once(text, "static qboolean CL_IsPredicted( void )\n{\n",
            MOVE_SPLIT + """extern convar_t cl_pocket_nopredict;
int HLP_LocalNoPredict( void )
{
	return cl_pocket_nopredict.value != 0.0f && cl.maxclients == 1 && !cls.demoplayback && Host_IsLocalClient();
}

static qboolean CL_IsPredicted( void )
{
	if( HLP_LocalNoPredict( ))
		return false;
""")
        return replace_once(text, "\tif( u->msec > 50 )\n\t{\n\t\tlocal_state_t\ttemp;",
            "\tif( u->msec > HLP_MoveSplit( ))\n\t{\n\t\tlocal_state_t\ttemp;")
    edit("engine/client/dll_int/cl_pmove.c", client_move)

    def client_frame(text):
        return replace_once(text, "\t// set client ideal pitch when mlook is disabled\n\tCL_SetIdealPitch ();",
            "\t// set client ideal pitch when mlook is disabled\n"
            "\t{ extern convar_t cl_pocket_idealpitch; if( cl_pocket_idealpitch.value != 0.0f ) CL_SetIdealPitch (); }")
    edit("engine/client/cl_frame.c", client_frame)
