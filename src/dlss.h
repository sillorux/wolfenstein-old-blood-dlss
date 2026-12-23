// Included by core.cpp after interop.h. DLSS runs on a private D3D11 device. The game's scene colour
// and depth are copied into textures shared through WGL_NV_DX_interop2; a GL pass builds depth and
// motion vectors from the game's camera matrices; NGX evaluates; the result is copied back over the
// game's colour texture. Render thread only, with the game's GL context current.
#pragma once

namespace dlss {
using interop::ComPtr;

constexpr char kVertex[] = R"(#version 330 core
void main() {
	vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
	gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
})";

// Depth and motion from the game's depth and camera matrices. uInv rows map (uv, depth, 1) to
// world space (the game's _fa_[1..4]); uPrev rows are last frame's world-to-clip (_fa_[8..11]).
// Neither contains the viewport jitter, so the unjittered position is the pixel centre minus it.
// Motion is previous minus current in pixels of the texture (row index grows with v).
constexpr char kFragment[] = R"(#version 330 core
uniform sampler2D uDepth;
uniform vec4 uInv[4];
uniform vec4 uPrev[4];
uniform vec2 uJitter;
uniform vec2 uSize;
uniform vec2 uInvScale; // screen uv to the uv the inverse matrix takes (the render fraction, or 1)
uniform float uNearDepth; // window depth below which motion is zero (first-person hands and weapon), 0 = off
layout(location = 0) out float oDepth;
layout(location = 1) out vec2 oMotion;
void main() {
	ivec2 p = ivec2(gl_FragCoord.xy);
	float d = texelFetch(uDepth, p, 0).r;
	vec2 uv = (vec2(p) + 0.5 - uJitter) / uSize;
	vec4 wp = vec4(uv * uInvScale, min(d, 0.99999), 1.0);
	vec4 world = vec4(dot(wp, uInv[0]), dot(wp, uInv[1]), dot(wp, uInv[2]), dot(wp, uInv[3]));
	world = vec4(world.xyz / world.w, 1.0);
	vec4 clip = vec4(dot(world, uPrev[0]), dot(world, uPrev[1]), dot(world, uPrev[2]), dot(world, uPrev[3]));
	vec2 motion = vec2(0.0);
	if (clip.w > 0.0001 && d >= uNearDepth) motion = ((clip.xy / clip.w) * 0.5 + 0.5 - uv) * uSize;
	oDepth = d;
	oMotion = motion;
})";

// The game keeps its picture darker than it is shown: the grade multiplies it by "screenscale" and clips.
// Antialiasing before that clip is lost on bright edges (halfway between dark and bright, times two, is
// white again). So DLSS and the passes after it work on what the grade will show: scaled and clipped here,
// divided back at the end.
constexpr char kExpose[] = R"(#version 330 core
uniform sampler2D uSource;
uniform vec3 uScale;
layout(location = 0) out vec4 oColor;
void main() {
	vec4 c = texelFetch(uSource, ivec2(gl_FragCoord.xy), 0);
	oColor = vec4(min(c.rgb * uScale, 1.0), c.a);
})";

// Shared by the two passes after DLSS. While something moves DLSS has less history: thin lines and outlines
// (also those of things that stand still in front of a moving background) come out jagged. moving() is 0
// where nothing near a pixel moves and 1 from three pixels a frame.
#define TOB_MOVING R"(
uniform sampler2D uMotion; // previous minus current position, in render pixels
vec2 motion_at(vec2 uv) { return textureLod(uMotion, uv, 0.0).xy * vec2(textureSize(uSource, 0)) / vec2(textureSize(uMotion, 0)); }
float moving(vec2 p, vec2 texel) {
	float most = 0.0;
	for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) most = max(most, length(motion_at((p + vec2(x, y) * 3.0) * texel)));
	return smoothstep(0.4, 3.0, most);
}
)"

// Finds stair steps that DLSS left and blends along the edge by how far the pixel is from the end of the
// step. Where things move it also reacts to weaker edges and to thin lines.
constexpr char kSmooth[] = "#version 330 core\nuniform sampler2D uSource;\n" TOB_MOVING R"(
uniform float uStrength;
layout(location = 0) out vec4 oColor;
float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }
vec2 texel;
float at(vec2 p) { return luma(textureLod(uSource, p * texel, 0.0).rgb); }
void main() {
	texel = 1.0 / vec2(textureSize(uSource, 0));
	vec2 p = gl_FragCoord.xy, place = p;
	vec4 source = textureLod(uSource, p * texel, 0.0);
	float moves = moving(p, texel);
	float m = luma(source.rgb), n = at(p + vec2(0, 1)), s = at(p - vec2(0, 1)), e = at(p + vec2(1, 0)), w = at(p - vec2(1, 0));
	float high = max(m, max(max(n, s), max(e, w))), low = min(m, min(min(n, s), min(e, w))), range = high - low;
	if (range >= max(mix(0.05, 0.02, moves), high * mix(0.15, 0.07, moves))) {
		float ne = at(p + vec2(1, 1)), nw = at(p + vec2(-1, 1)), se = at(p + vec2(1, -1)), sw = at(p + vec2(-1, -1));
		float across_y = abs(nw + sw - 2.0 * w) + 2.0 * abs(n + s - 2.0 * m) + abs(ne + se - 2.0 * e);
		float across_x = abs(nw + ne - 2.0 * n) + 2.0 * abs(w + e - 2.0 * m) + abs(sw + se - 2.0 * s);
		bool horizontal = across_y >= across_x;
		float a = horizontal ? s : w, b = horizontal ? n : e;
		bool steeper = abs(a - m) >= abs(b - m);
		float step_side = steeper ? -1.0 : 1.0, middle = 0.5 * ((steeper ? a : b) + m), gradient = 0.25 * max(abs(a - m), abs(b - m));
		vec2 side = horizontal ? vec2(0, step_side) : vec2(step_side, 0), along = horizontal ? vec2(1, 0) : vec2(0, 1);
		vec2 start = p + side * 0.5;
		const float steps[12] = float[12](1.0, 1.0, 1.0, 1.0, 1.0, 1.5, 2.0, 2.0, 2.0, 2.0, 4.0, 8.0);
		float back = 0.0, ahead = 0.0, back_luma = 0.0, ahead_luma = 0.0; bool back_done = false, ahead_done = false;
		for (int i = 0; i < 12 && !(back_done && ahead_done); ++i) {
			if (!back_done) { back += steps[i]; back_luma = at(start - along * back) - middle; back_done = abs(back_luma) >= gradient; }
			if (!ahead_done) { ahead += steps[i]; ahead_luma = at(start + along * ahead) - middle; ahead_done = abs(ahead_luma) >= gradient; }
		}
		float end_luma = back < ahead ? back_luma : ahead_luma;
		float shift = (end_luma < 0.0) == (m - middle < 0.0) ? 0.0 : 0.5 - min(back, ahead) / (back + ahead);
		// How much the pixel stands out from all its neighbours: lines a pixel or two wide, and dots.
		float thin = clamp(abs((2.0 * (n + s + e + w) + ne + nw + se + sw) / 12.0 - m) / range, 0.0, 1.0);
		thin = smoothstep(0.0, 1.0, thin);
		shift = max(shift, thin * thin * 0.75 * moves);
		place = p + side * shift;
	}
	vec3 result = textureLod(uSource, place * texel, 0.0).rgb;
	oColor = vec4(mix(source.rgb, result, uStrength), source.a);
})";

// Sharpening with bounded overshoot, so edges do not ring; then back to the brightness the game stores.
// Somewhat weaker where things move, where it would turn softened edges back into steps.
constexpr char kFinish[] = "#version 330 core\nuniform sampler2D uSource;\n" TOB_MOVING R"(
uniform vec3 uScale;
uniform float uStrength;
layout(location = 0) out vec4 oColor;
void main() {
	ivec2 p = ivec2(gl_FragCoord.xy), last = textureSize(uSource, 0) - 1;
	vec4 center = texelFetch(uSource, p, 0);
	vec3 n = texelFetch(uSource, clamp(p + ivec2(0, -1), ivec2(0), last), 0).rgb, s = texelFetch(uSource, clamp(p + ivec2(0, 1), ivec2(0), last), 0).rgb;
	vec3 w = texelFetch(uSource, clamp(p + ivec2(-1, 0), ivec2(0), last), 0).rgb, e = texelFetch(uSource, clamp(p + ivec2(1, 0), ivec2(0), last), 0).rgb;
	vec3 lo = min(center.rgb, min(n, min(s, min(w, e)))), hi = max(center.rgb, max(n, max(s, max(w, e))));
	float strength = uStrength * mix(1.0, 0.6, moving(gl_FragCoord.xy, 1.0 / vec2(last + 1)));
	vec3 detail = center.rgb - 0.25 * (n + s + w + e), headroom = 0.25 * strength * (hi - lo);
	oColor = vec4(clamp(clamp(center.rgb + 2.0 * strength * detail, lo - headroom, hi + headroom), 0.0, 1.0) / uScale, center.a);
})";
#undef TOB_MOVING

struct Shared {
	ComPtr<ID3D11Texture2D> d3d;
	GLuint gl = 0;
	HANDLE object = nullptr;
	bool create(ID3D11Device *device, HANDLE gl_device, UINT w, UINT h, DXGI_FORMAT format) {
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = w; desc.Height = h; desc.Format = format;
		desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET | D3D11_BIND_UNORDERED_ACCESS;
		if (FAILED(device->CreateTexture2D(&desc, nullptr, &d3d))) return false;
		glGenTextures(1, &gl);
		object = interop::wglDXRegisterObjectNV(gl_device, d3d.Get(), gl, GL_TEXTURE_2D, interop::WGL_ACCESS_READ_WRITE_NV_);
		return object != nullptr;
	}
	void destroy(HANDLE gl_device) {
		if (object && gl_device) interop::wglDXUnregisterObjectNV(gl_device, object);
		if (gl) glDeleteTextures(1, &gl);
		object = nullptr; gl = 0; d3d.Reset();
	}
};

// Saves and restores the GL state the depth/motion pass changes.
struct GlState {
	GLint program, vao, fbo, active, sampler15, texture15, mask_fix = 0;
	GLfloat viewport[4];
	GLboolean color_mask[4];
	GLboolean blend, depth, cull, scissor, stencil, srgb;
	GlState() {
		glGetIntegerv(interop::GL_CURRENT_PROGRAM_, &program);
		glGetIntegerv(interop::GL_VERTEX_ARRAY_BINDING_, &vao);
		glGetIntegerv(interop::GL_DRAW_FRAMEBUFFER_BINDING_, &fbo);
		glGetIntegerv(interop::GL_ACTIVE_TEXTURE_, &active);
		interop::glGetFloati_v(interop::GL_VIEWPORT_, 0, viewport);
		glGetBooleanv(GL_COLOR_WRITEMASK, color_mask);
		blend = glIsEnabled(interop::GL_BLEND_); depth = glIsEnabled(interop::GL_DEPTH_TEST_);
		cull = glIsEnabled(interop::GL_CULL_FACE_); scissor = glIsEnabled(interop::GL_SCISSOR_TEST_);
		stencil = glIsEnabled(interop::GL_STENCIL_TEST_); srgb = glIsEnabled(interop::GL_FRAMEBUFFER_SRGB_);
		interop::glActiveTexture(interop::GL_TEXTURE0_ + 15);
		glGetIntegerv(interop::GL_SAMPLER_BINDING_, &sampler15);
		glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture15);
		interop::glActiveTexture(active);
	}
	~GlState() {
		interop::glActiveTexture(interop::GL_TEXTURE0_ + 15);
		glBindTexture(GL_TEXTURE_2D, texture15);
		interop::glBindSampler(15, sampler15);
		interop::glActiveTexture(active);
		interop::glUseProgram(program); interop::glBindVertexArray(vao);
		interop::glBindFramebuffer(interop::GL_FRAMEBUFFER_, fbo);
		interop::glViewportIndexedf(0, viewport[0], viewport[1], viewport[2], viewport[3]);
		glColorMask(color_mask[0], color_mask[1], color_mask[2], color_mask[3]);
		auto set = [](GLenum cap, GLboolean on) { if (on) glEnable(cap); else glDisable(cap); };
		set(interop::GL_BLEND_, blend); set(interop::GL_DEPTH_TEST_, depth); set(interop::GL_CULL_FACE_, cull);
		set(interop::GL_SCISSOR_TEST_, scissor); set(interop::GL_STENCIL_TEST_, stencil); set(interop::GL_FRAMEBUFFER_SRGB_, srgb);
	}
};

struct Engine {
	ComPtr<ID3D11Device> device; ComPtr<ID3D11DeviceContext> ctx;
	HANDLE gl_device = nullptr;
	Shared color, depth, motion, output;
	struct Pass { GLuint program = 0; GLint source = -1, scale = -1, strength = -1, motion = -1; } expose, smooth, finish;
	GLuint smoothed = 0, linear = 0, pass_fbo = 0; // smoothed: the edge pass's result
	float display_scale[3] = { 1.0f, 1.0f, 1.0f }; // the grade's multiplier, set before run()
	float edge_strength = 0.0f;
	GLuint fbo = 0, blit_fbo = 0, vao = 0, program = 0, sampler = 0; GLint u_inv_scale = -1, u_near_depth = -1;
	float hands_distance = 0.0f; // world units; pixels closer than this move with the camera (0 = off)
	UINT out_width = 0, out_height = 0;
		GLint u_depth = -1, u_inv = -1, u_prev = -1, u_jitter = -1, u_size = -1;
	NVSDK_NGX_Parameter *parameters = nullptr;
	NVSDK_NGX_Handle *feature = nullptr;
	UINT width = 0, height = 0;
	bool ready = false, failed = false, ngx = false;
	uint64_t last_eval = ~0ull, evaluations = 0;
	// Adds the motion of moving objects over the camera motion; runs inside the saved GL state.
	void (*draw_objects)(GLuint depth, GLuint motion, UINT w, UINT h, const float jitter[2]) = nullptr;
	void (*log)(const char *, ...) = nullptr;

	GLuint compile(GLenum type, const char *source) {
		const GLuint shader = interop::glCreateShader(type);
		interop::glShaderSource(shader, 1, &source, nullptr);
		interop::glCompileShader(shader);
		GLint ok = 0; interop::glGetShaderiv(shader, interop::GL_COMPILE_STATUS_, &ok);
		if (!ok) { char text[1024]; interop::glGetShaderInfoLog(shader, sizeof text, nullptr, text); log("DLSS GL shader error: %s", text); return 0; }
		return shader;
	}

	bool make_pass(Pass &pass, const char *source) {
		const GLuint vs = compile(interop::GL_VERTEX_SHADER_, kVertex), fs = compile(interop::GL_FRAGMENT_SHADER_, source);
		if (!vs || !fs) return false;
		pass.program = interop::glCreateProgram();
		interop::glAttachShader(pass.program, vs); interop::glAttachShader(pass.program, fs); interop::glLinkProgram(pass.program);
		GLint ok = 0; interop::glGetProgramiv(pass.program, interop::GL_LINK_STATUS_, &ok);
		interop::glDeleteShader(vs); interop::glDeleteShader(fs);
		if (!ok) { char text[1024]; interop::glGetProgramInfoLog(pass.program, sizeof text, nullptr, text); log("DLSS GL link error: %s", text); return false; }
		pass.source = interop::glGetUniformLocation(pass.program, "uSource"); pass.scale = interop::glGetUniformLocation(pass.program, "uScale");
		pass.strength = interop::glGetUniformLocation(pass.program, "uStrength"); pass.motion = interop::glGetUniformLocation(pass.program, "uMotion");
		return true;
	}
	// Full-screen draw from one texture into another. Inside a saved GlState with everything disabled.
	void draw_pass(const Pass &pass, GLuint from, GLuint to, UINT w, UINT h, bool filtered, const float scale[3], float strength) {
		interop::glNamedFramebufferTexture(pass_fbo, interop::GL_COLOR_ATTACHMENT0_, to, 0);
		interop::glBindFramebuffer(interop::GL_FRAMEBUFFER_, pass_fbo);
		interop::glViewportIndexedf(0, 0, 0, float(w), float(h));
		interop::glUseProgram(pass.program); interop::glBindVertexArray(vao);
		interop::glActiveTexture(interop::GL_TEXTURE0_ + 15); glBindTexture(GL_TEXTURE_2D, from); interop::glBindSampler(15, filtered ? linear : sampler);
		interop::glUniform1i(pass.source, 15);
		if (pass.scale >= 0) interop::glUniform3f(pass.scale, scale[0], scale[1], scale[2]);
		if (pass.strength >= 0) interop::glUniform1f(pass.strength, strength);
		GLint old_texture = 0, old_sampler = 0;
		if (pass.motion >= 0) {
			interop::glActiveTexture(interop::GL_TEXTURE0_ + 14);
			glGetIntegerv(GL_TEXTURE_BINDING_2D, &old_texture); glGetIntegerv(interop::GL_SAMPLER_BINDING_, &old_sampler);
			glBindTexture(GL_TEXTURE_2D, motion.gl); interop::glBindSampler(14, sampler); interop::glUniform1i(pass.motion, 14);
		}
		glDrawArrays(interop::GL_TRIANGLES_, 0, 3);
		if (pass.motion >= 0) { glBindTexture(GL_TEXTURE_2D, GLuint(old_texture)); interop::glBindSampler(14, GLuint(old_sampler)); }
		interop::glNamedFramebufferTexture(pass_fbo, interop::GL_COLOR_ATTACHMENT0_, 0, 0);
	}
	static void plain_state() {
		glDisable(interop::GL_BLEND_); glDisable(interop::GL_DEPTH_TEST_); glDisable(interop::GL_CULL_FACE_);
		glDisable(interop::GL_SCISSOR_TEST_); glDisable(interop::GL_STENCIL_TEST_); glDisable(interop::GL_FRAMEBUFFER_SRGB_);
		glColorMask(1, 1, 1, 1);
	}
	bool ldr() const { return format == 0x8058 || format == 0x8C43 || format == 0x8059; }
	bool init(const wchar_t *dir, void (*logger)(const char *, ...)) {
		if (ready || failed) return ready;
		log = logger;
		failed = true;
		log("DLSS init: start");
		const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
		if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &level, 1, D3D11_SDK_VERSION, &device, nullptr, &ctx)))
		{ log("DLSS: D3D11 device failed"); return false; }
		log("DLSS init: D3D11 device ok");
		gl_device = interop::wglDXOpenDeviceNV(device.Get());
		if (!gl_device) { log("DLSS: wglDXOpenDeviceNV failed (%lu)", GetLastError()); return false; }
		log("DLSS init: interop device ok, compiling GL shaders");
		const GLuint vs = compile(interop::GL_VERTEX_SHADER_, kVertex), fs = compile(interop::GL_FRAGMENT_SHADER_, kFragment);
		if (!vs || !fs) return false;
		program = interop::glCreateProgram();
		interop::glAttachShader(program, vs); interop::glAttachShader(program, fs);
		interop::glLinkProgram(program);
		GLint ok = 0; interop::glGetProgramiv(program, interop::GL_LINK_STATUS_, &ok);
		interop::glDeleteShader(vs); interop::glDeleteShader(fs);
		if (!ok) { char text[1024]; interop::glGetProgramInfoLog(program, sizeof text, nullptr, text); log("DLSS GL link error: %s", text); return false; }
		u_depth = interop::glGetUniformLocation(program, "uDepth"); u_inv = interop::glGetUniformLocation(program, "uInv[0]");
		u_prev = interop::glGetUniformLocation(program, "uPrev[0]"); u_jitter = interop::glGetUniformLocation(program, "uJitter");
		u_size = interop::glGetUniformLocation(program, "uSize");
		u_inv_scale = interop::glGetUniformLocation(program, "uInvScale");
		u_near_depth = interop::glGetUniformLocation(program, "uNearDepth");
		log("DLSS init: GL program ok");
		interop::glGenVertexArrays(1, &vao);
		interop::glGenFramebuffers(1, &fbo); interop::glGenFramebuffers(1, &blit_fbo);
		interop::glGenSamplers(1, &sampler);
		interop::glSamplerParameteri(sampler, interop::GL_TEXTURE_MIN_FILTER_, interop::GL_NEAREST_);
		interop::glSamplerParameteri(sampler, interop::GL_TEXTURE_MAG_FILTER_, interop::GL_NEAREST_);
		interop::glSamplerParameteri(sampler, interop::GL_TEXTURE_WRAP_S_, interop::GL_CLAMP_TO_EDGE_);
		interop::glSamplerParameteri(sampler, interop::GL_TEXTURE_WRAP_T_, interop::GL_CLAMP_TO_EDGE_);
		interop::glGenSamplers(1, &linear);
		interop::glSamplerParameteri(linear, interop::GL_TEXTURE_MIN_FILTER_, GL_LINEAR); interop::glSamplerParameteri(linear, interop::GL_TEXTURE_MAG_FILTER_, GL_LINEAR);
		interop::glSamplerParameteri(linear, interop::GL_TEXTURE_WRAP_S_, interop::GL_CLAMP_TO_EDGE_); interop::glSamplerParameteri(linear, interop::GL_TEXTURE_WRAP_T_, interop::GL_CLAMP_TO_EDGE_);
		interop::glCreateFramebuffers(1, &pass_fbo);
		if (!make_pass(expose, kExpose) || !make_pass(smooth, kSmooth) || !make_pass(finish, kFinish)) return false;
		{
			GLint old_fbo = 0; glGetIntegerv(interop::GL_DRAW_FRAMEBUFFER_BINDING_, &old_fbo);
			interop::glBindFramebuffer(interop::GL_FRAMEBUFFER_, fbo);
			const GLenum buffers[2] = { interop::GL_COLOR_ATTACHMENT0_, interop::GL_COLOR_ATTACHMENT1_ };
			interop::glDrawBuffers(2, buffers);
			interop::glBindFramebuffer(interop::GL_FRAMEBUFFER_, old_fbo);
		}

		log("DLSS init: GL objects ok, starting NGX");
		const wchar_t *paths[]{dir};
		NVSDK_NGX_FeatureCommonInfo info{};
		info.PathListInfo.Path = paths; info.PathListInfo.Length = 1;
		const auto init_result = NVSDK_NGX_D3D11_Init_with_ProjectID("7be1c4d2-3f95-4a68-9c07-d15e8a42b6f3",
			NVSDK_NGX_ENGINE_TYPE_CUSTOM, "1.0", dir, device.Get(), &info);
		ngx = NVSDK_NGX_SUCCEED(init_result);
		const auto capability = ngx ? NVSDK_NGX_D3D11_GetCapabilityParameters(&parameters) : init_result;
		int available = 0;
		if (parameters) NVSDK_NGX_Parameter_GetI(parameters, NVSDK_NGX_Parameter_SuperSampling_Available, &available);
		log("NGX init=0x%08x capability=0x%08x DLSS available=%d", init_result, capability, available);
		if (!ngx || NVSDK_NGX_FAILED(capability) || !available) return false;
		failed = false; ready = true;
		return true;
	}

	int shown = 0; // frames since DLSS started
	void release_feature() {
		if (feature) NVSDK_NGX_D3D11_ReleaseFeature(feature);
		feature = nullptr;
		if (smoothed) glDeleteTextures(1, &smoothed);
		smoothed = 0;
		color.destroy(gl_device); depth.destroy(gl_device); motion.destroy(gl_device); output.destroy(gl_device);
		width = height = out_width = out_height = 0; last_eval = ~0ull; shown = 0;
	}

	// The copy to and from the game's image needs the same bit layout, so the shared textures follow its format.
	GLint format = 0; bool hdr = false; // set by run()
	DXGI_FORMAT shared_format() {
		switch (format) {
		case 0x8058: case 0x8C43: hdr = false; return DXGI_FORMAT_R8G8B8A8_UNORM;  // GL_RGBA8, GL_SRGB8_ALPHA8
		case 0x8059: hdr = false; return DXGI_FORMAT_R10G10B10A2_UNORM;
		case 0x8C3A: hdr = true; return DXGI_FORMAT_R11G11B10_FLOAT;
		case 0x881A: hdr = true; return DXGI_FORMAT_R16G16B16A16_FLOAT;
		default: return DXGI_FORMAT_UNKNOWN;
		}
	}
	unsigned model = 0, created_model = 0; // DLSS render preset hint, 0 = the runtime's default
	// w x h: render size (DLSS inputs); ow x oh: output size. Equal sizes are DLAA.
	bool ensure(UINT w, UINT h, UINT ow, UINT oh) {
		if (feature && width == w && height == h && out_width == ow && out_height == oh && created_model == model) return true;
		release_feature();
		const DXGI_FORMAT layout = shared_format();
		if (layout == DXGI_FORMAT_UNKNOWN) { log("DLSS: scene colour format 0x%x is not supported", format); failed = true; return false; }
		if (!color.create(device.Get(), gl_device, w, h, layout) ||
			!output.create(device.Get(), gl_device, ow, oh, layout) ||
			!depth.create(device.Get(), gl_device, w, h, DXGI_FORMAT_R32_FLOAT) ||
			!motion.create(device.Get(), gl_device, w, h, DXGI_FORMAT_R16G16_FLOAT))
		{ log("DLSS: shared texture creation failed"); failed = true; return false; }
		width = w; height = h; out_width = ow; out_height = oh;
		interop::glCreateTextures(GL_TEXTURE_2D, 1, &smoothed); interop::glTextureStorage2D(smoothed, 1, 0x8058 /* GL_RGBA8 */, ow, oh);
		NVSDK_NGX_DLSS_Create_Params params{};
		params.Feature.InWidth = w; params.Feature.InHeight = h;
		params.Feature.InTargetWidth = ow; params.Feature.InTargetHeight = oh;
		const float ratio = float(w) / float(ow);
		params.Feature.InPerfQualityValue = ratio > 0.99f ? NVSDK_NGX_PerfQuality_Value_DLAA : ratio > 0.62f ? NVSDK_NGX_PerfQuality_Value_MaxQuality :
			ratio > 0.54f ? NVSDK_NGX_PerfQuality_Value_Balanced : ratio > 0.42f ? NVSDK_NGX_PerfQuality_Value_MaxPerf : NVSDK_NGX_PerfQuality_Value_UltraPerformance;
		params.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes | (hdr ? NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_AutoExposure : 0); // depth is not inverted
		for (const char *key : { NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality,
				NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance,
				NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraPerformance, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraQuality })
			NVSDK_NGX_Parameter_SetUI(parameters, key, model);
		created_model = model;
		const auto result = NGX_D3D11_CREATE_DLSS_EXT(ctx.Get(), &feature, parameters, &params);
		log("DLSS create %ux%u -> %ux%u model %u result=0x%08x", w, h, ow, oh, model, result);
		if (NVSDK_NGX_FAILED(result)) { failed = true; return false; }
		return true;
	}

	// invvp / prevvp: 16 floats, row major as the game stores them (4 rows of vec4).
	// The game's colour and depth hold the render image in their lower-left w x h. The result (ow x oh)
	// is copied into dest: game_color itself for DLAA, a full-size texture of the add-on for SR.
	// inv_scale: what screen uv is multiplied by for the inverse matrix (the render fraction or 1).
	bool run(GLuint game_color, GLuint game_depth, UINT w, UINT h, UINT ow, UINT oh, const float inv_scale[2],
		const float *invvp, const float *prevvp, const float jitter[2], uint64_t frame, bool reset, float sharpness, GLuint dest) {
		if (!ready || failed) return false;
		GLint now_format = 0; interop::glGetTextureLevelParameteriv(game_color, 0, 0x1003 /* GL_TEXTURE_INTERNAL_FORMAT */, &now_format);
		if (now_format != format) { if (feature) release_feature(); format = now_format; log("scene colour format 0x%x", format); }
		if (!feature) log("DLSS run: creating feature");
		if (!ensure(w, h, ow, oh)) return false;
		HANDLE objects[4] = { color.object, depth.object, motion.object, output.object };
		if (evaluations < 3) log("DLSS run: lock, copy, GL pass");
		if (!interop::wglDXLockObjectsNV(gl_device, 4, objects)) { log("DLSS: lock failed (%lu)", GetLastError()); failed = true; return false; }
		if (!ldr()) interop::glCopyImageSubData(game_color, GL_TEXTURE_2D, 0, 0, 0, 0, color.gl, GL_TEXTURE_2D, 0, 0, 0, 0, w, h, 1);
		{
			const GlState saved;
			interop::glBindFramebuffer(interop::GL_FRAMEBUFFER_, fbo);
			interop::glFramebufferTexture2D(interop::GL_FRAMEBUFFER_, interop::GL_COLOR_ATTACHMENT0_, GL_TEXTURE_2D, depth.gl, 0);
			interop::glFramebufferTexture2D(interop::GL_FRAMEBUFFER_, interop::GL_COLOR_ATTACHMENT1_, GL_TEXTURE_2D, motion.gl, 0);
			if (interop::glCheckFramebufferStatus(interop::GL_FRAMEBUFFER_) == interop::GL_FRAMEBUFFER_COMPLETE_) {
				plain_state();
				interop::glViewportIndexedf(0, 0, 0, float(w), float(h));
				interop::glUseProgram(program);
				interop::glBindVertexArray(vao);
				interop::glActiveTexture(interop::GL_TEXTURE0_ + 15);
				glBindTexture(GL_TEXTURE_2D, game_depth);
				interop::glBindSampler(15, sampler);
				interop::glUniform1i(u_depth, 15);
				interop::glUniform4fv(u_inv, 4, invvp);
				interop::glUniform4fv(u_prev, 4, prevvp);
				interop::glUniform2f(u_jitter, jitter[0], jitter[1]);
				interop::glUniform2f(u_size, float(w), float(h));
				interop::glUniform2f(u_inv_scale, inv_scale[0], inv_scale[1]);
				// Forward z with near plane 6 and no far plane: window depth = 1 - 6 / view distance.
				interop::glUniform1f(u_near_depth, hands_distance > 6.0f ? 1.0f - 6.0f / hands_distance : 0.0f);
				glDrawArrays(interop::GL_TRIANGLES_, 0, 3);
				if (draw_objects) draw_objects(depth.gl, motion.gl, w, h, jitter);
			}
			plain_state();
			if (ldr()) draw_pass(expose, game_color, color.gl, w, h, false, display_scale, 0.0f);
		}
		const bool do_reset = reset || last_eval == ~0ull || last_eval + 1 != frame;
		interop::wglDXUnlockObjectsNV(gl_device, 4, objects);

		if (evaluations < 3) log("DLSS run: evaluate");
		NVSDK_NGX_D3D11_DLSS_Eval_Params params{};
		params.Feature.pInColor = color.d3d.Get(); params.Feature.pInOutput = output.d3d.Get();
		params.pInDepth = depth.d3d.Get(); params.pInMotionVectors = motion.d3d.Get();
		params.InRenderSubrectDimensions.Width = w; params.InRenderSubrectDimensions.Height = h;
		params.InMVScaleX = params.InMVScaleY = 1;
		params.InJitterOffsetX = jitter[0]; params.InJitterOffsetY = jitter[1];
		params.InReset = do_reset;
		const auto result = NGX_D3D11_EVALUATE_DLSS_EXT(ctx.Get(), feature, parameters, &params);
		if (NVSDK_NGX_FAILED(result)) { failed = true; log("DLSS evaluate failed=0x%08x", result); return false; }
		if (last_eval == ~0ull) log("DLSS evaluate ok, jitter=(%g,%g)", jitter[0], jitter[1]);
		last_eval = frame; ++evaluations;
		// The first two frames only warm DLSS up: the game's own picture is shown, in case the first output is not usable yet.
		if (dest == game_color && shown < 2) { ++shown; return true; }
		if (evaluations < 5) log("DLSS run: copy back");
		if (!interop::wglDXLockObjectsNV(gl_device, 4, objects)) { failed = true; return false; }
		const GLuint result_texture = output.gl;
		if (ldr()) {
			const GlState saved;
			plain_state();
			const bool edges = edge_strength > 0.001f;
			const float unit[3] = { 1.0f, 1.0f, 1.0f };
			if (edges) draw_pass(smooth, output.gl, smoothed, ow, oh, true, unit, edge_strength);
			glColorMask(1, 1, 1, 0); // the game's alpha stays
			draw_pass(finish, edges ? smoothed : output.gl, dest, ow, oh, false, display_scale, sharpness);
		} else interop::glCopyImageSubData(output.gl, GL_TEXTURE_2D, 0, 0, 0, 0, dest, GL_TEXTURE_2D, 0, 0, 0, 0, ow, oh, 1);
		interop::wglDXUnlockObjectsNV(gl_device, 4, objects);
		return true;
	}

	// The game is quitting. Without a current OpenGL context the shared textures cannot be released, so
	// then only DLSS itself is shut down and the device is left for the process to clean up.
	void close(bool gl_current) {
		if (!ready) return;
		ready = false; failed = true;
		if (gl_current) { stop(); failed = true; return; }
		if (feature) NVSDK_NGX_D3D11_ReleaseFeature(feature);
		feature = nullptr;
		if (parameters) NVSDK_NGX_D3D11_DestroyParameters(parameters);
		parameters = nullptr;
		if (ngx) NVSDK_NGX_D3D11_Shutdown1(device.Get());
		ngx = false;
		ctx->ClearState(); ctx->Flush();
		// Left alive on purpose, and forgotten, so a later start begins from nothing.
		for (Shared *t : { &color, &depth, &motion, &output }) { t->object = nullptr; t->gl = 0; t->d3d.Detach(); }
		smoothed = 0; ctx.Detach(); device.Detach();
		gl_device = nullptr; width = height = out_width = out_height = 0; last_eval = ~0ull;
	}

	void stop() {
		release_feature();
		if (parameters) NVSDK_NGX_D3D11_DestroyParameters(parameters);
		parameters = nullptr;
		if (ngx && device) NVSDK_NGX_D3D11_Shutdown1(device.Get());
		ngx = false;
		if (fbo) interop::glDeleteFramebuffers(1, &fbo);
		if (blit_fbo) interop::glDeleteFramebuffers(1, &blit_fbo);
		if (gl_device) interop::wglDXCloseDeviceNV(gl_device);
		gl_device = nullptr; fbo = blit_fbo = 0; ready = failed = false;
		ctx.Reset(); device.Reset();
	}
};
}
