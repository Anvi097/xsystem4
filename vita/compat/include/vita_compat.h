#pragma once
#include <limits.h>
#ifndef PATH_MAX
#define PATH_MAX 1024
#endif

/* ES 3.0 stubs so the 3D code compiles. These do nothing on Vita. */
#ifndef GL_TEXTURE_WRAP_R
#define GL_TEXTURE_WRAP_R 0x8072
#endif
#ifndef GL_RED_INTEGER
#define GL_RED_INTEGER 0x8D94
#endif
#ifndef GL_R16UI
#define GL_R16UI 0x8234
#endif
static inline void glDrawBuffers(int n, const unsigned int *bufs) { (void)n; (void)bufs; }
static inline void glVertexAttribI4i(unsigned int i, int x, int y, int z, int w) { (void)i; (void)x; (void)y; (void)z; (void)w; }
static inline void glVertexAttribIPointer(unsigned int i, int size, unsigned int type, int stride, const void *p) { (void)i; (void)size; (void)type; (void)stride; (void)p; }

/* constant blend factor tokens (draw.c emulates them, see vita_glBlendFuncSeparate) */
#ifndef GL_CONSTANT_COLOR
#define GL_CONSTANT_COLOR 0x8001
#endif
#ifndef GL_ONE_MINUS_CONSTANT_COLOR
#define GL_ONE_MINUS_CONSTANT_COLOR 0x8002
#endif
#ifndef GL_CONSTANT_ALPHA
#define GL_CONSTANT_ALPHA 0x8003
#endif
#ifndef GL_ONE_MINUS_CONSTANT_ALPHA
#define GL_ONE_MINUS_CONSTANT_ALPHA 0x8004
#endif
