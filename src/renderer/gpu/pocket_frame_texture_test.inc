/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Explicit diagnostic: exercise the actual GL/frame-acquisition path, not
 * hand-built GPU commands. Run with -pocket-frame-texture-test. No game state
 * is loaded or saved. Non-byte-uniform clears use the SDRAM draw path. */
static void hlp_frame_texture_test(void)
{
    if(!OFQ2_HasFastTexMem()||!hlp_alpha_enabled())
        gEngfuncs.Host_Error("Frame texture test requires fast textures and alpha");
    hlp_profile_cv->value=0;
    GLuint textures[4];
    ofgl_GenTextures(4,textures);
    for(unsigned kind=0;kind<4;kind++){
        uint8_t pixels[16];
        for(unsigned i=0;i<4;i++){
            pixels[i*4]=255;pixels[i*4+1]=pixels[i*4+2]=0;
            pixels[i*4+3]=(kind&1)&&(i&1)?0:255;
        }
        ofgl_BindTexture(GL_TEXTURE_2D,textures[kind]);
        ofgl_TexImage2D(GL_TEXTURE_2D,0,GL_RGBA,2,2,0,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
        if(kind&2)ofgl_TexSubImage2D(GL_TEXTURE_2D,0,0,0,2,2,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
    }
    ofgl_MatrixMode(GL_PROJECTION);ofgl_LoadIdentity();
    ofgl_Orthof(0,320,240,0,-1,1);
    ofgl_MatrixMode(GL_MODELVIEW);ofgl_LoadIdentity();
    ofgl_Viewport(0,0,320,240);
    ofgl_Disable(GL_DEPTH_TEST);ofgl_Disable(GL_BLEND);ofgl_Disable(GL_CULL_FACE);
    ofgl_Disable(GL_FOG);ofgl_Enable(GL_TEXTURE_2D);
    ofgl_Color4f(1,1,1,1);ofgl_TexEnvi(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,GL_REPLACE);
    hlp_gl_AlphaFunc(GL_GREATER,0.5f);
    /* Every tested frame must start with an outstanding asynchronous flip. */
    HLP_GL_EndFrame();
    unsigned failures=0;
    for(unsigned frame=0;frame<16;frame++){
        unsigned kind=frame/4;
        float clear=(frame&1)?0.5f:0;
        ofgl_ClearColor(clear,clear,clear,1);
        uint16_t background=ofgl_clear565;
        ofgl_Clear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);
        ofgl_BindTexture(GL_TEXTURE_2D,textures[kind]);
        if(kind&1)ofgl_Enable(GL_ALPHA_TEST);else ofgl_Disable(GL_ALPHA_TEST);
        hlp_gl_Begin(GL_QUADS);
        hlp_gl_TexCoord2f(0,0);hlp_gl_Vertex2f(32,32);
        hlp_gl_TexCoord2f(1,0);hlp_gl_Vertex2f(96,32);
        hlp_gl_TexCoord2f(1,1);hlp_gl_Vertex2f(96,96);
        hlp_gl_TexCoord2f(0,1);hlp_gl_Vertex2f(32,96);
        hlp_gl_End();
        OFQ2_Finish();
        const volatile uint16_t *pixels=ofgl_fb16();
        unsigned left=pixels[48*ofgl_fb_stride_px()+48];
        unsigned right=pixels[48*ofgl_fb_stride_px()+80];
        unsigned outside=pixels[16*ofgl_fb_stride_px()+16];
        int okay=left==0xf800&&right==((kind&1)?background:0xf800)&&outside==background;
        failures+=!okay;
        Com_Printf("HLP_FRAME_TEXTURE frame=%u buffer=%d dynamic=%u alpha=%u gray=%u left=%04x right=%04x outside=%04x passed=%d\n",
            frame,hlp_draw_index,kind>>1,kind&1,frame&1,left,right,outside,okay);
        HLP_GL_EndFrame();
    }
    OFQ2_Finish();of_video_wait_flip();
    Com_Printf("HLP_FRAME_TEXTURE_RESULT frames=16 failures=%u\n",failures);
    exit(failures?1:0);
}
