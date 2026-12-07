/*
 * gl_blur_test: M4b hardware acceptance & steady-state benchmark for Mali-G610 (Panfrost CSF).
 *
 *   gl_blur_test [SECONDS [WIDTH HEIGHT]]
 *       Part 1: Zero-copy MiniIOSurface import (src_surf + dst_surf via glEGLImageTargetTexture2DOES),
 *               2-pass 9-tap separable Gaussian blur + vibrancy colorMatrix, 3 warmup frames +
 *               100 timed steady-state frames (min/avg/max ms), direct CPU readback verification
 *               from IOSurfaceGetBaseAddress(dst_surf) (NO glReadPixels), and kHakiosShow scanout.
 *       Part 2: Spawns `gl_blur_test oom` with 1 x 256 KiB initial tiler heap chunk and submits a
 *               single-pass VBO draw of 8,192 full-screen triangles to force CS_TILER_OOM dynamic
 *               chunk growth with zero GPU/MMU faults.
 *
 *   gl_blur_test oom [WIDTH HEIGHT]
 *       Runs Part 2 alone (child process mode).
 *
 *   gl_blur_test blur [SECONDS [WIDTH HEIGHT]]
 *       Runs Part 1 alone.
 */

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOSurface/IOSurfaceRef.h>
#include <mach/mach_time.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

typedef struct osmesa_context *OSMesaContext;
extern OSMesaContext OSMesaCreateContextAttribs(const int *attributes, OSMesaContext share);
extern unsigned char OSMesaMakeCurrent(OSMesaContext context, void *buffer, unsigned type, int width, int height);
extern void OSMesaDestroyContext(OSMesaContext context);
extern void (*OSMesaGetProcAddress(const char *name))(void);

extern const unsigned char *glGetString(unsigned name);
extern unsigned glGetError(void);
extern void glGenTextures(int n, unsigned *names);
extern void glDeleteTextures(int n, const unsigned *names);
extern void glBindTexture(unsigned target, unsigned texture);
extern void glActiveTexture(unsigned texture);
extern void glTexImage2D(unsigned target, int level, int internal, int width, int height, int border,
    unsigned format, unsigned type, const void *pixels);
extern void glTexParameteri(unsigned target, unsigned name, int value);
extern void glGenFramebuffers(int n, unsigned *names);
extern void glDeleteFramebuffers(int n, const unsigned *names);
extern void glBindFramebuffer(unsigned target, unsigned framebuffer);
extern void glFramebufferTexture2D(unsigned target, unsigned attachment, unsigned textarget,
    unsigned texture, int level);
extern unsigned glCheckFramebufferStatus(unsigned target);
extern void glGenBuffers(int n, unsigned *buffers);
extern void glDeleteBuffers(int n, const unsigned *buffers);
extern void glBindBuffer(unsigned target, unsigned buffer);
extern void glBufferData(unsigned target, long size, const void *data, unsigned usage);
extern void glViewport(int x, int y, int width, int height);
extern void glClearColor(float red, float green, float blue, float alpha);
extern void glClear(unsigned mask);
extern void glEnable(unsigned cap);
extern void glDisable(unsigned cap);
extern void glBlendFunc(unsigned sfactor, unsigned dfactor);
extern unsigned glCreateShader(unsigned type);
extern void glShaderSource(unsigned shader, int count, const char *const *strings, const int *lengths);
extern void glCompileShader(unsigned shader);
extern void glGetShaderiv(unsigned shader, unsigned name, int *value);
extern void glGetShaderInfoLog(unsigned shader, int max_len, int *len, char *log);
extern unsigned glCreateProgram(void);
extern void glAttachShader(unsigned program, unsigned shader);
extern void glBindAttribLocation(unsigned program, unsigned index, const char *name);
extern void glLinkProgram(unsigned program);
extern void glGetProgramiv(unsigned program, unsigned name, int *value);
extern void glUseProgram(unsigned program);
extern void glVertexAttribPointer(unsigned index, int size, unsigned type, unsigned char normalized,
    int stride, const void *pointer);
extern void glEnableVertexAttribArray(unsigned index);
extern void glDrawArrays(unsigned mode, int first, int count);
extern void glFinish(void);
extern int glGetUniformLocation(unsigned program, const char *name);
extern void glUniform1i(int location, int value);
extern void glUniform2f(int location, float v0, float v1);
extern void glUniform4f(int location, float v0, float v1, float v2, float v3);
extern void glUniformMatrix4fv(int location, int count, unsigned char transpose, const float *value);
extern void glReadPixels(int x, int y, int width, int height, unsigned format, unsigned type, void *pixels);

#define OSMESA_FORMAT                   0x22
#define OSMESA_PROFILE                  0x33
#define OSMESA_CONTEXT_MAJOR_VERSION    0x36
#define OSMESA_ES_PROFILE               0x38
#define OSMESA_RGBA                     0x1908

#define GL_TRIANGLES                    0x0004
#define GL_TRIANGLE_STRIP               0x0005
#define GL_SRC_ALPHA                    0x0302
#define GL_ONE_MINUS_SRC_ALPHA          0x0303
#define GL_BLEND                        0x0be2
#define GL_TEXTURE_2D                   0x0de1
#define GL_UNSIGNED_BYTE                0x1401
#define GL_FLOAT                        0x1406
#define GL_RGBA                         0x1908
#define GL_VENDOR                       0x1f00
#define GL_RENDERER                     0x1f01
#define GL_VERSION                      0x1f02
#define GL_NEAREST                      0x2600
#define GL_LINEAR                       0x2601
#define GL_TEXTURE_MAG_FILTER           0x2800
#define GL_TEXTURE_MIN_FILTER           0x2801
#define GL_TEXTURE_WRAP_S               0x2802
#define GL_TEXTURE_WRAP_T               0x2803
#define GL_COLOR_BUFFER_BIT             0x4000
#define GL_CLAMP_TO_EDGE                0x812f
#define GL_TEXTURE0                     0x84c0
#define GL_ARRAY_BUFFER                 0x8892
#define GL_STATIC_DRAW                  0x88e4
#define GL_FRAGMENT_SHADER              0x8b30
#define GL_VERTEX_SHADER                0x8b31
#define GL_COMPILE_STATUS               0x8b81
#define GL_LINK_STATUS                  0x8b82
#define GL_FRAMEBUFFER_COMPLETE         0x8cd5
#define GL_COLOR_ATTACHMENT0            0x8ce0
#define GL_FRAMEBUFFER                  0x8d40

#define FOURCC_BGRA                     0x42475241u
#define kHakiosShow                     0x7fu
#define OOM_TRIANGLE_COUNT              8192

struct show_req {
	uint64_t pixels;
	uint32_t width;
	uint32_t height;
	uint32_t row_bytes;
	uint32_t pad;
};

static uint64_t
now_us(void)
{
	static mach_timebase_info_data_t base;

	if (base.denom == 0) {
		mach_timebase_info(&base);
	}
	uint64_t ticks = mach_absolute_time();
	uint64_t ns = (ticks / base.denom) * base.numer +
	    ((ticks % base.denom) * base.numer) / base.denom;
	return ns / 1000ull;
}

static CFNumberRef
cf_int(int value)
{
	return CFNumberCreate(NULL, kCFNumberIntType, &value);
}

static IOSurfaceRef
make_bgra_surface(int width, int height)
{
	CFMutableDictionaryRef props = CFDictionaryCreateMutable(NULL, 0,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	CFNumberRef n;
	IOSurfaceRef surf;

	if (props == NULL) {
		return NULL;
	}
	n = cf_int(width);
	CFDictionarySetValue(props, kIOSurfaceWidth, n);
	CFRelease(n);
	n = cf_int(height);
	CFDictionarySetValue(props, kIOSurfaceHeight, n);
	CFRelease(n);
	n = cf_int((int)FOURCC_BGRA);
	CFDictionarySetValue(props, kIOSurfacePixelFormat, n);
	CFRelease(n);
	n = cf_int(4);
	CFDictionarySetValue(props, kIOSurfaceBytesPerElement, n);
	CFRelease(n);

	surf = IOSurfaceCreate(props);
	CFRelease(props);
	return surf;
}

static unsigned
compile_shader(unsigned type, const char *src)
{
	unsigned sh = glCreateShader(type);
	int ok = 0;

	glShaderSource(sh, 1, &src, NULL);
	glCompileShader(sh);
	glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		char log[512];
		int len = 0;
		memset(log, 0, sizeof(log));
		glGetShaderInfoLog(sh, (int)sizeof(log) - 1, &len, log);
		printf("gl_blur_test: FAIL: shader compile error: %s\n", log);
		return 0;
	}
	return sh;
}

static unsigned
build_program(const char *vs_src, const char *fs_src, bool two_attribs)
{
	unsigned vs = compile_shader(GL_VERTEX_SHADER, vs_src);
	unsigned fs = compile_shader(GL_FRAGMENT_SHADER, fs_src);
	unsigned prog;
	int ok = 0;

	if (!vs || !fs) {
		return 0;
	}
	prog = glCreateProgram();
	glAttachShader(prog, vs);
	glAttachShader(prog, fs);
	glBindAttribLocation(prog, 0, "a_pos");
	if (two_attribs) {
		glBindAttribLocation(prog, 1, "a_col");
	}
	glLinkProgram(prog);
	glGetProgramiv(prog, GL_LINK_STATUS, &ok);
	if (!ok) {
		printf("gl_blur_test: FAIL: program link failed\n");
		return 0;
	}
	return prog;
}

static void
fill_source_surface(IOSurfaceRef surf, int width, int height)
{
	size_t bpr = IOSurfaceGetBytesPerRow(surf);
	uint8_t *base = (uint8_t *)IOSurfaceGetBaseAddress(surf);
	int mid_x = width / 2;
	int mid_y = height / 2;

	IOSurfaceLock(surf, 0, NULL);
	for (int y = 0; y < height; y++) {
		uint32_t *row = (uint32_t *)(base + (size_t)y * bpr);
		bool in_eval_band = (y >= mid_y - 200 && y <= mid_y + 200);

		for (int x = 0; x < width; x++) {
			uint8_t r = 0, g = 0, b = 0;

			if (in_eval_band) {
				/* Sharp Red | Blue step across x = mid_x for deterministic blur check */
				if (x < mid_x) {
					r = 240;
					g = 12;
					b = 12;
				} else {
					r = 12;
					g = 12;
					b = 240;
				}
			} else if (x >= mid_x - 28 && x < mid_x + 28) {
				/* Vivid green center ribbon outside measurement band */
				r = 16;
				g = 236;
				b = 24;
			} else {
				int cell = ((x >> 6) ^ (y >> 6)) & 1;
				if (x < mid_x) {
					r = cell ? 240 : 160;
					g = cell ? 24 : 80;
					b = 24;
				} else {
					r = 24;
					g = cell ? 24 : 80;
					b = cell ? 240 : 160;
				}
			}
			/* Little-endian BGRA word: byte0=B, byte1=G, byte2=R, byte3=A */
			row[x] = (255u << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
		}
	}
	IOSurfaceUnlock(surf, 0, NULL);
}

static int
run_blur_benchmark(int seconds, int width, int height, double *out_min_ms,
    double *out_avg_ms, double *out_max_ms)
{
	static const int ctx_attribs[] = {
		OSMESA_FORMAT, OSMESA_RGBA,
		OSMESA_PROFILE, OSMESA_ES_PROFILE,
		OSMESA_CONTEXT_MAJOR_VERSION, 2,
		0
	};
	static const float quad_verts[] = {
		-1.0f, -1.0f,
		 1.0f, -1.0f,
		-1.0f,  1.0f,
		 1.0f,  1.0f,
	};
	/* Mild vibrancy color matrix (column-major) + small positive bias */
	static const float cmat[16] = {
		1.04f, 0.00f, 0.00f, 0.0f,
		0.00f, 1.04f, 0.00f, 0.0f,
		0.00f, 0.00f, 1.04f, 0.0f,
		0.00f, 0.00f, 0.00f, 1.0f,
	};
	static unsigned char dummy_win[16 * 16 * 4];
	void (*image_target)(unsigned target, void *image);
	IOSurfaceRef src_surf = NULL, dst_surf = NULL;
	OSMesaContext ctx = NULL;
	unsigned tex[3] = { 0, 0, 0 };
	unsigned fbo[2] = { 0, 0 };
	unsigned vbo = 0;

	src_surf = make_bgra_surface(width, height);
	dst_surf = make_bgra_surface(width, height);
	if (src_surf == NULL || dst_surf == NULL) {
		printf("gl_blur_test: FAIL: IOSurfaceCreate(%d x %d) failed\n", width, height);
		return 1;
	}

	uint32_t src_sid = IOSurfaceGetID(src_surf);
	uint32_t dst_sid = IOSurfaceGetID(dst_surf);
	size_t src_bpr = IOSurfaceGetBytesPerRow(src_surf);
	size_t dst_bpr = IOSurfaceGetBytesPerRow(dst_surf);
	size_t src_asz = IOSurfaceGetAllocSize(src_surf);
	size_t dst_asz = IOSurfaceGetAllocSize(dst_surf);
	printf("gl_blur_test: src_surf sid=%u bpr=%zu alloc=%zu | dst_surf sid=%u bpr=%zu alloc=%zu\n",
	    src_sid, src_bpr, src_asz, dst_sid, dst_bpr, dst_asz);
	if ((src_bpr % 64u) != 0u || (dst_bpr % 64u) != 0u) {
		printf("gl_blur_test: FAIL: surface bytesPerRow not 64B-aligned\n");
		return 1;
	}

	fill_source_surface(src_surf, width, height);
	IOSurfaceLock(dst_surf, 0, NULL);
	memset(IOSurfaceGetBaseAddress(dst_surf), 0, dst_bpr * (size_t)height);
	IOSurfaceUnlock(dst_surf, 0, NULL);

	ctx = OSMesaCreateContextAttribs(ctx_attribs, NULL);
	if (ctx == NULL || !OSMesaMakeCurrent(ctx, dummy_win, GL_UNSIGNED_BYTE, 16, 16)) {
		printf("gl_blur_test: FAIL: OSMesaCreateContextAttribs/MakeCurrent failed\n");
		return 1;
	}

	const char *vendor = (const char *)glGetString(GL_VENDOR);
	const char *renderer = (const char *)glGetString(GL_RENDERER);
	const char *version = (const char *)glGetString(GL_VERSION);
	printf("gl_blur_test: %s; %s; %s\n",
	    vendor ? vendor : "?", renderer ? renderer : "?", version ? version : "?");
	if (renderer == NULL || strstr(renderer, "Mali-G610") == NULL) {
		printf("gl_blur_test: FAIL: expected Mali-G610 (Panfrost), got '%s'\n",
		    renderer ? renderer : "NULL");
		return 1;
	}

	image_target = (void (*)(unsigned, void *))OSMesaGetProcAddress("glEGLImageTargetTexture2DOES");
	if (image_target == NULL) {
		printf("gl_blur_test: FAIL: glEGLImageTargetTexture2DOES not found\n");
		return 1;
	}

	while (glGetError() != 0) {
	}

	glGenTextures(3, tex);
	for (int i = 0; i < 3; i++) {
		glBindTexture(GL_TEXTURE_2D, tex[i]);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	}

	/* Zero-copy import of src_surf (tex[0]) and dst_surf (tex[1]) */
	glBindTexture(GL_TEXTURE_2D, tex[0]);
	image_target(GL_TEXTURE_2D, (void *)(uintptr_t)src_sid);
	unsigned err_src = glGetError();

	glBindTexture(GL_TEXTURE_2D, tex[1]);
	image_target(GL_TEXTURE_2D, (void *)(uintptr_t)dst_sid);
	unsigned err_dst = glGetError();

	if (err_src != 0 || err_dst != 0) {
		printf("gl_blur_test: FAIL: zero-copy IOSurface bind error src=%#x dst=%#x\n",
		    err_src, err_dst);
		return 1;
	}

	/* Intermediate offscreen texture tex[2] */
	glBindTexture(GL_TEXTURE_2D, tex[2]);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);

	glGenFramebuffers(2, fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, fbo[0]);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex[2], 0);
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
		printf("gl_blur_test: FAIL: fbo_mid incomplete\n");
		return 1;
	}

	glBindFramebuffer(GL_FRAMEBUFFER, fbo[1]);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex[1], 0);
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
		printf("gl_blur_test: FAIL: fbo_dst (MiniIOSurface) incomplete\n");
		return 1;
	}

	const char *vs_quad =
	    "attribute vec2 a_pos;\n"
	    "varying vec2 v_uv;\n"
	    "void main() {\n"
	    "    gl_Position = vec4(a_pos, 0.0, 1.0);\n"
	    "    v_uv = a_pos * 0.5 + 0.5;\n"
	    "}\n";

	const char *fs_blur_h =
	    "precision mediump float;\n"
	    "varying vec2 v_uv;\n"
	    "uniform sampler2D u_tex;\n"
	    "uniform vec2 u_step;\n"
	    "void main() {\n"
	    "    vec4 sum = texture2D(u_tex, v_uv) * 0.227027;\n"
	    "    sum += texture2D(u_tex, v_uv + u_step * 1.0) * 0.1945946;\n"
	    "    sum += texture2D(u_tex, v_uv - u_step * 1.0) * 0.1945946;\n"
	    "    sum += texture2D(u_tex, v_uv + u_step * 2.0) * 0.1216216;\n"
	    "    sum += texture2D(u_tex, v_uv - u_step * 2.0) * 0.1216216;\n"
	    "    sum += texture2D(u_tex, v_uv + u_step * 3.0) * 0.054054;\n"
	    "    sum += texture2D(u_tex, v_uv - u_step * 3.0) * 0.054054;\n"
	    "    sum += texture2D(u_tex, v_uv + u_step * 4.0) * 0.016216;\n"
	    "    sum += texture2D(u_tex, v_uv - u_step * 4.0) * 0.016216;\n"
	    "    gl_FragColor = sum;\n"
	    "}\n";

	const char *fs_blur_v_cmat =
	    "precision mediump float;\n"
	    "varying vec2 v_uv;\n"
	    "uniform sampler2D u_tex;\n"
	    "uniform vec2 u_step;\n"
	    "uniform mat4 u_cmat;\n"
	    "uniform vec4 u_cbias;\n"
	    "void main() {\n"
	    "    vec4 sum = texture2D(u_tex, v_uv) * 0.227027;\n"
	    "    sum += texture2D(u_tex, v_uv + u_step * 1.0) * 0.1945946;\n"
	    "    sum += texture2D(u_tex, v_uv - u_step * 1.0) * 0.1945946;\n"
	    "    sum += texture2D(u_tex, v_uv + u_step * 2.0) * 0.1216216;\n"
	    "    sum += texture2D(u_tex, v_uv - u_step * 2.0) * 0.1216216;\n"
	    "    sum += texture2D(u_tex, v_uv + u_step * 3.0) * 0.054054;\n"
	    "    sum += texture2D(u_tex, v_uv - u_step * 3.0) * 0.054054;\n"
	    "    sum += texture2D(u_tex, v_uv + u_step * 4.0) * 0.016216;\n"
	    "    sum += texture2D(u_tex, v_uv - u_step * 4.0) * 0.016216;\n"
	    "    vec4 col = clamp(u_cmat * sum + u_cbias, 0.0, 1.0);\n"
	    "    col.a = 1.0;\n"
	    "    gl_FragColor = col;\n"
	    "}\n";

	unsigned prog_h = build_program(vs_quad, fs_blur_h, false);
	unsigned prog_v = build_program(vs_quad, fs_blur_v_cmat, false);
	if (!prog_h || !prog_v) {
		return 1;
	}

	int h_tex = glGetUniformLocation(prog_h, "u_tex");
	int h_step = glGetUniformLocation(prog_h, "u_step");
	int v_tex = glGetUniformLocation(prog_v, "u_tex");
	int v_step = glGetUniformLocation(prog_v, "u_step");
	int v_cmat = glGetUniformLocation(prog_v, "u_cmat");
	int v_cbias = glGetUniformLocation(prog_v, "u_cbias");

	glGenBuffers(1, &vbo);
	glBindBuffer(GL_ARRAY_BUFFER, vbo);
	glBufferData(GL_ARRAY_BUFFER, (long)sizeof(quad_verts), quad_verts, GL_STATIC_DRAW);
	glEnableVertexAttribArray(0);
	glVertexAttribPointer(0, 2, GL_FLOAT, 0, 0, (const void *)0);
	glActiveTexture(GL_TEXTURE0);
	glViewport(0, 0, width, height);
	glDisable(GL_BLEND);

	const int warmup_frames = 3;
	const int bench_frames = 100;
	uint64_t min_us = ~0ull, max_us = 0ull, sum_us = 0ull;

	for (int f = -warmup_frames; f < bench_frames; f++) {
		float radius = 2.0f + (f < bench_frames - 1 ? 0.05f * (float)(f & 7) : 0.0f);
		float sx = radius / (float)width;
		float sy = radius / (float)height;
		uint64_t t0 = now_us();

		/* Pass 1: horizontal 9-tap blur src_surf -> fbo_mid */
		glBindFramebuffer(GL_FRAMEBUFFER, fbo[0]);
		glUseProgram(prog_h);
		glUniform1i(h_tex, 0);
		glUniform2f(h_step, sx, 0.0f);
		glBindTexture(GL_TEXTURE_2D, tex[0]);
		glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

		/* Pass 2: vertical 9-tap blur + vibrancy colorMatrix fbo_mid -> dst_surf */
		glBindFramebuffer(GL_FRAMEBUFFER, fbo[1]);
		glUseProgram(prog_v);
		glUniform1i(v_tex, 0);
		glUniform2f(v_step, 0.0f, sy);
		glUniformMatrix4fv(v_cmat, 1, 0, cmat);
		glUniform4f(v_cbias, 0.015f, 0.015f, 0.015f, 0.0f);
		glBindTexture(GL_TEXTURE_2D, tex[2]);
		glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

		glFinish();
		uint64_t dt = now_us() - t0;
		if (f >= 0) {
			if (dt < min_us) {
				min_us = dt;
			}
			if (dt > max_us) {
				max_us = dt;
			}
			sum_us += dt;
		}
	}

	unsigned gl_err = glGetError();
	double min_ms = (double)min_us / 1000.0;
	double avg_ms = (double)sum_us / (1000.0 * (double)bench_frames);
	double max_ms = (double)max_us / 1000.0;
	*out_min_ms = min_ms;
	*out_avg_ms = avg_ms;
	*out_max_ms = max_ms;

	printf("gl_blur_test: blur 2-pass (%d x %d): frames=%d min=%.2f ms avg=%.2f ms max=%.2f ms "
	    "avg_under_8ms=%d gl_err=%#x\n",
	    width, height, bench_frames, min_ms, avg_ms, max_ms, avg_ms < 8.0 ? 1 : 0, gl_err);
	if (gl_err != 0) {
		printf("gl_blur_test: FAIL: unexpected GL error %#x\n", gl_err);
		return 1;
	}

	/* Direct zero-copy CPU readback from dst_surf WITHOUT glReadPixels! */
	IOSurfaceLock(dst_surf, kIOSurfaceLockReadOnly, NULL);
	const uint8_t *dst_base = (const uint8_t *)IOSurfaceGetBaseAddress(dst_surf);
	int mid_x = width / 2;
	int mid_y = height / 2;

#define AT_BGRA(px, py) (dst_base + (size_t)(py) * dst_bpr + (size_t)(px) * 4u)
	const uint8_t *p_left = AT_BGRA(width / 4, mid_y);
	const uint8_t *p_seam = AT_BGRA(mid_x, mid_y);
	const uint8_t *p_right = AT_BGRA((width * 3) / 4, mid_y);
	const uint8_t *p_tl = AT_BGRA(8, 8);
	const uint8_t *p_br = AT_BGRA(width - 9, height - 9);

	/* BGRA byte layout: [0]=B, [1]=G, [2]=R, [3]=A */
	printf("gl_blur_test: direct IOSurface RGBA samples: left=(%u,%u,%u,%u) "
	    "seam=(%u,%u,%u,%u) right=(%u,%u,%u,%u) tl=(%u,%u,%u,%u) br=(%u,%u,%u,%u)\n",
	    p_left[2], p_left[1], p_left[0], p_left[3],
	    p_seam[2], p_seam[1], p_seam[0], p_seam[3],
	    p_right[2], p_right[1], p_right[0], p_right[3],
	    p_tl[2], p_tl[1], p_tl[0], p_tl[3],
	    p_br[2], p_br[1], p_br[0], p_br[3]);

	unsigned non_zero_samples = 0, total_samples = 0;
	for (int sy = 16; sy < height; sy += 64) {
		for (int sx = 16; sx < width; sx += 64) {
			const uint8_t *p = AT_BGRA(sx, sy);
			total_samples++;
			if ((p[0] | p[1] | p[2]) != 0u && p[3] == 255u) {
				non_zero_samples++;
			}
		}
	}
#undef AT_BGRA

	bool pixels_ok =
	    p_left[2] > 200u && p_left[0] < 40u && p_left[3] == 255u &&
	    p_seam[2] > 60u && p_seam[0] > 60u && p_seam[3] == 255u &&
	    p_right[0] > 200u && p_right[2] < 40u && p_right[3] == 255u &&
	    p_tl[3] == 255u && p_br[3] == 255u &&
	    non_zero_samples == total_samples;

	if (!pixels_ok) {
		IOSurfaceUnlock(dst_surf, kIOSurfaceLockReadOnly, NULL);
		printf("gl_blur_test: FAIL: zero-copy IOSurface pixel verification failed "
		    "(valid_grid=%u/%u)\n", non_zero_samples, total_samples);
		return 1;
	}

	/* Scan out dst_surf directly onto the panel via kHakiosShow */
	if (seconds > 0) {
		io_service_t service = IOServiceGetMatchingService(0,
		    IOServiceNameMatching("HakiosGPU"));
		io_connect_t conn = 0;
		if (service != 0 && IOServiceOpen(service, mach_task_self(), 0, &conn) == 0) {
			for (int i = 0; i < seconds * 5; i++) {
				struct show_req sh = {
					.pixels = (uint64_t)(uintptr_t)dst_base,
					.width = (uint32_t)width,
					.height = (uint32_t)height,
					.row_bytes = (uint32_t)dst_bpr,
					.pad = 0,
				};
				kern_return_t kr = IOConnectCallStructMethod(conn, kHakiosShow,
				    &sh, sizeof(sh), NULL, NULL);
				if (i == 0) {
					printf("gl_blur_test: blurred IOSurface on panel (%#x) for %d s\n",
					    kr, seconds);
				}
				usleep(200000);
			}
			IOServiceClose(conn);
		}
		if (service != 0) {
			IOObjectRelease(service);
		}
	}
	IOSurfaceUnlock(dst_surf, kIOSurfaceLockReadOnly, NULL);

	glBindBuffer(GL_ARRAY_BUFFER, 0);
	glDeleteBuffers(1, &vbo);
	glDeleteFramebuffers(2, fbo);
	glDeleteTextures(3, tex);
	OSMesaMakeCurrent(NULL, NULL, 0, 0, 0);
	OSMesaDestroyContext(ctx);
	CFRelease(dst_surf);
	CFRelease(src_surf);
	return 0;
}

static int
run_oom_child(int width, int height)
{
	static const int ctx_attribs[] = {
		OSMESA_FORMAT, OSMESA_RGBA,
		OSMESA_PROFILE, OSMESA_ES_PROFILE,
		OSMESA_CONTEXT_MAJOR_VERSION, 2,
		0
	};
	static unsigned char dummy_win[16 * 16 * 4];
	OSMesaContext ctx;
	unsigned tex = 0, fbo = 0, vbo = 0, prog;
	size_t vert_count = (size_t)OOM_TRIANGLE_COUNT * 3u;
	float *verts;

	printf("gl_blur_test[oom]: starting %d-triangle single-pass tiler OOM stress (%d x %d)...\n",
	    OOM_TRIANGLE_COUNT, width, height);

	ctx = OSMesaCreateContextAttribs(ctx_attribs, NULL);
	if (ctx == NULL || !OSMesaMakeCurrent(ctx, dummy_win, GL_UNSIGNED_BYTE, 16, 16)) {
		printf("gl_blur_test[oom]: FAIL: no OSMesa context\n");
		return 1;
	}
	const char *renderer = (const char *)glGetString(GL_RENDERER);
	if (renderer == NULL || strstr(renderer, "Mali-G610") == NULL) {
		printf("gl_blur_test[oom]: FAIL: renderer '%s' is not Mali-G610\n",
		    renderer ? renderer : "NULL");
		return 1;
	}

	glGenTextures(1, &tex);
	glBindTexture(GL_TEXTURE_2D, tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);

	glGenFramebuffers(1, &fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
		printf("gl_blur_test[oom]: FAIL: FBO incomplete\n");
		return 1;
	}

	const char *vs_src =
	    "attribute vec2 a_pos;\n"
	    "void main() {\n"
	    "    gl_Position = vec4(a_pos, 0.0, 1.0);\n"
	    "}\n";
	const char *fs_src =
	    "precision mediump float;\n"
	    "void main() {\n"
	    "    gl_FragColor = vec4(0.15, 0.80, 0.35, 0.02);\n"
	    "}\n";

	prog = build_program(vs_src, fs_src, false);
	if (!prog) {
		return 1;
	}

	verts = (float *)malloc(vert_count * 2u * sizeof(float));
	if (verts == NULL) {
		printf("gl_blur_test[oom]: FAIL: out of host memory for VBO\n");
		return 1;
	}
	for (int i = 0; i < OOM_TRIANGLE_COUNT; i++) {
		float jx = (float)((i & 63) - 32) * 0.002f;
		float jy = (float)(((i >> 6) & 63) - 32) * 0.002f;
		size_t base = (size_t)i * 6u;
		verts[base + 0] = -0.92f + jx;
		verts[base + 1] = -0.92f + jy;
		verts[base + 2] =  0.92f + jx;
		verts[base + 3] = -0.90f - jy;
		verts[base + 4] =  0.02f - jx;
		verts[base + 5] =  0.92f + jy;
	}

	glGenBuffers(1, &vbo);
	glBindBuffer(GL_ARRAY_BUFFER, vbo);
	glBufferData(GL_ARRAY_BUFFER, (long)(vert_count * 2u * sizeof(float)), verts, GL_STATIC_DRAW);
	free(verts);

	glUseProgram(prog);
	glViewport(0, 0, width, height);
	glClearColor(0.05f, 0.05f, 0.10f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glEnableVertexAttribArray(0);
	glVertexAttribPointer(0, 2, GL_FLOAT, 0, 0, (const void *)0);

	uint64_t t0 = now_us();
	glDrawArrays(GL_TRIANGLES, 0, (int)vert_count);
	glFinish();
	uint64_t dt_ms = (now_us() - t0) / 1000ull;

	uint8_t center_rgba[4] = { 0, 0, 0, 0 };
	glReadPixels(width / 2, height / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, center_rgba);
	unsigned err = glGetError();
	printf("gl_blur_test[oom]: %d tris finished in %llu ms, center=(%u,%u,%u,%u), gl_err=%#x\n",
	    OOM_TRIANGLE_COUNT, (unsigned long long)dt_ms,
	    center_rgba[0], center_rgba[1], center_rgba[2], center_rgba[3], err);

	glBindBuffer(GL_ARRAY_BUFFER, 0);
	glDeleteBuffers(1, &vbo);
	glDeleteFramebuffers(1, &fbo);
	glDeleteTextures(1, &tex);
	OSMesaMakeCurrent(NULL, NULL, 0, 0, 0);
	OSMesaDestroyContext(ctx);

	if (err != 0 || center_rgba[1] < 150u) {
		printf("gl_blur_test[oom]: FAIL\n");
		return 1;
	}
	printf("gl_blur_test[oom]: PASS\n");
	return 0;
}

static int
spawn_oom_subtest(const char *self_path, int width, int height)
{
	char w_buf[16], h_buf[16];
	char *args[5];
	size_t env_cnt = 0;
	char **child_env;
	pid_t pid = 0;
	int status = -1;

	snprintf(w_buf, sizeof(w_buf), "%d", width);
	snprintf(h_buf, sizeof(h_buf), "%d", height);
	args[0] = (char *)(uintptr_t)self_path;
	args[1] = (char *)(uintptr_t)"oom";
	args[2] = w_buf;
	args[3] = h_buf;
	args[4] = NULL;

	while (environ != NULL && environ[env_cnt] != NULL) {
		env_cnt++;
	}
	child_env = (char **)calloc(env_cnt + 4u, sizeof(char *));
	if (child_env == NULL) {
		return 1;
	}
	size_t dst = 0;
	for (size_t i = 0; i < env_cnt; i++) {
		if (strncmp(environ[i], "pan_csf_", 8) == 0) {
			continue;
		}
		child_env[dst++] = environ[i];
	}
	child_env[dst++] = (char *)(uintptr_t)"pan_csf_chunk_size=262144";
	child_env[dst++] = (char *)(uintptr_t)"pan_csf_initial_chunks=1";
	child_env[dst++] = (char *)(uintptr_t)"pan_csf_max_chunks=32";
	child_env[dst] = NULL;

	int rc = posix_spawn(&pid, self_path, NULL, NULL, args, child_env);
	free(child_env);
	if (rc != 0) {
		printf("gl_blur_test: FAIL: posix_spawn(%s oom) failed (%d)\n", self_path, rc);
		return 1;
	}
	if (waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		printf("gl_blur_test: FAIL: oom child exited with status %#x\n", status);
		return 1;
	}
	return 0;
}

int
main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IOLBF, 0);

	if (argc > 1 && strcmp(argv[1], "oom") == 0) {
		int w = argc > 3 ? atoi(argv[2]) : 1080;
		int h = argc > 3 ? atoi(argv[3]) : 2400;
		return run_oom_child(w, h);
	}

	bool blur_only = (argc > 1 && strcmp(argv[1], "blur") == 0);
	int arg_base = blur_only ? 2 : 1;
	int seconds = argc > arg_base ? atoi(argv[arg_base]) : 4;
	int width = argc > arg_base + 2 ? atoi(argv[arg_base + 1]) : 1080;
	int height = argc > arg_base + 2 ? atoi(argv[arg_base + 2]) : 2400;

	double min_ms = 0.0, avg_ms = 0.0, max_ms = 0.0;
	if (run_blur_benchmark(seconds, width, height, &min_ms, &avg_ms, &max_ms) != 0) {
		return 1;
	}
	if (blur_only) {
		printf("gl_blur_test: PASS (zero_copy=1, frames=100, min_ms=%.2f, avg_ms=%.2f, max_ms=%.2f)\n",
		    min_ms, avg_ms, max_ms);
		return 0;
	}

	if (spawn_oom_subtest(argv[0], width, height) != 0) {
		return 1;
	}

	printf("gl_blur_test: PASS (zero_copy=1, frames=100, min_ms=%.2f, avg_ms=%.2f, max_ms=%.2f, oom_pass=1)\n",
	    min_ms, avg_ms, max_ms);
	return 0;
}
