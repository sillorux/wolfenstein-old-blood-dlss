// Finds the frame's passes, camera and jitter, runs DLSS before the grade pass, and draws the menu.
#define NOMINMAX
#define ImTextureID ImU64
#include "host.h"
#include "version.h"
#include "bridge.h"
#include <cstring>
#include <algorithm>
#include <d3d11.h>
#include <shlobj.h>
#include <d3dcompiler.h>
#include <GL/gl.h>
#include <wrl/client.h>
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_helpers.h>
#include <unordered_map>
#include <atomic>
#include <cstdio>
#include <thread>
#include <vector>
#include <string>
#include <unordered_set>
#include <algorithm>
#include <cmath>

using namespace reshade::api;
using reshade::addon_event;

namespace {
const tob::Host *g_host = nullptr;
std::wstring g_ini;
FILE *g_logfile = nullptr;

bool g_hotkeys = true;
// Jitter (on while DLAA is on): fractional viewport offset on scene geometry draws.
bool g_dlaa = false, g_no_dof = false;
float g_sharpness = 0.5f;
float g_edge = 0.0f; // edge smoothing after DLSS
// Super Resolution: the engine's own resolution scale (rs_* variables, as in The Evil Within).
struct QualityMode { const char *name; float scale; };
constexpr QualityMode kQualityModes[] = { { "DLAA (100%)", 1.0f }, { "Quality (67%)", 0.667f }, { "Balanced (58%)", 0.58f },
	{ "Performance (50%)", 0.5f }, { "Ultra performance (33%)", 0.333f } };
constexpr int kQualityCount = sizeof(kQualityModes) / sizeof(kQualityModes[0]);
int g_quality = 0;
constexpr unsigned kModels[] = { 0, 5, 6, 10, 11, 12, 13 };
constexpr int kModelCount = sizeof(kModels) / sizeof(kModels[0]);
constexpr char kModelNames[] = "Default (DLSS decides)\0E (deprecated)\0F (deprecated)\0J\0K\0L\0M\0";
unsigned g_model = 0;
constexpr float g_jitter_strength = 1.0f; // pixels, peak to peak: what DLSS requires, so not a setting
int g_hands_distance = 0; // world units; motion is zero closer than this (first-person hands), 0 = off

void log(const char *fmt, ...)
{
	if (!g_logfile) return;
	SYSTEMTIME now; GetLocalTime(&now); fprintf(g_logfile, "%02u:%02u:%02u ", now.wHour, now.wMinute, now.wSecond);
	va_list args; va_start(args, fmt);
	vfprintf(g_logfile, fmt, args); fputc('\n', g_logfile); fflush(g_logfile);
	va_end(args);
}
int read_int(const wchar_t *key, int fallback) { return GetPrivateProfileIntW(L"DLSS", key, fallback, g_ini.c_str()); }
void write_int(const wchar_t *key, int value) { WritePrivateProfileStringW(L"DLSS", key, std::to_wstring(value).c_str(), g_ini.c_str()); }
namespace objmotion { extern bool enabled; }
namespace pool { extern bool fix; }
void save() { write_int(L"Dlaa", g_dlaa); write_int(L"NoDof", g_no_dof); write_int(L"ObjectMotion", objmotion::enabled); write_int(L"SharpHundredths", int(g_sharpness * 100.0f + 0.5f)); write_int(L"EdgeHundredths", int(g_edge * 100.0f + 0.5f)); write_int(L"BigTexturePool", pool::fix); write_int(L"Quality", g_quality); write_int(L"Model", int(g_model)); write_int(L"Hotkeys", g_hotkeys);
}

#include "cvar.h"
#include "pool.h"
#include "interop.h"
#include "dlss.h"
#include "objmotion.h"
// Never destroyed: a static destructor would release Direct3D while Windows is unloading DLLs.
dlss::Engine &g_engine = *new dlss::Engine;
std::atomic<bool> g_in_engine = false, g_closing = false; // a DLSS run is in progress; the game is quitting
uint64_t g_dlaa_done = 0, g_grade_frame = 0; // frame in which the grade pass was reached: nothing after it is jittered


// ---- Pipeline classes and camera matrices -------------------------------------------------------
// scene_vs: the vertex shader reads in_Normal (world meshes). ssr: the SSR pass (fragment shader
// c038e9ce) receives the world-to-clip rows as _fa_[8..11] = words 32..47 of its uniform block.
// Old Blood has three versions of the grade pass (postprocess: plain, RADIAL_BLUR_HQ, RADIAL_BLUR_LQ) and
// switches between them in play, so it is recognised by what it samples, not by one hash. Checked against
// all 476 programs in the game's data: only those three match. The constants the add-on changes are read
// from each shader's text, because their slots differ between versions.
struct PipeClass { bool video = false, scene_vs = false, ssr = false, grade = false, final_copy = false; uint32_t vs = 0, fs = 0; int vt_index = -1, vt_component = 0;
	int window_slot = -1, dof_slot = -1, sss_slot = -1, scale_slot = -1; };
int slot_after(const std::string &text, const char *pattern)
{
	const size_t at = text.find(pattern);
	return at == std::string::npos ? -1 : atoi(text.c_str() + at + strlen(pattern));
}
std::mutex g_class_mutex;
std::unordered_map<uint64_t, PipeClass> g_classes;
PipeClass classify(uint64_t pipe)
{
	{
		const std::lock_guard lock(g_class_mutex);
		auto it = g_classes.find(pipe);
		if (it != g_classes.end()) return it->second;
	}
	PipeClass c;
	{
		const std::lock_guard lock(g_host->metadata->mutex);
		auto it = g_host->metadata->programs.find(pipe);
		if (it == g_host->metadata->programs.end()) return c; // not known yet: do not cache
		// Any vertex shader that transforms by matrices (meshes, particles, light volumes). Full-screen
		// shaders just pass in_Position through.
		c.scene_vs = it->second.source[1].find("_va_[") != std::string::npos;
		c.ssr = it->second.hash[5] == 0xc038e9ce;
		c.final_copy = it->second.hash[5] == 0x419dac37; // scales the render area up to the back buffer
		c.vs = it->second.hash[1]; c.fs = it->second.hash[5];
		// Virtual texture sampling takes its LOD from screen derivatives times widthInTexels.
		const std::string &fs_source = it->second.source[5];
		const auto has = [&](const char *sampler) { return fs_source.find(std::string("uniform sampler2D ") + sampler + ";") != std::string::npos; };
		c.video = has("samp_binkcr") && has("samp_binkcb");
		c.grade = has("samp_viewcolormap") && has("samp_viewdepthmap") && has("samp_glaremap") && has("samp_dynamiccc");
		if (c.grade)
		{
			c.window_slot = slot_after(fs_source, "windowTexCoord = screenPosToTexcoord( gl_FragCoord.xy, _fa_[");
			c.dof_slot = slot_after(fs_source, "blurMip = ( dof * _fa_[");
			c.scale_slot = slot_after(fs_source, "final = final * _fa_[");
			log("grade pass version %08x: window slot %d, blur slot %d", it->second.hash[5], c.window_slot, c.dof_slot);
		}
		c.sss_slot = slot_after(fs_source, "vec2 sssStep = _fa_["); // skin, eyes and skin decals
		const size_t at = fs_source.find("widthInTexels = _fa_[");
		if (at != std::string::npos)
		{
			const char *p = fs_source.c_str() + at + 21;
			c.vt_index = atoi(p);
			const char *dot = strchr(p, '.');
			if (dot) c.vt_component = dot[1] == 'x' ? 0 : dot[1] == 'y' ? 1 : dot[1] == 'z' ? 2 : 3;
		}
	}
	const std::lock_guard lock(g_class_mutex);
	g_classes[pipe] = c;
	return c;
}
float g_vp_cur[16] = {}, g_vp_prev[16] = {}, g_inv_cur[16] = {};
// The shader gets one combined matrix and an identity "previous": world positions are thousands of
// units from the origin, and going through them in float made motion jump by tenths of a pixel.
float g_reproj[16] = {};
constexpr float kIdentity[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
// Screen uv and window depth of this frame to last frame's clip space. The game's own inverse matrix
// is not the exact inverse of its world-to-clip matrix: both are rounded to float with translations
// of thousands of units, and their round trip was off by up to 0.13 px sideways (at 1280 px, 16000
// units from the origin), a different amount each frame, which blurred everything. So invert the
// world-to-clip matrix here, in double.
const float *reprojection()
{
	double a[4][8] = {};
	for (int r = 0; r < 4; ++r) { for (int c = 0; c < 4; ++c) a[r][c] = g_vp_cur[r * 4 + c]; a[r][4 + r] = 1.0; }
	for (int c = 0; c < 4; ++c)
	{
		int pivot = c;
		for (int r = c + 1; r < 4; ++r) if (std::abs(a[r][c]) > std::abs(a[pivot][c])) pivot = r;
		if (std::abs(a[pivot][c]) < 1e-12) return g_reproj; // not invertible: keep the last one
		if (pivot != c) for (int k = 0; k < 8; ++k) std::swap(a[c][k], a[pivot][k]);
		const double scale = 1.0 / a[c][c];
		for (int k = 0; k < 8; ++k) a[c][k] *= scale;
		for (int r = 0; r < 4; ++r) if (r != c) { const double f = a[r][c]; if (f != 0.0) for (int k = 0; k < 8; ++k) a[r][k] -= f * a[c][k]; }
	}
	for (int r = 0; r < 4; ++r)
	{
		double m[4] = {};
		for (int c = 0; c < 4; ++c) for (int k = 0; k < 4; ++k) m[c] += double(g_vp_prev[r * 4 + k]) * a[k][4 + c];
		// (uv, depth, 1) to normalized device coordinates is 2x - 1 on the first three.
		for (int c = 0; c < 3; ++c) g_reproj[r * 4 + c] = float(2.0 * m[c]);
		g_reproj[r * 4 + 3] = float(m[3] - m[0] - m[1] - m[2]);
	}
	return g_reproj;
}
bool g_vp_valid = false, g_vp_prev_valid = false;
unsigned g_vp_updates = 0;
float g_jx = 0.0f, g_jy = 0.0f;
// Render area (lower-left of the scene targets): the grade pass's viewport. Equal to the target size
// unless the engine's resolution scale is on.
uint32_t g_render_w = 0, g_render_h = 0;
// Set while the add-on draws through GL itself (DLSS inputs, replays): ReShade reports those draws too.
bool g_in_replay = false;
bool g_rs_written_flag = false; // the engine scale is ours and below 1
constexpr float kUnitScale[2] = { 1.0f, 1.0f }; // reprojection() takes plain screen uv
unsigned g_jitter_frame = 0;

float halton(unsigned index, unsigned base)
{
	float f = 1.0f, r = 0.0f;
	for (; index; index /= base) { f /= base; r += f * (index % base); }
	return r;
}

uint32_t g_frame = 0;
thread_local uint64_t t_pipe = 0, t_rtv0 = 0, t_dsv = 0;
thread_local viewport t_vp = {};
thread_local uint32_t t_rt_w = 0, t_rt_h = 0, t_ds_w = 0, t_ds_h = 0;
uint32_t g_scene_w = 0, g_scene_h = 0; // size of the image DLSS works on, taken at the grade pass
thread_local bool t_jittered = false, t_in_viewport = false;
thread_local unsigned t_jitter_frame = 0;

bool g_gl_loaded = false;
unsigned g_jittered_draws = 0, g_jittered_last = 0;
void count_jittered() { if (t_jittered) ++g_jittered_draws; }
bool g_f8_down = false;

// Vertex array state binds as an input-assembler pipeline (handle tag 0x8074); only shader programs count.
void bind_pipeline(command_list *, pipeline_stage stages, pipeline handle)
{
	constexpr uint32_t shader_stages = (uint32_t)pipeline_stage::vertex_shader | (uint32_t)pipeline_stage::pixel_shader | (uint32_t)pipeline_stage::compute_shader;
	if ((uint32_t)stages & shader_stages) t_pipe = handle.handle;
}
void bind_viewports(command_list *, uint32_t first, uint32_t count, const viewport *vp)
{
	if (t_in_viewport) return; // our own jittered viewport
	if (count && first == 0) { t_vp = vp[0]; t_jittered = false; } // the game set the real state
}
void bind_targets(command_list *cmd, uint32_t count, const resource_view *rtvs, resource_view dsv)
{
	t_rtv0 = count ? rtvs[0].handle : 0; t_dsv = dsv.handle; t_rt_w = t_rt_h = t_ds_w = t_ds_h = 0;
	if (t_rtv0) bridge_view_size(cmd, t_rtv0, &t_rt_w, &t_rt_h);
	if (t_dsv) bridge_view_size(cmd, t_dsv, &t_ds_w, &t_ds_h);
}

// The GL texture bound to a named sampler of the current program, read from the render thread's GL state.
GLuint bound_texture(uint64_t pipe, const char *name)
{
	if (!g_gl_loaded) { g_gl_loaded = interop::load_functions(log); if (!g_gl_loaded) return 0; }
	const GLuint program = GLuint(pipe & 0xffffffff);
	const GLint location = interop::glGetUniformLocation(program, name);
	if (location < 0) return 0;
	GLint unit = -1; interop::glGetUniformiv(program, location, &unit);
	if (unit < 0 || unit > 31) return 0;
	GLint active = 0; glGetIntegerv(interop::GL_ACTIVE_TEXTURE_, &active);
	interop::glActiveTexture(interop::GL_TEXTURE0_ + unit);
	GLint texture = 0; glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
	interop::glActiveTexture(active);
	return GLuint(texture);
}

// Catches a crash inside the DLAA code: logs where, and turns DLAA off so the game keeps running.
int log_fault(EXCEPTION_POINTERS *info)
{
	HMODULE module = nullptr; wchar_t name[MAX_PATH] = L"?";
	GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
		static_cast<LPCWSTR>(info->ExceptionRecord->ExceptionAddress), &module);
	if (module) GetModuleFileNameW(module, name, MAX_PATH);
	log("FAULT code=%08lx address=%p offset=0x%llx module=%ls", info->ExceptionRecord->ExceptionCode, info->ExceptionRecord->ExceptionAddress,
		(unsigned long long)(reinterpret_cast<uintptr_t>(info->ExceptionRecord->ExceptionAddress) - reinterpret_cast<uintptr_t>(module)), name);
	if (info->ExceptionRecord->NumberParameters >= 2 && info->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION)
		log("FAULT access violation: %s address %p", info->ExceptionRecord->ExceptionInformation[0] ? "write" : "read", (void *)info->ExceptionRecord->ExceptionInformation[1]);
	return EXCEPTION_EXECUTE_HANDLER;
}
bool guarded_init()
{
	__try { return g_engine.init(g_host->dir, log); }
	__except (log_fault(GetExceptionInformation())) { g_dlaa = false; return false; }
}
bool guarded_run(GLuint color, GLuint depth, const float jitter[2])
{
	__try { return g_engine.run(color, depth, t_rt_w, t_rt_h, t_rt_w, t_rt_h, kUnitScale, reprojection(), kIdentity, jitter, g_frame, false, g_sharpness, color); }
	__except (log_fault(GetExceptionInformation())) { g_dlaa = false; g_engine.failed = true; return false; }
}

// Reads the grade's brightness multiplier for this frame.
void read_display_scale()
{
	const PipeClass c = classify(t_pipe); const GLuint program = GLuint(t_pipe & 0xffffffff);
	GLfloat v[4] = { 1, 1, 1, 1 };
	char name[16]; snprintf(name, sizeof name, "_fa_[%d]", c.scale_slot);
	const GLint location = c.scale_slot >= 0 ? interop::glGetUniformLocation(program, name) : -1;
	if (location >= 0) interop::glGetUniformfv(program, location, v);
	static float told[3] = {};
	bool news = false;
	for (int i = 0; i < 3; ++i)
	{
		// Below 1 (fades) nothing clips; the division at the end needs a sane number.
		g_engine.display_scale[i] = std::isfinite(v[i]) ? std::clamp(v[i], 1.0f, 16.0f) : 1.0f;
		news |= std::abs(told[i] - v[i]) > 0.25f;
	}
	static int lines = 0;
	if (news && lines < 40) { ++lines; for (int i = 0; i < 3; ++i) told[i] = v[i]; log("screen scale %g %g %g", v[0], v[1], v[2]); }
	g_engine.edge_strength = g_edge;
}

// Runs once per frame, just before the game's grade pass reads the scene colour.
void maybe_dlaa()
{
	if (g_dlaa && classify(t_pipe).grade) { g_grade_frame = g_frame; g_scene_w = t_rt_w; g_scene_h = t_rt_h; g_render_w = uint32_t(t_vp.width + 0.5f); g_render_h = uint32_t(t_vp.height + 0.5f); }
	if (!g_dlaa || g_dlaa_done == g_frame || !g_vp_valid || !g_vp_prev_valid || !classify(t_pipe).grade) return;
	g_dlaa_done = g_frame;
	if (g_quality != 0) return; // Super Resolution runs at the final copy (sr_final_copy)
	if (!g_gl_loaded) g_gl_loaded = interop::load_functions(log); // the GL entry points belong to this core copy
	if (!g_gl_loaded) { g_dlaa = false; return; }
	if (!g_engine.ready && !g_engine.failed) guarded_init();
	if (!g_engine.ready) return;
	const GLuint color = bound_texture(t_pipe, "samp_viewcolormap"), depth = bound_texture(t_pipe, "samp_viewdepthmap");
	if (!color || !depth || !t_rt_w || !t_rt_h)
	{
		static bool told = false;
		if (!told) { told = true; log("grade pass inputs missing: colour texture %u, depth texture %u, target %ux%u", color, depth, t_rt_w, t_rt_h); }
		return;
	}
	// Menus, loading screens and the first frame have no jittered draws: telling DLSS otherwise smears them.
	const bool moved = g_jittered_draws > 0;
	const float jitter[2] = { moved ? g_jx : 0.0f, moved ? g_jy : 0.0f };
	g_in_engine = true; read_display_scale();
	if (!g_closing) { g_in_replay = true; guarded_run(color, depth, jitter); g_in_replay = false; }
	g_in_engine = false;
}

// Super Resolution. The engine renders the scene into the lower-left render area of its targets and
// runs its post chain there. At the grade pass (a8439887) DLSS upscales the clean, ungraded render
// area to the output size; the add-on then draws the grade once more at full size into its own
// texture, with the grade's render-area inputs (depth, glare, distortion) stretched to full layout
// and the two uniforms the engine scales put back (_fa_[1] window scale, _fa_[10].x blur size). The
// game's own grade still runs at render size, so the chain after it (exposure, haze) is unchanged.
// The haze flare (0088d2b1) is added to the full-size image the same way, and the final copy
// (419dac37) shows the full-size image instead of scaling up the render area.
struct OwnTex { GLuint tex = 0; GLint w = 0, h = 0, format = 0; };
OwnTex g_full_color, g_full_graded;           // DLSS output (with mips: the grade blurs with them); graded
std::unordered_map<GLuint, OwnTex> g_stretched; // full-layout copies of render-area textures, by source
GLuint g_fbo_a = 0, g_fbo_b = 0;
uint64_t g_sr_frame = 0, g_sr_graded_frame = 0;
int g_sr_debug = 0; // 1: show the DLSS output without the grade

GLuint g_tri_vbo = 0, g_tri_vao[16] = {};


bool sr_active() { return g_dlaa && g_quality != 0 && g_rs_written_flag; }
bool own_texture(OwnTex &t, GLint w, GLint h, GLint format, bool mips)
{
	if (t.tex && t.w == w && t.h == h && t.format == format) return true;
	if (t.tex) glDeleteTextures(1, &t.tex);
	GLint levels = 1;
	if (mips) for (GLint m = (std::max)(w, h); m > 1; m >>= 1) ++levels;
	interop::glCreateTextures(GL_TEXTURE_2D, 1, &t.tex);
	interop::glTextureStorage2D(t.tex, levels, GLenum(format), w, h);
	t.w = w; t.h = h; t.format = format;
	return t.tex != 0;
}
bool is_depth_format(GLint f) { return f == 0x88F0 || f == 0x81A5 || f == 0x81A6 || f == 0x81A7 || f == 0x8CAC || f == 0x8CAD || f == 0x1902; }
// Full-layout copy of a texture whose lower-left (fraction of its size) holds the render area.
GLuint stretched(GLuint source)
{
	if (!source) return 0;
	GLint w = 0, h = 0, format = 0;
	interop::glGetTextureLevelParameteriv(source, 0, GL_TEXTURE_WIDTH, &w);
	interop::glGetTextureLevelParameteriv(source, 0, GL_TEXTURE_HEIGHT, &h);
	interop::glGetTextureLevelParameteriv(source, 0, 0x1003 /* GL_TEXTURE_INTERNAL_FORMAT */, &format);
	if (w <= 0 || h <= 0 || !g_scene_w || !g_scene_h) return 0;
	OwnTex &t = g_stretched[source];
	if (!own_texture(t, w, h, format, false)) return 0;
	const GLint sw = (std::max)(1, GLint(std::lround(double(w) * g_render_w / g_scene_w)));
	const GLint sh = (std::max)(1, GLint(std::lround(double(h) * g_render_h / g_scene_h)));
	const bool depth = is_depth_format(format);
	const GLenum attachment = depth ? (format == 0x88F0 || format == 0x8CAD ? 0x821A /* DEPTH_STENCIL */ : 0x8D00 /* DEPTH */) : interop::GL_COLOR_ATTACHMENT0_;
	interop::glNamedFramebufferTexture(g_fbo_a, attachment, source, 0);
	interop::glNamedFramebufferTexture(g_fbo_b, attachment, t.tex, 0);
	// Blits obey the scissor test, and the game reaches the grade with the scissor on the render area:
	// the depth outside it stayed 0 (touching the camera) and depth of field blurred all of it.
	const GLboolean scissor = glIsEnabled(interop::GL_SCISSOR_TEST_);
	glDisable(interop::GL_SCISSOR_TEST_);
	interop::glBlitNamedFramebuffer(g_fbo_a, g_fbo_b, 0, 0, sw, sh, 0, 0, w, h, depth ? GL_DEPTH_BUFFER_BIT : GL_COLOR_BUFFER_BIT, depth ? GL_NEAREST : GL_LINEAR);
	if (scissor) glEnable(interop::GL_SCISSOR_TEST_);
	interop::glNamedFramebufferTexture(g_fbo_a, attachment, 0, 0);
	interop::glNamedFramebufferTexture(g_fbo_b, attachment, 0, 0);
	return t.tex;
}

// Swaps textures and uniforms of the bound program for one replayed draw and puts them back.
struct Replay {
	GLuint program;
	struct Unit { GLint unit; GLint old; };
	std::vector<Unit> units;
	struct Uniform { GLint location; GLfloat old[4]; };
	std::vector<Uniform> uniforms;
	explicit Replay(GLuint p) : program(p) {}
	void texture(const char *sampler, GLuint tex)
	{
		const GLint location = interop::glGetUniformLocation(program, sampler);
		if (location < 0 || !tex) return;
		GLint unit = -1; interop::glGetUniformiv(program, location, &unit);
		if (unit < 0 || unit > 31) return;
		interop::glActiveTexture(interop::GL_TEXTURE0_ + unit);
		GLint old = 0; glGetIntegerv(GL_TEXTURE_BINDING_2D, &old);
		glBindTexture(GL_TEXTURE_2D, tex);
		units.push_back({ unit, old });
	}
	// Reads _fa_[index], lets edit change it, uploads it.
	template <typename F> void uniform(int index, F edit)
	{
		char name[16]; snprintf(name, sizeof name, "_fa_[%d]", index);
		const GLint location = interop::glGetUniformLocation(program, name);
		if (location < 0) return;
		Uniform u{ location, {} };
		interop::glGetUniformfv(program, location, u.old);
		GLfloat v[4] = { u.old[0], u.old[1], u.old[2], u.old[3] };
		edit(v);
		interop::glUniform4fv(location, 1, v);
		uniforms.push_back(u);
	}
	~Replay()
	{
		for (auto it = units.rbegin(); it != units.rend(); ++it) { interop::glActiveTexture(interop::GL_TEXTURE0_ + it->unit); glBindTexture(GL_TEXTURE_2D, GLuint(it->old)); }
		for (const auto &u : uniforms) interop::glUniform4fv(u.location, 1, u.old);
	}
};

// Draws the bound draw call again into g_full_graded at full size.
template <typename F> void replay_full(command_list *cmd, uint32_t count, uint32_t first, int32_t vertex_offset, bool indexed, F setup)
{
	GLint draw_fbo = 0, active = 0; GLfloat viewport[4];
	glGetIntegerv(interop::GL_DRAW_FRAMEBUFFER_BINDING_, &draw_fbo);
	glGetIntegerv(interop::GL_ACTIVE_TEXTURE_, &active);
	interop::glGetFloati_v(interop::GL_VIEWPORT_, 0, viewport);
	const GLboolean scissor = glIsEnabled(interop::GL_SCISSOR_TEST_);
	{
		Replay r(GLuint(t_pipe & 0xffffffff));
		setup(r);
		interop::glNamedFramebufferTexture(g_fbo_b, interop::GL_COLOR_ATTACHMENT0_, g_full_graded.tex, 0);
		interop::glBindFramebuffer(interop::GL_DRAW_FRAMEBUFFER_, g_fbo_b);
		glDisable(interop::GL_SCISSOR_TEST_);
		interop::glViewportIndexedf(0, 0, 0, float(g_full_graded.w), float(g_full_graded.h));
		g_in_replay = true;
		// The game draws its full-screen quads from client-side indices, which cannot be replayed: draw one
		// full-screen triangle of our own through the game's program (its vertex shader only reads in_Position).
		(void)cmd; (void)count; (void)first; (void)vertex_offset; (void)indexed;
		const GLint position = interop::glGetAttribLocation(r.program, "in_Position");
		if (position >= 0)
		{
			GLuint &vao = g_tri_vao[position & 15];
			if (!vao)
			{
				if (!g_tri_vbo)
				{
					static const float vertices[] = { -1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1 };
					interop::glCreateBuffers(1, &g_tri_vbo);
					interop::glNamedBufferData(g_tri_vbo, sizeof vertices, vertices, 0x88E4 /* GL_STATIC_DRAW */);
				}
				interop::glCreateVertexArrays(1, &vao);
				interop::glVertexArrayVertexBuffer(vao, 0, g_tri_vbo, 0, 16);
				interop::glEnableVertexArrayAttrib(vao, GLuint(position));
				interop::glVertexArrayAttribFormat(vao, GLuint(position), 4, GL_FLOAT, 0, 0);
				interop::glVertexArrayAttribBinding(vao, GLuint(position), 0);
			}
			GLint old_vao = 0; glGetIntegerv(interop::GL_VERTEX_ARRAY_BINDING_, &old_vao);
			interop::glBindVertexArray(vao);
			glDrawArrays(GL_TRIANGLES, 0, 3);
			interop::glBindVertexArray(GLuint(old_vao));
		}
		g_in_replay = false;
	}
	interop::glNamedFramebufferTexture(g_fbo_b, interop::GL_COLOR_ATTACHMENT0_, 0, 0);
	interop::glBindFramebuffer(interop::GL_DRAW_FRAMEBUFFER_, GLuint(draw_fbo));
	interop::glViewportIndexedf(0, viewport[0], viewport[1], viewport[2], viewport[3]);
	if (scissor) glEnable(interop::GL_SCISSOR_TEST_);
	interop::glActiveTexture(GLenum(active));
}

bool sr_run_guarded(GLuint color, GLuint depth, UINT ow, UINT oh, const float jitter[2])
{
	__try { return g_engine.run(color, depth, g_render_w, g_render_h, ow, oh, kUnitScale, reprojection(), kIdentity, jitter, g_frame, false, g_sharpness, g_full_color.tex); }
	__except (log_fault(GetExceptionInformation())) { g_dlaa = false; g_engine.failed = true; return false; }
}

// Called before each draw. Returns true when the game's draw must be skipped.
bool sr_draw(command_list *cmd, uint32_t count, uint32_t first, int32_t vertex_offset, bool indexed)
{
	if (g_in_replay || !sr_active()) return false;
	const PipeClass c = classify(t_pipe);
	if (c.grade && g_sr_frame != g_frame)
	{
		g_sr_frame = g_frame;
		if (!g_vp_valid || !g_vp_prev_valid || !t_rt_w || !t_rt_h) return false;
		const UINT W = t_rt_w, H = t_rt_h;
		if (g_render_w >= W || g_render_h >= H) return false; // engine not scaling (yet)
		if (!g_gl_loaded && !(g_gl_loaded = interop::load_functions(log))) return false;
		if (!g_engine.ready && !g_engine.failed) guarded_init();
		if (!g_engine.ready) return false;
		if (!g_fbo_a) { interop::glCreateFramebuffers(1, &g_fbo_a); interop::glCreateFramebuffers(1, &g_fbo_b); }
		const GLuint color = bound_texture(t_pipe, "samp_viewcolormap"), depth = bound_texture(t_pipe, "samp_viewdepthmap");
		if (!color || !depth) return false;
		GLint format = 0; interop::glGetTextureLevelParameteriv(color, 0, 0x1003 /* GL_TEXTURE_INTERNAL_FORMAT */, &format);
		if (!own_texture(g_full_color, GLint(W), GLint(H), format, true) || !own_texture(g_full_graded, GLint(W), GLint(H), 0x8058, false)) return false;
		const bool moved = g_jittered_draws > 0;
		const float jitter[2] = { moved ? g_jx : 0.0f, moved ? g_jy : 0.0f };
		g_in_engine = true; g_in_replay = true; read_display_scale();
		const bool ran = !g_closing && sr_run_guarded(color, depth, W, H, jitter);
		g_in_replay = false; g_in_engine = false;
		if (!ran) return false;
		interop::glGenerateTextureMipmap(g_full_color.tex);
		const GLuint depth_full = stretched(depth), glare_full = stretched(bound_texture(t_pipe, "samp_glaremap")),
			distortion_full = stretched(bound_texture(t_pipe, "samp_postdistortionmap"));
		const float sx = float(g_render_w) / W, sy = float(g_render_h) / H;
		replay_full(cmd, count, first, vertex_offset, indexed, [&](Replay &r) {
			r.texture("samp_viewcolormap", g_full_color.tex);
			r.texture("samp_viewdepthmap", depth_full);
			r.texture("samp_glaremap", glare_full);
			r.texture("samp_postdistortionmap", distortion_full);
			if (c.window_slot >= 0) r.uniform(c.window_slot, [&](GLfloat *v) { v[2] *= sx; v[3] *= sy; });  // window scale: 1 / render size -> 1 / output size
			if (c.dof_slot >= 0) r.uniform(c.dof_slot, [&](GLfloat *v) { v[0] /= sx; });              // blur size in output pixels
		});
		g_sr_graded_frame = g_frame;
		return false;
	}
	if (g_sr_graded_frame != g_frame) return false;
	if (c.fs == 0x0088d2b1)
	{
		const GLuint haze_full = stretched(bound_texture(t_pipe, "samp_hazeflaremap"));
		const float sx = float(g_render_w) / g_full_graded.w, sy = float(g_render_h) / g_full_graded.h;
		replay_full(cmd, count, first, vertex_offset, indexed, [&](Replay &r) {
			r.texture("samp_hazeflaremap", haze_full);
			r.uniform(2, [&](GLfloat *v) { v[2] += 1.0f - sx; v[3] += 1.0f - sy; }); // mirror clamp: render fraction -> whole
		});
		return false;
	}
	if (c.final_copy)
	{
		// Show the full-size image: blit it to the bound back buffer instead of the game's scaled copy.
		GLint draw_fbo = 0; glGetIntegerv(interop::GL_DRAW_FRAMEBUFFER_BINDING_, &draw_fbo);
		const GLboolean scissor = glIsEnabled(interop::GL_SCISSOR_TEST_);
		glDisable(interop::GL_SCISSOR_TEST_);
		interop::glNamedFramebufferTexture(g_fbo_a, interop::GL_COLOR_ATTACHMENT0_, g_sr_debug == 1 ? g_full_color.tex : g_full_graded.tex, 0);
		interop::glBlitNamedFramebuffer(g_fbo_a, GLuint(draw_fbo), 0, 0, g_full_graded.w, g_full_graded.h, 0, 0, g_full_graded.w, g_full_graded.h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
		interop::glNamedFramebufferTexture(g_fbo_a, interop::GL_COLOR_ATTACHMENT0_, 0, 0);
		if (scissor) glEnable(interop::GL_SCISSOR_TEST_);
		return true;
	}
	return false;
}

// The SSR pass (c038e9ce) discards where nothing reflects, so its target keeps older contents: the
// skin pass's hands from the frame before. The composite (bceef930) stretches the whole target over
// the render area, so with the engine's resolution scale those leftovers showed as a small copy of
// the hands in the lower-left. Clear the target first while the engine renders smaller.
uint64_t g_ssr_clear_frame = 0;
// The trace also reads its inputs as if the scene filled them: depth, normals and colour at the
// texture coordinates of the full-size target, while the scene only fills the render area. The
// composite then shrinks the result into the render area, so a small copy of whatever reflects
// showed in the lower-left. So for these two draws: the trace gets full-layout copies of its inputs
// and draws into the render area only, and the composite gets a full-layout copy of the result.
// The trace must run at the render resolution: it takes the surface direction from the depth of
// neighbouring pixels, and enlarged depth has equal neighbours, which rejected every reflection.
struct Swap { GLint unit; GLuint ours, old; };
std::vector<Swap> g_ssr_swaps;
uint64_t g_ssr_traced = 0; bool g_ssr_viewport = false; GLfloat g_ssr_old_viewport[4] = {};
void ssr_restore()
{
	if (g_ssr_viewport)
	{
		g_ssr_viewport = false;
		GLfloat now[4] = {}; glGetFloatv(GL_VIEWPORT, now);
		if (now[2] == float(g_render_w) && now[3] == float(g_render_h) && !g_ssr_swaps.empty() && t_vp.width == g_ssr_old_viewport[2]) // the game set none since
			interop::glViewportIndexedf(0, g_ssr_old_viewport[0], g_ssr_old_viewport[1], g_ssr_old_viewport[2], g_ssr_old_viewport[3]);
	}
	if (g_ssr_swaps.empty()) return;
	GLint active = 0; glGetIntegerv(interop::GL_ACTIVE_TEXTURE_, &active);
	for (const Swap &w : g_ssr_swaps)
	{
		interop::glActiveTexture(interop::GL_TEXTURE0_ + w.unit);
		GLint bound = 0; glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
		if (GLuint(bound) == w.ours) glBindTexture(GL_TEXTURE_2D, w.old); // unless the game bound something since
	}
	interop::glActiveTexture(active);
	g_ssr_swaps.clear();
}
void ssr_swap(std::initializer_list<const char *> names)
{
	if (!g_fbo_a) { interop::glCreateFramebuffers(1, &g_fbo_a); interop::glCreateFramebuffers(1, &g_fbo_b); }
	const GLuint program = GLuint(t_pipe & 0xffffffff);
	GLint active = 0; glGetIntegerv(interop::GL_ACTIVE_TEXTURE_, &active);
	for (const char *name : names)
	{
		const GLuint old = bound_texture(t_pipe, name), ours = stretched(old);
		GLint unit = -1; interop::glGetUniformiv(program, interop::glGetUniformLocation(program, name), &unit);
		if (!old || !ours || unit < 0) continue;
		interop::glActiveTexture(interop::GL_TEXTURE0_ + unit); glBindTexture(GL_TEXTURE_2D, ours);
		g_ssr_swaps.push_back({ unit, ours, old });
	}
	interop::glActiveTexture(active);
}
bool ssr_scaled() { return sr_active() && g_gl_loaded && g_render_w && g_render_h && g_render_w < g_scene_w && g_render_h < g_scene_h; }
void ssr_trace_inputs()
{
	if (!ssr_scaled()) return;
	ssr_swap({ "samp_viewdepthmap", "samp_viewnormalmap", "samp_viewtarget" });
	if (g_ssr_swaps.size() != 3) return;
	glGetFloatv(GL_VIEWPORT, g_ssr_old_viewport);
	const viewport game = t_vp;
	t_in_viewport = true; interop::glViewportIndexedf(0, 0.0f, 0.0f, float(g_render_w), float(g_render_h)); t_in_viewport = false;
	t_vp = game; g_ssr_viewport = true; g_ssr_traced = g_frame;
}
void ssr_composite_input() { if (g_ssr_traced == g_frame && classify(t_pipe).fs == 0xbceef930 && ssr_scaled()) ssr_swap({ "samp_ssrmap" }); }
void clear_ssr_target()
{
	if (!g_dlaa || g_quality == 0 || !g_rs_written_flag || g_ssr_clear_frame == g_frame || !classify(t_pipe).ssr || !t_rtv0) return;
	if (!g_gl_loaded && !(g_gl_loaded = interop::load_functions(log))) return;
	g_ssr_clear_frame = g_frame;
	const GLboolean scissor = glIsEnabled(interop::GL_SCISSOR_TEST_);
	GLboolean mask[4]; glGetBooleanv(GL_COLOR_WRITEMASK, mask);
	glDisable(interop::GL_SCISSOR_TEST_); glColorMask(1, 1, 1, 1);
	const GLfloat zero[4] = {};
	interop::glClearBufferfv(GL_COLOR, 0, zero);
	if (scissor) glEnable(interop::GL_SCISSOR_TEST_);
	glColorMask(mask[0], mask[1], mask[2], mask[3]);
	ssr_trace_inputs();
}

// Texture detail while rendering smaller: virtual texture shaders compute their LOD from screen
// derivatives times widthInTexels, so scaling that uniform by the render fraction biases the LOD by
// log2(fraction), for sampling and for the page requests alike. Patched per draw before the grade,
// put back before the next draw (by program, as another may be bound by then) and at present.
bool g_vt_enabled = true; uint32_t g_vt_patched = 0;
thread_local bool t_own_write = false; // ReShade reports the add-on's own uniform writes too
struct VtPatch { GLuint program = 0; GLint location = -1, base = -1; GLfloat old[4] = {}; } g_vt_patch, g_sss_patch;
std::unordered_map<uint64_t, GLint> g_vt_locations, g_sss_locations;
// Subsurface scattering (skin, eyes, skin decals) blurs with a step in texture coordinates of the full-size
// target. In the smaller render area that covers proportionally more of the face: scale it by the fraction.
bool g_sss_enabled = true, g_lixel_enabled = true;
void restore_patch(VtPatch &p)
{
	if (p.location < 0) return;
	t_own_write = true; interop::glProgramUniform4fv(p.program, p.location, 1, p.old); t_own_write = false;
	p.location = -1;
}
void vt_restore() { restore_patch(g_vt_patch); restore_patch(g_sss_patch); }
// The game set the patched uniform itself since: its value stands, nothing to put back. ReShade
// reports glUniform* with first = location * 4.
void drop_patch(VtPatch &p, uint32_t first, uint32_t count)
{
	// Only writes that start inside the fragment constants count: a longer write to the vertex constants
	// before them can seem to reach here, but OpenGL cuts it off at the end of its own array.
	const uint32_t at = uint32_t(p.location) * 4, from = uint32_t(p.base >= 0 ? p.base : p.location) * 4;
	if (p.location >= 0 && p.program == GLuint(t_pipe & 0xffffffff) && first >= from && first < at + 4 && first + count > at) p.location = -1;
}
// Scales components of _fa_[index] of the bound program until the next draw.
void patch_uniform(VtPatch &p, std::unordered_map<uint64_t, GLint> &locations, int index, const bool components[4], float factor)
{
	const GLuint program = GLuint(t_pipe & 0xffffffff);
	auto found = locations.find(t_pipe);
	if (found == locations.end())
	{
		char name[16]; snprintf(name, sizeof name, "_fa_[%d]", index);
		found = locations.emplace(t_pipe, interop::glGetUniformLocation(program, name)).first;
	}
	if (found->second < 0) return;
	GLfloat v[4];
	interop::glGetUniformfv(program, found->second, v);
	p.program = program; p.location = found->second; p.base = interop::glGetUniformLocation(program, "_fa_[0]");
	memcpy(p.old, v, sizeof v);
	for (int i = 0; i < 4; ++i) if (components[i]) v[i] *= factor;
	t_own_write = true; interop::glProgramUniform4fv(program, found->second, 1, v); t_own_write = false;
}
void vt_patch()
{
	vt_restore();
	if (!g_vt_enabled || !sr_active() || g_grade_frame == g_frame || !g_scene_w || !g_render_w) return;
	const PipeClass c = classify(t_pipe);
	if (c.vt_index < 0 && c.sss_slot < 0) return;
	if (!g_gl_loaded && !(g_gl_loaded = interop::load_functions(log))) return;
	const float fraction = float(g_render_w) / float(g_scene_w);
	if (c.vt_index >= 0)
	{
		++g_vt_patched;
		bool components[4] = {}; components[c.vt_component] = true;
		patch_uniform(g_vt_patch, g_vt_locations, c.vt_index, components, fraction);
	}
	if (c.sss_slot >= 0 && g_sss_enabled && fraction < 0.999f)
	{
		const bool components[4] = { true, true, false, false };
		patch_uniform(g_sss_patch, g_sss_locations, c.sss_slot, components, fraction);
	}
}

// Sub-pixel jitter without touching any matrix: shift the viewport of world-mesh draws that go to a
// full-size scene target with depth. glViewportIndexedf takes a fractional origin.
void apply_jitter(command_list *cmd)
{
	// Only while DLSS is actually resolving the frames: it reached the grade pass in the previous frame
	// and has not failed. Menus and loading screens have no grade pass (or no camera), and jitter there
	// with nothing to resolve it flickers. A DLSS start failure (no NVIDIA runtime) must not leave
	// jitter on either.
	const bool jit = g_dlaa && !g_engine.failed && g_dlaa_done + 1 >= g_frame;
	if (!jit && !t_jittered) return;
	// No depth requirement: the skin SSS mask is drawn into a full-size target without depth, and an
	// unjittered mask under jittered skin made hands flicker. Shadow maps have no colour target.
	// Depth-only draws into the full-size scene depth count too: the first-person hands and weapon
	// have a depth pre-pass, and an unjittered one under jittered colour made their edges flicker.
	// Shadow maps are depth-only at other sizes and stay out.
	const uint32_t tw = t_rtv0 ? t_rt_w : t_ds_w, th = t_rtv0 ? t_rt_h : t_ds_h;
	const bool scene_depth = !t_rtv0 && t_dsv && g_scene_w && tw == g_scene_w && th == g_scene_h;
	// The scene fills the lower-left render area: the whole target, or the engine's scaled part of it.
	const float aw = g_scene_w && g_render_w ? float(g_render_w) * tw / g_scene_w : float(tw);
	const float ah = g_scene_h && g_render_h ? float(g_render_h) * th / g_scene_h : float(th);
	const bool want = jit && g_grade_frame != g_frame && (t_rtv0 || scene_depth) && tw && t_vp.x == 0.0f && t_vp.y == 0.0f &&
		std::abs(t_vp.width - aw) < 1.5f && std::abs(t_vp.height - ah) < 1.5f && classify(t_pipe).scene_vs;
	if (!want && !t_jittered) return;
	if (want && t_jittered && t_jitter_frame == g_jitter_frame) return;
	viewport v = t_vp;
	// The offset is in scene pixels: a quarter-size target moves by a quarter as many of its own.
	if (want) { v.x += g_jx * (g_scene_w ? float(tw) / g_scene_w : 1.0f); v.y += g_jy * (g_scene_h ? float(th) / g_scene_h : 1.0f); }
	t_in_viewport = true; bridge_viewport(cmd, &v); t_in_viewport = false;
	t_jittered = want; t_jitter_frame = g_jitter_frame;
}
uint32_t g_index_size = 2;
GLenum g_draw_mode = 4; // GL_TRIANGLES or GL_TRIANGLE_STRIP; 0 = something else
std::string vertex_source(uint64_t pipe)
{
	const std::lock_guard lock(g_host->metadata->mutex);
	auto it = g_host->metadata->programs.find(pipe);
	if (it == g_host->metadata->programs.end()) return {};
	return it->second.source[1].c_str(); // up to the terminating zero, which the stored text includes
}
std::unordered_map<GLuint, uint64_t> g_object_pipes; // GL program to ReShade handle
// The jitter rule already picks exactly the scene's mesh draws.
void note_object(uint32_t count, uint32_t instances, uint32_t first, int32_t base)
{
	if (!objmotion::enabled || !t_jittered || !t_dsv || instances > 1 || count < 3 || !g_draw_mode || !g_gl_loaded || g_grade_frame == g_frame) return;
	const uint64_t pipe = t_pipe; const GLuint program = GLuint(pipe & 0xffffffff);
	g_object_pipes[program] = pipe;
	objmotion::note(g_frame, program, classify(pipe).vs, [pipe] { return vertex_source(pipe); }, count, first, base, g_index_size, g_draw_mode, log);
}
void draw_objects(GLuint depth, GLuint motion, UINT w, UINT h, const float jitter[2])
{
	objmotion::replay(g_frame, depth, motion, w, h, jitter, g_vp_cur, g_vp_prev, [](GLuint program) { return vertex_source(g_object_pipes[program]); }, log);
}
void bind_index_buffer(command_list *, resource, uint64_t, uint32_t size) { if (size) g_index_size = size; }
// ReShade reports a change of the draw mode before the draw. Our own draws are reported too.
void bind_pipeline_states(command_list *, uint32_t count, const dynamic_state *states, const uint32_t *values)
{
	for (uint32_t i = 0; i < count; ++i)
		if (states[i] == dynamic_state::primitive_topology)
			g_draw_mode = values[i] == uint32_t(primitive_topology::triangle_list) ? 4 : values[i] == uint32_t(primitive_topology::triangle_strip) ? 5 : 0;
}


// The game draws its loading video a few frames before the first picture has been decoded. The textures are all zero
// then, which in the video's colour format is bright green. Neutral colour textures make those frames black.
struct VideoSwap { GLint unit; GLuint ours, old; };
std::vector<VideoSwap> g_video_swaps; GLuint g_video_grey = 0; uint64_t g_video_frame = 0; bool g_video_started = false;
void video_restore()
{
	if (g_video_swaps.empty()) return;
	GLint active = 0; glGetIntegerv(interop::GL_ACTIVE_TEXTURE_, &active);
	for (const VideoSwap &w : g_video_swaps)
	{
		interop::glActiveTexture(interop::GL_TEXTURE0_ + w.unit); GLint bound = 0; glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
		if (GLuint(bound) == w.ours) glBindTexture(GL_TEXTURE_2D, w.old);
	}
	interop::glActiveTexture(active); g_video_swaps.clear();
}
bool empty_texture(GLuint texture) // looks at the middle only
{
	GLint w = 0, h = 0; interop::glGetTextureLevelParameteriv(texture, 0, GL_TEXTURE_WIDTH, &w); interop::glGetTextureLevelParameteriv(texture, 0, GL_TEXTURE_HEIGHT, &h);
	if (w < 1 || h < 1) return false;
	GLint pack = 0; glGetIntegerv(0x88ED /* PIXEL_PACK_BUFFER_BINDING */, &pack); if (pack) interop::glBindBuffer(0x88EB, 0);
	unsigned char value[8] = { 1 }; interop::glGetTextureSubImage(texture, 0, w / 2, h / 2, 0, 1, 1, 1, 0x1903 /* RED */, GL_UNSIGNED_BYTE, sizeof value, value);
	if (pack) interop::glBindBuffer(0x88EB, pack);
	return value[0] == 0;
}
void video_draw()
{
	if (!classify(t_pipe).video) return;
	if (g_frame > g_video_frame + 10) g_video_started = false; // another video
	g_video_frame = g_frame;
	if (g_video_started || (!g_gl_loaded && !(g_gl_loaded = interop::load_functions(log)))) return;
	const GLuint cr = bound_texture(t_pipe, "samp_binkcr"), cb = bound_texture(t_pipe, "samp_binkcb");
	if (!cr || !cb || !empty_texture(cr) || !empty_texture(cb)) { g_video_started = true; return; }
	static int told = 0; if (told < 20) { ++told; log("video without a picture yet: drawn black"); }
	GLint active = 0; glGetIntegerv(interop::GL_ACTIVE_TEXTURE_, &active);
	if (!g_video_grey)
	{
		static const unsigned char grey[4] = { 128, 128, 128, 255 }; interop::glCreateTextures(GL_TEXTURE_2D, 1, &g_video_grey);
		interop::glTextureStorage2D(g_video_grey, 1, 0x8058, 1, 1); interop::glClearTexImage(g_video_grey, 0, GL_RGBA, GL_UNSIGNED_BYTE, grey);
	}
	const GLuint program = GLuint(t_pipe & 0xffffffff);
	for (const auto &[name, old] : { std::pair<const char *, GLuint>{ "samp_binkcr", cr }, { "samp_binkcb", cb } })
	{
		GLint unit = -1; interop::glGetUniformiv(program, interop::glGetUniformLocation(program, name), &unit); if (unit < 0 || unit > 31) continue;
		interop::glActiveTexture(interop::GL_TEXTURE0_ + unit); glBindTexture(GL_TEXTURE_2D, g_video_grey); g_video_swaps.push_back({ unit, g_video_grey, old });
	}
	interop::glActiveTexture(active);
}

void rec_draw(uint32_t, uint32_t, int32_t) {}

bool draw(command_list *cmd, uint32_t v, uint32_t i, uint32_t, uint32_t) { if (g_in_replay) return false; rec_draw(v, 0, 0); video_restore(); video_draw(); ssr_restore(); clear_ssr_target(); ssr_composite_input(); vt_patch(); apply_jitter(cmd); maybe_dlaa(); if (sr_draw(cmd, v, i, 0, false)) return true; count_jittered(); return false; }
bool draw_indexed(command_list *cmd, uint32_t n, uint32_t i, uint32_t first, int32_t vo, uint32_t) { if (g_in_replay) return false; rec_draw(n, first, vo); video_restore(); video_draw(); ssr_restore(); clear_ssr_target(); ssr_composite_input(); vt_patch(); apply_jitter(cmd); note_object(n, i, first, vo); maybe_dlaa(); if (sr_draw(cmd, n, i, vo, true)) return true; count_jittered(); return false; }

// glUniform* arrives as push_constants: param is the uniform location, values are 32-bit words.
void push_constants(command_list *, shader_stage, pipeline_layout, uint32_t param, uint32_t first, uint32_t count, const void *values)
{
	if (t_own_write) return;
	drop_patch(g_vt_patch, first, count); drop_patch(g_sss_patch, first, count);
	if (!g_in_replay) objmotion::constants(GLuint(t_pipe & 0xffffffff), first, count, values);
	if (first == 0 && count >= 48 && classify(t_pipe).ssr)
	{
		memcpy(g_vp_cur, static_cast<const float *>(values) + 32, sizeof g_vp_cur);
		memcpy(g_inv_cur, static_cast<const float *>(values) + 4, sizeof g_inv_cur);
		g_vp_valid = true; ++g_vp_updates;
	}
}

// Depth of field: r_postProcessDofMode is -1 for off. The original value is restored when unticked.
cvar::Variable g_dof; bool g_dof_found = false, g_dof_written = false; float g_dof_original = 0.0f;
void apply_dof()
{
	if (!g_dof_found) { g_dof_found = true; g_dof = cvar::find_loose("r_postProcessDofMode"); log("r_postProcessDofMode %s, value %g", g_dof.valid() ? "found" : "not found", g_dof.valid() ? g_dof.read() : 0.0f); }
	if (!g_dof.valid()) return;
	if (g_no_dof)
	{
		if (!g_dof_written) { g_dof_original = g_dof.read(); g_dof_written = true; }
		g_dof.write(-1.0f);
	}
	else if (g_dof_written) { g_dof.write(g_dof_original); g_dof_written = false; }
}

// Writes rs_enable / rs_forceFractionX / rs_forceFractionY while DLAA is on with a scaled mode;
// otherwise puts back the values they had before the add-on wrote them.
cvar::Variable g_rs_enable, g_rs_x, g_rs_y; bool g_rs_found = false, g_rs_written = false; float g_rs_orig[3] = {};
// Character shadow maps are sized from their projected size in render pixels (times the lixel scale),
// capped by a resolution cap that the engine's scale shrinks too (2048 became 688 at a third). Both
// shrank with the render size: faces lost their self-shadows, first up close (the cap), then at a
// distance (the lixel scale). Multiplying all four by 1 / scale gives the output resolution's sizes.
constexpr const char *kLixelNames[] = { "r_selfShadowLixelScale", "r_dimShadowLixelScale" } /* Old Blood has no resolution caps */;
constexpr int kLixels = 2;
cvar::Variable g_lixel[kLixels]; float g_lixel_orig[kLixels] = {};
float render_scale() { return g_dlaa ? kQualityModes[g_quality].scale : 1.0f; }
void apply_scale()
{
	if (!g_rs_found)
	{
		g_rs_found = true;
		g_rs_enable = cvar::find_loose("rs_enable"); g_rs_x = cvar::find_loose("rs_forceFractionX"); g_rs_y = cvar::find_loose("rs_forceFractionY");
		for (int i = 0; i < kLixels; ++i)
		{
			g_lixel[i] = cvar::find_loose(kLixelNames[i]);
			log("%s %s, value %g", kLixelNames[i], g_lixel[i].valid() ? (g_lixel[i].is_float ? "found" : "found (not float)") : "not found", g_lixel[i].valid() ? g_lixel[i].read() : 0.0f);
		}
		log("rs_enable %d (%g), rs_forceFractionX %d (%g), rs_forceFractionY %d (%g)", g_rs_enable.valid(), g_rs_enable.valid() ? g_rs_enable.read() : 0.0f,
			g_rs_x.valid(), g_rs_x.valid() ? g_rs_x.read() : 0.0f, g_rs_y.valid(), g_rs_y.valid() ? g_rs_y.read() : 0.0f);
	}
	if (!g_rs_enable.valid() || !g_rs_x.valid() || !g_rs_y.valid() || !g_rs_x.is_float || !g_rs_y.is_float) return;
	// A DLSS start failure leaves nothing to upscale: keep the native resolution.
	const float scale = g_engine.failed ? 1.0f : render_scale();
	if (scale < 0.999f)
	{
		g_rs_written_flag = true;
		if (!g_rs_written)
		{
			g_rs_orig[0] = g_rs_enable.read(); g_rs_orig[1] = g_rs_x.read(); g_rs_orig[2] = g_rs_y.read(); g_rs_written = true; log("render scale %.3f", scale);
			for (int i = 0; i < kLixels; ++i) if (g_lixel[i].valid()) g_lixel_orig[i] = g_lixel[i].read();
		}
		g_rs_enable.write(1.0f); g_rs_x.write(scale); g_rs_y.write(scale);
		for (int i = 0; i < kLixels; ++i) if (g_lixel[i].valid() && g_lixel_enabled) g_lixel[i].write(g_lixel_orig[i] / scale);
		for (int i = 0; i < kLixels; ++i) if (g_lixel[i].valid() && !g_lixel_enabled) g_lixel[i].write(g_lixel_orig[i]);
		static float logged_scale = 0;
		if (logged_scale != scale) { logged_scale = scale; for (int i = 0; i < kLixels; ++i) if (g_lixel[i].valid()) log("%s now %g (was %g)", kLixelNames[i], g_lixel[i].read(), g_lixel_orig[i]); }
	}
	else if (g_rs_written)
	{
		g_rs_enable.write(g_rs_orig[0]); g_rs_x.write(g_rs_orig[1]); g_rs_y.write(g_rs_orig[2]);
		for (int i = 0; i < kLixels; ++i) if (g_lixel[i].valid()) g_lixel[i].write(g_lixel_orig[i]);
		g_rs_written = false; g_rs_written_flag = false; log("render scale restored");
	}
}


// Why DLSS is not running, for the log and the overlay. MSAA switches the game to other versions of
// the passes this add-on looks for; the game has no menu entry for it, but tweak tools force it on.
int g_msaa = 0;
void watch_state()
{
	static cvar::Variable msaa = cvar::find_loose("r_multiSamples");
	g_msaa = msaa.valid() ? int(msaa.read()) : 0;
	// Forced off while DLSS is on, and left off: tweak tools set it again on every level load.
	if (g_dlaa && g_msaa > 0) { log("r_multiSamples was %d, set to 0", g_msaa); msaa.write(0.0f); }
	static int logged = -1;
	const bool grade = g_grade_frame + 2 >= g_frame && g_grade_frame, ran = g_dlaa_done + 2 >= g_frame && g_dlaa_done;
	const int state = (grade ? 1 : 0) | (g_vp_valid ? 2 : 0) | (ran ? 4 : 0) | (g_dlaa ? 8 : 0) | (g_msaa << 4);
	if (state != logged) log("state: on=%d grade pass=%d camera=%d reached=%d r_multiSamples=%d", g_dlaa ? 1 : 0, grade ? 1 : 0, g_vp_valid ? 1 : 0, ran ? 1 : 0, g_msaa);
	logged = state;
}

// The game deletes its OpenGL context as it quits and then ends the process. DLSS and its Direct3D device
// must be gone by then, and ReShade has no event for it (other contexts keep its device alive). So the
// game's import of wglDeleteContext points here once DLSS runs; no code is changed.
using DeleteContext = BOOL(WINAPI *)(HGLRC);
DeleteContext *g_import = nullptr, g_real_delete = nullptr;
void set_import(DeleteContext to)
{
	DWORD old = 0;
	if (!VirtualProtect(g_import, sizeof *g_import, PAGE_READWRITE, &old)) return;
	*g_import = to; VirtualProtect(g_import, sizeof *g_import, old, &old);
}
void close_engine() { g_engine.close(wglGetCurrentContext() != nullptr); }
void guarded_close()
{
	__try { close_engine(); }
	__except (log_fault(GetExceptionInformation())) {}
}
BOOL WINAPI deleting_context(HGLRC context)
{
	if (!g_closing.exchange(true))
	{
		log("game is closing its OpenGL context: shutting DLSS down"); pool::write_settings();
		for (int i = 0; i < 200 && g_in_engine; ++i) Sleep(1); // let a frame on the render thread finish
		if (!g_in_engine) guarded_close();
		log("DLSS shut down");
	}
	const BOOL result = g_real_delete(context);
	log("OpenGL context deleted");
	return result;
}
void watch_exit()
{
	static bool tried = false;
	if (tried || !g_engine.ready) return;
	tried = true;
	auto *base = reinterpret_cast<uint8_t *>(GetModuleHandleW(nullptr));
	const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS64 *>(base + reinterpret_cast<const IMAGE_DOS_HEADER *>(base)->e_lfanew);
	const DWORD table = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
	if (!table) return;
	for (auto *dll = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR *>(base + table); dll->Name; ++dll)
	{
		if (_stricmp(reinterpret_cast<const char *>(base + dll->Name), "opengl32.dll") || !dll->OriginalFirstThunk) continue;
		const auto *names = reinterpret_cast<const IMAGE_THUNK_DATA64 *>(base + dll->OriginalFirstThunk);
		auto *slots = reinterpret_cast<IMAGE_THUNK_DATA64 *>(base + dll->FirstThunk);
		for (; names->u1.AddressOfData; ++names, ++slots)
		{
			if (names->u1.Ordinal & IMAGE_ORDINAL_FLAG64) continue;
			if (strcmp(reinterpret_cast<const IMAGE_IMPORT_BY_NAME *>(base + names->u1.AddressOfData)->Name, "wglDeleteContext")) continue;
			g_import = reinterpret_cast<DeleteContext *>(&slots->u1.Function); g_real_delete = *g_import;
			set_import(deleting_context); log("orderly shutdown ready");
			return;
		}
	}
	log("orderly shutdown not available");
}

// Shaders that need a motion program sooner or later, from play. Built in the menu and on loading screens, so that
// they do not stop the game for a tenth of a second in the middle of a fight. New ones are remembered in the ini.
std::unordered_set<uint32_t> g_moving_shaders = { 0x35b28aca, 0xd2f9cbf0, 0xc237960c, 0xd8b11a86, 0xf30dd5c1, 0xdfce9207, 0x9e691688,
	0x1966f8de, 0x80ea9931, 0x3d08a286, 0x12e640c9, 0x09b84766, 0xa966fbfb, 0xf5d96cc2, 0xa18cf899, 0xddbaf17b, 0x97788ec4,
	0xa742f1a3, 0x7874663a, 0x5455e2e5, 0x2ff031b0 };
void load_moving_shaders()
{
	wchar_t text[1024] = L""; GetPrivateProfileStringW(L"DLSS", L"MovingShaders", L"", text, 1024, g_ini.c_str());
	for (wchar_t *p = text; *p;) { wchar_t *end = nullptr; const uint32_t v = uint32_t(wcstoul(p, &end, 16)); if (end == p) break; if (v) g_moving_shaders.insert(v); p = *end ? end + 1 : end; }
}
void remember_shader(uint32_t vs)
{
	if (!g_moving_shaders.insert(vs).second || g_moving_shaders.size() > 100) return;
	wchar_t text[1024] = L"", one[12]; GetPrivateProfileStringW(L"DLSS", L"MovingShaders", L"", text, 1000, g_ini.c_str());
	swprintf(one, 12, L"%ls%08x", *text ? L"," : L"", vs); wcscat(text, one); WritePrivateProfileStringW(L"DLSS", L"MovingShaders", text, g_ini.c_str());
}
void prepare_shaders()
{
	static std::vector<std::pair<uint64_t, uint32_t>> waiting; static std::unordered_set<uint64_t> done; static size_t known = 0;
	if (!g_dlaa || !objmotion::enabled || !g_gl_loaded || !g_engine.ready) return;
	if (g_jittered_draws > 0 || g_jittered_last > 0) return; // in play
	if (waiting.empty() && g_frame % 30 == 0)
	{
		const std::lock_guard lock(g_host->metadata->mutex);
		if (g_host->metadata->programs.size() == known) return;
		known = g_host->metadata->programs.size();
		for (const auto &[pipe, program] : g_host->metadata->programs) if (g_moving_shaders.count(program.hash[1]) && done.insert(pipe).second) waiting.emplace_back(pipe, program.hash[1]);
	}
	const unsigned before = objmotion::shared.size();
	while (!waiting.empty() && objmotion::shared.size() == before) // at most one new one per frame
	{
		const auto [pipe, vs] = waiting.back(); waiting.pop_back(); const GLuint program = GLuint(pipe & 0xffffffff);
		if (interop::glIsProgram(program)) objmotion::prepare(program, vs, vertex_source(pipe), log);
	}
}

void present(effect_runtime *runtime)
{
	watch_exit();
	if (g_closing)
	{
		// Not quitting after all (a video mode change makes a new context): start DLSS again.
		static unsigned frames = 0;
		if (++frames > 120) { frames = 0; g_closing = false; g_engine.failed = false; log("still running: DLSS may start again"); }
	}
	if (g_gl_loaded) { vt_restore(); ssr_restore(); video_restore(); }
	apply_dof();
	apply_scale();
	watch_state();
	g_engine.model = g_model;
	g_engine.draw_objects = draw_objects;
	// Safety net: without bones the hands and weapon would get the scenery's motion. No motion is nearly right for them.
	if (objmotion::bones_missing && g_engine.hands_distance == 0.0f) { g_engine.hands_distance = 32.0f; log("bones missing: nothing closer than 32 units moves with the scenery"); }
	objmotion::end_frame();
	prepare_shaders();
	pool::frame(g_frame, g_vp_valid && g_grade_frame + 2 >= g_frame && g_grade_frame);
	g_jittered_last = g_jittered_draws; g_jittered_draws = 0;
	{
		static uint64_t next = 300;
		if (g_dlaa && g_engine.evaluations >= next)
		{
			static LARGE_INTEGER then{}; static uint64_t then_frame = 0; LARGE_INTEGER t, f; QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f);
			const double fps = then.QuadPart ? double(g_frame - then_frame) * double(f.QuadPart) / double(t.QuadPart - then.QuadPart) : 0.0;
			then = t; then_frame = g_frame;
			next = g_engine.evaluations < 3000 ? g_engine.evaluations + 900 : g_engine.evaluations + 18000;
			const auto &o = objmotion::last_stats;
			log("running: %llu frames, %.0f fps, render %ux%u of %ux%u, %u jittered draws, jitter %.3f,%.3f, objects %u noted %u moving %u world %u new %u failed, %.0f us",
				(unsigned long long)g_engine.evaluations, fps, g_render_w, g_render_h, g_scene_w, g_scene_h, g_jittered_last, g_jx, g_jy, o.noted, o.drawn, o.still, o.fresh, o.failed, o.note_us + o.draw_us);
		}
	}
	++g_frame;
	if (g_vp_valid)
	{
		memcpy(g_vp_prev, g_vp_cur, sizeof g_vp_prev); g_vp_prev_valid = true;
	}
	{
		// 8 phases at full resolution, 8 / scale^2 below it (DLSS programming guide).
		const float scale = g_dlaa ? kQualityModes[g_quality].scale : 1.0f;
		const unsigned phases = std::clamp(unsigned(std::lround(8.0f / (scale * scale))), 8u, 72u);
		const unsigned phase = unsigned(g_frame % phases) + 1;
		g_jx = (halton(phase, 2) - 0.5f) * g_jitter_strength;
		g_jy = (halton(phase, 3) - 0.5f) * g_jitter_strength;
		g_jitter_frame = g_frame;
	}
	const bool f8 = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
	if (g_hotkeys && f8 && !g_f8_down) { g_dlaa = !g_dlaa; save(); }
	g_f8_down = f8;
}

void overlay(effect_runtime *)
{
	bool changed = ImGui::Checkbox("DLAA (F8)", &g_dlaa);
	if (g_dlaa)
	{
		if (g_rs_enable.valid() && g_rs_x.valid() && g_rs_y.valid())
		{
			std::string modes;
			for (const auto &mode : kQualityModes) modes += std::string(mode.name) + '\0';
			changed |= ImGui::Combo("Mode", &g_quality, modes.c_str());
		}
		else ImGui::TextUnformatted("Super Resolution: engine scale variables not found.");
		int model = 0;
		for (int i = 0; i < kModelCount; ++i) if (kModels[i] == g_model) model = i;
		if (ImGui::Combo("DLSS model", &model, kModelNames)) { g_model = kModels[model]; changed = true; }
		changed |= ImGui::SliderFloat("Sharpening", &g_sharpness, 0.0f, 1.0f, "%.2f");
		if (ImGui::IsItemHovered()) ImGui::SetTooltip("Sharpens what DLSS puts out. High values draw outlines around things.");
		changed |= ImGui::SliderFloat("Edge smoothing", &g_edge, 0.0f, 1.0f, "%.2f");
		if (ImGui::IsItemHovered()) ImGui::SetTooltip("Extra smoothing after DLSS. Softens the picture; 0 is off.");
	}
	pool::menu(changed);
	changed |= ImGui::Checkbox("Disable depth of field", &g_no_dof);
	if (g_dlaa && g_msaa > 0) ImGui::TextWrapped("The game's own anti-aliasing (MSAA, %d) is on. DLSS replaces it: set Anti-Aliasing to Off in the video options.", g_msaa);
	if (g_dlaa) ImGui::Text("DLSS: %s, evaluations %llu", g_engine.ready ? "ready" : g_engine.failed ? "FAILED (see tobdlss.log)" : "starting", (unsigned long long)g_engine.evaluations);
	ImGui::Separator();
	if (g_dlaa && !g_vp_valid) ImGui::TextUnformatted("Camera not found: turn on Screen Space Reflections (Advanced video options).");
	ImGui::Separator();
	changed |= ImGui::Checkbox("Object motion vectors", &objmotion::enabled);
	changed |= ImGui::Checkbox("Enable hotkeys", &g_hotkeys);
	ImGui::TextUnformatted("Version " TOB_VERSION);
	if (changed) save();
}

bool start(const tob::Host *host)
{
	reshade::internal::get_reshade_module_handle(host->reshade);
	reshade::internal::get_current_module_handle(host->owner);
	imgui_function_table_instance() = host->imgui;
	static tob::Host copy;
	copy = *host; g_host = &copy;
	g_ini = std::wstring(host->dir) + L"\\tobdlss.ini";
	const std::wstring log_path = std::wstring(host->dir) + L"\\tobdlss.log"; WIN32_FILE_ATTRIBUTE_DATA old{};
	const bool full = GetFileAttributesExW(log_path.c_str(), GetFileExInfoStandard, &old) && old.nFileSizeLow > 1000000; // start a new one now and then
	if (!g_logfile) g_logfile = _wfopen(log_path.c_str(), full ? L"w" : L"a");
	g_hotkeys = read_int(L"Hotkeys", 1) != 0;
	g_dlaa = read_int(L"Dlaa", 1) != 0; // on for new installs; a saved choice wins
	g_no_dof = read_int(L"NoDof", 0) != 0;
	objmotion::enabled = read_int(L"ObjectMotion", 1) != 0;
	g_sharpness = read_int(L"SharpHundredths", 50) / 100.0f;
	g_edge = std::clamp(read_int(L"EdgeHundredths", 0) / 100.0f, 0.0f, 1.0f);
	pool::fix = read_int(L"BigTexturePool", 1) != 0; pool::seen_compressed = read_int(L"SeenCompressed", 0) != 0;
	if (GetFileAttributesW((std::wstring(host->dir) + L"\\WolfTOBUnlocker.ini").c_str()) != INVALID_FILE_ATTRIBUTES) log("FPS unlock mod (WolfTOBUnlocker) found: %s", GetModuleHandleW(L"dinput8.dll") ? "loaded" : "not loaded yet");
	g_quality = std::clamp(read_int(L"Quality", 0), 0, kQualityCount - 1);
	g_model = unsigned(read_int(L"Model", 11));
	log("core started");
	load_moving_shaders(); objmotion::on_build = remember_shader;
	log("Wolfenstein Old Blood DLSS " TOB_VERSION " started");
	return true;
}
void stop() { const bool was = g_dlaa; g_dlaa = false; apply_scale(); g_dlaa = was;
	if (g_gl_loaded) objmotion::stop();
	g_engine.stop(); log("core stopped"); }

const tob::Core g_api = {
	tob::kVersion, sizeof(tob::Core), start, stop,
	bind_pipeline, bind_viewports, bind_targets, draw, draw_indexed, nullptr, push_constants, present, overlay,
	bind_index_buffer, nullptr, nullptr, bind_pipeline_states,
};
}

void tob_texture_created(uint64_t handle, uint32_t w, uint32_t h, uint32_t kind) { pool::texture_created(handle, w, h, kind); }
void tob_texture_destroyed(uint64_t handle) { pool::texture_destroyed(handle); }

// From DllMain. If this DLL goes while the process lives, the game must not call into it any more.
void tob_detach(bool process_ending)
{
	if (g_import && !process_ending && *g_import == deleting_context) set_import(g_real_delete);
	log(process_ending ? "process ending" : "add-on unloaded");
}

extern "C" __declspec(dllexport) const tob::Core *tob_get_core_api(uint32_t version, uint32_t size)
{
	return version == tob::kVersion && size == sizeof(tob::Core) ? &g_api : nullptr;
}
