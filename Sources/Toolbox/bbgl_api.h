/*
 * Blue Box's OpenGL 1.2 and GLU (bbgl.c and the files beside it), by
 * OpenGL's own names: each gl or glu call here is a #define of a bbgl_ or
 * bbglu_ function, so the code that uses the host's GL calls (opengl.c,
 * opengl_hib.c) uses these instead, with no OpenGL.framework.  The
 * prototypes are the specification's.
 */
#ifndef BBGL_API_H
#define BBGL_API_H

void bbgl_Accum(GLenum op, GLfloat value);
#define glAccum bbgl_Accum
void bbgl_ActiveTexture(GLenum texture);
#define glActiveTexture bbgl_ActiveTexture
void bbgl_AlphaFunc(GLenum func, GLclampf ref);
#define glAlphaFunc bbgl_AlphaFunc
GLboolean bbgl_AreTexturesResident(GLsizei n, const GLuint *textures, GLboolean *residences);
#define glAreTexturesResident bbgl_AreTexturesResident
void bbgl_ArrayElement(GLint i);
#define glArrayElement bbgl_ArrayElement
void bbgl_Begin(GLenum mode);
#define glBegin bbgl_Begin
void bbgl_BindTexture(GLenum target, GLuint texture);
#define glBindTexture bbgl_BindTexture
void bbgl_Bitmap(GLsizei width, GLsizei height, GLfloat xorig, GLfloat yorig, GLfloat xmove, GLfloat ymove, const GLubyte *bitmap);
#define glBitmap bbgl_Bitmap
void bbgl_BlendColor(GLclampf red, GLclampf green, GLclampf blue, GLclampf alpha);
#define glBlendColor bbgl_BlendColor
void bbgl_BlendEquation(GLenum mode);
#define glBlendEquation bbgl_BlendEquation
void bbgl_BlendEquationSeparate(GLenum modeRGB, GLenum modeAlpha);
#define glBlendEquationSeparate bbgl_BlendEquationSeparate
void bbgl_BlendFunc(GLenum sfactor, GLenum dfactor);
#define glBlendFunc bbgl_BlendFunc
void bbgl_BlendFuncSeparate(GLenum srcRGB, GLenum dstRGB, GLenum srcAlpha, GLenum dstAlpha);
#define glBlendFuncSeparate bbgl_BlendFuncSeparate
void bbgl_CallList(GLuint list);
#define glCallList bbgl_CallList
void bbgl_CallLists(GLsizei n, GLenum type, const GLvoid *lists);
#define glCallLists bbgl_CallLists
void bbgl_Clear(GLbitfield mask);
#define glClear bbgl_Clear
void bbgl_ClearAccum(GLfloat red, GLfloat green, GLfloat blue, GLfloat alpha);
#define glClearAccum bbgl_ClearAccum
void bbgl_ClearColor(GLclampf red, GLclampf green, GLclampf blue, GLclampf alpha);
#define glClearColor bbgl_ClearColor
void bbgl_ClearDepth(GLclampd depth);
#define glClearDepth bbgl_ClearDepth
void bbgl_ClearIndex(GLfloat c);
#define glClearIndex bbgl_ClearIndex
void bbgl_ClearStencil(GLint s);
#define glClearStencil bbgl_ClearStencil
void bbgl_ClientActiveTexture(GLenum texture);
#define glClientActiveTexture bbgl_ClientActiveTexture
void bbgl_ClipPlane(GLenum plane, const GLdouble *equation);
#define glClipPlane bbgl_ClipPlane
void bbgl_Color3b(GLbyte red, GLbyte green, GLbyte blue);
#define glColor3b bbgl_Color3b
void bbgl_Color3bv(const GLbyte *v);
#define glColor3bv bbgl_Color3bv
void bbgl_Color3d(GLdouble red, GLdouble green, GLdouble blue);
#define glColor3d bbgl_Color3d
void bbgl_Color3dv(const GLdouble *v);
#define glColor3dv bbgl_Color3dv
void bbgl_Color3f(GLfloat red, GLfloat green, GLfloat blue);
#define glColor3f bbgl_Color3f
void bbgl_Color3fv(const GLfloat *v);
#define glColor3fv bbgl_Color3fv
void bbgl_Color3i(GLint red, GLint green, GLint blue);
#define glColor3i bbgl_Color3i
void bbgl_Color3iv(const GLint *v);
#define glColor3iv bbgl_Color3iv
void bbgl_Color3s(GLshort red, GLshort green, GLshort blue);
#define glColor3s bbgl_Color3s
void bbgl_Color3sv(const GLshort *v);
#define glColor3sv bbgl_Color3sv
void bbgl_Color3ub(GLubyte red, GLubyte green, GLubyte blue);
#define glColor3ub bbgl_Color3ub
void bbgl_Color3ubv(const GLubyte *v);
#define glColor3ubv bbgl_Color3ubv
void bbgl_Color3ui(GLuint red, GLuint green, GLuint blue);
#define glColor3ui bbgl_Color3ui
void bbgl_Color3uiv(const GLuint *v);
#define glColor3uiv bbgl_Color3uiv
void bbgl_Color3us(GLushort red, GLushort green, GLushort blue);
#define glColor3us bbgl_Color3us
void bbgl_Color3usv(const GLushort *v);
#define glColor3usv bbgl_Color3usv
void bbgl_Color4b(GLbyte red, GLbyte green, GLbyte blue, GLbyte alpha);
#define glColor4b bbgl_Color4b
void bbgl_Color4bv(const GLbyte *v);
#define glColor4bv bbgl_Color4bv
void bbgl_Color4d(GLdouble red, GLdouble green, GLdouble blue, GLdouble alpha);
#define glColor4d bbgl_Color4d
void bbgl_Color4dv(const GLdouble *v);
#define glColor4dv bbgl_Color4dv
void bbgl_Color4f(GLfloat red, GLfloat green, GLfloat blue, GLfloat alpha);
#define glColor4f bbgl_Color4f
void bbgl_Color4fv(const GLfloat *v);
#define glColor4fv bbgl_Color4fv
void bbgl_Color4i(GLint red, GLint green, GLint blue, GLint alpha);
#define glColor4i bbgl_Color4i
void bbgl_Color4iv(const GLint *v);
#define glColor4iv bbgl_Color4iv
void bbgl_Color4s(GLshort red, GLshort green, GLshort blue, GLshort alpha);
#define glColor4s bbgl_Color4s
void bbgl_Color4sv(const GLshort *v);
#define glColor4sv bbgl_Color4sv
void bbgl_Color4ub(GLubyte red, GLubyte green, GLubyte blue, GLubyte alpha);
#define glColor4ub bbgl_Color4ub
void bbgl_Color4ubv(const GLubyte *v);
#define glColor4ubv bbgl_Color4ubv
void bbgl_Color4ui(GLuint red, GLuint green, GLuint blue, GLuint alpha);
#define glColor4ui bbgl_Color4ui
void bbgl_Color4uiv(const GLuint *v);
#define glColor4uiv bbgl_Color4uiv
void bbgl_Color4us(GLushort red, GLushort green, GLushort blue, GLushort alpha);
#define glColor4us bbgl_Color4us
void bbgl_Color4usv(const GLushort *v);
#define glColor4usv bbgl_Color4usv
void bbgl_ColorMask(GLboolean red, GLboolean green, GLboolean blue, GLboolean alpha);
#define glColorMask bbgl_ColorMask
void bbgl_ColorMaterial(GLenum face, GLenum mode);
#define glColorMaterial bbgl_ColorMaterial
void bbgl_ColorPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *pointer);
#define glColorPointer bbgl_ColorPointer
void bbgl_CopyPixels(GLint x, GLint y, GLsizei width, GLsizei height, GLenum type);
#define glCopyPixels bbgl_CopyPixels
void bbgl_CopyTexImage1D(GLenum target, GLint level, GLenum internalformat, GLint x, GLint y, GLsizei width, GLint border);
#define glCopyTexImage1D bbgl_CopyTexImage1D
void bbgl_CopyTexImage2D(GLenum target, GLint level, GLenum internalformat, GLint x, GLint y, GLsizei width, GLsizei height, GLint border);
#define glCopyTexImage2D bbgl_CopyTexImage2D
void bbgl_CopyTexSubImage1D(GLenum target, GLint level, GLint xoffset, GLint x, GLint y, GLsizei width);
#define glCopyTexSubImage1D bbgl_CopyTexSubImage1D
void bbgl_CopyTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint x, GLint y, GLsizei width, GLsizei height);
#define glCopyTexSubImage2D bbgl_CopyTexSubImage2D
void bbgl_CopyTexSubImage3D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint zoffset, GLint x, GLint y, GLsizei width, GLsizei height);
#define glCopyTexSubImage3D bbgl_CopyTexSubImage3D
void bbgl_CullFace(GLenum mode);
#define glCullFace bbgl_CullFace
void bbgl_DeleteLists(GLuint list, GLsizei range);
#define glDeleteLists bbgl_DeleteLists
void bbgl_DeleteTextures(GLsizei n, const GLuint *textures);
#define glDeleteTextures bbgl_DeleteTextures
void bbgl_DepthFunc(GLenum func);
#define glDepthFunc bbgl_DepthFunc
void bbgl_DepthMask(GLboolean flag);
#define glDepthMask bbgl_DepthMask
void bbgl_DepthRange(GLclampd zNear, GLclampd zFar);
#define glDepthRange bbgl_DepthRange
void bbgl_Disable(GLenum cap);
#define glDisable bbgl_Disable
void bbgl_DisableClientState(GLenum array);
#define glDisableClientState bbgl_DisableClientState
void bbgl_DrawArrays(GLenum mode, GLint first, GLsizei count);
#define glDrawArrays bbgl_DrawArrays
void bbgl_DrawBuffer(GLenum mode);
#define glDrawBuffer bbgl_DrawBuffer
void bbgl_DrawElements(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices);
#define glDrawElements bbgl_DrawElements
void bbgl_DrawPixels(GLsizei width, GLsizei height, GLenum format, GLenum type, const GLvoid *pixels);
#define glDrawPixels bbgl_DrawPixels
void bbgl_DrawRangeElements(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type, const GLvoid *indices);
#define glDrawRangeElements bbgl_DrawRangeElements
void bbgl_EdgeFlag(GLboolean flag);
#define glEdgeFlag bbgl_EdgeFlag
void bbgl_EdgeFlagPointer(GLsizei stride, const GLvoid *pointer);
#define glEdgeFlagPointer bbgl_EdgeFlagPointer
void bbgl_EdgeFlagv(const GLboolean *flag);
#define glEdgeFlagv bbgl_EdgeFlagv
void bbgl_Enable(GLenum cap);
#define glEnable bbgl_Enable
void bbgl_EnableClientState(GLenum array);
#define glEnableClientState bbgl_EnableClientState
void bbgl_End(void);
#define glEnd bbgl_End
void bbgl_EndList(void);
#define glEndList bbgl_EndList
void bbgl_EvalCoord1d(GLdouble u);
#define glEvalCoord1d bbgl_EvalCoord1d
void bbgl_EvalCoord1dv(const GLdouble *u);
#define glEvalCoord1dv bbgl_EvalCoord1dv
void bbgl_EvalCoord1f(GLfloat u);
#define glEvalCoord1f bbgl_EvalCoord1f
void bbgl_EvalCoord1fv(const GLfloat *u);
#define glEvalCoord1fv bbgl_EvalCoord1fv
void bbgl_EvalCoord2d(GLdouble u, GLdouble v);
#define glEvalCoord2d bbgl_EvalCoord2d
void bbgl_EvalCoord2dv(const GLdouble *u);
#define glEvalCoord2dv bbgl_EvalCoord2dv
void bbgl_EvalCoord2f(GLfloat u, GLfloat v);
#define glEvalCoord2f bbgl_EvalCoord2f
void bbgl_EvalCoord2fv(const GLfloat *u);
#define glEvalCoord2fv bbgl_EvalCoord2fv
void bbgl_EvalMesh1(GLenum mode, GLint i1, GLint i2);
#define glEvalMesh1 bbgl_EvalMesh1
void bbgl_EvalMesh2(GLenum mode, GLint i1, GLint i2, GLint j1, GLint j2);
#define glEvalMesh2 bbgl_EvalMesh2
void bbgl_EvalPoint1(GLint i);
#define glEvalPoint1 bbgl_EvalPoint1
void bbgl_EvalPoint2(GLint i, GLint j);
#define glEvalPoint2 bbgl_EvalPoint2
void bbgl_FeedbackBuffer(GLsizei size, GLenum type, GLfloat *buffer);
#define glFeedbackBuffer bbgl_FeedbackBuffer
void bbgl_Finish(void);
#define glFinish bbgl_Finish
void bbgl_Flush(void);
#define glFlush bbgl_Flush
void bbgl_Fogf(GLenum pname, GLfloat param);
#define glFogf bbgl_Fogf
void bbgl_Fogfv(GLenum pname, const GLfloat *params);
#define glFogfv bbgl_Fogfv
void bbgl_Fogi(GLenum pname, GLint param);
#define glFogi bbgl_Fogi
void bbgl_Fogiv(GLenum pname, const GLint *params);
#define glFogiv bbgl_Fogiv
void bbgl_FrontFace(GLenum mode);
#define glFrontFace bbgl_FrontFace
void bbgl_Frustum(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top, GLdouble zNear, GLdouble zFar);
#define glFrustum bbgl_Frustum
GLuint bbgl_GenLists(GLsizei range);
#define glGenLists bbgl_GenLists
void bbgl_GenTextures(GLsizei n, GLuint *textures);
#define glGenTextures bbgl_GenTextures
void bbgl_GetBooleanv(GLenum pname, GLboolean *params);
#define glGetBooleanv bbgl_GetBooleanv
void bbgl_GetClipPlane(GLenum plane, GLdouble *equation);
#define glGetClipPlane bbgl_GetClipPlane
void bbgl_GetDoublev(GLenum pname, GLdouble *params);
#define glGetDoublev bbgl_GetDoublev
GLenum bbgl_GetError(void);
#define glGetError bbgl_GetError
void bbgl_GetFloatv(GLenum pname, GLfloat *params);
#define glGetFloatv bbgl_GetFloatv
void bbgl_GetIntegerv(GLenum pname, GLint *params);
#define glGetIntegerv bbgl_GetIntegerv
void bbgl_GetLightfv(GLenum light, GLenum pname, GLfloat *params);
#define glGetLightfv bbgl_GetLightfv
void bbgl_GetLightiv(GLenum light, GLenum pname, GLint *params);
#define glGetLightiv bbgl_GetLightiv
void bbgl_GetMapdv(GLenum target, GLenum query, GLdouble *v);
#define glGetMapdv bbgl_GetMapdv
void bbgl_GetMapfv(GLenum target, GLenum query, GLfloat *v);
#define glGetMapfv bbgl_GetMapfv
void bbgl_GetMapiv(GLenum target, GLenum query, GLint *v);
#define glGetMapiv bbgl_GetMapiv
void bbgl_GetMaterialfv(GLenum face, GLenum pname, GLfloat *params);
#define glGetMaterialfv bbgl_GetMaterialfv
void bbgl_GetMaterialiv(GLenum face, GLenum pname, GLint *params);
#define glGetMaterialiv bbgl_GetMaterialiv
void bbgl_GetPixelMapfv(GLenum map, GLfloat *values);
#define glGetPixelMapfv bbgl_GetPixelMapfv
void bbgl_GetPixelMapuiv(GLenum map, GLuint *values);
#define glGetPixelMapuiv bbgl_GetPixelMapuiv
void bbgl_GetPixelMapusv(GLenum map, GLushort *values);
#define glGetPixelMapusv bbgl_GetPixelMapusv
void bbgl_GetPointerv(GLenum pname, GLvoid **params);
#define glGetPointerv bbgl_GetPointerv
void bbgl_GetPolygonStipple(GLubyte *mask);
#define glGetPolygonStipple bbgl_GetPolygonStipple
const GLubyte * bbgl_GetString(GLenum name);
#define glGetString bbgl_GetString
void bbgl_GetTexEnvfv(GLenum target, GLenum pname, GLfloat *params);
#define glGetTexEnvfv bbgl_GetTexEnvfv
void bbgl_GetTexEnviv(GLenum target, GLenum pname, GLint *params);
#define glGetTexEnviv bbgl_GetTexEnviv
void bbgl_GetTexGendv(GLenum coord, GLenum pname, GLdouble *params);
#define glGetTexGendv bbgl_GetTexGendv
void bbgl_GetTexGenfv(GLenum coord, GLenum pname, GLfloat *params);
#define glGetTexGenfv bbgl_GetTexGenfv
void bbgl_GetTexGeniv(GLenum coord, GLenum pname, GLint *params);
#define glGetTexGeniv bbgl_GetTexGeniv
void bbgl_GetTexImage(GLenum target, GLint level, GLenum format, GLenum type, GLvoid *pixels);
#define glGetTexImage bbgl_GetTexImage
void bbgl_GetTexLevelParameterfv(GLenum target, GLint level, GLenum pname, GLfloat *params);
#define glGetTexLevelParameterfv bbgl_GetTexLevelParameterfv
void bbgl_GetTexLevelParameteriv(GLenum target, GLint level, GLenum pname, GLint *params);
#define glGetTexLevelParameteriv bbgl_GetTexLevelParameteriv
void bbgl_GetTexParameterfv(GLenum target, GLenum pname, GLfloat *params);
#define glGetTexParameterfv bbgl_GetTexParameterfv
void bbgl_GetTexParameteriv(GLenum target, GLenum pname, GLint *params);
#define glGetTexParameteriv bbgl_GetTexParameteriv
void bbgl_Hint(GLenum target, GLenum mode);
#define glHint bbgl_Hint
void bbgl_IndexMask(GLuint mask);
#define glIndexMask bbgl_IndexMask
void bbgl_IndexPointer(GLenum type, GLsizei stride, const GLvoid *pointer);
#define glIndexPointer bbgl_IndexPointer
void bbgl_Indexd(GLdouble c);
#define glIndexd bbgl_Indexd
void bbgl_Indexdv(const GLdouble *c);
#define glIndexdv bbgl_Indexdv
void bbgl_Indexf(GLfloat c);
#define glIndexf bbgl_Indexf
void bbgl_Indexfv(const GLfloat *c);
#define glIndexfv bbgl_Indexfv
void bbgl_Indexi(GLint c);
#define glIndexi bbgl_Indexi
void bbgl_Indexiv(const GLint *c);
#define glIndexiv bbgl_Indexiv
void bbgl_Indexs(GLshort c);
#define glIndexs bbgl_Indexs
void bbgl_Indexsv(const GLshort *c);
#define glIndexsv bbgl_Indexsv
void bbgl_Indexub(GLubyte c);
#define glIndexub bbgl_Indexub
void bbgl_Indexubv(const GLubyte *c);
#define glIndexubv bbgl_Indexubv
void bbgl_InitNames(void);
#define glInitNames bbgl_InitNames
void bbgl_InterleavedArrays(GLenum format, GLsizei stride, const GLvoid *pointer);
#define glInterleavedArrays bbgl_InterleavedArrays
GLboolean bbgl_IsEnabled(GLenum cap);
#define glIsEnabled bbgl_IsEnabled
GLboolean bbgl_IsList(GLuint list);
#define glIsList bbgl_IsList
GLboolean bbgl_IsTexture(GLuint texture);
#define glIsTexture bbgl_IsTexture
void bbgl_LightModelf(GLenum pname, GLfloat param);
#define glLightModelf bbgl_LightModelf
void bbgl_LightModelfv(GLenum pname, const GLfloat *params);
#define glLightModelfv bbgl_LightModelfv
void bbgl_LightModeli(GLenum pname, GLint param);
#define glLightModeli bbgl_LightModeli
void bbgl_LightModeliv(GLenum pname, const GLint *params);
#define glLightModeliv bbgl_LightModeliv
void bbgl_Lightf(GLenum light, GLenum pname, GLfloat param);
#define glLightf bbgl_Lightf
void bbgl_Lightfv(GLenum light, GLenum pname, const GLfloat *params);
#define glLightfv bbgl_Lightfv
void bbgl_Lighti(GLenum light, GLenum pname, GLint param);
#define glLighti bbgl_Lighti
void bbgl_Lightiv(GLenum light, GLenum pname, const GLint *params);
#define glLightiv bbgl_Lightiv
void bbgl_LineStipple(GLint factor, GLushort pattern);
#define glLineStipple bbgl_LineStipple
void bbgl_LineWidth(GLfloat width);
#define glLineWidth bbgl_LineWidth
void bbgl_ListBase(GLuint base);
#define glListBase bbgl_ListBase
void bbgl_LoadIdentity(void);
#define glLoadIdentity bbgl_LoadIdentity
void bbgl_LoadMatrixd(const GLdouble *m);
#define glLoadMatrixd bbgl_LoadMatrixd
void bbgl_LoadMatrixf(const GLfloat *m);
#define glLoadMatrixf bbgl_LoadMatrixf
void bbgl_LoadName(GLuint name);
#define glLoadName bbgl_LoadName
void bbgl_LoadTransposeMatrixd(const GLdouble *m);
#define glLoadTransposeMatrixd bbgl_LoadTransposeMatrixd
void bbgl_LoadTransposeMatrixf(const GLfloat *m);
#define glLoadTransposeMatrixf bbgl_LoadTransposeMatrixf
void bbgl_LogicOp(GLenum opcode);
#define glLogicOp bbgl_LogicOp
void bbgl_Map1d(GLenum target, GLdouble u1, GLdouble u2, GLint stride, GLint order, const GLdouble *points);
#define glMap1d bbgl_Map1d
void bbgl_Map1f(GLenum target, GLfloat u1, GLfloat u2, GLint stride, GLint order, const GLfloat *points);
#define glMap1f bbgl_Map1f
void bbgl_Map2d(GLenum target, GLdouble u1, GLdouble u2, GLint ustride, GLint uorder, GLdouble v1, GLdouble v2, GLint vstride, GLint vorder, const GLdouble *points);
#define glMap2d bbgl_Map2d
void bbgl_Map2f(GLenum target, GLfloat u1, GLfloat u2, GLint ustride, GLint uorder, GLfloat v1, GLfloat v2, GLint vstride, GLint vorder, const GLfloat *points);
#define glMap2f bbgl_Map2f
void bbgl_MapGrid1d(GLint un, GLdouble u1, GLdouble u2);
#define glMapGrid1d bbgl_MapGrid1d
void bbgl_MapGrid1f(GLint un, GLfloat u1, GLfloat u2);
#define glMapGrid1f bbgl_MapGrid1f
void bbgl_MapGrid2d(GLint un, GLdouble u1, GLdouble u2, GLint vn, GLdouble v1, GLdouble v2);
#define glMapGrid2d bbgl_MapGrid2d
void bbgl_MapGrid2f(GLint un, GLfloat u1, GLfloat u2, GLint vn, GLfloat v1, GLfloat v2);
#define glMapGrid2f bbgl_MapGrid2f
void bbgl_Materialf(GLenum face, GLenum pname, GLfloat param);
#define glMaterialf bbgl_Materialf
void bbgl_Materialfv(GLenum face, GLenum pname, const GLfloat *params);
#define glMaterialfv bbgl_Materialfv
void bbgl_Materiali(GLenum face, GLenum pname, GLint param);
#define glMateriali bbgl_Materiali
void bbgl_Materialiv(GLenum face, GLenum pname, const GLint *params);
#define glMaterialiv bbgl_Materialiv
void bbgl_MatrixMode(GLenum mode);
#define glMatrixMode bbgl_MatrixMode
void bbgl_MultMatrixd(const GLdouble *m);
#define glMultMatrixd bbgl_MultMatrixd
void bbgl_MultMatrixf(const GLfloat *m);
#define glMultMatrixf bbgl_MultMatrixf
void bbgl_MultTransposeMatrixd(const GLdouble *m);
#define glMultTransposeMatrixd bbgl_MultTransposeMatrixd
void bbgl_MultTransposeMatrixf(const GLfloat *m);
#define glMultTransposeMatrixf bbgl_MultTransposeMatrixf
void bbgl_MultiTexCoord1d(GLenum target, GLdouble s);
#define glMultiTexCoord1d bbgl_MultiTexCoord1d
void bbgl_MultiTexCoord1dv(GLenum target, const GLdouble *v);
#define glMultiTexCoord1dv bbgl_MultiTexCoord1dv
void bbgl_MultiTexCoord1f(GLenum target, GLfloat s);
#define glMultiTexCoord1f bbgl_MultiTexCoord1f
void bbgl_MultiTexCoord1fv(GLenum target, const GLfloat *v);
#define glMultiTexCoord1fv bbgl_MultiTexCoord1fv
void bbgl_MultiTexCoord1i(GLenum target, GLint s);
#define glMultiTexCoord1i bbgl_MultiTexCoord1i
void bbgl_MultiTexCoord1iv(GLenum target, const GLint *v);
#define glMultiTexCoord1iv bbgl_MultiTexCoord1iv
void bbgl_MultiTexCoord1s(GLenum target, GLshort s);
#define glMultiTexCoord1s bbgl_MultiTexCoord1s
void bbgl_MultiTexCoord1sv(GLenum target, const GLshort *v);
#define glMultiTexCoord1sv bbgl_MultiTexCoord1sv
void bbgl_MultiTexCoord2d(GLenum target, GLdouble s, GLdouble t);
#define glMultiTexCoord2d bbgl_MultiTexCoord2d
void bbgl_MultiTexCoord2dv(GLenum target, const GLdouble *v);
#define glMultiTexCoord2dv bbgl_MultiTexCoord2dv
void bbgl_MultiTexCoord2f(GLenum target, GLfloat s, GLfloat t);
#define glMultiTexCoord2f bbgl_MultiTexCoord2f
void bbgl_MultiTexCoord2fv(GLenum target, const GLfloat *v);
#define glMultiTexCoord2fv bbgl_MultiTexCoord2fv
void bbgl_MultiTexCoord2i(GLenum target, GLint s, GLint t);
#define glMultiTexCoord2i bbgl_MultiTexCoord2i
void bbgl_MultiTexCoord2iv(GLenum target, const GLint *v);
#define glMultiTexCoord2iv bbgl_MultiTexCoord2iv
void bbgl_MultiTexCoord2s(GLenum target, GLshort s, GLshort t);
#define glMultiTexCoord2s bbgl_MultiTexCoord2s
void bbgl_MultiTexCoord2sv(GLenum target, const GLshort *v);
#define glMultiTexCoord2sv bbgl_MultiTexCoord2sv
void bbgl_MultiTexCoord3d(GLenum target, GLdouble s, GLdouble t, GLdouble r);
#define glMultiTexCoord3d bbgl_MultiTexCoord3d
void bbgl_MultiTexCoord3dv(GLenum target, const GLdouble *v);
#define glMultiTexCoord3dv bbgl_MultiTexCoord3dv
void bbgl_MultiTexCoord3f(GLenum target, GLfloat s, GLfloat t, GLfloat r);
#define glMultiTexCoord3f bbgl_MultiTexCoord3f
void bbgl_MultiTexCoord3fv(GLenum target, const GLfloat *v);
#define glMultiTexCoord3fv bbgl_MultiTexCoord3fv
void bbgl_MultiTexCoord3i(GLenum target, GLint s, GLint t, GLint r);
#define glMultiTexCoord3i bbgl_MultiTexCoord3i
void bbgl_MultiTexCoord3iv(GLenum target, const GLint *v);
#define glMultiTexCoord3iv bbgl_MultiTexCoord3iv
void bbgl_MultiTexCoord3s(GLenum target, GLshort s, GLshort t, GLshort r);
#define glMultiTexCoord3s bbgl_MultiTexCoord3s
void bbgl_MultiTexCoord3sv(GLenum target, const GLshort *v);
#define glMultiTexCoord3sv bbgl_MultiTexCoord3sv
void bbgl_MultiTexCoord4d(GLenum target, GLdouble s, GLdouble t, GLdouble r, GLdouble q);
#define glMultiTexCoord4d bbgl_MultiTexCoord4d
void bbgl_MultiTexCoord4dv(GLenum target, const GLdouble *v);
#define glMultiTexCoord4dv bbgl_MultiTexCoord4dv
void bbgl_MultiTexCoord4f(GLenum target, GLfloat s, GLfloat t, GLfloat r, GLfloat q);
#define glMultiTexCoord4f bbgl_MultiTexCoord4f
void bbgl_MultiTexCoord4fv(GLenum target, const GLfloat *v);
#define glMultiTexCoord4fv bbgl_MultiTexCoord4fv
void bbgl_MultiTexCoord4i(GLenum target, GLint s, GLint t, GLint r, GLint q);
#define glMultiTexCoord4i bbgl_MultiTexCoord4i
void bbgl_MultiTexCoord4iv(GLenum target, const GLint *v);
#define glMultiTexCoord4iv bbgl_MultiTexCoord4iv
void bbgl_MultiTexCoord4s(GLenum target, GLshort s, GLshort t, GLshort r, GLshort q);
#define glMultiTexCoord4s bbgl_MultiTexCoord4s
void bbgl_MultiTexCoord4sv(GLenum target, const GLshort *v);
#define glMultiTexCoord4sv bbgl_MultiTexCoord4sv
void bbgl_NewList(GLuint list, GLenum mode);
#define glNewList bbgl_NewList
void bbgl_Normal3b(GLbyte nx, GLbyte ny, GLbyte nz);
#define glNormal3b bbgl_Normal3b
void bbgl_Normal3bv(const GLbyte *v);
#define glNormal3bv bbgl_Normal3bv
void bbgl_Normal3d(GLdouble nx, GLdouble ny, GLdouble nz);
#define glNormal3d bbgl_Normal3d
void bbgl_Normal3dv(const GLdouble *v);
#define glNormal3dv bbgl_Normal3dv
void bbgl_Normal3f(GLfloat nx, GLfloat ny, GLfloat nz);
#define glNormal3f bbgl_Normal3f
void bbgl_Normal3fv(const GLfloat *v);
#define glNormal3fv bbgl_Normal3fv
void bbgl_Normal3i(GLint nx, GLint ny, GLint nz);
#define glNormal3i bbgl_Normal3i
void bbgl_Normal3iv(const GLint *v);
#define glNormal3iv bbgl_Normal3iv
void bbgl_Normal3s(GLshort nx, GLshort ny, GLshort nz);
#define glNormal3s bbgl_Normal3s
void bbgl_Normal3sv(const GLshort *v);
#define glNormal3sv bbgl_Normal3sv
void bbgl_NormalPointer(GLenum type, GLsizei stride, const GLvoid *pointer);
#define glNormalPointer bbgl_NormalPointer
void bbgl_Ortho(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top, GLdouble zNear, GLdouble zFar);
#define glOrtho bbgl_Ortho
void bbgl_PassThrough(GLfloat token);
#define glPassThrough bbgl_PassThrough
void bbgl_PixelMapfv(GLenum map, GLint mapsize, const GLfloat *values);
#define glPixelMapfv bbgl_PixelMapfv
void bbgl_PixelMapuiv(GLenum map, GLint mapsize, const GLuint *values);
#define glPixelMapuiv bbgl_PixelMapuiv
void bbgl_PixelMapusv(GLenum map, GLint mapsize, const GLushort *values);
#define glPixelMapusv bbgl_PixelMapusv
void bbgl_PixelStoref(GLenum pname, GLfloat param);
#define glPixelStoref bbgl_PixelStoref
void bbgl_PixelStorei(GLenum pname, GLint param);
#define glPixelStorei bbgl_PixelStorei
void bbgl_PixelTransferf(GLenum pname, GLfloat param);
#define glPixelTransferf bbgl_PixelTransferf
void bbgl_PixelTransferi(GLenum pname, GLint param);
#define glPixelTransferi bbgl_PixelTransferi
void bbgl_PixelZoom(GLfloat xfactor, GLfloat yfactor);
#define glPixelZoom bbgl_PixelZoom
void bbgl_PointSize(GLfloat size);
#define glPointSize bbgl_PointSize
void bbgl_PolygonMode(GLenum face, GLenum mode);
#define glPolygonMode bbgl_PolygonMode
void bbgl_PolygonOffset(GLfloat factor, GLfloat units);
#define glPolygonOffset bbgl_PolygonOffset
void bbgl_PolygonStipple(const GLubyte *mask);
#define glPolygonStipple bbgl_PolygonStipple
void bbgl_PopAttrib(void);
#define glPopAttrib bbgl_PopAttrib
void bbgl_PopClientAttrib(void);
#define glPopClientAttrib bbgl_PopClientAttrib
void bbgl_PopMatrix(void);
#define glPopMatrix bbgl_PopMatrix
void bbgl_PopName(void);
#define glPopName bbgl_PopName
void bbgl_PrioritizeTextures(GLsizei n, const GLuint *textures, const GLclampf *priorities);
#define glPrioritizeTextures bbgl_PrioritizeTextures
void bbgl_PushAttrib(GLbitfield mask);
#define glPushAttrib bbgl_PushAttrib
void bbgl_PushClientAttrib(GLbitfield mask);
#define glPushClientAttrib bbgl_PushClientAttrib
void bbgl_PushMatrix(void);
#define glPushMatrix bbgl_PushMatrix
void bbgl_PushName(GLuint name);
#define glPushName bbgl_PushName
void bbgl_RasterPos2d(GLdouble x, GLdouble y);
#define glRasterPos2d bbgl_RasterPos2d
void bbgl_RasterPos2dv(const GLdouble *v);
#define glRasterPos2dv bbgl_RasterPos2dv
void bbgl_RasterPos2f(GLfloat x, GLfloat y);
#define glRasterPos2f bbgl_RasterPos2f
void bbgl_RasterPos2fv(const GLfloat *v);
#define glRasterPos2fv bbgl_RasterPos2fv
void bbgl_RasterPos2i(GLint x, GLint y);
#define glRasterPos2i bbgl_RasterPos2i
void bbgl_RasterPos2iv(const GLint *v);
#define glRasterPos2iv bbgl_RasterPos2iv
void bbgl_RasterPos2s(GLshort x, GLshort y);
#define glRasterPos2s bbgl_RasterPos2s
void bbgl_RasterPos2sv(const GLshort *v);
#define glRasterPos2sv bbgl_RasterPos2sv
void bbgl_RasterPos3d(GLdouble x, GLdouble y, GLdouble z);
#define glRasterPos3d bbgl_RasterPos3d
void bbgl_RasterPos3dv(const GLdouble *v);
#define glRasterPos3dv bbgl_RasterPos3dv
void bbgl_RasterPos3f(GLfloat x, GLfloat y, GLfloat z);
#define glRasterPos3f bbgl_RasterPos3f
void bbgl_RasterPos3fv(const GLfloat *v);
#define glRasterPos3fv bbgl_RasterPos3fv
void bbgl_RasterPos3i(GLint x, GLint y, GLint z);
#define glRasterPos3i bbgl_RasterPos3i
void bbgl_RasterPos3iv(const GLint *v);
#define glRasterPos3iv bbgl_RasterPos3iv
void bbgl_RasterPos3s(GLshort x, GLshort y, GLshort z);
#define glRasterPos3s bbgl_RasterPos3s
void bbgl_RasterPos3sv(const GLshort *v);
#define glRasterPos3sv bbgl_RasterPos3sv
void bbgl_RasterPos4d(GLdouble x, GLdouble y, GLdouble z, GLdouble w);
#define glRasterPos4d bbgl_RasterPos4d
void bbgl_RasterPos4dv(const GLdouble *v);
#define glRasterPos4dv bbgl_RasterPos4dv
void bbgl_RasterPos4f(GLfloat x, GLfloat y, GLfloat z, GLfloat w);
#define glRasterPos4f bbgl_RasterPos4f
void bbgl_RasterPos4fv(const GLfloat *v);
#define glRasterPos4fv bbgl_RasterPos4fv
void bbgl_RasterPos4i(GLint x, GLint y, GLint z, GLint w);
#define glRasterPos4i bbgl_RasterPos4i
void bbgl_RasterPos4iv(const GLint *v);
#define glRasterPos4iv bbgl_RasterPos4iv
void bbgl_RasterPos4s(GLshort x, GLshort y, GLshort z, GLshort w);
#define glRasterPos4s bbgl_RasterPos4s
void bbgl_RasterPos4sv(const GLshort *v);
#define glRasterPos4sv bbgl_RasterPos4sv
void bbgl_ReadBuffer(GLenum mode);
#define glReadBuffer bbgl_ReadBuffer
void bbgl_ReadPixels(GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, GLvoid *pixels);
#define glReadPixels bbgl_ReadPixels
void bbgl_Rectd(GLdouble x1, GLdouble y1, GLdouble x2, GLdouble y2);
#define glRectd bbgl_Rectd
void bbgl_Rectdv(const GLdouble *v1, const GLdouble *v2);
#define glRectdv bbgl_Rectdv
void bbgl_Rectf(GLfloat x1, GLfloat y1, GLfloat x2, GLfloat y2);
#define glRectf bbgl_Rectf
void bbgl_Rectfv(const GLfloat *v1, const GLfloat *v2);
#define glRectfv bbgl_Rectfv
void bbgl_Recti(GLint x1, GLint y1, GLint x2, GLint y2);
#define glRecti bbgl_Recti
void bbgl_Rectiv(const GLint *v1, const GLint *v2);
#define glRectiv bbgl_Rectiv
void bbgl_Rects(GLshort x1, GLshort y1, GLshort x2, GLshort y2);
#define glRects bbgl_Rects
void bbgl_Rectsv(const GLshort *v1, const GLshort *v2);
#define glRectsv bbgl_Rectsv
GLint bbgl_RenderMode(GLenum mode);
#define glRenderMode bbgl_RenderMode
void bbgl_Rotated(GLdouble angle, GLdouble x, GLdouble y, GLdouble z);
#define glRotated bbgl_Rotated
void bbgl_Rotatef(GLfloat angle, GLfloat x, GLfloat y, GLfloat z);
#define glRotatef bbgl_Rotatef
void bbgl_Scaled(GLdouble x, GLdouble y, GLdouble z);
#define glScaled bbgl_Scaled
void bbgl_Scalef(GLfloat x, GLfloat y, GLfloat z);
#define glScalef bbgl_Scalef
void bbgl_Scissor(GLint x, GLint y, GLsizei width, GLsizei height);
#define glScissor bbgl_Scissor
void bbgl_SelectBuffer(GLsizei size, GLuint *buffer);
#define glSelectBuffer bbgl_SelectBuffer
void bbgl_ShadeModel(GLenum mode);
#define glShadeModel bbgl_ShadeModel
void bbgl_StencilFunc(GLenum func, GLint ref, GLuint mask);
#define glStencilFunc bbgl_StencilFunc
void bbgl_StencilMask(GLuint mask);
#define glStencilMask bbgl_StencilMask
void bbgl_StencilOp(GLenum fail, GLenum zfail, GLenum zpass);
#define glStencilOp bbgl_StencilOp
void bbgl_TexCoord1d(GLdouble s);
#define glTexCoord1d bbgl_TexCoord1d
void bbgl_TexCoord1dv(const GLdouble *v);
#define glTexCoord1dv bbgl_TexCoord1dv
void bbgl_TexCoord1f(GLfloat s);
#define glTexCoord1f bbgl_TexCoord1f
void bbgl_TexCoord1fv(const GLfloat *v);
#define glTexCoord1fv bbgl_TexCoord1fv
void bbgl_TexCoord1i(GLint s);
#define glTexCoord1i bbgl_TexCoord1i
void bbgl_TexCoord1iv(const GLint *v);
#define glTexCoord1iv bbgl_TexCoord1iv
void bbgl_TexCoord1s(GLshort s);
#define glTexCoord1s bbgl_TexCoord1s
void bbgl_TexCoord1sv(const GLshort *v);
#define glTexCoord1sv bbgl_TexCoord1sv
void bbgl_TexCoord2d(GLdouble s, GLdouble t);
#define glTexCoord2d bbgl_TexCoord2d
void bbgl_TexCoord2dv(const GLdouble *v);
#define glTexCoord2dv bbgl_TexCoord2dv
void bbgl_TexCoord2f(GLfloat s, GLfloat t);
#define glTexCoord2f bbgl_TexCoord2f
void bbgl_TexCoord2fv(const GLfloat *v);
#define glTexCoord2fv bbgl_TexCoord2fv
void bbgl_TexCoord2i(GLint s, GLint t);
#define glTexCoord2i bbgl_TexCoord2i
void bbgl_TexCoord2iv(const GLint *v);
#define glTexCoord2iv bbgl_TexCoord2iv
void bbgl_TexCoord2s(GLshort s, GLshort t);
#define glTexCoord2s bbgl_TexCoord2s
void bbgl_TexCoord2sv(const GLshort *v);
#define glTexCoord2sv bbgl_TexCoord2sv
void bbgl_TexCoord3d(GLdouble s, GLdouble t, GLdouble r);
#define glTexCoord3d bbgl_TexCoord3d
void bbgl_TexCoord3dv(const GLdouble *v);
#define glTexCoord3dv bbgl_TexCoord3dv
void bbgl_TexCoord3f(GLfloat s, GLfloat t, GLfloat r);
#define glTexCoord3f bbgl_TexCoord3f
void bbgl_TexCoord3fv(const GLfloat *v);
#define glTexCoord3fv bbgl_TexCoord3fv
void bbgl_TexCoord3i(GLint s, GLint t, GLint r);
#define glTexCoord3i bbgl_TexCoord3i
void bbgl_TexCoord3iv(const GLint *v);
#define glTexCoord3iv bbgl_TexCoord3iv
void bbgl_TexCoord3s(GLshort s, GLshort t, GLshort r);
#define glTexCoord3s bbgl_TexCoord3s
void bbgl_TexCoord3sv(const GLshort *v);
#define glTexCoord3sv bbgl_TexCoord3sv
void bbgl_TexCoord4d(GLdouble s, GLdouble t, GLdouble r, GLdouble q);
#define glTexCoord4d bbgl_TexCoord4d
void bbgl_TexCoord4dv(const GLdouble *v);
#define glTexCoord4dv bbgl_TexCoord4dv
void bbgl_TexCoord4f(GLfloat s, GLfloat t, GLfloat r, GLfloat q);
#define glTexCoord4f bbgl_TexCoord4f
void bbgl_TexCoord4fv(const GLfloat *v);
#define glTexCoord4fv bbgl_TexCoord4fv
void bbgl_TexCoord4i(GLint s, GLint t, GLint r, GLint q);
#define glTexCoord4i bbgl_TexCoord4i
void bbgl_TexCoord4iv(const GLint *v);
#define glTexCoord4iv bbgl_TexCoord4iv
void bbgl_TexCoord4s(GLshort s, GLshort t, GLshort r, GLshort q);
#define glTexCoord4s bbgl_TexCoord4s
void bbgl_TexCoord4sv(const GLshort *v);
#define glTexCoord4sv bbgl_TexCoord4sv
void bbgl_TexCoordPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *pointer);
#define glTexCoordPointer bbgl_TexCoordPointer
void bbgl_TexEnvf(GLenum target, GLenum pname, GLfloat param);
#define glTexEnvf bbgl_TexEnvf
void bbgl_TexEnvfv(GLenum target, GLenum pname, const GLfloat *params);
#define glTexEnvfv bbgl_TexEnvfv
void bbgl_TexEnvi(GLenum target, GLenum pname, GLint param);
#define glTexEnvi bbgl_TexEnvi
void bbgl_TexEnviv(GLenum target, GLenum pname, const GLint *params);
#define glTexEnviv bbgl_TexEnviv
void bbgl_TexGend(GLenum coord, GLenum pname, GLdouble param);
#define glTexGend bbgl_TexGend
void bbgl_TexGendv(GLenum coord, GLenum pname, const GLdouble *params);
#define glTexGendv bbgl_TexGendv
void bbgl_TexGenf(GLenum coord, GLenum pname, GLfloat param);
#define glTexGenf bbgl_TexGenf
void bbgl_TexGenfv(GLenum coord, GLenum pname, const GLfloat *params);
#define glTexGenfv bbgl_TexGenfv
void bbgl_TexGeni(GLenum coord, GLenum pname, GLint param);
#define glTexGeni bbgl_TexGeni
void bbgl_TexGeniv(GLenum coord, GLenum pname, const GLint *params);
#define glTexGeniv bbgl_TexGeniv
void bbgl_TexImage1D(GLenum target, GLint level, GLint internalformat, GLsizei width, GLint border, GLenum format, GLenum type, const GLvoid *pixels);
#define glTexImage1D bbgl_TexImage1D
void bbgl_TexImage2D(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const GLvoid *pixels);
#define glTexImage2D bbgl_TexImage2D
void bbgl_TexImage3D(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height, GLsizei depth, GLint border, GLenum format, GLenum type, const GLvoid *pixels);
#define glTexImage3D bbgl_TexImage3D
void bbgl_TexParameterf(GLenum target, GLenum pname, GLfloat param);
#define glTexParameterf bbgl_TexParameterf
void bbgl_TexParameterfv(GLenum target, GLenum pname, const GLfloat *params);
#define glTexParameterfv bbgl_TexParameterfv
void bbgl_TexParameteri(GLenum target, GLenum pname, GLint param);
#define glTexParameteri bbgl_TexParameteri
void bbgl_TexParameteriv(GLenum target, GLenum pname, const GLint *params);
#define glTexParameteriv bbgl_TexParameteriv
void bbgl_TexSubImage1D(GLenum target, GLint level, GLint xoffset, GLsizei width, GLenum format, GLenum type, const GLvoid *pixels);
#define glTexSubImage1D bbgl_TexSubImage1D
void bbgl_TexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width, GLsizei height, GLenum format, GLenum type, const GLvoid *pixels);
#define glTexSubImage2D bbgl_TexSubImage2D
void bbgl_TexSubImage3D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint zoffset, GLsizei width, GLsizei height, GLsizei depth, GLenum format, GLenum type, const GLvoid *pixels);
#define glTexSubImage3D bbgl_TexSubImage3D
void bbgl_Translated(GLdouble x, GLdouble y, GLdouble z);
#define glTranslated bbgl_Translated
void bbgl_Translatef(GLfloat x, GLfloat y, GLfloat z);
#define glTranslatef bbgl_Translatef
void bbgl_Vertex2d(GLdouble x, GLdouble y);
#define glVertex2d bbgl_Vertex2d
void bbgl_Vertex2dv(const GLdouble *v);
#define glVertex2dv bbgl_Vertex2dv
void bbgl_Vertex2f(GLfloat x, GLfloat y);
#define glVertex2f bbgl_Vertex2f
void bbgl_Vertex2fv(const GLfloat *v);
#define glVertex2fv bbgl_Vertex2fv
void bbgl_Vertex2i(GLint x, GLint y);
#define glVertex2i bbgl_Vertex2i
void bbgl_Vertex2iv(const GLint *v);
#define glVertex2iv bbgl_Vertex2iv
void bbgl_Vertex2s(GLshort x, GLshort y);
#define glVertex2s bbgl_Vertex2s
void bbgl_Vertex2sv(const GLshort *v);
#define glVertex2sv bbgl_Vertex2sv
void bbgl_Vertex3d(GLdouble x, GLdouble y, GLdouble z);
#define glVertex3d bbgl_Vertex3d
void bbgl_Vertex3dv(const GLdouble *v);
#define glVertex3dv bbgl_Vertex3dv
void bbgl_Vertex3f(GLfloat x, GLfloat y, GLfloat z);
#define glVertex3f bbgl_Vertex3f
void bbgl_Vertex3fv(const GLfloat *v);
#define glVertex3fv bbgl_Vertex3fv
void bbgl_Vertex3i(GLint x, GLint y, GLint z);
#define glVertex3i bbgl_Vertex3i
void bbgl_Vertex3iv(const GLint *v);
#define glVertex3iv bbgl_Vertex3iv
void bbgl_Vertex3s(GLshort x, GLshort y, GLshort z);
#define glVertex3s bbgl_Vertex3s
void bbgl_Vertex3sv(const GLshort *v);
#define glVertex3sv bbgl_Vertex3sv
void bbgl_Vertex4d(GLdouble x, GLdouble y, GLdouble z, GLdouble w);
#define glVertex4d bbgl_Vertex4d
void bbgl_Vertex4dv(const GLdouble *v);
#define glVertex4dv bbgl_Vertex4dv
void bbgl_Vertex4f(GLfloat x, GLfloat y, GLfloat z, GLfloat w);
#define glVertex4f bbgl_Vertex4f
void bbgl_Vertex4fv(const GLfloat *v);
#define glVertex4fv bbgl_Vertex4fv
void bbgl_Vertex4i(GLint x, GLint y, GLint z, GLint w);
#define glVertex4i bbgl_Vertex4i
void bbgl_Vertex4iv(const GLint *v);
#define glVertex4iv bbgl_Vertex4iv
void bbgl_Vertex4s(GLshort x, GLshort y, GLshort z, GLshort w);
#define glVertex4s bbgl_Vertex4s
void bbgl_Vertex4sv(const GLshort *v);
#define glVertex4sv bbgl_Vertex4sv
void bbgl_VertexPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *pointer);
#define glVertexPointer bbgl_VertexPointer
void bbgl_Viewport(GLint x, GLint y, GLsizei width, GLsizei height);
#define glViewport bbgl_Viewport
void bbgl_WindowPos2i(GLint x, GLint y);
#define glWindowPos2i bbgl_WindowPos2i
void bbgl_WindowPos3d(GLdouble x, GLdouble y, GLdouble z);
#define glWindowPos3d bbgl_WindowPos3d
GLint bbglu_Build1DMipmapLevels(GLenum target, GLint internalFormat, GLsizei width, GLenum format, GLenum type, GLint level, GLint base, GLint max, const void *data);
#define gluBuild1DMipmapLevels bbglu_Build1DMipmapLevels
GLint bbglu_Build1DMipmaps(GLenum target, GLint internalFormat, GLsizei width, GLenum format, GLenum type, const void *data);
#define gluBuild1DMipmaps bbglu_Build1DMipmaps
GLint bbglu_Build2DMipmapLevels(GLenum target, GLint internalFormat, GLsizei width, GLsizei height, GLenum format, GLenum type, GLint level, GLint base, GLint max, const void *data);
#define gluBuild2DMipmapLevels bbglu_Build2DMipmapLevels
GLint bbglu_Build2DMipmaps(GLenum target, GLint internalFormat, GLsizei width, GLsizei height, GLenum format, GLenum type, const void *data);
#define gluBuild2DMipmaps bbglu_Build2DMipmaps
GLint bbglu_Build3DMipmapLevels(GLenum target, GLint internalFormat, GLsizei width, GLsizei height, GLsizei depth, GLenum format, GLenum type, GLint level, GLint base, GLint max, const void *data);
#define gluBuild3DMipmapLevels bbglu_Build3DMipmapLevels
GLint bbglu_Build3DMipmaps(GLenum target, GLint internalFormat, GLsizei width, GLsizei height, GLsizei depth, GLenum format, GLenum type, const void *data);
#define gluBuild3DMipmaps bbglu_Build3DMipmaps
void bbglu_Cylinder(GLUquadric* quad, GLdouble base, GLdouble top, GLdouble height, GLint slices, GLint stacks);
#define gluCylinder bbglu_Cylinder
void bbglu_DeleteQuadric(GLUquadric* quad);
#define gluDeleteQuadric bbglu_DeleteQuadric
void bbglu_Disk(GLUquadric* quad, GLdouble inner, GLdouble outer, GLint slices, GLint loops);
#define gluDisk bbglu_Disk
void bbglu_LookAt(GLdouble eyeX, GLdouble eyeY, GLdouble eyeZ, GLdouble centerX, GLdouble centerY, GLdouble centerZ, GLdouble upX, GLdouble upY, GLdouble upZ);
#define gluLookAt bbglu_LookAt
GLUquadric* bbglu_NewQuadric(void);
#define gluNewQuadric bbglu_NewQuadric
void bbglu_Ortho2D(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top);
#define gluOrtho2D bbglu_Ortho2D
void bbglu_PartialDisk(GLUquadric* quad, GLdouble inner, GLdouble outer, GLint slices, GLint loops, GLdouble start, GLdouble sweep);
#define gluPartialDisk bbglu_PartialDisk
void bbglu_Perspective(GLdouble fovy, GLdouble aspect, GLdouble zNear, GLdouble zFar);
#define gluPerspective bbglu_Perspective
void bbglu_PickMatrix(GLdouble x, GLdouble y, GLdouble delX, GLdouble delY, GLint *viewport);
#define gluPickMatrix bbglu_PickMatrix
GLint bbglu_Project(GLdouble objX, GLdouble objY, GLdouble objZ, const GLdouble *model, const GLdouble *proj, const GLint *view, GLdouble* winX, GLdouble* winY, GLdouble* winZ);
#define gluProject bbglu_Project
void bbglu_QuadricCallback(GLUquadric* quad, GLenum which, void (*CallBackFunc)(void));
#define gluQuadricCallback bbglu_QuadricCallback
void bbglu_QuadricDrawStyle(GLUquadric* quad, GLenum draw);
#define gluQuadricDrawStyle bbglu_QuadricDrawStyle
void bbglu_QuadricNormals(GLUquadric* quad, GLenum normal);
#define gluQuadricNormals bbglu_QuadricNormals
void bbglu_QuadricOrientation(GLUquadric* quad, GLenum orientation);
#define gluQuadricOrientation bbglu_QuadricOrientation
void bbglu_QuadricTexture(GLUquadric* quad, GLboolean texture);
#define gluQuadricTexture bbglu_QuadricTexture
GLint bbglu_ScaleImage(GLenum format, GLsizei wIn, GLsizei hIn, GLenum typeIn, const void *dataIn, GLsizei wOut, GLsizei hOut, GLenum typeOut, GLvoid* dataOut);
#define gluScaleImage bbglu_ScaleImage
void bbglu_Sphere(GLUquadric* quad, GLdouble radius, GLint slices, GLint stacks);
#define gluSphere bbglu_Sphere
GLint bbglu_UnProject(GLdouble winX, GLdouble winY, GLdouble winZ, const GLdouble *model, const GLdouble *proj, const GLint *view, GLdouble* objX, GLdouble* objY, GLdouble* objZ);
#define gluUnProject bbglu_UnProject
GLint bbglu_UnProject4(GLdouble winX, GLdouble winY, GLdouble winZ, GLdouble clipW, const GLdouble *model, const GLdouble *proj, const GLint *view, GLdouble nearPlane, GLdouble farPlane, GLdouble* objX, GLdouble* objY, GLdouble* objZ, GLdouble* objW);
#define gluUnProject4 bbglu_UnProject4

/* the imaging subset (bbgl_img.c) */
void bbgl_ColorTable(GLenum target, GLenum internalformat, GLsizei width, GLenum format, GLenum type, const GLvoid *table);
#define glColorTable bbgl_ColorTable
void bbgl_ColorSubTable(GLenum target, GLsizei start, GLsizei count, GLenum format, GLenum type, const GLvoid *data);
#define glColorSubTable bbgl_ColorSubTable
void bbgl_ColorTableParameterfv(GLenum target, GLenum pname, const GLfloat *params);
#define glColorTableParameterfv bbgl_ColorTableParameterfv
void bbgl_ColorTableParameteriv(GLenum target, GLenum pname, const GLint *params);
#define glColorTableParameteriv bbgl_ColorTableParameteriv
void bbgl_CopyColorTable(GLenum target, GLenum internalformat, GLint x, GLint y, GLsizei width);
#define glCopyColorTable bbgl_CopyColorTable
void bbgl_CopyColorSubTable(GLenum target, GLsizei start, GLint x, GLint y, GLsizei width);
#define glCopyColorSubTable bbgl_CopyColorSubTable
void bbgl_GetColorTable(GLenum target, GLenum format, GLenum type, GLvoid *table);
#define glGetColorTable bbgl_GetColorTable
void bbgl_GetColorTableParameterfv(GLenum target, GLenum pname, GLfloat *params);
#define glGetColorTableParameterfv bbgl_GetColorTableParameterfv
void bbgl_GetColorTableParameteriv(GLenum target, GLenum pname, GLint *params);
#define glGetColorTableParameteriv bbgl_GetColorTableParameteriv
void bbgl_ConvolutionFilter1D(GLenum target, GLenum internalformat, GLsizei width, GLenum format, GLenum type, const GLvoid *image);
#define glConvolutionFilter1D bbgl_ConvolutionFilter1D
void bbgl_ConvolutionFilter2D(GLenum target, GLenum internalformat, GLsizei width, GLsizei height, GLenum format, GLenum type, const GLvoid *image);
#define glConvolutionFilter2D bbgl_ConvolutionFilter2D
void bbgl_SeparableFilter2D(GLenum target, GLenum internalformat, GLsizei width, GLsizei height, GLenum format, GLenum type, const GLvoid *row, const GLvoid *column);
#define glSeparableFilter2D bbgl_SeparableFilter2D
void bbgl_CopyConvolutionFilter1D(GLenum target, GLenum internalformat, GLint x, GLint y, GLsizei width);
#define glCopyConvolutionFilter1D bbgl_CopyConvolutionFilter1D
void bbgl_CopyConvolutionFilter2D(GLenum target, GLenum internalformat, GLint x, GLint y, GLsizei width, GLsizei height);
#define glCopyConvolutionFilter2D bbgl_CopyConvolutionFilter2D
void bbgl_ConvolutionParameterf(GLenum target, GLenum pname, GLfloat params);
#define glConvolutionParameterf bbgl_ConvolutionParameterf
void bbgl_ConvolutionParameterfv(GLenum target, GLenum pname, const GLfloat *params);
#define glConvolutionParameterfv bbgl_ConvolutionParameterfv
void bbgl_ConvolutionParameteri(GLenum target, GLenum pname, GLint params);
#define glConvolutionParameteri bbgl_ConvolutionParameteri
void bbgl_ConvolutionParameteriv(GLenum target, GLenum pname, const GLint *params);
#define glConvolutionParameteriv bbgl_ConvolutionParameteriv
void bbgl_GetConvolutionFilter(GLenum target, GLenum format, GLenum type, GLvoid *image);
#define glGetConvolutionFilter bbgl_GetConvolutionFilter
void bbgl_GetSeparableFilter(GLenum target, GLenum format, GLenum type, GLvoid *row, GLvoid *column, GLvoid *span);
#define glGetSeparableFilter bbgl_GetSeparableFilter
void bbgl_GetConvolutionParameterfv(GLenum target, GLenum pname, GLfloat *params);
#define glGetConvolutionParameterfv bbgl_GetConvolutionParameterfv
void bbgl_GetConvolutionParameteriv(GLenum target, GLenum pname, GLint *params);
#define glGetConvolutionParameteriv bbgl_GetConvolutionParameteriv
void bbgl_Histogram(GLenum target, GLsizei width, GLenum internalformat, GLboolean sink);
#define glHistogram bbgl_Histogram
void bbgl_ResetHistogram(GLenum target);
#define glResetHistogram bbgl_ResetHistogram
void bbgl_GetHistogram(GLenum target, GLboolean reset, GLenum format, GLenum type, GLvoid *values);
#define glGetHistogram bbgl_GetHistogram
void bbgl_GetHistogramParameterfv(GLenum target, GLenum pname, GLfloat *params);
#define glGetHistogramParameterfv bbgl_GetHistogramParameterfv
void bbgl_GetHistogramParameteriv(GLenum target, GLenum pname, GLint *params);
#define glGetHistogramParameteriv bbgl_GetHistogramParameteriv
void bbgl_Minmax(GLenum target, GLenum internalformat, GLboolean sink);
#define glMinmax bbgl_Minmax
void bbgl_ResetMinmax(GLenum target);
#define glResetMinmax bbgl_ResetMinmax
void bbgl_GetMinmax(GLenum target, GLboolean reset, GLenum format, GLenum type, GLvoid *values);
#define glGetMinmax bbgl_GetMinmax
void bbgl_GetMinmaxParameterfv(GLenum target, GLenum pname, GLfloat *params);
#define glGetMinmaxParameterfv bbgl_GetMinmaxParameterfv
void bbgl_GetMinmaxParameteriv(GLenum target, GLenum pname, GLint *params);
#define glGetMinmaxParameteriv bbgl_GetMinmaxParameteriv

#endif
