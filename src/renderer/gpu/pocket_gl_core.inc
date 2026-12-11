/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Required GL 1.1 loader entries that stock Xash never calls. Fail visibly
 * if a future engine change needs them; optional extensions return NULL. */
#define HLP_UNSUPPORTED(n) static void hlp_unsupported_##n(void) { gEngfuncs.Host_Error("Pocket GL: unsupported call gl" #n); }
HLP_UNSUPPORTED(Accum)
HLP_UNSUPPORTED(ArrayElement)
HLP_UNSUPPORTED(ClipPlane)
HLP_UNSUPPORTED(CopyTexImage1D)
HLP_UNSUPPORTED(CopyTexImage2D)
HLP_UNSUPPORTED(CopyTexSubImage1D)
HLP_UNSUPPORTED(CopyTexSubImage2D)
HLP_UNSUPPORTED(DrawPixels)
HLP_UNSUPPORTED(GetClipPlane)
HLP_UNSUPPORTED(GetTexEnviv)
HLP_UNSUPPORTED(GetTexImage)
HLP_UNSUPPORTED(GetTexLevelParameterfv)
HLP_UNSUPPORTED(GetTexLevelParameteriv)
HLP_UNSUPPORTED(IndexPointer)
HLP_UNSUPPORTED(IsList)
HLP_UNSUPPORTED(LoadMatrixd)
HLP_UNSUPPORTED(MultMatrixd)
HLP_UNSUPPORTED(NormalPointer)
HLP_UNSUPPORTED(PixelStoref)
HLP_UNSUPPORTED(PolygonStipple)
HLP_UNSUPPORTED(PopAttrib)
HLP_UNSUPPORTED(PushAttrib)
HLP_UNSUPPORTED(RasterPos2f)
HLP_UNSUPPORTED(Rotated)
HLP_UNSUPPORTED(Scaled)
HLP_UNSUPPORTED(TexCoord1f)
HLP_UNSUPPORTED(TexCoord1fv)
HLP_UNSUPPORTED(TexCoord3f)
HLP_UNSUPPORTED(TexCoord3fv)
HLP_UNSUPPORTED(TexCoord4f)
HLP_UNSUPPORTED(TexCoord4fv)
HLP_UNSUPPORTED(TexEnvfv)
HLP_UNSUPPORTED(TexGenf)
HLP_UNSUPPORTED(TexGenfv)
HLP_UNSUPPORTED(TexImage1D)
HLP_UNSUPPORTED(TexSubImage1D)
HLP_UNSUPPORTED(Translated)
#undef HLP_UNSUPPORTED
static void *hlp_gl_core_stub(const char *name)
{
#define HLP_STUB(n) if(!strcmp(name,"gl" #n))return (void *)hlp_unsupported_##n
    HLP_STUB(Accum);
    HLP_STUB(ArrayElement);
    HLP_STUB(ClipPlane);
    HLP_STUB(CopyTexImage1D);
    HLP_STUB(CopyTexImage2D);
    HLP_STUB(CopyTexSubImage1D);
    HLP_STUB(CopyTexSubImage2D);
    HLP_STUB(DrawPixels);
    HLP_STUB(GetClipPlane);
    HLP_STUB(GetTexEnviv);
    HLP_STUB(GetTexImage);
    HLP_STUB(GetTexLevelParameterfv);
    HLP_STUB(GetTexLevelParameteriv);
    HLP_STUB(IndexPointer);
    HLP_STUB(IsList);
    HLP_STUB(LoadMatrixd);
    HLP_STUB(MultMatrixd);
    HLP_STUB(NormalPointer);
    HLP_STUB(PixelStoref);
    HLP_STUB(PolygonStipple);
    HLP_STUB(PopAttrib);
    HLP_STUB(PushAttrib);
    HLP_STUB(RasterPos2f);
    HLP_STUB(Rotated);
    HLP_STUB(Scaled);
    HLP_STUB(TexCoord1f);
    HLP_STUB(TexCoord1fv);
    HLP_STUB(TexCoord3f);
    HLP_STUB(TexCoord3fv);
    HLP_STUB(TexCoord4f);
    HLP_STUB(TexCoord4fv);
    HLP_STUB(TexEnvfv);
    HLP_STUB(TexGenf);
    HLP_STUB(TexGenfv);
    HLP_STUB(TexImage1D);
    HLP_STUB(TexSubImage1D);
    HLP_STUB(Translated);
#undef HLP_STUB
    if(!strcmp(name,"glClearDepth"))return (void *)ofgl_noop;
    if(!strcmp(name,"glClearStencil"))return (void *)ofgl_noop;
    if(!strcmp(name,"glColorMask"))return (void *)ofgl_noop;
    if(!strcmp(name,"glDrawBuffer"))return (void *)ofgl_noop;
    if(!strcmp(name,"glHint"))return (void *)ofgl_noop;
    if(!strcmp(name,"glLineWidth"))return (void *)ofgl_noop;
    if(!strcmp(name,"glNormal3f"))return (void *)ofgl_noop;
    if(!strcmp(name,"glNormal3fv"))return (void *)ofgl_noop;
    if(!strcmp(name,"glPointSize"))return (void *)ofgl_noop;
    if(!strcmp(name,"glPolygonMode"))return (void *)ofgl_noop;
    if(!strcmp(name,"glPolygonOffset"))return (void *)ofgl_noop;
    if(!strcmp(name,"glReadBuffer"))return (void *)ofgl_noop;
    if(!strcmp(name,"glShadeModel"))return (void *)ofgl_noop;
    if(!strcmp(name,"glStencilFunc"))return (void *)ofgl_noop;
    if(!strcmp(name,"glStencilMask"))return (void *)ofgl_noop;
    if(!strcmp(name,"glStencilOp"))return (void *)ofgl_noop;
    if(!strcmp(name,"glTexGeni"))return (void *)ofgl_noop;
    return NULL;
}
