/* Copyright (C) 2019 Nunuhara Cabbage <nunuhara@haniwa.technology>
 * Copyright (C) 2000- Fumihiko Murata <fmurata@p1.tcnet.ne.jp>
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

#ifdef __vita__
#include <malloc.h>
extern int vita_main_thread;
#endif
#include <SDL.h>
#include "gfx/gl.h"
#include <cglm/cglm.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>
#include <limits.h>

#include "system4.h"
#include "system4/cg.h"
#include "system4/file.h"
#include "system4/utfsjis.h"

#include "gfx/gfx.h"
#include "gfx/private.h"
#include "icon.h"
#include "xsystem4.h"

struct sdl_private sdl;

static const GLchar glsl_preamble[] =
#ifdef USE_GLES
#ifdef __vita__
	"precision highp float;\n";
#else
	"#version 300 es\n"
	"precision highp float;\n"
	"precision highp int;\n";
#endif
#else
	"#version 140\n";
#endif

/*
 * Transform from the window coordinate system -> clip-space.
 *
 * Window CS:  x= 0..w, y= 0..h (+y down)
 * clip-space: x=-1..1, y=-1..1 (+y up)
 *
 * +-                 -+
 * | 2/w   0    0   -1 |
 * |  0   -2/h  0    1 |
 * |  0    0    2   -1 |
 * |  0    0    0    1 |
 * +-                 -+
 */
static mat4 world_view_transform = MAT4(
	0, 0, 0, -1,
	0, 0, 0, -1,
	0, 0, 1, -1,
	0, 0, 0,  1);

static struct shader default_shader;

static GLuint main_surface_fb;
static struct texture main_surface;
static struct texture *view = &main_surface;
static GLint max_texture_size;
static SDL_Color clear_color = { 0, 0, 0, 255 };
static float frame_rate;
static bool wait_vsync = false;

static GLchar *read_shader_file(const char *path)
{
#ifdef __vita__
	char vita_path[PATH_MAX];
	snprintf(vita_path, PATH_MAX, "app0:/%s", path);
	GLchar *source = SDL_LoadFile(vita_path, NULL);
	if (!source)
		source = SDL_LoadFile(path, NULL);
#else
	GLchar *source = SDL_LoadFile(path, NULL);
#endif
	if (!source) {
		char full_path[PATH_MAX];
		snprintf(full_path, PATH_MAX, XSYS4_DATA_DIR "/%s", path);
		source = SDL_LoadFile(full_path, NULL);
		if (!source)
			ERROR("Failed to load shader file %s", full_path, strerror(errno));
	}
	return source;
}

GLuint gfx_load_shader_file(const char *path, GLenum type, const char *defines)
{
	GLint shader_compiled;
	GLuint shader;
	const GLchar *source[3] = {
		glsl_preamble,
		defines ? defines : "",
		read_shader_file(path)
	};
	shader = glCreateShader(type);
	glShaderSource(shader, 3, source, NULL);
	glCompileShader(shader);
	glGetShaderiv(shader, GL_COMPILE_STATUS, &shader_compiled);
	if (!shader_compiled) {
		GLint len;
		glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &len);
		char *infolog = xmalloc(len + 1);
		glGetShaderInfoLog(shader, len, NULL, infolog);
		ERROR("Failed to compile shader %s: %s", path, infolog);
	}
	SDL_free((char*)source[2]);
	return shader;
}

#ifdef __vita__
/*
 * Compiling the shaders on the Vita takes about 12 seconds at every start.
 * The compiled programs are kept in ux0:data/xsystem4/shaders, under a hash
 * of their sources and of this build.
 */
#define VITA_SHADER_DIR "ux0:data/xsystem4/shaders"
#define VITA_SHADER_MAGIC 0x31485358 // "XSH1"

static uint64_t vita_fnv1a(uint64_t h, const char *s)
{
	for (; *s; s++) {
		h ^= (uint8_t)*s;
		h *= 1099511628211ULL;
	}
	return h;
}

static uint32_t vita_sum(const uint8_t *p, size_t n)
{
	uint32_t a = 1, b = 0;
	for (size_t i = 0; i < n; i++) {
		a = (a + p[i]) % 65521;
		b = (b + a) % 65521;
	}
	return (b << 16) | a;
}

static void vita_shader_cache_path(const char *vertex_shader_path, const char *fragment_shader_path,
		char *path, size_t n)
{
	uint64_t h = 14695981039346656037ULL;
	h = vita_fnv1a(h, __DATE__ " " __TIME__);
	h = vita_fnv1a(h, glsl_preamble);
	GLchar *v = read_shader_file(vertex_shader_path);
	GLchar *f = read_shader_file(fragment_shader_path);
	h = vita_fnv1a(h, v);
	h = vita_fnv1a(h, "\n//fragment\n");
	h = vita_fnv1a(h, f);
	SDL_free(v);
	SDL_free(f);
	snprintf(path, n, VITA_SHADER_DIR "/%016llx.bin", (unsigned long long)h);
}

// load PROGRAM from the cache; false if it is not there (or not usable)
static bool vita_shader_load(GLuint program, const char *path)
{
	size_t n = 0;
	uint32_t *data = SDL_LoadFile(path, &n);
	if (!data)
		return false;
	bool ok = n > 12 && data[0] == VITA_SHADER_MAGIC && data[1] == n - 12
		&& data[2] == vita_sum((uint8_t *)&data[3], n - 12);
	if (ok) {
		glProgramBinary(program, 0, &data[3], n - 12);
		GLint linked = 0;
		glGetProgramiv(program, GL_LINK_STATUS, &linked);
		ok = linked;
	}
	SDL_free(data);
	return ok;
}

static void vita_shader_store(GLuint program, const char *path)
{
	GLint len = 0;
	glGetProgramiv(program, GL_PROGRAM_BINARY_LENGTH, &len);
	if (len <= 0)
		return;
	uint32_t *data = xcalloc(1, len + 12);
	GLsizei got = 0;
	GLenum format = 0;
	glGetProgramBinary(program, len, &got, &format, &data[3]);
	if (got > 0 && got <= len) {
		data[0] = VITA_SHADER_MAGIC;
		data[1] = got;
		data[2] = vita_sum((uint8_t *)&data[3], got);
		mkdir(VITA_SHADER_DIR, 0777);
		char tmp[PATH_MAX + 8];
		snprintf(tmp, sizeof tmp, "%s.tmp", path);
		FILE *fp = fopen(tmp, "wb");
		if (fp) {
			bool written = fwrite(data, 1, got + 12, fp) == (size_t)got + 12;
			written = fclose(fp) == 0 && written;
			if (written) {
				rename(tmp, path);
				fprintf(stderr, "vita-shader: compiled and saved %s\n", path);
			}
			else
				remove(tmp);
		}
	}
	free(data);
}
#endif

void gfx_load_shader(struct shader *dst, const char *vertex_shader_path, const char *fragment_shader_path)
{
	GLuint program = glCreateProgram();
#ifdef __vita__
	char cache_path[PATH_MAX];
	vita_shader_cache_path(vertex_shader_path, fragment_shader_path, cache_path, sizeof cache_path);
	bool cached = vita_shader_load(program, cache_path);
	if (!cached) {
		glDeleteProgram(program);
		program = glCreateProgram();
	}
	if (!cached) {
#endif
	GLuint vertex_shader = gfx_load_shader_file(vertex_shader_path, GL_VERTEX_SHADER, NULL);
	GLuint fragment_shader = gfx_load_shader_file(fragment_shader_path, GL_FRAGMENT_SHADER, NULL);

	glAttachShader(program, vertex_shader);
	glAttachShader(program, fragment_shader);
	glLinkProgram(program);

	GLint link_success;
	glGetProgramiv(program, GL_LINK_STATUS, &link_success);
	if (!link_success)
		ERROR("Failed to link shader: %s, %s", vertex_shader_path, fragment_shader_path);
#ifdef __vita__
	vita_shader_store(program, cache_path);
	}
#endif

	dst->program = program;
	dst->world_transform = glGetUniformLocation(program, "world_transform");
	dst->view_transform = glGetUniformLocation(program, "view_transform");
	dst->texture = glGetUniformLocation(program, "tex");
	dst->vertex_pos = glGetAttribLocation(program, "vertex_pos");
	dst->vertex_uv = glGetAttribLocation(program, "vertex_uv");
	dst->prepare = NULL;
}

static int gl_initialize(void)
{
	gfx_load_shader(&default_shader, "shaders/render.v.glsl", "shaders/render.f.glsl");

	const struct gfx_vertex vertex_data[] = {
		//  x,   y,   z,   w,   u,   v
		{ 0.f, 0.f, 0.f, 1.f, 0.f, 0.f },
		{ 1.f, 0.f, 0.f, 1.f, 1.f, 0.f },
		{ 0.f, 1.f, 0.f, 1.f, 0.f, 1.f },
		{ 1.f, 1.f, 0.f, 1.f, 1.f, 1.f }
	};

	const GLuint rect_index_data[] = { 0, 1, 3, 2 };
	const GLuint line_index_data[] = { 0, 3 };

	glGenVertexArrays(1, &sdl.gl.vao);
	glBindVertexArray(sdl.gl.vao);

	glGenBuffers(1, &sdl.gl.vbo);
	glBindBuffer(GL_ARRAY_BUFFER, sdl.gl.vbo);
	glBufferData(GL_ARRAY_BUFFER, sizeof(vertex_data), vertex_data, GL_STATIC_DRAW);
	glGenBuffers(1, &sdl.gl.quad_vbo);

	glGenBuffers(1, &sdl.gl.rect_ibo);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, sdl.gl.rect_ibo);
	glBufferData(GL_ELEMENT_ARRAY_BUFFER, 4 * sizeof(GLuint), rect_index_data, GL_STATIC_DRAW);

	glGenBuffers(1, &sdl.gl.line_ibo);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, sdl.gl.line_ibo);
	glBufferData(GL_ELEMENT_ARRAY_BUFFER, 2 * sizeof(GLuint), line_index_data, GL_STATIC_DRAW);

	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

	glBindVertexArray(0);

	glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_texture_size);

	return 0;
}

static void set_window_title(void)
{
	char title[1024] = { [1023] = 0 };
	char *game_name = sjis2utf(config.game_name, 0);
	snprintf(title, 1023, "%s - XSystem4", game_name);
	free(game_name);

	SDL_SetWindowTitle(sdl.window, title);
}

static bool gfx_initialized = false;

/*
 * Reduce window size if the display resolution is smaller than the game
 * resolution.
 */
static void init_window_size(void)
{
#ifndef __ANDROID__
	int display_id = SDL_GetWindowDisplayIndex(sdl.window);
	if (display_id < 0)
		return;

	SDL_Rect bounds;
	if (SDL_GetDisplayUsableBounds(display_id, &bounds) < 0)
		return;

	int w, h;
	SDL_GetWindowSize(sdl.window, &w, &h);
	if (bounds.w > w && bounds.h > h)
		return;

	int border_top, border_bot;
	if (SDL_GetWindowBordersSize(sdl.window, &border_top, NULL, &border_bot, NULL) < 0)
		return;

	int scaled_h = bounds.h - (border_top + border_bot);
	int scaled_w = ((float)scaled_h / h) * w;
	int scaled_x = bounds.w / 2 - scaled_w / 2;

	SDL_SetWindowSize(sdl.window, scaled_w, scaled_h);
	SDL_SetWindowPosition(sdl.window, bounds.x + scaled_x, bounds.y + border_top);
#endif
}

int gfx_init(void)
{
	if (gfx_initialized)
		return true;

	uint32_t flags = SDL_INIT_VIDEO | SDL_INIT_AUDIO;
	if (config.joypad)
		flags |= SDL_INIT_GAMECONTROLLER;
	if (SDL_Init(flags) < 0)
		ERROR("SDL_Init failed: %s", SDL_GetError());

#ifdef USE_GLES
#ifdef __vita__
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
#else
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
#endif
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
#else
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
#endif

	sdl.format = SDL_AllocFormat(SDL_PIXELFORMAT_RGBA32);
#ifdef __vita__
	// vitaGL's garbage collector thread frees GPU memory and resets lists that
	// the main thread uses, without locking. On the same core and with a higher
	// priority it always finishes before the main thread goes on.
	extern int sceKernelChangeThreadCpuAffinityMask(int thid, int mask);
	extern int sceKernelGetThreadId(void);
	sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), 0x10000);
	{ extern int sceKernelGetThreadId(void); vita_main_thread = sceKernelGetThreadId(); }
	vglSetupGarbageCollector(0x40, 0x10000);
	// The main surface is rendered to in many scenes per frame (default is 1).
	vglSetupRenderTargetScenesNum(1, 8);
	fprintf(stderr, "vita-mem at start: vitaGL vram %uK ram %uK phy %uK free\n",
		(unsigned)vglMemFree(VGL_MEM_VRAM) / 1024, (unsigned)vglMemFree(VGL_MEM_RAM) / 1024,
		(unsigned)vglMemFree(VGL_MEM_PHYCONT) / 1024);
#endif
	sdl.window =  SDL_CreateWindow("XSystem4",
				       SDL_WINDOWPOS_UNDEFINED,
				       SDL_WINDOWPOS_UNDEFINED,
				       config.view_width,
				       config.view_height,
				       SDL_WINDOW_OPENGL | SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE);
	if (!sdl.window)
		ERROR("SDL_CreateWindow failed: %s", SDL_GetError());

	set_window_title();

	sdl.gl.context = SDL_GL_CreateContext(sdl.window);
	if (!sdl.gl.context)
		ERROR("SDL_GL_CreateContext failed: %s", SDL_GetError());

#ifndef USE_GLES
	glewExperimental = GL_TRUE;
	GLenum err = glewInit();
	if (err != GLEW_OK && err != GLEW_ERROR_NO_GLX_DISPLAY)
		ERROR("glewInit failed");
#endif

	SDL_GL_SetSwapInterval(wait_vsync ? 1 : 0);
	gl_initialize();
	gfx_draw_init();
	gfx_set_window_logical_size(config.view_width, config.view_height);
	init_window_size();
	atexit(gfx_fini);
	gfx_clear();
	icon_init();
	gfx_initialized = true;
	return 0;
}

void gfx_fini(void)
{
	glDeleteProgram(default_shader.program);
	SDL_DestroyWindow(sdl.window);
	SDL_FreeFormat(sdl.format);
	SDL_Quit();
}

Texture *gfx_main_surface(void)
{
	return &main_surface;
}

static void main_surface_init(int w, int h)
{
	gfx_delete_texture(&main_surface);

	glGenTextures(1, &main_surface.handle);
	glBindTexture(GL_TEXTURE_2D, main_surface.handle);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, w, h, 0, GL_RGB, GL_UNSIGNED_BYTE, NULL);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	// GLES2 requires CLAMP_TO_EDGE for non-power-of-two textures
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glBindTexture(GL_TEXTURE_2D, 0);

	main_surface.w = w;
	main_surface.h = h;

	glGenFramebuffers(1, &main_surface_fb);
	glBindFramebuffer(GL_FRAMEBUFFER, main_surface_fb);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, main_surface.handle, 0);
}

void gfx_set_window_logical_size(int w, int h)
{
	sdl.w = w;
	sdl.h = h;
	world_view_transform[0][0] = 2.0 / w;
	world_view_transform[1][1] = 2.0 / h;
	gfx_update_screen_scale();
	main_surface_init(w, h);
}

bool gfx_set_fullscreen(bool enable)
{
	uint32_t flags = enable ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0;
	if (SDL_SetWindowFullscreen(sdl.window, flags) < 0) {
		WARNING("Failed to set fullscreen mode: %s", SDL_GetError());
		return false;
	}
	return true;
}

bool gfx_is_fullscreen(void)
{
	return SDL_GetWindowFlags(sdl.window) & SDL_WINDOW_FULLSCREEN_DESKTOP;
}

void gfx_toggle_fullscreen(void)
{
	gfx_set_fullscreen(!gfx_is_fullscreen());
}

#ifdef __vita__
/*
 * Zoom (Select): 0 = whole picture, 1 = picture as wide as the screen,
 * 2 = twice the normal size. The zoomed view follows the cursor when the
 * stick or D-pad moves it, but not a touch: the picture must stay under the
 * finger between press and release.
 */
static int vita_zoom;
static float vita_pan_x = 0.5f, vita_pan_y = 0.5f;

void vita_zoom_follow(float x, float y)
{
	vita_pan_x = max(0.f, min(1.f, x / (sdl.w - 1)));
	vita_pan_y = max(0.f, min(1.f, y / (sdl.h - 1)));
	if (vita_zoom)
		gfx_update_screen_scale();
}

void vita_zoom_cycle(void)
{
	extern void mouse_get_pos(int *x, int *y);
	int x, y;
	vita_zoom = (vita_zoom + 1) % 3;
	mouse_get_pos(&x, &y);
	vita_zoom_follow(x, y);
	gfx_update_screen_scale();
}
#endif

void gfx_update_screen_scale(void)
{
	int display_w, display_h;
	SDL_GL_GetDrawableSize(sdl.window, &display_w, &display_h);
#ifdef __vita__
	// SDL reports the window size (the game's resolution), but vitaGL
	// always draws to the 960x544 screen.
	display_w = 960;
	display_h = 544;
	if (vita_zoom) {
		float fit = min(960.f / sdl.w, 544.f / sdl.h);
		float scale = vita_zoom == 1 ? max(960.f / sdl.w, fit * 1.3f) : fit * 2.f;
		sdl.viewport.w = sdl.w * scale + 0.5f;
		sdl.viewport.h = sdl.h * scale + 0.5f;
		sdl.viewport.x = sdl.viewport.w <= 960 ? (960 - sdl.viewport.w) / 2
			: -(int)((sdl.viewport.w - 960) * vita_pan_x);
		sdl.viewport.y = sdl.viewport.h <= 544 ? (544 - sdl.viewport.h) / 2
			: -(int)((sdl.viewport.h - 544) * vita_pan_y);
		return;
	}
#endif

	if (display_w * sdl.h == display_h * sdl.w) {
		// The aspect ratios are the same, just scale appropriately.
		sdl.viewport.x = 0;
		sdl.viewport.y = 0;
		sdl.viewport.w = display_w;
		sdl.viewport.h = display_h;
		return;
	}

	double logical_aspect = (double)sdl.w / sdl.h;
	double display_aspect = (double)display_w / display_h;
	if (logical_aspect > display_aspect) {
		// letterbox
		sdl.viewport.w = display_w;
		sdl.viewport.h = sdl.h * display_w / sdl.w;
		sdl.viewport.x = 0;
		sdl.viewport.y = (display_h - sdl.viewport.h) / 2;
	} else {
		// pillarbox (side bars)
		sdl.viewport.w = sdl.w * display_h / sdl.h;
		sdl.viewport.h = display_h;
		sdl.viewport.x = (display_w - sdl.viewport.w) / 2;
		sdl.viewport.y = 0;
	}
}

void gfx_set_wait_vsync(bool wait)
{
	wait_vsync = wait;
	if (gfx_initialized)
		SDL_GL_SetSwapInterval(wait ? 1 : 0);
}

void gfx_set_clear_color(int r, int g, int b, int a)
{
	clear_color.r = max(0, min(255, r));
	clear_color.g = max(0, min(255, g));
	clear_color.b = max(0, min(255, b));
	clear_color.a = max(0, min(255, a));
}

void gfx_clear(void)
{
	glClearColor(clear_color.r / 255.f, clear_color.g / 255.f, clear_color.b / 255.f, clear_color.a / 255.f);
	glClear(GL_COLOR_BUFFER_BIT);
}

static mat4 mw_transform = GLM_MAT4_IDENTITY_INIT;

void gfx_set_view_offset(int x, int y)
{
	glm_mat4_identity(mw_transform);
	if (!x && !y)
		return;
	vec3 off = { (float)x / config.view_width, (float)y / config.view_height, 0 };
	glm_translate(mw_transform, off);
}

float gfx_get_frame_rate(void)
{
	return frame_rate;
}

static void gfx_update_frame_rate_counter(void)
{
	static uint64_t timestamp;
	static int frame_count;

	frame_count++;
	uint64_t current_time = SDL_GetTicks64();
	if (current_time > timestamp + 1000) {
		frame_rate = frame_count * 1000.f / (current_time - timestamp);
		timestamp = current_time;
		frame_count = 0;
	}
}

#ifdef __vita__
extern uint64_t sceKernelGetProcessTimeWide(void);
static uint64_t vita_last_swap;
static int vita_fbo_depth; // > 0 while drawing into a texture
int vita_in_render;        // > 0 while the scene is being drawn

/*
 * Called after loading an image. The engine does not draw frames while it
 * loads a screen, which froze the cursor. Show the last frame again with the
 * cursor at its new position; this also lets vitaGL free memory.
 */
void vita_load_tick(void)
{
	extern void vita_poll_cursor(void);
	if (!vita_last_swap || vita_in_render || vita_fbo_depth)
		return;
	if (sceKernelGetProcessTimeWide() - vita_last_swap < 66000)
		return;
	vita_poll_cursor();
	gfx_swap();
}

// What the last frame showed, to know if it has to be shown again.
static struct { int x, y; bool visible; Rectangle view; } vita_shown;

// Did the cursor or the zoom change since the last frame?
bool vita_needs_present(void)
{
	extern bool vita_cursor_get(int *x, int *y);
	int x = 0, y = 0;
	bool visible = vita_cursor_get(&x, &y);
	return visible != vita_shown.visible
		|| (visible && (x != vita_shown.x || y != vita_shown.y))
		|| memcmp(&vita_shown.view, &sdl.viewport, sizeof(Rectangle));
}

// Called often while the game runs: keeps the cursor moving when the game
// is busy and draws no frames.
void vita_idle_tick(void)
{
	extern void vita_poll_cursor(void);
	if (!vita_last_swap || vita_in_render || vita_fbo_depth)
		return;
	if (sceKernelGetProcessTimeWide() - vita_last_swap < 50000)
		return;
	vita_poll_cursor();
	if (vita_needs_present())
		gfx_swap();
}

#endif

void gfx_swap(void)
{
#ifdef __vita__
	{ // effects and movies draw frames without handling input
		extern void vita_poll_cursor(void);
		vita_poll_cursor();
	}
#endif
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
#ifdef __vita__
	// vitaGL drops draws whose viewport starts at a negative position, so
	// the zoomed picture is placed by the transform instead.
	if (vita_zoom)
		glViewport(0, 0, 960, 544);
	else
#endif
	glViewport(sdl.viewport.x, sdl.viewport.y, sdl.viewport.w, sdl.viewport.h);
	gfx_clear();

	static mat4 wv_transform = MAT4(
		2,  0, 0, -1,
		0, -2, 0,  1,
		0,  0, 1,  0,
		0,  0, 0,  1);
	struct gfx_render_job job = {
		.shader = &default_shader,
		.shape = GFX_RECTANGLE,
		.texture = view->handle,
		.world_transform = mw_transform[0],
		.view_transform = wv_transform[0],
		.data = view
	};
#ifdef __vita__
	mat4 zoom_transform = MAT4(
		2.f * sdl.viewport.w / 960, 0, 0, 2.f * sdl.viewport.x / 960 - 1,
		0, -2.f * sdl.viewport.h / 544, 0, 1 - 2.f * sdl.viewport.y / 544,
		0, 0, 1, 0,
		0, 0, 0, 1);
	if (vita_zoom)
		job.view_transform = zoom_transform[0];
#endif
	gfx_render(&job);

#ifdef __vita__
	{ // Vita: draw the virtual mouse cursor (see input.c): a small arrow
		extern bool vita_cursor_get(int *x, int *y);
		int cx = 0, cy = 0;
		vita_shown.visible = vita_cursor_get(&cx, &cy);
		vita_shown.x = cx;
		vita_shown.y = cy;
		vita_shown.view = sdl.viewport;
		if (vita_shown.visible) {
			int tx = sdl.viewport.x + cx * sdl.viewport.w / sdl.w;
			int ty = sdl.viewport.y + cy * sdl.viewport.h / sdl.h;
			static Texture arrow;
			if (!arrow.handle) {
				// black right triangle with a white inside
				uint8_t px[18 * 14 * 4] = {0};
				for (int y = 0; y < 18; y++) {
					int w = 2 + y * 2 / 3;
					for (int x = 0; x < w && x < 14; x++) {
						uint8_t *p = px + (y * 14 + x) * 4;
						bool inside = x > 0 && x < w - 2 && y < 16;
						p[0] = p[1] = p[2] = inside ? 255 : 0;
						p[3] = 255;
					}
				}
				gfx_init_texture_with_pixels(&arrow, 14, 18, px);
			}
			mat4 world = WORLD_TRANSFORM(14, 18, tx - 1, ty - 1);
			mat4 screen = MAT4(
				2.0 / 960, 0,          0, -1,
				0,         -2.0 / 544, 0,  1,
				0,         0,          1,  0,
				0,         0,          0,  1);
			struct gfx_render_job cursor = {
				.shader = &default_shader,
				.shape = GFX_RECTANGLE,
				.texture = arrow.handle,
				.world_transform = world[0],
				.view_transform = screen[0],
				.data = &arrow
			};
			glViewport(0, 0, 960, 544);
			gfx_render(&cursor);
		}
	}
#endif
#ifdef __vita__
	{ // test mode marker: a small red square in the top left corner
		extern bool vita_test_mode;
		if (vita_test_mode) {
			glViewport(0, 0, 960, 544);
			glEnable(GL_SCISSOR_TEST);
			glScissor(4, 544 - 14, 10, 10);
			glClearColor(0.9f, 0.1f, 0.1f, 1.f);
			glClear(GL_COLOR_BUFFER_BIT);
			glDisable(GL_SCISSOR_TEST);
		}
	}
#endif
	SDL_GL_SwapWindow(sdl.window);
#ifdef __vita__
	vita_last_swap = sceKernelGetProcessTimeWide();
#endif
	glBindFramebuffer(GL_FRAMEBUFFER, main_surface_fb);
	glViewport(0, 0, sdl.w, sdl.h);

	gfx_update_frame_rate_counter();
}

void gfx_set_view(struct texture *t)
{
	view = t;
}

void gfx_reset_view(void)
{
	view = &main_surface;
}

/*
 * Set up mandatory shader arguments.
 */
void gfx_prepare_job(struct gfx_render_job *job)
{
	glUseProgram(job->shader->program);

	glUniformMatrix4fv(job->shader->world_transform, 1, GL_FALSE, job->world_transform);
	glUniformMatrix4fv(job->shader->view_transform, 1, GL_FALSE, job->view_transform);

	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, job->texture);
	glUniform1i(job->shader->texture, 0);

	if (job->shader->prepare)
		job->shader->prepare(job, job->data);
}

/*
 * Execute a render job set up previously with gfx_prepare_job.
 */
void gfx_run_job(struct gfx_render_job *job)
{
	glBindVertexArray(sdl.gl.vao);
	glEnableVertexAttribArray(job->shader->vertex_pos);
	glEnableVertexAttribArray(job->shader->vertex_uv);

	glBindBuffer(GL_ARRAY_BUFFER, job->shape == GFX_QUADRILATERAL ? sdl.gl.quad_vbo : sdl.gl.vbo);
	glVertexAttribPointer(job->shader->vertex_pos, 4, GL_FLOAT, GL_FALSE, sizeof(struct gfx_vertex), NULL);
	glVertexAttribPointer(job->shader->vertex_uv, 2, GL_FLOAT, GL_FALSE, sizeof(struct gfx_vertex), (void*)offsetof(struct gfx_vertex, u));

	switch (job->shape) {
	case GFX_RECTANGLE:
	case GFX_QUADRILATERAL:
		glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, sdl.gl.rect_ibo);
		glDrawElements(GL_TRIANGLE_FAN, 4, GL_UNSIGNED_INT, NULL);
		break;
	case GFX_LINE:
		glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, sdl.gl.line_ibo);
		glDrawElements(GL_LINES, 2, GL_UNSIGNED_INT, NULL);
		break;
	}

	glDisableVertexAttribArray(job->shader->vertex_pos);
	glDisableVertexAttribArray(job->shader->vertex_uv);
	glBindVertexArray(0);
	glUseProgram(0);
}

void gfx_render(struct gfx_render_job *job)
{
	if (!job->shader) {
		job->shader = &default_shader;
		gfx_prepare_job(job);
		gfx_run_job(job);
		job->shader = NULL;
	} else {
		gfx_prepare_job(job);
		gfx_run_job(job);
	}
}

void _gfx_render_texture(struct shader *s, struct texture *t, Rectangle *r, void *data)
{
	if (!t->handle) {
		WARNING("Attempted to render uninitialized texture");
		return;
	}

	mat4 world_transform = WORLD_TRANSFORM(t->w, t->h, r ? r->x : 0, r ? r->y : 0);

	struct gfx_render_job job = {
		.shader = s,
		.shape = GFX_RECTANGLE,
		.texture = t->handle,
		.world_transform = world_transform[0],
		.view_transform = world_view_transform[0],
		.data = data
	};
	gfx_render(&job);
}

void gfx_render_texture(struct texture *t, Rectangle *r)
{
	_gfx_render_texture(&default_shader, t, r, t);
}

void gfx_render_quadrilateral(struct texture *t, struct gfx_vertex vertices[4])
{
	if (!t->handle) {
		WARNING("Attempted to render uninitialized texture");
		return;
	}

	// Normalize the texture coordinates to [0, 1]
	struct gfx_vertex buf[4];
	memcpy(buf, vertices, sizeof(struct gfx_vertex) * 4);
	for (int i = 0; i < 4; i++) {
		buf[i].u /= t->w;
		buf[i].v /= t->h;
	}

	glBindBuffer(GL_ARRAY_BUFFER, sdl.gl.quad_vbo);
	glBufferData(GL_ARRAY_BUFFER, sizeof(buf), buf, GL_DYNAMIC_DRAW);

	mat4 world_transform = GLM_MAT4_IDENTITY_INIT;
	struct gfx_render_job job = {
		.shader = &default_shader,
		.shape = GFX_QUADRILATERAL,
		.texture = t->handle,
		.world_transform = world_transform[0],
		.view_transform = world_view_transform[0],
		.data = t
	};
	gfx_render(&job);
}

#ifdef __vita__
/*
 * Workarounds for the vitaGL in vitasdk (checked by disassembling it):
 *
 * - Rendering into a texture does not mark it as in use, so deleting or
 *   re-specifying it right after frees its memory while the GPU still has to
 *   write there. That corrupts the GPU heap or another texture. Newer vitaGL
 *   stamps the texture in scene_reset; vita_mark_rendered does the same.
 * - glDeleteFramebuffers queues render targets in a list of 128 per frame
 *   without a bounds check. vita_purge_guard empties it before it overflows.
 * - Every framebuffer creates its own render target and depth buffer, which
 *   is slow, so framebuffers are kept attached to their texture.
 *
 * These depend on vitaGL internals: check them again if vitaGL is updated.
 */
#define VITA_TEX_SLOT_SIZE 56 // sizeof(texture), last_frame is the first member
extern uint8_t texture_slots[];
extern uint32_t vgl_framecount;
extern int frame_purge_idx, frame_elem_purge_idx, frame_rt_purge_idx;
extern void *frame_purge_list[4][16384];
extern void *frame_rt_purge_list[4][128];
extern void vgl_free(void *ptr);

static void vita_mark_rendered(GLuint handle)
{
	if (handle && handle < 16384)
		*(uint32_t *)(texture_slots + handle * VITA_TEX_SLOT_SIZE) = vgl_framecount;
}

// Memory of deleted textures is only freed some frames later. During a long
// load there are no frames, so also free it when little memory is left.
static bool vita_memory_low(void)
{
	static unsigned calls;
	if (++calls % 16)
		return false;
	return vglMemFree(VGL_MEM_VRAM) + vglMemFree(VGL_MEM_RAM) < 48 * 1024 * 1024;
}

static void vita_purge_guard(void)
{
	if (frame_rt_purge_idx < 96 && frame_elem_purge_idx < 4096 && !vita_memory_low())
		return;
	glFinish(); // after this the GPU uses nothing that is queued
	for (int slot = 0; slot < 4; slot++) {
		for (int i = 0; i < 128 && frame_rt_purge_list[slot][i]; i++) {
			sceGxmDestroyRenderTarget(frame_rt_purge_list[slot][i]);
			frame_rt_purge_list[slot][i] = NULL;
		}
		for (int i = 0; i < 16384 && frame_purge_list[slot][i]; i++) {
			vgl_free(frame_purge_list[slot][i]);
			frame_purge_list[slot][i] = NULL;
		}
	}
	frame_rt_purge_idx = 0;
	frame_elem_purge_idx = 0;
}

#define VITA_FBO_MAX 24
#define VITA_FBO_MAX_AREA (3 * 1024 * 1024) // each also has a depth buffer
static struct vita_fbo { GLuint fbo, tex; int w, h; unsigned used; } vita_fbos[VITA_FBO_MAX];
static unsigned vita_fbo_clock;

static void vita_fbo_free(struct vita_fbo *f)
{
	glDeleteFramebuffers(1, &f->fbo);
	*f = (struct vita_fbo) {0};
	vita_purge_guard();
}

void vita_fbo_drop(GLuint tex)
{
	for (int i = 0; tex && i < VITA_FBO_MAX; i++) {
		if (vita_fbos[i].fbo && vita_fbos[i].tex == tex)
			vita_fbo_free(&vita_fbos[i]);
	}
}

static GLuint vita_fbo_bind(GLenum target, struct texture *t)
{
	struct vita_fbo *slot, *oldest;
	for (int i = 0; i < VITA_FBO_MAX; i++) {
		struct vita_fbo *f = &vita_fbos[i];
		if (!f->fbo || f->tex != t->handle)
			continue;
		if (f->w != t->w || f->h != t->h) {
			vita_fbo_free(f);
			break;
		}
		f->used = ++vita_fbo_clock;
		glBindFramebuffer(target, f->fbo);
		return f->fbo;
	}
	for (;;) {
		size_t area = (size_t)t->w * t->h;
		slot = oldest = NULL;
		for (int i = 0; i < VITA_FBO_MAX; i++) {
			struct vita_fbo *f = &vita_fbos[i];
			if (!f->fbo) {
				slot = f;
				continue;
			}
			area += (size_t)f->w * f->h;
			if (!oldest || f->used < oldest->used)
				oldest = f;
		}
		if (!oldest || (slot && area <= VITA_FBO_MAX_AREA))
			break;
		vita_fbo_free(oldest);
	}
	glGenFramebuffers(1, &slot->fbo);
	slot->tex = t->handle;
	slot->w = t->w;
	slot->h = t->h;
	slot->used = ++vita_fbo_clock;
	glBindFramebuffer(target, slot->fbo);
	glFramebufferTexture2D(target, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->handle, 0);
	return slot->fbo;
}
#endif

#ifdef __vita__
/*
 * RAM copies of small textures, so that draw.c can draw into them on the CPU
 * (see vita_cpu_draw). Dropped whenever the GPU renders into the texture.
 */
#define VITA_PX_HANDLES 16384
#define VITA_PX_MAX_AREA (256 * 256)       // loaded images
#define VITA_PX_MAX_FILL_AREA (160 * 1024) // created empty, e.g. for text
#define VITA_PX_MAX_TOTAL (20 * 1024 * 1024)
static struct {
	uint8_t *px;
	int w, h;
	unsigned used;
	bool rgb;    // alpha must stay 255
	bool pinned; // never evicted: font glyphs
} vita_px[VITA_PX_HANDLES];
static size_t vita_px_total;
static unsigned vita_px_clock;

void vita_px_drop(GLuint handle)
{
	if (handle >= VITA_PX_HANDLES || !vita_px[handle].px)
		return;
	vita_px_total -= (size_t)vita_px[handle].w * vita_px[handle].h * 4;
	free(vita_px[handle].px);
	vita_px[handle].px = NULL;
	vita_px[handle].rgb = false;
	vita_px[handle].pinned = false;
}

// The GPU always has the same contents, so a copy can be dropped at any time.
static void vita_px_evict(void)
{
	if (vita_px_total <= VITA_PX_MAX_TOTAL)
		return;
	unsigned oldest = vita_px_clock;
	for (int i = 0; i < VITA_PX_HANDLES; i++) {
		if (vita_px[i].px && !vita_px[i].rgb && !vita_px[i].pinned && vita_px[i].used < oldest)
			oldest = vita_px[i].used;
	}
	unsigned limit = oldest + (vita_px_clock - oldest) / 4; // the oldest quarter
	for (int i = 0; i < VITA_PX_HANDLES; i++) {
		if (vita_px[i].px && !vita_px[i].rgb && !vita_px[i].pinned
				&& vita_px[i].used <= limit && vita_px[i].used != vita_px_clock)
			vita_px_drop(i);
	}
}

// Takes ownership of px.
static void vita_px_store(struct texture *t, uint8_t *px, bool rgb)
{
	vita_px_drop(t->handle);
	vita_px[t->handle].px = px;
	vita_px[t->handle].w = t->w;
	vita_px[t->handle].h = t->h;
	vita_px[t->handle].rgb = rgb;
	vita_px[t->handle].used = ++vita_px_clock;
	vita_px_total += (size_t)t->w * t->h * 4;
	vita_px_evict();
}

// Remember the contents of a newly created texture, if it is small.
static void vita_px_set(struct texture *t, const void *rgba, bool rgb, size_t max_area)
{
	size_t area = (size_t)t->w * t->h;
	if (t->handle >= VITA_PX_HANDLES || !area || area > max_area)
		return;
	uint8_t *px = xmalloc(area * 4);
	memcpy(px, rgba, area * 4);
	vita_px_store(t, px, rgb);
}

// Get the RAM copy of a texture. Textures without one are drawn by the GPU:
// reading them back is slow and gave opaque black text boxes.
uint8_t *vita_px_get(struct texture *t, bool *rgb)
{
	if (!t->handle || t->handle >= VITA_PX_HANDLES)
		return NULL;
	if (!vita_px[t->handle].px)
		return NULL;
	vita_px[t->handle].used = ++vita_px_clock;
	if (vita_px[t->handle].w != t->w || vita_px[t->handle].h != t->h)
		return NULL;
	if (rgb)
		*rgb = vita_px[t->handle].rgb;
	return vita_px[t->handle].px;
}

/*
 * Make sure a texture has a RAM copy, reading it back from the GPU if it
 * was evicted or never kept (e.g. a digit sheet for numbers). GPU draws into
 * small textures fail on the Vita, so this is better than a GPU draw.
 */
bool vita_px_fetch(struct texture *t, size_t max_area)
{
	if (!t->handle || t->handle >= VITA_PX_HANDLES || t->w <= 0 || t->h <= 0)
		return false;
	if (vita_px[t->handle].px)
		return true;
	if ((size_t)t->w * t->h > max_area)
		return false;
	uint8_t *px;
	px = gfx_get_pixels(t);
	vita_px_store(t, px, false);
	return vita_px[t->handle].px != NULL;
}

bool vita_px_cached(struct texture *t)
{
	return t->handle < VITA_PX_HANDLES && vita_px[t->handle].px;
}

// Send modified pixels to the GPU.
void vita_px_upload(struct texture *t)
{
	vita_fbo_drop(t->handle);
	vita_purge_guard();
	glBindTexture(GL_TEXTURE_2D, t->handle);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, t->w, t->h, 0, GL_RGBA, GL_UNSIGNED_BYTE, vita_px[t->handle].px);
}
#endif

#ifdef __vita__
/*
 * Out of memory: malloc, calloc and realloc are wrapped at link time
 * (-Wl,--wrap=...). When one fails, the caches (decoded images, RAM copies
 * of textures) are emptied and the allocation is tried again, instead of the
 * game stopping with "Out of memory". Only on the main thread: the caches
 * are not shared with other threads.
 */
extern void *__real_malloc(size_t n);
extern void *__real_calloc(size_t n, size_t size);
extern void *__real_realloc(void *p, size_t n);
extern int sceKernelGetThreadId(void);
int vita_main_thread;
static bool vita_releasing;

/*
 * Frees memory in steps; returns false when there is nothing more to free.
 * Never drops the RAM copies of font glyphs: text drawn from a glyph without
 * one comes out blank (that is how letters went missing after the first
 * out-of-memory). Copies of other textures are rebuilt when the texture is
 * recreated.
 */
static int vita_release_step;
static bool vita_release_memory(size_t wanted)
{
	if (vita_releasing || !vita_main_thread || sceKernelGetThreadId() != vita_main_thread)
		return false;
	if (vita_release_step >= 2)
		return false;
	vita_releasing = true;
	if (vita_release_step == 0) {
		extern void vita_cg_cache_clear(void);
		vita_cg_cache_clear();
	} else {
		for (int i = 0; i < VITA_PX_HANDLES; i++) {
			if (vita_px[i].px && !vita_px[i].rgb && !vita_px[i].pinned)
				vita_px_drop(i);
		}
	}
	struct mallinfo mi = mallinfo();
	fprintf(stderr, "vita-oom: %u bytes failed; step %d, heap used %uK of %uK\n",
		(unsigned)wanted, vita_release_step, (unsigned)mi.uordblks / 1024, (unsigned)mi.arena / 1024);
	vita_release_step++;
	vita_releasing = false;
	return true;
}

static void *vita_retry(void *(*fn)(void *, size_t, size_t), void *a, size_t b, size_t c, size_t wanted)
{
	void *p = NULL;
	vita_release_step = 0;
	while (!p && vita_release_memory(wanted))
		p = fn(a, b, c);
	return p;
}
static void *vita_do_malloc(void *a, size_t n, size_t c) { (void)a; (void)c; return __real_malloc(n); }
static void *vita_do_calloc(void *a, size_t n, size_t size) { (void)a; return __real_calloc(n, size); }
static void *vita_do_realloc(void *ptr, size_t n, size_t c) { (void)c; return __real_realloc(ptr, n); }

/*
 * Large allocations (decoded images, sound and file buffers) each get their
 * own kernel memory block, so they never have to find a contiguous hole in
 * the heap between small allocations. vitaGL's own allocations stay in the
 * heap, which it maps for the GPU.
 */
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#define VITA_BIG_MIN (1024 * 1024)
#define VITA_BIG_SLOTS 512
static struct { void *p; SceUID uid; size_t size; } vita_big[VITA_BIG_SLOTS];
static volatile int vita_big_lock_flag;
static size_t vita_big_total;
static void vita_big_lock(void)
{
	while (__atomic_test_and_set(&vita_big_lock_flag, __ATOMIC_ACQUIRE))
		sceKernelDelayThread(10);
}
static void vita_big_unlock(void) { __atomic_clear(&vita_big_lock_flag, __ATOMIC_RELEASE); }

static bool vita_big_caller_ok(void *ret)
{
	// vitaGL's allocator (mem_utils.o: vgl_mem_init .. vgl_realloc) needs heap memory
	extern void vgl_mem_init(void);
	extern void vgl_realloc(void);
	uintptr_t r = (uintptr_t)ret & ~1u;
	uintptr_t lo = (uintptr_t)vgl_mem_init & ~1u, hi = ((uintptr_t)vgl_realloc & ~1u) + 0x100;
	return r < lo || r >= hi;
}

/*
 * The heap fragments: with ~37MB used of 128MB a 4MB image could not be
 * allocated. So a region of the heap is reserved at the first allocation
 * for large allocations only; small ones can never break it up.
 */
#define VITA_POOL_SIZE (48 * 1024 * 1024)
#define VITA_POOL_BLOCKS 512
static uint8_t *vita_pool;
static struct { uint32_t off, size; bool used; } vita_pool_blk[VITA_POOL_BLOCKS];
static int vita_pool_n;

static void vita_pool_init(void)
{
	static bool tried;
	if (tried)
		return;
	tried = true;
	extern void *__real_malloc(size_t n);
	uint8_t *raw = __real_malloc(VITA_POOL_SIZE + 4096);
	// 4KB aligned: the free wrapper only looks up 4KB-aligned pointers
	vita_pool = raw ? (uint8_t *)(((uintptr_t)raw + 4095) & ~(uintptr_t)4095) : NULL;
	if (vita_pool) {
		vita_pool_blk[0].off = 0;
		vita_pool_blk[0].size = VITA_POOL_SIZE;
		vita_pool_blk[0].used = false;
		vita_pool_n = 1;
	}
}

// with the lock held
static void *vita_pool_alloc(size_t n)
{
	if (!vita_pool || n > VITA_POOL_SIZE)
		return NULL;
	uint32_t size = (n + 0xFFF) & ~(size_t)0xFFF;
	int best = -1;
	for (int i = 0; i < vita_pool_n; i++) { // best fit
		if (!vita_pool_blk[i].used && vita_pool_blk[i].size >= size
				&& (best < 0 || vita_pool_blk[i].size < vita_pool_blk[best].size))
			best = i;
	}
	if (best < 0)
		return NULL;
	if (vita_pool_blk[best].size > size) {
		if (vita_pool_n >= VITA_POOL_BLOCKS)
			return NULL;
		memmove(&vita_pool_blk[best + 2], &vita_pool_blk[best + 1],
			(vita_pool_n - best - 1) * sizeof(vita_pool_blk[0]));
		vita_pool_n++;
		vita_pool_blk[best + 1].off = vita_pool_blk[best].off + size;
		vita_pool_blk[best + 1].size = vita_pool_blk[best].size - size;
		vita_pool_blk[best + 1].used = false;
		vita_pool_blk[best].size = size;
	}
	vita_pool_blk[best].used = true;
	return vita_pool + vita_pool_blk[best].off;
}

static bool vita_in_pool(void *p)
{
	return vita_pool && (uint8_t *)p >= vita_pool && (uint8_t *)p < vita_pool + VITA_POOL_SIZE;
}

// with the lock held; returns the block index or -1
static int vita_pool_find(void *p)
{
	uint32_t off = (uint8_t *)p - vita_pool;
	int lo = 0, hi = vita_pool_n - 1;
	while (lo <= hi) {
		int mid = (lo + hi) / 2;
		if (vita_pool_blk[mid].off == off)
			return vita_pool_blk[mid].used ? mid : -1;
		if (vita_pool_blk[mid].off < off)
			lo = mid + 1;
		else
			hi = mid - 1;
	}
	return -1;
}

// with the lock held
static void vita_pool_free_at(int i)
{
	vita_pool_blk[i].used = false;
	if (i + 1 < vita_pool_n && !vita_pool_blk[i + 1].used) { // merge with the next
		vita_pool_blk[i].size += vita_pool_blk[i + 1].size;
		memmove(&vita_pool_blk[i + 1], &vita_pool_blk[i + 2],
			(vita_pool_n - i - 2) * sizeof(vita_pool_blk[0]));
		vita_pool_n--;
	}
	if (i > 0 && !vita_pool_blk[i - 1].used) { // merge with the previous
		vita_pool_blk[i - 1].size += vita_pool_blk[i].size;
		memmove(&vita_pool_blk[i], &vita_pool_blk[i + 1],
			(vita_pool_n - i - 1) * sizeof(vita_pool_blk[0]));
		vita_pool_n--;
	}
}

static void *vita_big_alloc(size_t n)
{
	vita_pool_init();
	vita_big_lock();
	void *pp = vita_pool_alloc(n);
	vita_big_unlock();
	if (pp)
		return pp;
	size_t size = (n + 0xFFF) & ~(size_t)0xFFF;
	SceUID uid = sceKernelAllocMemBlock("xsys4big", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, size, NULL);
	if (uid < 0) {
		static int logged;
		if (logged++ < 5)
			fprintf(stderr, "vita-big: %u bytes: no memory block (0x%x), %uK in blocks\n",
				(unsigned)n, (unsigned)uid, (unsigned)(vita_big_total / 1024));
		return NULL;
	}
	void *p = NULL;
	if (sceKernelGetMemBlockBase(uid, &p) < 0 || !p) {
		sceKernelFreeMemBlock(uid);
		return NULL;
	}
	vita_big_lock();
	for (int i = 0; i < VITA_BIG_SLOTS; i++) {
		if (!vita_big[i].p) {
			vita_big[i].p = p;
			vita_big[i].uid = uid;
			vita_big[i].size = n;
			vita_big_total += size;
			vita_big_unlock();
			return p;
		}
	}
	vita_big_unlock();
	sceKernelFreeMemBlock(uid);
	return NULL;
}

// size of a big block, or 0 if P is not one
static size_t vita_big_size(void *p)
{
	if (!p || ((uintptr_t)p & 0xFFF))
		return 0;
	size_t n = 0;
	vita_big_lock();
	if (vita_in_pool(p)) {
		int i = vita_pool_find(p);
		n = i >= 0 ? vita_pool_blk[i].size : 0;
		vita_big_unlock();
		return n;
	}
	for (int i = 0; i < VITA_BIG_SLOTS; i++) {
		if (vita_big[i].p == p) {
			n = vita_big[i].size;
			break;
		}
	}
	vita_big_unlock();
	return n;
}

static bool vita_big_free(void *p)
{
	if (!p || ((uintptr_t)p & 0xFFF))
		return false;
	SceUID uid = -1;
	vita_big_lock();
	if (vita_in_pool(p)) {
		int i = vita_pool_find(p);
		if (i >= 0)
			vita_pool_free_at(i);
		vita_big_unlock();
		return i >= 0;
	}
	for (int i = 0; i < VITA_BIG_SLOTS; i++) {
		if (vita_big[i].p == p) {
			uid = vita_big[i].uid;
			vita_big_total -= (vita_big[i].size + 0xFFF) & ~(size_t)0xFFF;
			vita_big[i].p = NULL;
			break;
		}
	}
	vita_big_unlock();
	if (uid < 0)
		return false;
	sceKernelFreeMemBlock(uid);
	return true;
}

size_t vita_big_in_use(void) { return vita_big_total; }

void __real_free(void *p);
void __wrap_free(void *p)
{
	if (!p || vita_big_free(p))
		return;
	__real_free(p);
}

void *__wrap_malloc(size_t n)
{
	if (n >= VITA_BIG_MIN && vita_big_caller_ok(__builtin_return_address(0))) {
		void *b = vita_big_alloc(n);
		if (b)
			return b;
	}
	void *p = __real_malloc(n);
	if (!p && n)
		p = vita_retry(vita_do_malloc, NULL, n, 0, n);
	return p;
}

void *__wrap_calloc(size_t n, size_t size)
{
	if (size && n >= VITA_BIG_MIN / size && n <= SIZE_MAX / size
			&& vita_big_caller_ok(__builtin_return_address(0))) {
		void *b = vita_big_alloc(n * size);
		if (b) {
			memset(b, 0, n * size);
			return b;
		}
	}
	void *p = __real_calloc(n, size);
	if (!p && n && size)
		p = vita_retry(vita_do_calloc, NULL, n, size, n * size);
	return p;
}

void *__wrap_realloc(void *ptr, size_t n)
{
	size_t old = vita_big_size(ptr);
	if (old) { // a big block
		if (!n) {
			vita_big_free(ptr);
			return NULL;
		}
		if (n <= old)
			return ptr;
		void *q = vita_big_alloc(n);
		if (!q) {
			q = __real_malloc(n);
			if (!q)
				q = vita_retry(vita_do_malloc, NULL, n, 0, n);
		}
		if (!q)
			return NULL;
		memcpy(q, ptr, old);
		vita_big_free(ptr);
		return q;
	}
	if (ptr && n >= VITA_BIG_MIN && vita_big_caller_ok(__builtin_return_address(0))) {
		void *q = vita_big_alloc(n);
		if (q) {
			size_t have = malloc_usable_size(ptr);
			memcpy(q, ptr, have < n ? have : n);
			__real_free(ptr);
			return q;
		}
	}
	void *p = __real_realloc(ptr, n);
	if (!p && n)
		p = vita_retry(vita_do_realloc, ptr, n, 0, n);
	return p;
}
#endif

static void init_texture(struct texture *t, int w, int h)
{
	glGenTextures(1, &t->handle);
	glBindTexture(GL_TEXTURE_2D, t->handle);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

	t->w = w;
	t->h = h;
#ifdef __vita__
	vita_px_drop(t->handle);
#endif
}

void gfx_init_texture_with_pixels(struct texture *t, int w, int h, void *pixels)
{
	init_texture(t, w, h);
#ifdef __vita__
	// vitaGL leaves a texture created without data uninitialised (often
	// opaque black); desktop drivers give zeros, which the games expect.
	if (!pixels && w > 0 && h > 0) {
		void *zero = xcalloc((size_t)w * h, 4);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, zero);
		vita_px_set(t, zero, false, VITA_PX_MAX_FILL_AREA);
		free(zero);
		return;
	}
	if (pixels && w > 0 && h > 0)
		vita_px_set(t, pixels, false, VITA_PX_MAX_AREA);
#endif
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
}

void gfx_update_texture_with_pixels(struct texture *t, void *pixels)
{
#ifdef __vita__
	vita_px_drop(t->handle);
	vita_fbo_drop(t->handle);
#endif
	glBindTexture(GL_TEXTURE_2D, t->handle);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, t->w, t->h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
}

void gfx_init_texture_with_cg(struct texture *t, struct cg *cg)
{
	gfx_init_texture_with_pixels(t, cg->metrics.w, cg->metrics.h, cg->pixels);
}

#ifdef __vita__
/*
 * vitaGL crashes inside sceGxm when many freshly created textures are cleared
 * through short-lived framebuffers (e.g. one per text character), so on Vita
 * new solid-colour textures are filled from CPU memory instead.
 */
static void vita_fill_rgba(struct texture *t, int w, int h, SDL_Color color)
{
	uint8_t *px = xmalloc((size_t)w * h * 4);
	for (size_t i = 0; i < (size_t)w * h; i++) {
		px[i*4 + 0] = color.r;
		px[i*4 + 1] = color.g;
		px[i*4 + 2] = color.b;
		px[i*4 + 3] = color.a;
	}
	gfx_init_texture_with_pixels(t, w, h, px);
	if (!vita_px_cached(t))
		vita_px_set(t, px, false, VITA_PX_MAX_FILL_AREA);
	free(px);
}

// Stored as RGBA with alpha 255; the CPU drawing code keeps alpha at 255.
static void vita_fill_rgb(struct texture *t, int w, int h, SDL_Color color)
{
	uint8_t *px = xmalloc((size_t)w * h * 4);
	for (size_t i = 0; i < (size_t)w * h; i++) {
		px[i*4 + 0] = color.r;
		px[i*4 + 1] = color.g;
		px[i*4 + 2] = color.b;
		px[i*4 + 3] = 255;
	}
	if ((size_t)w * h <= VITA_PX_MAX_AREA) {
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
		vita_px_store(t, px, true);
		return;
	}
	// vitaGL ignores GL_UNPACK_ALIGNMENT: rows are tightly packed
	for (size_t i = 0; i < (size_t)w * h; i++) {
		px[i*3 + 0] = color.r;
		px[i*3 + 1] = color.g;
		px[i*3 + 2] = color.b;
	}
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, w, h, 0, GL_RGB, GL_UNSIGNED_BYTE, px);
	free(px);
}
#endif

void gfx_init_texture_rgba(struct texture *t, int w, int h, SDL_Color color)
{
	if (w > max_texture_size) {
		WARNING("Texture width %d exceeds maximum texture size %d", w, max_texture_size);
		w = max_texture_size;
	}
	if (h > max_texture_size) {
		WARNING("Texture height %d exceeds maximum texture size %d", h, max_texture_size);
		h = max_texture_size;
	}
#ifdef __vita__
	if (w > 0 && h > 0) {
		vita_fill_rgba(t, w, h, color);
		return;
	}
#endif
	gfx_init_texture_blank(t, w, h);
	if (w <= 0 || h <= 0)
		return;
	GLuint fbo = gfx_set_framebuffer(GL_DRAW_FRAMEBUFFER, t, 0, 0, w, h);
	glClearColor(color.r / 255.f, color.g / 255.f, color.b / 255.f, color.a / 255.f);
	glClear(GL_COLOR_BUFFER_BIT);
	gfx_reset_framebuffer(GL_DRAW_FRAMEBUFFER, fbo);
}

void gfx_init_texture_rgb(struct texture *t, int w, int h, SDL_Color color)
{
	if (w > max_texture_size) {
		WARNING("Texture width %d exceeds maximum texture size %d", w, max_texture_size);
		w = max_texture_size;
	}
	if (h > max_texture_size) {
		WARNING("Texture height %d exceeds maximum texture size %d", h, max_texture_size);
		h = max_texture_size;
	}
	init_texture(t, w, h);
#ifdef __vita__
	if (w > 0 && h > 0) {
		vita_fill_rgb(t, w, h, color);
		return;
	}
#endif
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, w, h, 0, GL_RGB, GL_UNSIGNED_BYTE, NULL);
	if (w <= 0 || h <= 0)
		return;
	GLuint fbo = gfx_set_framebuffer(GL_DRAW_FRAMEBUFFER, t, 0, 0, w, h);
	glClearColor(color.r / 255.f, color.g / 255.f, color.b / 255.f, 255.f);
	glClear(GL_COLOR_BUFFER_BIT);
	gfx_reset_framebuffer(GL_DRAW_FRAMEBUFFER, fbo);
}

void gfx_init_texture_amap(struct texture *t, int w, int h, uint8_t *amap, SDL_Color color)
{
	uint32_t *pixels = xmalloc(sizeof(uint32_t) * w * h);
	for (int i = 0; i < w*h; i++) {
		uint32_t c = SDL_MapRGBA(sdl.format, color.r, color.g, color.b, amap[i]);
		pixels[i] = c;
	}

	gfx_init_texture_with_pixels(t, w, h, pixels);
	free(pixels);
}

void gfx_init_texture_rmap(struct texture *t, int w, int h, uint8_t *rmap)
{
	init_texture(t, w, h);
#ifdef __vita__
	// GLES2 has no GL_R8/GL_RED: upload as RGBA (r, 0, 0, 1), which samples
	// the same as a red-only texture.
	uint8_t *px = xmalloc((size_t)w * h * 4);
	for (size_t i = 0; i < (size_t)w * h; i++) {
		px[i*4 + 0] = rmap ? rmap[i] : 0;
		px[i*4 + 1] = 0;
		px[i*4 + 2] = 0;
		px[i*4 + 3] = 255;
	}
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
	vita_px_set(t, px, false, VITA_PX_MAX_FILL_AREA);
	if (vita_px_cached(t))
		vita_px[t->handle].pinned = true;
	free(px);
#else
	glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, w, h, 0, GL_RED, GL_UNSIGNED_BYTE, rmap);
#endif
}

void gfx_init_texture_blank(struct texture *t, int w, int h)
{
	gfx_init_texture_with_pixels(t, w, h, NULL);
}

void gfx_copy_main_surface(struct texture *dst)
{
#ifdef __vita__
	// glCopyTexImage2D waits for the GPU and copies through the CPU (0.2-0.7s
	// at the start of each transition). Draw the copy on the GPU instead.
	gfx_init_texture_blank(dst, main_surface.w, main_surface.h);
	gfx_copy(dst, 0, 0, &main_surface, 0, 0, main_surface.w, main_surface.h);
	// A GPU draw into a fresh texture sometimes does not happen on the Vita;
	// a transition would then start from a black picture (the screen blinks
	// when a character changes expression). Check a few pixels and fall back
	// to the slow, reliable copy if they differ.
	const int w = main_surface.w, h = main_surface.h;
	const int pts[4][2] = { { w / 2, h / 2 }, { w / 4, h / 3 }, { 3 * w / 4, 2 * h / 3 }, { w / 3, 3 * h / 4 } };
	bool same = true;
	for (int i = 0; i < 4 && same; i++) {
		SDL_Color a = gfx_get_pixel(&main_surface, pts[i][0], pts[i][1]);
		SDL_Color b = gfx_get_pixel(dst, pts[i][0], pts[i][1]);
		same = a.r == b.r && a.g == b.g && a.b == b.b;
	}
	if (same)
		return;
	static int logged;
	if (logged++ < 3)
		fprintf(stderr, "vita-effect: GPU copy of the screen failed, using glCopyTexImage2D\n");
	gfx_delete_texture(dst);
	glBindFramebuffer(GL_FRAMEBUFFER, main_surface_fb);
	init_texture(dst, main_surface.w, main_surface.h);
	glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 0, 0, main_surface.w, main_surface.h, 0);
	return;
#endif
	init_texture(dst, main_surface.w, main_surface.h);
	glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 0, 0, main_surface.w, main_surface.h, 0);
}

void gfx_delete_texture(struct texture *t)
{
#ifdef __vita__
	vita_px_drop(t->handle);
	vita_fbo_drop(t->handle);
	vita_purge_guard();
#endif
	if (t->handle)
		glDeleteTextures(1, &t->handle);
	t->handle = 0;
}

GLuint gfx_set_framebuffer(GLenum target, Texture *t, int x, int y, int w, int h)
{
	GLuint fbo;
#ifdef __vita__
	if (target != GL_READ_FRAMEBUFFER)
		vita_px_drop(t->handle); // the GPU is about to change it
	vita_mark_rendered(t->handle);
	fbo = vita_fbo_bind(target, t);
	vita_fbo_depth++;
#else
	glGenFramebuffers(1, &fbo);
	glBindFramebuffer(target, fbo);
	glFramebufferTexture2D(target, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->handle, 0);
#endif
	glViewport(x, y, w, h);
#ifdef __vita__
	// GL clips drawing to the framebuffer; sceGxm does not, so a viewport
	// larger than the texture (common for glyphs) writes past it.
	glEnable(GL_SCISSOR_TEST);
	glScissor(0, 0, t->w, t->h);
#endif

	if (glCheckFramebufferStatus(target) != GL_FRAMEBUFFER_COMPLETE)
		ERROR("Incomplete framebuffer");
	return fbo;
}

void gfx_reset_framebuffer(GLenum target, GLuint fbo)
{
	glBindFramebuffer(target, main_surface_fb);
#ifdef __vita__
	glDisable(GL_SCISSOR_TEST); // the framebuffer stays in vita_fbos
	vita_fbo_depth--;
#else
	glDeleteFramebuffers(1, &fbo);
#endif
	glViewport(0, 0, sdl.w, sdl.h);
}

SDL_Color gfx_get_pixel(Texture *t, int x, int y)
{
#ifdef __vita__
	if (vita_px_cached(t) && x >= 0 && y >= 0 && x < t->w && y < t->h) {
		uint8_t *p = vita_px[t->handle].px + ((size_t)y * t->w + x) * 4;
		return (SDL_Color) { .r = p[0], .g = p[1], .b = p[2], .a = p[3] };
	}
#endif
	GLuint fbo = gfx_set_framebuffer(GL_READ_FRAMEBUFFER, t, 0, 0, t->w, t->h);

	uint8_t pixel[4];
	glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);

	gfx_reset_framebuffer(GL_READ_FRAMEBUFFER, fbo);

	return (SDL_Color) {
		.r = pixel[0],
		.g = pixel[1],
		.b = pixel[2],
		.a = pixel[3],
	};
}

void *gfx_get_pixels(Texture *t)
{
#ifdef __vita__
	if (vita_px_cached(t)) {
		void *copy = xmalloc((size_t)t->w * t->h * 4);
		memcpy(copy, vita_px[t->handle].px, (size_t)t->w * t->h * 4);
		return copy;
	}
#endif
	GLuint fbo = gfx_set_framebuffer(GL_READ_FRAMEBUFFER, t, 0, 0, t->w, t->h);
	void *pixels = xmalloc(t->w * t->h * 4);
	glReadPixels(0, 0, t->w, t->h, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
	gfx_reset_framebuffer(GL_READ_FRAMEBUFFER, fbo);
	return pixels;
}

int gfx_save_texture(Texture *t, const char *path, enum cg_type format)
{
	void *pixels = gfx_get_pixels(t);
	struct cg cg = {
		.type = ALCG_UNKNOWN,
		.metrics = {
			.w = t->w,
			.h = t->h,
			.bpp = 24,
			.has_pixel = true,
			.has_alpha = true,
			.pixel_pitch = t->w * 3,
			.alpha_pitch = 1
		},
		.pixels = pixels
	};
	FILE *fp = file_open_utf8(path, "wb");
	if (!fp) {
		WARNING("Failed to open %s: %s", display_utf0(path), strerror(errno));
		free(pixels);
		return 0;
	}
	int r = cg_write(&cg, format, fp);
	fclose(fp);
	free(pixels);
	return r;
}
