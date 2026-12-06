/* Copyright (C) 2019 Nunuhara Cabbage <nunuhara@haniwa.technology>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, see <http://gnu.org/licenses/>.
 */

#include <math.h>
#include <SDL.h>
#include "gfx/gl.h"
#include <cglm/cglm.h>

#include "gfx/gfx.h"
#include "gfx/private.h"
#include "system4.h"

/* Vita port: vitaGL has no constant blend factors (GL_CONSTANT_COLOR etc.).
 * These shims record the constant and rewrite the blend function into an
 * equivalent one; shaders/copy_const.f.glsl then applies the constant.
 *   mode 1: out = tex * const
 *   mode 2: out = (tex.rgb, const.a)
 *   mode 3: out = (tex.rgb * const.rgb, const.a)
 *   mode 4: out = const.rgb
 */
#include <stdio.h>
static GLfloat vita_bc[4];
static int vita_blend_mode;
static GLfloat vita_tex_w, vita_tex_h;

static void vita_glBlendColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
        vita_bc[0] = r; vita_bc[1] = g; vita_bc[2] = b; vita_bc[3] = a;
}

// unmodified blend state, for vita_cpu_draw
static GLenum vita_bf[4] = { GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA };
static GLenum vita_be[2] = { GL_FUNC_ADD, GL_FUNC_ADD };

static GLenum vita_gl_bf[4] = { GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA };

// OpenGL ignores the blend factors for GL_MIN/GL_MAX. On Vita such draws kept
// the previous blend state unless the factors are ONE, ONE.
static void vita_fix_minmax(void)
{
	bool a = vita_be[1] == GL_MAX || vita_be[1] == GL_MIN;
	glBlendFuncSeparate(vita_gl_bf[0], vita_gl_bf[1], a ? GL_ONE : vita_gl_bf[2], a ? GL_ONE : vita_gl_bf[3]);
}

static void vita_glBlendEquationSeparate(GLenum rgb, GLenum alpha)
{
	vita_be[0] = rgb; vita_be[1] = alpha;
	glBlendEquationSeparate(rgb, alpha);
	vita_fix_minmax();
}

static void vita_glBlendFuncSeparate(GLenum sr, GLenum dr, GLenum sa, GLenum da)
{
	vita_bf[0] = sr; vita_bf[1] = dr; vita_bf[2] = sa; vita_bf[3] = da;
        vita_blend_mode = 0;
        if (sr == GL_CONSTANT_ALPHA && dr == GL_ONE_MINUS_CONSTANT_ALPHA) {
                vita_blend_mode = 2; sr = GL_SRC_ALPHA; dr = GL_ONE_MINUS_SRC_ALPHA;
        } else if (sr == GL_CONSTANT_COLOR && dr == GL_ONE_MINUS_CONSTANT_ALPHA) {
                vita_blend_mode = 3; sr = GL_ONE; dr = GL_ONE_MINUS_SRC_ALPHA;
        } else if (sr == GL_CONSTANT_COLOR) {
                vita_blend_mode = 1; sr = GL_ONE;
        } else if (dr == GL_CONSTANT_COLOR) {
                vita_blend_mode = 4; dr = GL_SRC_COLOR;
        }
        if (sa == GL_CONSTANT_COLOR) {
                vita_blend_mode = 1; sa = GL_ONE;
        }
	vita_gl_bf[0] = sr; vita_gl_bf[1] = dr; vita_gl_bf[2] = sa; vita_gl_bf[3] = da;
	vita_fix_minmax();
}
#define glBlendColor vita_glBlendColor
#define glBlendFuncSeparate vita_glBlendFuncSeparate
#define glBlendEquationSeparate vita_glBlendEquationSeparate
#define glBlendFunc(s, d) vita_glBlendFuncSeparate(s, d, s, d)


#ifndef M_PI
#define M_PI (3.14159265358979323846)
#endif

struct copy_shader {
	Shader s;
	GLint bot_left;
	GLint top_right;
	// optional
	GLint color;
	GLint threshold;
	GLint threshold2;
	GLint bconst; // Vita: emulated constant blend factor
	GLint bmode;
	GLint tex_size; // Vita: replaces textureSize()
};

struct copy_data {
	int dx, dy, sx, sy, w, h;
	int vpx, vpy, vpw, vph;
	int sw, sh; // used to compute scale factor for stretch
	// optional
	float r, g, b, a;
	float threshold;
	float threshold2;
};

#define ROTATE_DATA(dst, _sx, _sy, _w, _h)		\
	{ .dx = 0, .dy = 0, .sx=_sx, .sy=_sy, .w=_w, .h=_h, .sw=_w, .sh=_h, .vpx=0, .vpy=0, .vpw=dst->w, .vph=dst->h }

// set copy_data required for a stretch operation
#define STRETCH_DATA(_dx, _dy, _dw, _dh, _sx, _sy, _sw, _sh)		\
	{ .dx=_dx, .dy=_dy, .sx=_sx, .sy=_sy, .w=_dw, .h=_dh, .sw=_sw, .sh=_sh, .vpx=_dx, .vpy=_dy, .vpw=_dw, .vph=_dh }

// set copy_data required for a simple copy operation
#define COPY_DATA(_dx, _dy, _sx, _sy, _w, _h)			\
	STRETCH_DATA(_dx, _dy, _w, _h, _sx, _sy, _w, _h)

static struct copy_shader copy_shader;
static struct copy_shader copy_color_reverse_shader;
static struct copy_shader copy_key_shader;
static struct copy_shader copy_alpha_key_shader;
static struct copy_shader copy_use_amap_under_shader;
static struct copy_shader copy_use_amap_border_shader;
static struct copy_shader copy_grayscale_shader;
static struct copy_shader blend_amap_color_shader;
static struct copy_shader blend_amap_alpha_bright_shader;
static struct copy_shader blend_use_amap_color_shader;
static struct copy_shader fill_shader;
static struct copy_shader fill_amap_over_border_shader;
static struct copy_shader fill_amap_under_border_shader;
static struct copy_shader fill_amap_gradation_ud_shader;
static struct copy_shader hitbox_shader;
static struct copy_shader hitbox_noblend_shader;
static struct copy_shader amap_saturate_shader;
static struct copy_shader blend_rmap_color_shader;
static struct copy_shader dilate_shader;
static struct copy_shader copy_const_shader;

static void prepare_copy_shader(struct gfx_render_job *job, void *data)
{
	struct copy_shader *s = (struct copy_shader*)job->shader;
	struct copy_data *d = (struct copy_data*)data;
	glUniform2f(s->bot_left, d->sx, d->sy);
	glUniform2f(s->top_right, d->sx + d->w, d->sy + d->h);

	glUniform4f(s->color, d->r, d->g, d->b, d->a);
	glUniform1f(s->threshold, d->threshold);
	glUniform1f(s->threshold2, d->threshold2);
	glUniform4f(s->bconst, vita_bc[0], vita_bc[1], vita_bc[2], vita_bc[3]);
	glUniform1f(s->bmode, (GLfloat)vita_blend_mode);
	glUniform2f(s->tex_size, vita_tex_w, vita_tex_h);
}

static void load_copy_shader(struct copy_shader *s, const char *v_path, const char *f_path)
{
	gfx_load_shader(&s->s, v_path, f_path);
	s->bot_left = glGetUniformLocation(s->s.program, "bot_left");
	s->top_right = glGetUniformLocation(s->s.program, "top_right");
	s->color = glGetUniformLocation(s->s.program, "color");
	s->threshold = glGetUniformLocation(s->s.program, "threshold");
	s->threshold2 = glGetUniformLocation(s->s.program, "threshold2");
	s->bconst = glGetUniformLocation(s->s.program, "bconst");
	s->bmode = glGetUniformLocation(s->s.program, "bmode");
	s->tex_size = glGetUniformLocation(s->s.program, "vita_tex_size");
	s->s.prepare = prepare_copy_shader;
}

// load shaders
void gfx_draw_init(void)
{
	// generic copy shader; discards fragments outside of a given rectangle
	load_copy_shader(&copy_shader, "shaders/render.v.glsl", "shaders/copy.f.glsl");

	// copy shader which inverts colors
	load_copy_shader(&copy_color_reverse_shader, "shaders/render.v.glsl", "shaders/copy_color_reverse.f.glsl");

	// copy shader which also discards fragments matching a color key
	load_copy_shader(&copy_key_shader, "shaders/render.v.glsl", "shaders/copy_key.f.glsl");

	// copy shader which also discards fragments matching an alpha key
	load_copy_shader(&copy_alpha_key_shader, "shaders/render.v.glsl", "shaders/copy_alpha_key.f.glsl");

	// copy shader that only keeps fragments below a certain alpha threshold
	load_copy_shader(&copy_use_amap_under_shader, "shaders/render.v.glsl", "shaders/copy_use_amap_under.f.glsl");

	// copy shader that only keeps fragments above a certain alpha threshold
	load_copy_shader(&copy_use_amap_border_shader, "shaders/render.v.glsl", "shaders/copy_use_amap_border.f.glsl");

	// copy shader with grayscale conversion
	load_copy_shader(&copy_grayscale_shader, "shaders/render.v.glsl", "shaders/copy_grayscale.f.glsl");

	// copy shader that sets source RGB to a constant
	load_copy_shader(&blend_amap_color_shader, "shaders/render.v.glsl", "shaders/blend_amap_color.f.glsl");

	// copy shader that multiples the source color and alpha by a constant
	load_copy_shader(&blend_amap_alpha_bright_shader, "shaders/render.v.glsl", "shaders/blend_amap_alpha_bright.f.glsl");

	load_copy_shader(&blend_use_amap_color_shader, "shaders/render.v.glsl", "shaders/blend_use_amap_color.f.glsl");

	// basic fill shader
	load_copy_shader(&fill_shader, "shaders/render.v.glsl", "shaders/fill.f.glsl");

	// fill shader that only fills fragments above a certain alpha threshold
	load_copy_shader(&fill_amap_over_border_shader, "shaders/render.v.glsl", "shaders/fill_amap_over_border.f.glsl");

	// fill shader that only fills fragments below a certain alpha threshold
	load_copy_shader(&fill_amap_under_border_shader, "shaders/render.v.glsl", "shaders/fill_amap_under_border.f.glsl");

	// fill shader that fills the alpha map with a gradient
	load_copy_shader(&fill_amap_gradation_ud_shader, "shaders/render.v.glsl", "shaders/fill_amap_gradation_ud.f.glsl");

	// shader that discards texels that fail a hitbox test
	load_copy_shader(&hitbox_shader, "shaders/render.v.glsl", "shaders/hitbox.f.glsl");

	// hitbox shader which ignores alpha component of texture (a=1)
	load_copy_shader(&hitbox_noblend_shader, "shaders/render.v.glsl", "shaders/hitbox_noblend.f.glsl");

	// shader that sets the color to black or white depending on alpha value
	load_copy_shader(&amap_saturate_shader, "shaders/render.v.glsl", "shaders/amap_saturate.f.glsl");

	// shader that sets source RGB to a constant, using source red channel as alpha
	load_copy_shader(&blend_rmap_color_shader, "shaders/render.v.glsl", "shaders/blend_rmap_color.f.glsl");

	// shader that dilates every pixel (for bold/outline text rendering)
	load_copy_shader(&dilate_shader, "shaders/render.v.glsl", "shaders/dilate.f.glsl");

	// Vita: copy shader that applies an emulated constant blend factor
	load_copy_shader(&copy_const_shader, "shaders/render.v.glsl", "shaders/copy_const.f.glsl");
}

#ifdef __vita__
/*
 * CPU version of run_draw_shader for small destination textures.
 *
 * Drawing text needs a framebuffer per character. With vitaGL those draws came
 * out empty, and creating many framebuffers crashed inside sceGxm. Small
 * textures are drawn here instead, then uploaded. Returns false if the draw
 * has to be done by the GPU.
 */
uint8_t *vita_px_get(struct texture *t, bool *rgb);
bool vita_px_cached(struct texture *t);
void vita_px_upload(struct texture *t);
static bool vita_force_gpu;

#define VITA_CPU_MAX_DST (160 * 1024)

static float vita_factor(GLenum f, const float *s, const float *d, int i)
{
	switch (f) {
	case GL_ZERO: return 0.f;
	case GL_ONE: return 1.f;
	case GL_SRC_COLOR: return s[i];
	case GL_ONE_MINUS_SRC_COLOR: return 1.f - s[i];
	case GL_DST_COLOR: return d[i];
	case GL_ONE_MINUS_DST_COLOR: return 1.f - d[i];
	case GL_SRC_ALPHA: return s[3];
	case GL_ONE_MINUS_SRC_ALPHA: return 1.f - s[3];
	case GL_DST_ALPHA: return d[3];
	case GL_ONE_MINUS_DST_ALPHA: return 1.f - d[3];
	case GL_CONSTANT_COLOR: return vita_bc[i];
	case GL_ONE_MINUS_CONSTANT_COLOR: return 1.f - vita_bc[i];
	case GL_CONSTANT_ALPHA: return vita_bc[3];
	case GL_ONE_MINUS_CONSTANT_ALPHA: return 1.f - vita_bc[3];
	default: return 1.f;
	}
}

static const uint8_t *vita_texel(const uint8_t *px, int w, int h, int x, int y)
{
	x = x < 0 ? 0 : x >= w ? w - 1 : x;
	y = y < 0 ? 0 : y >= h ? h - 1 : y;
	return px + ((size_t)y * w + x) * 4;
}

// bilinear sample at texel position (x, y), where integers are texel centres
static void vita_sample(const uint8_t *px, int w, int h, float x, float y, float *out)
{
	int x0 = floorf(x + 0.01f), y0 = floorf(y + 0.01f);
	float fx = x - x0, fy = y - y0;
	if (fx < 0.02f && fy < 0.02f) {
		const uint8_t *p = vita_texel(px, w, h, x0, y0);
		for (int i = 0; i < 4; i++)
			out[i] = p[i] / 255.f;
		return;
	}
	const uint8_t *a = vita_texel(px, w, h, x0, y0), *b = vita_texel(px, w, h, x0 + 1, y0);
	const uint8_t *c = vita_texel(px, w, h, x0, y0 + 1), *e = vita_texel(px, w, h, x0 + 1, y0 + 1);
	for (int i = 0; i < 4; i++)
		out[i] = ((a[i] * (1 - fx) + b[i] * fx) * (1 - fy) + (c[i] * (1 - fx) + e[i] * fx) * fy) / 255.f;
}

/*
 * Integer version of the loop in vita_cpu_draw for the usual blend modes.
 * Returns false without drawing in other cases.
 * op: 0 copy, 1 fill, 2 glyph, 3 dilated glyph, 4 alpha map with a colour,
 *     5 multiply by a colour, 6 grayscale
 */
static bool vita_cpu_draw_fast(int op, Texture *dst, uint8_t *out, Texture *src, const uint8_t *in,
		mat4 m, struct copy_data *data, bool rgb, int x0, int y0, int x1, int y1,
		const float *kernel, int cutoff)
{
	enum { WRITE, KEEP, BLEND, MAX } cmode, amode;
	if (op < 0 || (op != 1 && !in) || vita_be[0] != GL_FUNC_ADD)
		return false;
	if (vita_bf[0] == GL_ONE && vita_bf[1] == GL_ZERO) cmode = WRITE;
	else if (vita_bf[0] == GL_ZERO && vita_bf[1] == GL_ONE) cmode = KEEP;
	else if (vita_bf[0] == GL_SRC_ALPHA && vita_bf[1] == GL_ONE_MINUS_SRC_ALPHA) cmode = BLEND;
	else return false;
	if (rgb) amode = KEEP;
	else if (vita_be[1] == GL_MAX) amode = MAX;
	else if (vita_be[1] != GL_FUNC_ADD) return false;
	else if (vita_bf[2] == GL_ONE && vita_bf[3] == GL_ZERO) amode = WRITE;
	else if (vita_bf[2] == GL_ZERO && vita_bf[3] == GL_ONE) amode = KEEP;
	// sa*da + da*(1-sa) = da
	else if (vita_bf[2] == GL_DST_ALPHA && vita_bf[3] == GL_ONE_MINUS_SRC_ALPHA) amode = KEEP;
	else return false;

	// u (0..1 across the source) as a function of the pixel: u = ua * x + ub
	const float ua = 2.f / (data->vpw * m[0][0]), va = 2.f / (data->vph * m[1][1]);
	const float ub = ((0.5f - data->vpx) / data->vpw * 2.f - 1.f - m[3][0]) / m[0][0];
	const float vb = ((0.5f - data->vpy) / data->vph * 2.f - 1.f - m[3][1]) / m[1][1];
	int ox = 0, oy = 0; // source pixel = destination pixel + offset
	bool scaled = false;
	uint8_t *dilated = NULL;
	if (op != 1) {
		const float tx = ub * src->w - 0.5f, ty = vb * src->h - 0.5f;
		ox = (int)roundf(tx);
		oy = (int)roundf(ty);
		if (fabsf(ua * src->w - 1.f) > 1e-4f || fabsf(va * src->h - 1.f) > 1e-4f
				|| fabsf(tx - ox) > 0.02f || fabsf(ty - oy) > 0.02f) {
			scaled = true;
		} else {
			x0 = max(x0, -ox); x1 = min(x1, src->w - ox);
			y0 = max(y0, -oy); y1 = min(y1, src->h - oy);
		}
	}
	if (op == 1 || scaled) {
		while (x0 < x1 && (ua * x0 + ub < 0.f || ua * x0 + ub >= 1.f)) x0++;
		while (x1 > x0 && (ua * (x1 - 1) + ub < 0.f || ua * (x1 - 1) + ub >= 1.f)) x1--;
		while (y0 < y1 && (va * y0 + vb < 0.f || va * y0 + vb >= 1.f)) y0++;
		while (y1 > y0 && (va * (y1 - 1) + vb < 0.f || va * (y1 - 1) + vb >= 1.f)) y1--;
	}

	struct { int dx, dy, off, weight; } taps[(2*8 + 1) * (2*8 + 1)];
	int nr_taps = 0;
	if (op == 3) {
		for (int ky = -cutoff, n = 0; ky <= cutoff; ky++) {
			for (int kx = -cutoff; kx <= cutoff; kx++, n++) {
				int weight = lroundf(kernel[n] * 255.f * 256.f);
				if (!weight)
					continue;
				taps[nr_taps].dx = kx;
				taps[nr_taps].dy = ky;
				taps[nr_taps].off = (ky * src->w + kx) * 4;
				taps[nr_taps++].weight = weight;
			}
		}
	}

	if (scaled && op == 3) {
		// Dilate at the source's own size, then draw the result scaled.
		dilated = xcalloc((size_t)src->w * src->h, 4);
		for (int y = 0; y < src->h; y++) {
			for (int x = 0; x < src->w; x++) {
				const bool inside = x >= cutoff && y >= cutoff
					&& x < src->w - cutoff && y < src->h - cutoff;
				const uint8_t *q = in + ((size_t)y * src->w + x) * 4;
				int sum = 0;
				for (int i = 0; i < nr_taps && sum < 255 * 256; i++) {
					sum += taps[i].weight * (inside ? q[taps[i].off]
						: vita_texel(in, src->w, src->h, x + taps[i].dx, y + taps[i].dy)[0]);
				}
				dilated[((size_t)y * src->w + x) * 4] = min(255, (sum + 128) >> 8);
			}
		}
		in = dilated;
		op = 2;
	}
	struct { int a, b, f; } *cols = NULL; // the two source columns of each pixel
	if (scaled && x1 > x0) {
		cols = xmalloc((x1 - x0) * sizeof(*cols));
		for (int x = x0; x < x1; x++) {
			float t = (ua * x + ub) * src->w - 0.5f;
			int i = (int)floorf(t);
			cols[x - x0].f = (int)((t - i) * 256.f);
			cols[x - x0].a = max(0, min(src->w - 1, i)) * 4;
			cols[x - x0].b = max(0, min(src->w - 1, i + 1)) * 4;
		}
	}

	int c[4] = { data->r * 255.f + 0.5f, data->g * 255.f + 0.5f, data->b * 255.f + 0.5f, data->a * 255.f + 0.5f };
	for (int i = 0; i < 4; i++)
		c[i] = max(0, min(255, c[i]));
	const int min_a = (int)ceilf(data->a * 255.f - 1e-3f); // glyphs: discard threshold

	for (int y = y0; y < y1; y++) {
		uint8_t *p = out + ((size_t)y * dst->w + x0) * 4;
		const uint8_t *q = op == 1 || scaled ? NULL : in + ((size_t)(y + oy) * src->w + x0 + ox) * 4;
		const uint8_t *row0 = NULL, *row1 = NULL;
		int fy = 0;
		if (scaled) {
			float t = (va * y + vb) * src->h - 0.5f;
			int i = (int)floorf(t);
			fy = (int)((t - i) * 256.f);
			row0 = in + (size_t)max(0, min(src->h - 1, i)) * src->w * 4;
			row1 = in + (size_t)max(0, min(src->h - 1, i + 1)) * src->w * 4;
		}
		for (int x = x0; x < x1; x++, p += 4) {
			int r = c[0], g = c[1], b = c[2], a = c[3];
			uint8_t texel[4];
			const uint8_t *s = q;
			if (scaled) {
				const int ca = cols[x - x0].a, cb = cols[x - x0].b, fx = cols[x - x0].f;
				for (int i = 0; i < (op == 2 ? 1 : 4); i++) {
					int top = row0[ca + i] * (256 - fx) + row0[cb + i] * fx;
					int bot = row1[ca + i] * (256 - fx) + row1[cb + i] * fx;
					texel[i] = (top * (256 - fy) + bot * fy + 32768) >> 16;
				}
				s = texel;
			}
			switch (op) {
			case 0:
				r = s[0]; g = s[1]; b = s[2]; a = s[3];
				break;
			case 2:
				a = s[0];
				break;
			case 4:
				a = (s[3] * c[3] + 127) / 255;
				break;
			case 5:
				r = (s[0] * c[0] + 127) / 255;
				g = (s[1] * c[1] + 127) / 255;
				b = (s[2] * c[2] + 127) / 255;
				a = (s[3] * c[3] + 127) / 255;
				break;
			case 6:
				r = g = b = (s[0] * 77 + s[1] * 150 + s[2] * 29 + 128) >> 8;
				a = s[3];
				break;
			case 3: {
				const int sx = x + ox, sy = y + oy;
				const bool inside = sx >= cutoff && sy >= cutoff
					&& sx < src->w - cutoff && sy < src->h - cutoff;
				int sum = 0;
				for (int i = 0; i < nr_taps && sum < 255 * 256; i++) {
					sum += taps[i].weight * (inside ? q[taps[i].off]
						: vita_texel(in, src->w, src->h, sx + taps[i].dx, sy + taps[i].dy)[0]);
				}
				a = min(255, (sum + 128) >> 8);
				break;
			}
			}
			if (q)
				q += 4;
			if ((op == 2 || op == 3) && a < min_a)
				continue;
			if (cmode == WRITE) {
				p[0] = r; p[1] = g; p[2] = b;
			} else if (cmode == BLEND) {
				p[0] = (r * a + p[0] * (255 - a) + 127) / 255;
				p[1] = (g * a + p[1] * (255 - a) + 127) / 255;
				p[2] = (b * a + p[2] * (255 - a) + 127) / 255;
			}
			if (amode == WRITE || (amode == MAX && a > p[3]))
				p[3] = a;
		}
	}
	free(cols);
	free(dilated);
	return true;
}

static bool vita_cpu_draw(Shader *s, Texture *dst, Texture *src, mat4 mw, mat4 wv, struct copy_data *data)
{
	enum { COPY, FILL, RMAP, DILATE, AMAP_COLOR, ALPHA_BRIGHT, GRAY } op;
	if (s == &copy_shader.s) op = COPY;
	else if (s == &fill_shader.s) op = FILL;
	else if (s == &blend_rmap_color_shader.s) op = RMAP;
	else if (s == &dilate_shader.s) op = DILATE;
	else if (s == &blend_amap_color_shader.s) op = AMAP_COLOR;
	else if (s == &blend_amap_alpha_bright_shader.s) op = ALPHA_BRIGHT;
	else if (s == &copy_grayscale_shader.s) op = GRAY;
	else return false;

	if (vita_force_gpu || !dst->handle || dst->w <= 0 || dst->h <= 0
			|| dst->w * dst->h > VITA_CPU_MAX_DST)
		return false;
	if (op == FILL)
		src = NULL;
	extern bool vita_px_fetch(struct texture *t, size_t max_area);
	if (src && src->handle != dst->handle && !vita_px_fetch(src, 1024 * 1024))
		return false;
	if (!vita_px_fetch(dst, VITA_CPU_MAX_DST))
		return false;
	if (src && !vita_px_cached(src))
		return false;
	if (data->vpw <= 0 || data->vph <= 0)
		return true;

	// only axis-aligned rectangles
	mat4 m;
	glm_mat4_mul(wv, mw, m);
	if (fabsf(m[0][1]) > 1e-6f || fabsf(m[1][0]) > 1e-6f || fabsf(m[0][3]) > 1e-6f
			|| fabsf(m[1][3]) > 1e-6f || fabsf(m[3][3] - 1.f) > 1e-6f
			|| fabsf(m[0][0]) < 1e-9f || fabsf(m[1][1]) < 1e-9f)
		return false;

	bool rgb = false;
	uint8_t *out = vita_px_get(dst, &rgb);
	if (!out)
		return false;
	uint8_t *in = NULL, *in_copy = NULL;
	if (src) {
		if (!(in = vita_px_get(src, NULL)))
			return false;
		if (src->handle == dst->handle) {
			size_t size = (size_t)src->w * src->h * 4;
			in = in_copy = xmalloc(size);
			memcpy(in_copy, out, size);
		}
	}

	const float color[4] = { data->r, data->g, data->b, data->a };
	const int x0 = max(0, data->vpx), x1 = min(dst->w, data->vpx + data->vpw);
	const int y0 = max(0, data->vpy), y1 = min(dst->h, data->vpy + data->vph);
	const int size = floorf(data->threshold), cutoff = size + 1;
	const float edge_weight = (data->threshold - size) / 4.f;
	const float reach = ceilf(data->threshold);

	float kernel[(2*8 + 1) * (2*8 + 1)];
	if (op == DILATE) {
		if (cutoff > 8) {
			free(in_copy);
			return false;
		}
		int n = 0;
		for (int oy = -cutoff; oy <= cutoff; oy++) {
			for (int ox = -cutoff; ox <= cutoff; ox++) {
				float dist = sqrtf(ox * ox + oy * oy);
				kernel[n++] = dist > reach ? 0.f : (dist > size ? edge_weight : 1.f) / 255.f;
			}
		}
	}

	if (vita_cpu_draw_fast(op == COPY ? 0 : op == FILL ? 1 : op == RMAP ? 2 : op == DILATE ? 3
			: op == AMAP_COLOR ? 4 : op == ALPHA_BRIGHT ? 5 : op == GRAY ? 6 : -1,
			dst, out, src, in, m, data, rgb, x0, y0, x1, y1, op == DILATE ? kernel : NULL, cutoff)) {
		free(in_copy);
		vita_px_upload(dst);
		return true;
	}

	for (int y = y0; y < y1; y++) {
		float v = ((y + 0.5f - data->vpy) / data->vph * 2.f - 1.f - m[3][1]) / m[1][1];
		if (v < 0.f || v >= 1.f)
			continue;
		for (int x = x0; x < x1; x++) {
			float u = ((x + 0.5f - data->vpx) / data->vpw * 2.f - 1.f - m[3][0]) / m[0][0];
			if (u < 0.f || u >= 1.f)
				continue;

			// fragment shader
			float f[4] = { 0.f, 0.f, 0.f, 1.f };
			float tx = 0.f, ty = 0.f;
			if (in) {
				tx = u * src->w - 0.5f;
				ty = v * src->h - 0.5f;
				if (op != DILATE)
					vita_sample(in, src->w, src->h, tx, ty, f);
			}
			float a;
			switch (op) {
			case COPY:
				break;
			case FILL:
				memcpy(f, color, sizeof(f));
				break;
			case RMAP:
				a = f[0];
				if (a < color[3])
					continue;
				f[0] = color[0]; f[1] = color[1]; f[2] = color[2]; f[3] = a;
				break;
			case DILATE:
				a = 0.f;
				if (in && fabsf(tx - roundf(tx)) < 0.02f && fabsf(ty - roundf(ty)) < 0.02f) {
					// unscaled: plain texel reads with a precomputed kernel
					int cx = roundf(tx), cy = roundf(ty), n = 0;
					for (int oy = -cutoff; oy <= cutoff; oy++) {
						for (int ox = -cutoff; ox <= cutoff; ox++, n++) {
							if (kernel[n] > 0.f)
								a += kernel[n] * vita_texel(in, src->w, src->h, cx + ox, cy + oy)[0];
						}
					}
				} else for (int oy = -cutoff; in && oy <= cutoff; oy++) {
					for (int ox = -cutoff; ox <= cutoff; ox++) {
						float dist = sqrtf(ox * ox + oy * oy);
						if (dist > reach)
							continue;
						float t[4];
						vita_sample(in, src->w, src->h, tx + ox, ty + oy, t);
						a += dist > size ? t[0] * edge_weight : t[0];
					}
				}
				if (a < color[3])
					continue;
				f[0] = color[0]; f[1] = color[1]; f[2] = color[2]; f[3] = min(a, 1.f);
				break;
			case AMAP_COLOR:
				f[0] = color[0]; f[1] = color[1]; f[2] = color[2]; f[3] *= color[3];
				break;
			case ALPHA_BRIGHT:
				for (int i = 0; i < 4; i++)
					f[i] *= color[i];
				break;
			case GRAY:
				f[0] = f[1] = f[2] = f[0] * 0.299f + f[1] * 0.587f + f[2] * 0.114f;
				break;
			}

			// blending
			uint8_t *p = out + ((size_t)y * dst->w + x) * 4;
			const float d[4] = { p[0] / 255.f, p[1] / 255.f, p[2] / 255.f, p[3] / 255.f };
			for (int i = 0; i < (rgb ? 3 : 4); i++) {
				int k = i == 3;
				float sv = f[i] * vita_factor(vita_bf[k*2], f, d, i);
				float dv = d[i] * vita_factor(vita_bf[k*2 + 1], f, d, i);
				float r;
				switch (vita_be[k]) {
				case GL_MAX: r = max(f[i], d[i]); break;
				case GL_MIN: r = min(f[i], d[i]); break;
				case GL_FUNC_SUBTRACT: r = sv - dv; break;
				case GL_FUNC_REVERSE_SUBTRACT: r = dv - sv; break;
				default: r = sv + dv; break;
				}
				p[i] = (r <= 0.f ? 0.f : r >= 1.f ? 1.f : r) * 255.f + 0.5f;
			}
		}
	}

	free(in_copy);
	vita_px_upload(dst);
	return true;
}
#endif

static void run_draw_shader(Shader *s, Texture *dst, Texture *src, mat4 mw_transform, mat4 wv_transform, struct copy_data *data)
{
#ifdef __vita__
	if (vita_cpu_draw(s, dst, src, mw_transform, wv_transform, data))
		return;
#endif
        if (vita_blend_mode) {
                if (s == &copy_shader.s)
                        s = &copy_const_shader.s;
                else
                        fprintf(stderr, "draw: constant blend used with an unsupported shader\n");
        }
	vita_tex_w = src ? src->w : 0;
	vita_tex_h = src ? src->h : 0;
	int vpx = data->vpx, vpy = data->vpy;
#ifdef __vita__
	// vitaGL drops draws whose viewport starts at a negative position (e.g.
	// glyphs drawn at -4,-4 into a character texture). Move the viewport
	// origin to 0 and shift the geometry by the same amount in clip space:
	// x_ndc' = x_ndc + 2*vpx/vpw keeps every pixel where it was.
	mat4 vita_wv;
	glm_mat4_copy(wv_transform, vita_wv);
	if ((vpx < 0 || vpy < 0) && data->vpw > 0 && data->vph > 0) {
		mat4 shift = MAT4(
			1, 0, 0, vpx < 0 ? 2.0f * vpx / data->vpw : 0.0f,
			0, 1, 0, vpy < 0 ? 2.0f * vpy / data->vph : 0.0f,
			0, 0, 1, 0,
			0, 0, 0, 1);
		glm_mat4_mul(shift, wv_transform, vita_wv);
		if (vpx < 0)
			vpx = 0;
		if (vpy < 0)
			vpy = 0;
	}
#endif
	GLuint fbo = gfx_set_framebuffer(GL_DRAW_FRAMEBUFFER, dst, vpx, vpy, data->vpw, data->vph);

	struct gfx_render_job job = {
		.shader = s,
		.shape = GFX_RECTANGLE,
		.texture = src ? src->handle : 0,
		.world_transform = mw_transform[0],
#ifdef __vita__
		.view_transform = vita_wv[0],
#else
		.view_transform = wv_transform[0],
#endif
		.data = data
	};
	gfx_render(&job);

	gfx_reset_framebuffer(GL_DRAW_FRAMEBUFFER, fbo);
}

static void _run_copy_shader(Shader *s, Texture *dst, Texture *src, GLfloat src_w, GLfloat src_h, struct copy_data *data)
{
	GLfloat scale_x = (GLfloat)data->w / data->sw;
	GLfloat scale_y = (GLfloat)data->h / data->sh;

	mat4 mw_transform = MAT4(
	     src_w * scale_x, 0,               0, -data->sx * scale_y,
	     0,               src_h * scale_y, 0, -data->sy * scale_y,
	     0,               0,               1, 0,
	     0,               0,               0, 1);
	mat4 wv_transform = WV_TRANSFORM(data->w, data->h);
	run_draw_shader(s, dst, src, mw_transform, wv_transform, data);
}

static void run_copy_shader(Shader *s, Texture *dst, Texture *src, struct copy_data *data)
{
	GLfloat src_w = src ? src->w : data->w;
	GLfloat src_h = src ? src->h : data->h;
	_run_copy_shader(s, dst, src, src_w, src_h, data);
}

static void run_fill_shader(Shader *s, Texture *dst, struct copy_data *data)
{
	// NOTE: this differs from `run_copy_shader(s, dst, NULL, data)` in that
	//       `dst` can be sampled in the shader
	_run_copy_shader(s, dst, dst, data->w, data->h, data);
}

static void restore_blend_mode(void)
{
	glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
	glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ZERO);
	glBlendColor(0, 0, 0 ,0);
}

void gfx_copy(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h)
{
	glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ZERO, GL_ONE);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	run_copy_shader(&copy_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_copy_amap(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h)
{
	glBlendFuncSeparate(GL_ZERO, GL_ONE, GL_ONE, GL_ZERO);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	run_copy_shader(&copy_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_copy_bright(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h, int rate)
{
	GLfloat f_rate = rate / 255.0;
	glBlendFuncSeparate(GL_CONSTANT_COLOR, GL_ZERO, GL_ZERO, GL_ONE);
	glBlendColor(f_rate, f_rate, f_rate, f_rate);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	run_copy_shader(&copy_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_copy_sprite(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h, SDL_Color color)
{
	glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ZERO, GL_ONE);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	data.r = color.r / 255.0;
	data.g = color.g / 255.0;
	data.b = color.b / 255.0;
	run_copy_shader(&copy_key_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_sprite_copy_amap(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h, int alpha_key)
{
	glBlendFuncSeparate(GL_ZERO, GL_ONE, GL_ONE, GL_ZERO);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	data.a = alpha_key / 255.0;
	run_copy_shader(&copy_alpha_key_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_copy_color_reverse(struct texture *dst, int dx, int dy, struct texture *src, int sx, int sy, int w, int h)
{
	glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ZERO, GL_ONE);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	run_copy_shader(&copy_color_reverse_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_copy_use_amap_under(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h, int threshold)
{
	glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ZERO, GL_ONE);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	data.threshold = threshold / 255.0;
	run_copy_shader(&copy_use_amap_under_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_copy_use_amap_border(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h, int threshold)
{
	glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ZERO, GL_ONE);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	data.threshold = threshold / 255.0;
	run_copy_shader(&copy_use_amap_border_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_copy_amap_max(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h)
{
	glBlendEquationSeparate(GL_FUNC_ADD, GL_MAX);
	glBlendFuncSeparate(GL_ZERO, GL_ONE, GL_ONE, GL_ZERO);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	run_copy_shader(&copy_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_copy_amap_min(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h)
{
	glBlendEquationSeparate(GL_FUNC_ADD, GL_MIN);
	glBlendFuncSeparate(GL_ZERO, GL_ONE, GL_ONE, GL_ZERO);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	run_copy_shader(&copy_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_blend(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h, int a)
{
	glBlendFuncSeparate(GL_CONSTANT_ALPHA, GL_ONE_MINUS_CONSTANT_ALPHA, GL_ZERO, GL_ONE);
	glBlendColor(0, 0, 0, a / 255.0);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	run_copy_shader(&copy_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_blend_src_bright(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h, int a, int rate)
{
	GLfloat f_rate = rate / 255.0;
	f_rate *= (a / 255.0);
	glBlendFuncSeparate(GL_CONSTANT_COLOR, GL_ONE_MINUS_CONSTANT_ALPHA, GL_ZERO, GL_ONE);
	glBlendColor(f_rate, f_rate, f_rate, a / 255.0);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	run_copy_shader(&copy_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_blend_add_satur(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h)
{
	glBlendFuncSeparate(GL_DST_ALPHA, GL_ONE, GL_ZERO, GL_ONE);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	run_copy_shader(&copy_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_blend_amap(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h)
{
	glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	run_copy_shader(&copy_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_blend_amap_src_only(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h)
{
	glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE, GL_ZERO, GL_ONE);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	run_copy_shader(&copy_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_blend_amap_color(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h, int r, int g, int b)
{
	// color = (r,g,b) * src_alpha + dst_color * (1 - src_alpha)
	// alpha = dst_alpha
	glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	data.r = r / 255.0;
	data.g = g / 255.0;
	data.b = b / 255.0;
	data.a = 1.0;
	run_copy_shader(&blend_amap_color_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_blend_amap_color_alpha(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h, int r, int g, int b, int a)
{
	glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	data.r = r / 255.0;
	data.g = g / 255.0;
	data.b = b / 255.0;
	data.a = a / 255.0;
	run_copy_shader(&blend_amap_color_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_blend_amap_alpha(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h, int a)
{
	glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	data.r = 1.0;
	data.g = 1.0;
	data.b = 1.0;
	data.a = a / 255.0;
	run_copy_shader(&blend_amap_alpha_bright_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_blend_amap_bright(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h, int rate)
{
	glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	data.r = rate / 255.0;
	data.g = rate / 255.0;
	data.b = rate / 255.0;
	data.a = 1.0;
	run_copy_shader(&blend_amap_alpha_bright_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_blend_amap_alpha_src_bright(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h, int alpha, int rate)
{
	glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	data.r = rate / 255.0;
	data.g = rate / 255.0;
	data.b = rate / 255.0;
	data.a = alpha / 255.0;
	run_copy_shader(&blend_amap_alpha_bright_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_blend_use_amap_color(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h, int r, int g, int b, int rate)
{
	glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	data.r = r / 255.0;
	data.g = g / 255.0;
	data.b = b / 255.0;
	data.a = 1.0;
	data.threshold = rate / 255.0;
	run_copy_shader(&blend_use_amap_color_shader.s, dst, src, &data);

	restore_blend_mode();

}

void gfx_blend_screen(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h)
{
	glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_COLOR, GL_ZERO, GL_ONE);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	run_copy_shader(&copy_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_blend_multiply(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h)
{
	glBlendFuncSeparate(GL_DST_COLOR, GL_ZERO, GL_ZERO, GL_ONE);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	run_copy_shader(&copy_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_blend_screen_alpha(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h, int a)
{
	glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_COLOR, GL_ZERO, GL_ONE);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	data.r = a / 255.0;
	data.g = a / 255.0;
	data.b = a / 255.0;
	data.a = 1.0;
	run_copy_shader(&blend_amap_alpha_bright_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_fill(Texture *dst, int x, int y, int w, int h, int r, int g, int b)
{
	glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ZERO, GL_ONE);

	struct copy_data data = COPY_DATA(x, y, 0, 0, w, h);
	data.r = r / 255.0;
	data.g = g / 255.0;
	data.b = b / 255.0;
	data.a = 1;
	run_copy_shader(&fill_shader.s, dst, NULL, &data);

	restore_blend_mode();
}

void gfx_fill_alpha_color(Texture *dst, int x, int y, int w, int h, int r, int g, int b, int a)
{
	glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	struct copy_data data = COPY_DATA(x, y, 0, 0, w, h);
	data.r = r / 255.0;
	data.g = g / 255.0;
	data.b = b / 255.0;
	data.a = a / 255.0;
	run_copy_shader(&fill_shader.s, dst, NULL, &data);

	restore_blend_mode();
}

void gfx_fill_amap(Texture *dst, int x, int y, int w, int h, int a)
{
	glBlendFuncSeparate(GL_ZERO, GL_ONE, GL_ONE, GL_ZERO);

	struct copy_data data = COPY_DATA(x, y, 0, 0, w, h);
	data.a = a / 255.0;
	run_copy_shader(&fill_shader.s, dst, NULL, &data);

	restore_blend_mode();
}

void gfx_fill_amap_over_border(Texture *dst, int x, int y, int w, int h, int alpha, int border)
{
	glBlendFuncSeparate(GL_ZERO, GL_ONE, GL_ONE, GL_ZERO);

	struct copy_data data = COPY_DATA(x, y, 0, 0, w, h);
	data.a = alpha / 255.0;
	data.threshold = border / 255.0;
	run_fill_shader(&fill_amap_over_border_shader.s, dst, &data);

	restore_blend_mode();
}

void gfx_fill_amap_under_border(Texture *dst, int x, int y, int w, int h, int alpha, int border)
{
	glBlendFuncSeparate(GL_ZERO, GL_ONE, GL_ONE, GL_ZERO);

	struct copy_data data = COPY_DATA(x, y, 0, 0, w, h);
	data.a = alpha / 255.0;
	data.threshold = border / 255.0;
	run_fill_shader(&fill_amap_under_border_shader.s, dst, &data);

	restore_blend_mode();
}

void gfx_fill_amap_gradation_ud(Texture *dst, int x, int y, int w, int h, int up_a, int down_a)
{
	glBlendFuncSeparate(GL_ZERO, GL_ONE, GL_ONE, GL_ZERO);

	struct copy_data data = COPY_DATA(x, y, 0, 0, w, h);
	data.threshold = up_a / 255.0;
	data.threshold2 = down_a / 255.0;
	run_fill_shader(&fill_amap_gradation_ud_shader.s, dst, &data);

	restore_blend_mode();
}

void gfx_fill_screen(Texture *dst, int x, int y, int w, int h, int r, int g, int b)
{
	glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_COLOR, GL_ZERO, GL_ONE);

	struct copy_data data = COPY_DATA(x, y, 0, 0, w, h);
	data.r = r / 255.0;
	data.g = g / 255.0;
	data.b = b / 255.0;
	data.a = 1.0;
	run_copy_shader(&fill_shader.s, dst, NULL, &data);

	restore_blend_mode();
}

void gfx_fill_multiply(Texture *dst, int x, int y, int w, int h, int r, int g, int b)
{
	glBlendFuncSeparate(GL_DST_COLOR, GL_ZERO, GL_ZERO, GL_ONE);

	struct copy_data data = COPY_DATA(x, y, 0, 0, w, h);
	data.r = r / 255.0;
	data.g = g / 255.0;
	data.b = b / 255.0;
	data.a = 1.0;
	run_copy_shader(&fill_shader.s, dst, NULL, &data);

	restore_blend_mode();
}

void gfx_satur_dp_dpxsa(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h)
{
	glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE, GL_ZERO, GL_ONE);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	run_copy_shader(&amap_saturate_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_screen_da_daxsa(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h)
{
	glBlendFuncSeparate(GL_ZERO, GL_ONE, GL_ONE, GL_ONE);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	run_copy_shader(&copy_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_add_da_daxsa(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h)
{
	// color = dst_color
	// alpha = src_alpha + dst_alpha
	glBlendFuncSeparate(GL_ZERO, GL_ONE, GL_ONE, GL_ONE);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	run_copy_shader(&copy_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_blend_da_daxsa(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h)
{
	// color = dst_color
	// alpha = src_alpha * dst_alpha
	glBlendFuncSeparate(GL_ZERO, GL_ONE, GL_ZERO, GL_SRC_ALPHA);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	run_copy_shader(&copy_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_sub_da_daxsa(struct texture *dst, int dx, int dy, struct texture *src, int sx, int sy, int w, int h)
{
	// color = dst_color
	// alpha = dst_alpha - src_alpha
	glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_REVERSE_SUBTRACT);
	glBlendFuncSeparate(GL_ZERO, GL_ONE, GL_ONE, GL_ONE);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	run_copy_shader(&copy_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_bright_dest_only(Texture *dst, int x, int y, int w, int h, int rate)
{
	GLfloat f_rate = rate / 255.0;
	glBlendFuncSeparate(GL_ZERO, GL_CONSTANT_COLOR, GL_ZERO, GL_ONE);
	glBlendColor(f_rate, f_rate, f_rate, 1.0);

	struct copy_data data = COPY_DATA(x, y, 0, 0, w, h);
	run_copy_shader(&copy_shader.s, dst, NULL, &data);

	restore_blend_mode();
}

// FIXME: DrawGraph.dll does some really strange clipping on the src/dst rectangles
//        before drawing. This implementation does what you would normally expect
//        a stretch function to do when passed negative (x,y) coordinates.
//        Probably no games depend on this behavior, but we'll see.
void gfx_copy_stretch(Texture *dst, int dx, int dy, int dw, int dh, Texture *src, int sx, int sy, int sw, int sh)
{
	glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ZERO, GL_ONE);

	struct copy_data data = STRETCH_DATA(dx, dy, dw, dh, sx, sy, sw, sh);
	run_copy_shader(&copy_shader.s, dst, src, &data);

	restore_blend_mode();
}

// FIXME: as above
void gfx_copy_stretch_amap(Texture *dst, int dx, int dy, int dw, int dh, Texture *src, int sx, int sy, int sw, int sh)
{
	glBlendFuncSeparate(GL_ZERO, GL_ONE, GL_ONE, GL_ZERO);

	struct copy_data data = STRETCH_DATA(dx, dy, dw, dh, sx, sy, sw, sh);
	run_copy_shader(&copy_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_copy_stretch_blend(struct texture *dst, int dx, int dy, int dw, int dh, struct texture *src, int sx, int sy, int sw, int sh, int a)
{
	glBlendFuncSeparate(GL_CONSTANT_ALPHA, GL_ONE_MINUS_CONSTANT_ALPHA, GL_ZERO, GL_ONE);
	glBlendColor(0, 0, 0, a / 255.0);

	struct copy_data data = STRETCH_DATA(dx, dy, dw, dh, sx, sy, sw, sh);
	run_copy_shader(&copy_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_copy_stretch_blend_screen(struct texture *dst, int dx, int dy, int dw, int dh, struct texture *src, int sx, int sy, int sw, int sh)
{
	glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_COLOR, GL_ZERO, GL_ONE);

	struct copy_data data = STRETCH_DATA(dx, dy, dw, dh, sx, sy, sw, sh);
	run_copy_shader(&copy_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_copy_stretch_blend_amap(struct texture *dst, int dx, int dy, int dw, int dh, struct texture *src, int sx, int sy, int sw, int sh)
{
	glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	struct copy_data data = STRETCH_DATA(dx, dy, dw, dh, sx, sy, sw, sh);
	run_copy_shader(&copy_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_copy_stretch_blend_amap_alpha(struct texture *dst, int dx, int dy, int dw, int dh, struct texture *src, int sx, int sy, int sw, int sh, int a)
{
	glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	struct copy_data data = STRETCH_DATA(dx, dy, dw, dh, sx, sy, sw, sh);
	data.r = 1.0;
	data.g = 1.0;
	data.b = 1.0;
	data.a = a / 255.0;
	run_copy_shader(&blend_amap_alpha_bright_shader.s, dst, src, &data);

	restore_blend_mode();
}

// FIXME: this doesn't work correctly when the src rectangle crosses the edge of the CG.
static void copy_rot_zoom(Texture *dst, Texture *src, int sx, int sy, int w, int h, float rotate, float mag, Shader *shader)
{
	w = min(w, src->w - sx);
	h = min(h, src->h - sy);
	// 1. scale src vertices to texture size
	// 2. translate so that center point of copy region is at origin
	// 3. rotate
	// 4. scale
	// 4. tranlate to center of dst texture
	// (applied in reverse order)
	mat4 mw_transform = GLM_MAT4_IDENTITY_INIT;
	glm_translate(mw_transform, (vec3){ dst->w/2.0, dst->h/2.0, 0 });
	glm_scale(mw_transform, (vec3){ mag, mag, 0 });
	glm_rotate_z(mw_transform, -rotate * (M_PI/180.0), mw_transform);
	glm_translate(mw_transform, (vec3){ -(sx+w/2.0), -(sy+h/2.0), 0 });
	glm_scale(mw_transform, (vec3){ src->w, src->h, 1 });

	mat4 wv_transform = WV_TRANSFORM(dst->w, dst->h);

	struct copy_data data = ROTATE_DATA(dst, sx, sy, w, h);
	run_draw_shader(shader, dst, src, mw_transform, wv_transform, &data);
}

void gfx_copy_rot_zoom(Texture *dst, Texture *src, int sx, int sy, int w, int h, float rotate, float mag)
{
	gfx_fill_amap(dst, 0, 0, dst->w, dst->h, 0);
	copy_rot_zoom(dst, src, sx, sy, w, h, rotate, mag, &hitbox_noblend_shader.s);
}

void gfx_copy_rot_zoom_amap(Texture *dst, Texture *src, int sx, int sy, int w, int h, float rotate, float mag)
{
	gfx_fill_amap(dst, 0, 0, dst->w, dst->h, 0);

	glBlendFuncSeparate(GL_ZERO, GL_ONE, GL_ONE, GL_ZERO);
	copy_rot_zoom(dst, src, sx, sy, w, h, rotate, mag, &hitbox_shader.s);
	restore_blend_mode();
}

void gfx_copy_rot_zoom_use_amap(Texture *dst, Texture *src, int sx, int sy, int w, int h, float rotate, float mag)
{
	copy_rot_zoom(dst, src, sx, sy, w, h, rotate, mag, &hitbox_shader.s);
}

void gfx_copy_rot_zoom2(Texture *dst, float cx, float cy, Texture *src, float scx, float scy, float rot, float mag)
{
	gfx_fill_amap(dst, 0, 0, dst->w, dst->h, 0);
	glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ONE, GL_ZERO);

	// 1. scale src vertices to texture size
	// 2. translate so that center point of copy region is at origin
	// 3. rotate
	// 4. scale
	// 4. tranlate to center point of dst texture
	// (applied in reverse order)
	mat4 mw_transform = GLM_MAT4_IDENTITY_INIT;
	glm_translate(mw_transform, (vec3){ cx, cy, 0 });
	glm_scale(mw_transform, (vec3){ mag, mag, 0 });
	glm_rotate_z(mw_transform, -rot * (M_PI/180.0), mw_transform);
	glm_translate(mw_transform, (vec3){ -scx, -scy, 0 });
	glm_scale(mw_transform, (vec3){ src->w, src->h, 1 });

	mat4 wv_transform = WV_TRANSFORM(dst->w, dst->h);

	struct copy_data data = ROTATE_DATA(dst, 0, 0, src->w, src->h);
	run_draw_shader(&hitbox_shader.s, dst, src, mw_transform, wv_transform, &data);
	restore_blend_mode();
}

static void copy_rotate_y(Texture *dst, Texture *front, Texture *back, int sx, int sy, int w, int h, float rot, float mag, Shader *shader)
{
	Texture *src = front;
	vec3 scale = { src->w * mag, src->h * mag, 0 };
	if (rot > 90.0 && rot <= 270.0) {
		src = back;
		scale[0] *= -1.0f;
	}

	gfx_fill_amap(dst, 0, 0, dst->w, dst->h, 0);

	mat4 mw_transform = GLM_MAT4_IDENTITY_INIT;
	glm_rotate_y(mw_transform, rot * (M_PI/180.0), mw_transform);
	glm_scale(mw_transform, scale);
	glm_translate(mw_transform, (vec3){ -0.5, -0.5, 0});

	mat4 proj_transform;
	float fov = 45.0 * (M_PI / 180.0);
	// calculate the camera distance such that the height at the pivot is unchanged
	float cam_off = ((float)dst->h * 0.5) / tanf(fov * 0.5);
	glm_perspective(fov, (float)dst->w / dst->h, 0.1, cam_off + w * mag, proj_transform);
	glm_translate(proj_transform, (vec3){ 0, 0, -cam_off });

	struct copy_data data = ROTATE_DATA(dst, sx, sy, w, h);
	run_draw_shader(shader, dst, src, mw_transform, proj_transform, &data);
}

void gfx_copy_rotate_y(Texture *dst, Texture *front, Texture *back, int sx, int sy, int w, int h, float rot, float mag)
{
	copy_rotate_y(dst, front, back, sx, sy, w, h, rot, mag, &hitbox_noblend_shader.s);
}

void gfx_copy_rotate_y_use_amap(Texture *dst, Texture *front, Texture *back, int sx, int sy, int w, int h, float rot, float mag)
{
	copy_rotate_y(dst, front, back, sx, sy, w, h, rot, mag, &hitbox_shader.s);
}

static void copy_rotate_x(Texture *dst, Texture *front, Texture *back, int sx, int sy, int w, int h, float rot, float mag, Shader *shader)
{
	Texture *src = front;
	float flip_y = 1.0;
	rot = 360.0 - rot;
	if (rot > 90.0 && rot <= 270.0) {
		src = back;
		flip_y = -1.0;
	}


	gfx_fill_amap(dst, 0, 0, dst->w, dst->h, 0);

	mat4 mw_transform = GLM_MAT4_IDENTITY_INIT;
	glm_rotate_x(mw_transform, rot * (M_PI/180.0), mw_transform);
	glm_scale(mw_transform, (vec3){ src->w * mag, src->h * mag * flip_y, 0 });
	glm_translate(mw_transform, (vec3){ -0.5, -0.5, 0});

	mat4 proj_transform;
	float fov = 22.5 * (M_PI / 180.0);
	// calculate the camera distance such that the height at the pivot is unchanged
	float cam_off = ((float)dst->h * 0.5) / tanf(fov * 0.5);
	glm_perspective(fov, (float)dst->w / dst->h, 0.1, cam_off + w * mag, proj_transform);
	glm_translate(proj_transform, (vec3){ 0, 0, -cam_off });

	struct copy_data data = ROTATE_DATA(dst, sx, sy, w, h);
	run_draw_shader(shader, dst, src, mw_transform, proj_transform, &data);
}

void gfx_copy_rotate_x(Texture *dst, Texture *front, Texture *back, int sx, int sy, int w, int h, float rot, float mag)
{
	copy_rotate_x(dst, front, back, sx, sy, w, h, rot, mag, &hitbox_noblend_shader.s);
}

void gfx_copy_rotate_x_use_amap(Texture *dst, Texture *front, Texture *back, int sx, int sy, int w, int h, float rot, float mag)
{
	copy_rotate_x(dst, front, back, sx, sy, w, h, rot, mag, &hitbox_shader.s);
}

void gfx_copy_reverse_LR(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h)
{
	mat4 mw_transform = MAT4(
	     -src->w, 0,      0, sx + w,
	     0,       src->h, 0, -sy,
	     0,       0,      1, 0,
	     0,       0,      0, 1);
	mat4 wv_transform = WV_TRANSFORM(w, h);

	glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ZERO, GL_ONE);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	run_draw_shader(&copy_shader.s, dst, src, mw_transform, wv_transform, &data);

	restore_blend_mode();
}

void gfx_copy_reverse_UD(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h)
{
	mat4 mw_transform = MAT4(
	     src->w, 0,       0, -sx,
	     0,      -src->h, 0, sy + h,
	     0,      0,       1, 0,
	     0,      0,       0, 1);
	mat4 wv_transform = WV_TRANSFORM(w, h);

	glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ZERO, GL_ONE);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	run_draw_shader(&copy_shader.s, dst, src, mw_transform, wv_transform, &data);

	restore_blend_mode();
}

void gfx_copy_reverse_amap_LR(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h)
{
	mat4 mw_transform = MAT4(
	     -src->w, 0,      0, sx + w,
	     0,       src->h, 0, -sy,
	     0,       0,      1, 0,
	     0,       0,      0, 1);
	mat4 wv_transform = WV_TRANSFORM(w, h);

	glBlendFuncSeparate(GL_ZERO, GL_ONE, GL_ONE, GL_ZERO);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	run_draw_shader(&copy_shader.s, dst, src, mw_transform, wv_transform, &data);

	restore_blend_mode();
}

void gfx_copy_reverse_LR_with_alpha_map(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h)
{
	mat4 mw_transform = MAT4(
	     -src->w, 0,      0, sx + w,
	     0,       src->h, 0, -sy,
	     0,       0,      1, 0,
	     0,       0,      0, 1);
	mat4 wv_transform = WV_TRANSFORM(w, h);

	glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ONE, GL_ZERO);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	run_draw_shader(&copy_shader.s, dst, src, mw_transform, wv_transform, &data);

	restore_blend_mode();
}

void gfx_copy_width_blur(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h, int blur)
{
	GLfloat f_rate = 1.0 / (blur * 2 + 1);
	glBlendColor(f_rate, f_rate, f_rate, f_rate);

	glBlendFuncSeparate(GL_CONSTANT_COLOR, GL_ZERO, GL_ZERO, GL_ONE);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	run_copy_shader(&copy_shader.s, dst, src, &data);

	glBlendFuncSeparate(GL_CONSTANT_COLOR, GL_ONE, GL_ZERO, GL_ONE);

	for (int i = 1; i <= blur; i++) {
		struct copy_data data = COPY_DATA(dx, dy, sx + i, sy, w - i, h);
		run_copy_shader(&copy_shader.s, dst, src, &data);
	}
	for (int i = 1; i <= blur; i++) {
		struct copy_data data = COPY_DATA(dx + i, dy, sx, sy, w - i, h);
		run_copy_shader(&copy_shader.s, dst, src, &data);
	}

	restore_blend_mode();
}

void gfx_copy_height_blur(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h, int blur)
{
	GLfloat f_rate = 1.0 / (blur * 2 + 1);
	glBlendColor(f_rate, f_rate, f_rate, f_rate);

	glBlendFuncSeparate(GL_CONSTANT_COLOR, GL_ZERO, GL_ZERO, GL_ONE);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	run_copy_shader(&copy_shader.s, dst, src, &data);

	glBlendFuncSeparate(GL_CONSTANT_COLOR, GL_ONE, GL_ZERO, GL_ONE);

	for (int i = 1; i <= blur; i++) {
		struct copy_data data = COPY_DATA(dx, dy, sx, sy + i, w, h - i);
		run_copy_shader(&copy_shader.s, dst, src, &data);
	}
	for (int i = 1; i <= blur; i++) {
		struct copy_data data = COPY_DATA(dx, dy + i, sx, sy, w, h - i);
		run_copy_shader(&copy_shader.s, dst, src, &data);
	}

	restore_blend_mode();
}

void gfx_copy_amap_width_blur(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h, int blur)
{
	GLfloat f_rate = 1.0 / (blur * 2 + 1);
	glBlendColor(f_rate, f_rate, f_rate, f_rate);

	glBlendFuncSeparate(GL_ZERO, GL_ONE, GL_CONSTANT_COLOR, GL_ZERO);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	run_copy_shader(&copy_shader.s, dst, src, &data);

	glBlendFuncSeparate(GL_ZERO, GL_ONE, GL_CONSTANT_COLOR, GL_ONE);

	for (int i = 1; i <= blur; i++) {
		struct copy_data data = COPY_DATA(dx, dy, sx + i, sy, w - i, h);
		run_copy_shader(&copy_shader.s, dst, src, &data);
	}
	for (int i = 1; i <= blur; i++) {
		struct copy_data data = COPY_DATA(dx + i, dy, sx, sy, w - i, h);
		run_copy_shader(&copy_shader.s, dst, src, &data);
	}

	restore_blend_mode();
}

void gfx_copy_amap_height_blur(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h, int blur)
{
	GLfloat f_rate = 1.0 / (blur * 2 + 1);
	glBlendColor(f_rate, f_rate, f_rate, f_rate);

	glBlendFuncSeparate(GL_ZERO, GL_ONE, GL_CONSTANT_COLOR, GL_ZERO);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	run_copy_shader(&copy_shader.s, dst, src, &data);

	glBlendFuncSeparate(GL_ZERO, GL_ONE, GL_CONSTANT_COLOR, GL_ONE);

	for (int i = 1; i <= blur; i++) {
		struct copy_data data = COPY_DATA(dx, dy, sx, sy + i, w, h - i);
		run_copy_shader(&copy_shader.s, dst, src, &data);
	}
	for (int i = 1; i <= blur; i++) {
		struct copy_data data = COPY_DATA(dx, dy + i, sx, sy, w, h - i);
		run_copy_shader(&copy_shader.s, dst, src, &data);
	}

	restore_blend_mode();
}

void gfx_copy_with_alpha_map(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h)
{
	glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ONE, GL_ZERO);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	run_copy_shader(&copy_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_fill_with_alpha(Texture *dst, int x, int y, int w, int h, int r, int g, int b, int a)
{
	glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ONE, GL_ZERO);

	struct copy_data data = COPY_DATA(x, y, 0, 0, w, h);
	data.r = r / 255.0;
	data.g = g / 255.0;
	data.b = b / 255.0;
	data.a = a / 255.0;
	run_copy_shader(&fill_shader.s, dst, NULL, &data);

	restore_blend_mode();
}

void gfx_copy_stretch_with_alpha_map(Texture *dst, int dx, int dy, int dw, int dh, Texture *src, int sx, int sy, int sw, int sh)
{
	glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ONE, GL_ZERO);

	struct copy_data data = STRETCH_DATA(dx, dy, dw, dh, sx, sy, sw, sh);
	run_copy_shader(&copy_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_copy_grayscale(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h)
{
	glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ZERO, GL_ONE);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	run_copy_shader(&copy_grayscale_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_copy_grayscale_with_alpha_map(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h)
{
	glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ONE, GL_ZERO);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	run_copy_shader(&copy_grayscale_shader.s, dst, src, &data);

	restore_blend_mode();
}

void gfx_copy_grayscale_reverse_LR_with_alpha_map(Texture *dst, int dx, int dy, Texture *src, int sx, int sy, int w, int h)
{
	mat4 mw_transform = MAT4(
	     -src->w, 0,      0, sx + w,
	     0,       src->h, 0, -sy,
	     0,       0,      1, 0,
	     0,       0,      0, 1);
	mat4 wv_transform = WV_TRANSFORM(w, h);

	glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ONE, GL_ZERO);

	struct copy_data data = COPY_DATA(dx, dy, sx, sy, w, h);
	run_draw_shader(&copy_grayscale_shader.s, dst, src, mw_transform, wv_transform, &data);

	restore_blend_mode();
}

static void draw_line(Texture *dst, int x0, int y0, int x1, int y1, struct copy_data *data)
{
	GLfloat w = dst->w;
	GLfloat h = dst->h;

	mat4 mw_transform = MAT4(
	     x1 - x0, 0,       0, x0,
	     0,       y1 - y0, 0, y0,
	     0,       0,       1, 0,
	     0,       0,       0, 1);
	mat4 wv_transform = WV_TRANSFORM(w, h);

	GLuint fbo = gfx_set_framebuffer(GL_DRAW_FRAMEBUFFER, dst, 0, 0, w, h);

	struct gfx_render_job job = {
		.shader = &fill_shader.s,
		.shape = GFX_LINE,
		.texture = 0,
		.world_transform = mw_transform[0],
		.view_transform = wv_transform[0],
		.data = data
	};
	gfx_render(&job);

	gfx_reset_framebuffer(GL_DRAW_FRAMEBUFFER, fbo);
}

void gfx_draw_line(Texture *dst, int x0, int y0, int x1, int y1, int r, int g, int b)
{
	glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ZERO, GL_ONE);

	struct copy_data data = {
		.r = r / 255.0,
		.g = g / 255.0,
		.b = b / 255.0,
		.a = 1
	};
	draw_line(dst, x0, y0, x1, y1, &data);

	restore_blend_mode();
}

void gfx_draw_line_to_amap(Texture *dst, int x0, int y0, int x1, int y1, int a)
{
	glBlendFuncSeparate(GL_ZERO, GL_ONE, GL_ONE, GL_ZERO);

	struct copy_data data = { .a = a / 255.0 };
	draw_line(dst, x0, y0, x1, y1, &data);

	restore_blend_mode();
}

void gfx_draw_quadrilateral(Texture *dst, Texture *src, struct gfx_vertex vertices[4])
{
	glBlendFuncSeparate(GL_ONE, GL_ZERO, GL_ZERO, GL_ONE);
	GLuint fbo = gfx_set_framebuffer(GL_DRAW_FRAMEBUFFER, dst, 0, 0, dst->w, dst->h);
	gfx_render_quadrilateral(src, vertices);
	gfx_reset_framebuffer(GL_DRAW_FRAMEBUFFER, fbo);
	restore_blend_mode();
}

// XXX: Not an actual DrawGraph function; used for rendering text
void gfx_draw_glyph(Texture *dst, float dx, int dy, Texture *glyph, SDL_Color color, float scale_x, float bold_width, bool blend)
{
	if (blend) {
		glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
	} else {
		glBlendFunc(GL_ONE, GL_ZERO);
		glBlendEquationSeparate(GL_FUNC_ADD, GL_MAX);
	}

	dx = roundf(dx);
	struct copy_data data = STRETCH_DATA(
			dx, dy, glyph->w * scale_x, glyph->h,
			0,  0,  glyph->w,           glyph->h);
	data.r = color.r / 255.0;
	data.g = color.g / 255.0;
	data.b = color.b / 255.0;
	data.a = 0.01;  // discard threshold

	if (bold_width < 0.01) {
		run_copy_shader(&blend_rmap_color_shader.s, dst, glyph, &data);
	} else {
		data.threshold = bold_width;
		run_copy_shader(&dilate_shader.s, dst, glyph, &data);
	}

	restore_blend_mode();
}

void gfx_draw_glyph_to_pmap(Texture *dst, float dx, int dy, Texture *glyph, Rectangle glyph_pos, SDL_Color color, float scale_x)
{
	struct copy_data data = STRETCH_DATA(
			dx,          dy,          glyph_pos.w * scale_x, glyph_pos.h,
			glyph_pos.x, glyph_pos.y, glyph_pos.w,           glyph_pos.h);
	data.r = color.r / 255.0;
	data.g = color.g / 255.0;
	data.b = color.b / 255.0;
	data.a = 0.01;  // discard threshold
	glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
	run_copy_shader(&blend_rmap_color_shader.s, dst, glyph, &data);
	restore_blend_mode();
}

void gfx_draw_glyph_to_amap(Texture *dst, float dx, int dy, Texture *glyph, Rectangle glyph_pos, float scale_x)
{
	struct copy_data data = STRETCH_DATA(
			dx,          dy,          glyph_pos.w * scale_x, glyph_pos.h,
			glyph_pos.x, glyph_pos.y, glyph_pos.w,           glyph_pos.h);
	data.r = 1.0;
	data.g = 1.0;
	data.b = 1.0;
	data.a = 0.0;  // discard threshold
	glBlendFuncSeparate(GL_ZERO, GL_ONE, GL_ONE, GL_ZERO);
	run_copy_shader(&blend_rmap_color_shader.s, dst, glyph, &data);
	restore_blend_mode();
}

