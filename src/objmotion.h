// Included by core.cpp after dlss.h. Motion vectors for everything that moves on its own: characters,
// first-person hands and weapon, doors, vehicles.
//
// While the game draws the scene, each depth-writing mesh draw is noted: its geometry, the constants
// of its vertex shader and a GPU copy of its bone matrices. Just before DLSS runs, the draws that
// moved are drawn again into the motion texture with a program made from the game's own vertex
// shader: its main() runs twice, once on this frame's constants and bones and once on last frame's.
// The camera motion written before stays wherever no such draw is the visible surface.
#pragma once

namespace objmotion
{
constexpr GLuint kNowBinding = 13, kThenBinding = 14; // uniform buffer slots, restored after use
constexpr GLint kDepthUnit = 15;
constexpr ptrdiff_t kBlock = 12288, kRegion = 6 << 20; // the game's bone block; copies per frame
constexpr int kRegions = 3;

struct Uniform { std::string name; int size = 1; GLint game = -1, now = -1, then = -1; };
struct Program
{
	bool usable = false, bones = false;
	uint32_t vs = 0;
	int skinning = -1; // float offset of hardwareSkinning in Draw::constants; its x switches bones on
	GLuint block = ~0u; int told = 0; // the game program's bone block; what was logged about it
	int row = -1, words = 0; // float offset of the position matrix in Draw::constants; total floats
	std::vector<Uniform> uniforms;
	GLuint program = 0;
	GLint u_depth = -1, u_size = -1;
	std::vector<float> shadow; // the game's current values, 4 floats per uniform location
};
struct Draw
{
	GLuint source = 0, vao = 0, ibo = 0;
	uint32_t vs = 0, count = 0, first = 0, index_size = 2; int32_t base = 0;
	GLenum mode = 4; bool restart = false, restart_fixed = false; // how the game draws it: list or strip
	ptrdiff_t bones = -1;
	std::vector<float> constants;
	bool claimed = false;
	// For models the game poses itself: it writes them to a new place in its buffers every frame.
	uint64_t loose_key(bool with_place) const
	{
		uint64_t h = 1469598103934665603ull;
		for (uint64_t v : { uint64_t(vs), uint64_t(count), uint64_t(with_place ? ibo : 0), uint64_t(with_place ? first : 0) }) h = (h ^ v) * 1099511628211ull;
		return h;
	}
	// Without the vertex array: meshes with a morph stream (the first-person arms) alternate between two
	// arrays, one per frame, over the same positions and indices.
	uint64_t key() const
	{
		uint64_t h = 1469598103934665603ull;
		for (uint64_t v : { uint64_t(vs), uint64_t(ibo), uint64_t(count), uint64_t(first), uint64_t(uint32_t(base)) }) h = (h ^ v) * 1099511628211ull;
		return h;
	}
};

bool enabled = true; unsigned builds = 0;
bool bones_missing = false; // an animated model whose bones could not be found
std::unordered_map<GLuint, Program> programs;
std::vector<Draw> now, then;
std::unordered_set<uint64_t> seen; // meshes noted this frame, to skip their later passes
uint64_t now_frame = 0, then_frame = 0;
GLuint ring = 0, fbo = 0;
ptrdiff_t ring_used = 0; int region = 0;
struct Stats { unsigned noted = 0, drawn = 0, still = 0, fresh = 0, failed = 0; double note_us = 0, draw_us = 0; } stats, last_stats;

double clock_us() { LARGE_INTEGER t, f; QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f); return double(t.QuadPart) * 1e6 / double(f.QuadPart); }
bool word(char c) { return isalnum((unsigned char)c) || c == '_'; }

std::string rename(const std::string &text, const std::vector<std::string> &names)
{
	std::string out; out.reserve(text.size() + 1024);
	for (size_t i = 0; i < text.size();)
	{
		if (!word(text[i])) { out += text[i++]; continue; }
		size_t end = i; while (end < text.size() && word(text[end])) ++end;
		const std::string token = text.substr(i, end - i);
		if (std::find(names.begin(), names.end(), token) != names.end()) out += "then"; // no underscore: GL reserves names with two in a row, and the game has _va_
		out += token; i = end;
	}
	return out;
}

GLuint compile(GLenum type, const std::string &source, void (*log)(const char *, ...))
{
	const GLuint shader = interop::glCreateShader(type);
	const char *text = source.c_str();
	interop::glShaderSource(shader, 1, &text, nullptr); interop::glCompileShader(shader);
	GLint ok = 0; interop::glGetShaderiv(shader, interop::GL_COMPILE_STATUS_, &ok);
	if (ok) return shader;
	char message[600] = {}; interop::glGetShaderInfoLog(shader, sizeof message, nullptr, message);
	log("object motion: shader error: %s", message); interop::glDeleteShader(shader);
	return 0;
}

// Reads the game's vertex shader: its constants, its bone block and which constants hold the position
// matrix. The program itself is built later, when a draw first needs it.
void parse(Program &p, GLuint game, const std::string &source)
{
	if (source.find("uniform sampler") != std::string::npos) return;
	const size_t at = source.find("gl_Position.x = dot");
	const size_t row = at == std::string::npos ? at : source.find("_va_[", at);
	if (row == std::string::npos || row > source.find(';', at)) return;
	p.row = atoi(source.c_str() + row + 5) * 4;
	for (size_t i = 0; (i = source.find("uniform vec4 ", i)) != std::string::npos;)
	{
		i += 13;
		Uniform u; while (i < source.size() && word(source[i])) u.name += source[i++];
		while (source[i] == ' ') ++i;
		if (source[i] == '[') u.size = atoi(source.c_str() + i + 1);
		u.game = interop::glGetUniformLocation(game, (u.name + (source[i] == '[' ? "[0]" : "")).c_str());
		if (u.name == "_va_") { if (p.words) return; p.uniforms.insert(p.uniforms.begin(), u); p.words = u.size * 4; }
		else p.uniforms.push_back(u);
	}
	if (p.uniforms.empty() || p.uniforms[0].name != "_va_" || p.uniforms[0].game < 0 || p.row + 16 > p.words) return;
	p.words = 0; for (const Uniform &u : p.uniforms) { if (u.name == "hardwareSkinning") p.skinning = p.words; p.words += u.size * 4; }
	p.bones = source.find("uniform matrices_ubo") != std::string::npos;
	if (p.bones) p.block = interop::glGetUniformBlockIndex(game, "matrices_ubo");
	// Values set before this core saw the program; push_constants keeps them current from here on.
	for (const Uniform &u : p.uniforms)
	{
		if (u.game < 0) continue;
		if (p.shadow.size() < size_t(u.game + u.size) * 4) p.shadow.resize(size_t(u.game + u.size) * 4);
		for (int k = 0; k < u.size; ++k) interop::glGetUniformfv(game, u.game + k, &p.shadow[size_t(u.game + k) * 4]);
	}
	p.usable = true;
}

// The game links one vertex shader into many programs. The motion program made from it is the same each time unless
// the attribute slots differ, and building one can take a tenth of a second: so each is built once and shared.
std::unordered_map<std::string, GLuint> shared;
void (*on_build)(uint32_t vs) = nullptr;
bool build(Program &p, GLuint game, const std::string &source, void (*log)(const char *, ...))
{
	const size_t main = source.find("void main");
	if (main == std::string::npos) return false;
	// Same attribute slots as the game's program, so its vertex arrays fit.
	std::vector<std::pair<std::string, GLint>> slots; std::string key = std::to_string(p.vs);
	for (size_t i = 0; (i = source.find("\nin vec", i)) != std::string::npos;)
	{
		i += 9; std::string name; while (i < source.size() && word(source[i])) name += source[i++];
		const GLint slot = interop::glGetAttribLocation(game, name.c_str()); slots.emplace_back(name, slot); key += "," + std::to_string(slot);
	}
	const auto found = shared.find(key);
	if (found != shared.end()) p.program = found->second;
	else
	{
	std::vector<std::string> names{ "matrices_ubo", "matrices" };
	std::string declarations;
	for (const Uniform &u : p.uniforms) { names.push_back(u.name); declarations += "uniform vec4 then" + u.name + (u.size > 1 ? "[" + std::to_string(u.size) + "]" : "") + ";\n"; }
	if (p.bones) declarations += "uniform thenmatrices_ubo { vec4 thenmatrices[768]; };\n";
	std::string body = source.substr(main); body.erase(body.find_last_not_of(" \t\r\n") + 1);
	const std::string tail = body.substr(9); // after "void main"
	const std::string vertex = source.substr(0, main) + declarations + "out vec4 tob_now;\nout vec4 tob_then;\n" +
		"void now_main" + tail + "\nvoid then_main" + rename(tail, names) +
		"\nvoid main() { then_main(); tob_then = gl_Position; now_main(); tob_now = gl_Position; }\n";
	// Visible surfaces only: the game's depth decides. That also handles alpha-tested holes.
	static const char *fragment = R"(#version 150
uniform sampler2D uDepth;
uniform vec2 uSize;
in vec4 tob_now;
in vec4 tob_then;
out vec2 oMotion;
void main() {
	float slope = fwidth(gl_FragCoord.z);
	float scene = texelFetch(uDepth, ivec2(gl_FragCoord.xy), 0).r;
	if (abs(scene - gl_FragCoord.z) > slope * 2.0 + 4e-7) discard;
	if (tob_then.w < 0.0001 || tob_now.w < 0.0001) discard;
	vec2 motion = (tob_then.xy / tob_then.w - tob_now.xy / tob_now.w) * 0.5 * uSize;
	if (any(greaterThan(abs(motion), uSize * 0.5))) discard;
	oMotion = motion;
})";
	const GLuint vs = compile(interop::GL_VERTEX_SHADER_, vertex, log), fs = vs ? compile(interop::GL_FRAGMENT_SHADER_, fragment, log) : 0;
	if (!vs || !fs) return false;
	p.program = interop::glCreateProgram();
	interop::glAttachShader(p.program, vs); interop::glAttachShader(p.program, fs);
	for (const auto &[name, slot] : slots) if (slot >= 0) interop::glBindAttribLocation(p.program, GLuint(slot), name.c_str());
	interop::glLinkProgram(p.program);
	interop::glDeleteShader(vs); interop::glDeleteShader(fs);
	GLint ok = 0; interop::glGetProgramiv(p.program, interop::GL_LINK_STATUS_, &ok);
	if (!ok) { char message[600] = {}; interop::glGetProgramInfoLog(p.program, sizeof message, nullptr, message); log("object motion: link error for %08x: %s", p.vs, message); return false; }
	shared[key] = p.program;
	log("object motion: program for vertex shader %08x built", p.vs); ++builds;
	if (on_build) on_build(p.vs);
	}
	for (Uniform &u : p.uniforms)
	{
		const std::string index = u.size > 1 ? "[0]" : "";
		u.now = interop::glGetUniformLocation(p.program, (u.name + index).c_str());
		u.then = interop::glGetUniformLocation(p.program, ("then" + u.name + index).c_str());
	}
	p.u_depth = interop::glGetUniformLocation(p.program, "uDepth"); p.u_size = interop::glGetUniformLocation(p.program, "uSize");
	if (p.bones)
	{
		const GLuint a = interop::glGetUniformBlockIndex(p.program, "matrices_ubo"), b = interop::glGetUniformBlockIndex(p.program, "thenmatrices_ubo");
		if (a != ~0u) interop::glUniformBlockBinding(p.program, a, kNowBinding);
		if (b != ~0u) interop::glUniformBlockBinding(p.program, b, kThenBinding);
	}
	return true;
}

// The game set constants of its current program: first is the uniform location times 4.
void constants(GLuint game, uint32_t first, uint32_t count, const void *values)
{
	const auto it = programs.find(game);
	if (it == programs.end() || !it->second.usable) return;
	std::vector<float> &s = it->second.shadow;
	if (first >= s.size()) return;
	memcpy(&s[first], values, (std::min)(size_t(count), s.size() - first) * 4);
}

// A mesh draw into the scene is about to happen. source() returns the vertex shader's text.
template <typename Source>
void note(uint64_t frame, GLuint game, uint32_t vs, Source source, uint32_t count, uint32_t first, int32_t base, uint32_t index_size, GLenum mode, void (*log)(const char *, ...))
{
	const double begin = clock_us();
	if (now_frame != frame)
	{
		std::swap(now, then); then_frame = now_frame; now_frame = frame;
		now.clear(); seen.clear(); region = (region + 1) % kRegions; ring_used = 0;
	}
	auto it = programs.find(game);
	if (it == programs.end() || it->second.vs != vs)
	{
		it = programs.insert_or_assign(game, Program{}).first; it->second.vs = vs;
		parse(it->second, game, source());
	}
	Program &p = it->second;
	GLboolean depth_write = GL_FALSE;
	if (p.usable) glGetBooleanv(GL_DEPTH_WRITEMASK, &depth_write);
	if (p.usable && depth_write)
	{
		GLint vao = 0, ibo = 0; glGetIntegerv(0x85B5, &vao); glGetIntegerv(0x8895, &ibo);
		Draw d; d.source = game; d.vs = vs; d.vao = GLuint(vao); d.ibo = GLuint(ibo); d.count = count; d.first = first; d.base = base; d.index_size = index_size; d.mode = mode;
		if (mode != 4) { d.restart = glIsEnabled(0x8F9D /* PRIMITIVE_RESTART */); d.restart_fixed = glIsEnabled(0x8D69 /* PRIMITIVE_RESTART_FIXED_INDEX */); }
		const float *matrix = &p.shadow[size_t(p.uniforms[0].game) * 4 + p.row];
		// Depth pre-pass and colour pass draw the same mesh with the same matrix: once is enough.
		uint64_t id = 1469598103934665603ull;
		for (uint64_t v : { uint64_t(d.vao), uint64_t(d.ibo), uint64_t(count), uint64_t(first), uint64_t(uint32_t(base)) }) id = (id ^ v) * 1099511628211ull;
		for (int i = 0; i < 16; ++i) { uint32_t bits; memcpy(&bits, matrix + i, 4); id = (id ^ bits) * 1099511628211ull; }
		if (vao && ibo && seen.insert(id).second)
		{
			d.constants.reserve(p.words);
			for (const Uniform &u : p.uniforms)
			{
				if (u.game >= 0) d.constants.insert(d.constants.end(), &p.shadow[size_t(u.game) * 4], &p.shadow[size_t(u.game) * 4] + u.size * 4);
				else d.constants.insert(d.constants.end(), size_t(u.size) * 4, 0.0f);
			}
			bool good = true;
			if (p.bones)
			{
				// The bones are where this program's block points. Old Blood also draws models it has posed
				// itself with the same shaders: skinning is switched off then and no buffer is bound.
				const bool skinned = p.skinning < 0 || d.constants[p.skinning] != 0.0f;
				GLint slot = 0, buffer = 0; long long offset = 0, size = 0;
				if (p.block != ~0u) interop::glGetActiveUniformBlockiv(game, p.block, 0x8A3F /* UNIFORM_BLOCK_BINDING */, &slot);
				if (skinned)
				{
					interop::glGetIntegeri_v(0x8A28 /* UNIFORM_BUFFER_BINDING */, GLuint(slot), &buffer);
					interop::glGetInteger64i_v(0x8A29, GLuint(slot), &offset); interop::glGetInteger64i_v(0x8A2A, GLuint(slot), &size);
				}
				const int state = skinned ? buffer ? 1 : 2 : 4;
				if (!(p.told & state)) { p.told |= state; log("animated shader %08x: %s, slot %d buffer %d offset %lld size %lld", vs, skinned ? "bones" : "posed by the game", slot, buffer, offset, size); }
				if (skinned)
				{
					if (!ring) { interop::glCreateBuffers(1, &ring); interop::glNamedBufferData(ring, kRegion * kRegions + kBlock, nullptr, 0x88EA /* GL_DYNAMIC_COPY */); }
					if (size <= 0 || size > kBlock) size = kBlock;
					const ptrdiff_t room = ptrdiff_t(size + 255) & ~ptrdiff_t(255);
					good = buffer && ring_used + room <= kRegion;
					if (!buffer) bones_missing = true;
					if (good) { d.bones = region * kRegion + ring_used; interop::glCopyNamedBufferSubData(GLuint(buffer), ring, ptrdiff_t(offset), d.bones, ptrdiff_t(size)); ring_used += room; }
				}
			}
			if (good) { now.push_back(std::move(d)); ++stats.noted; }
		}
	}
	stats.note_us += clock_us() - begin;
}

bool invert(const float in[16], double out[16])
{
	double a[4][8] = {};
	for (int r = 0; r < 4; ++r) { for (int c = 0; c < 4; ++c) a[r][c] = in[r * 4 + c]; a[r][4 + r] = 1.0; }
	for (int c = 0; c < 4; ++c)
	{
		int pivot = c; for (int r = c + 1; r < 4; ++r) if (std::abs(a[r][c]) > std::abs(a[pivot][c])) pivot = r;
		if (std::abs(a[pivot][c]) < 1e-12) return false;
		if (pivot != c) for (int k = 0; k < 8; ++k) std::swap(a[c][k], a[pivot][k]);
		const double scale = 1.0 / a[c][c]; for (int k = 0; k < 8; ++k) a[c][k] *= scale;
		for (int r = 0; r < 4; ++r) if (r != c) { const double f = a[r][c]; for (int k = 0; k < 8; ++k) a[r][k] -= f * a[c][k]; }
	}
	for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) out[r * 4 + c] = a[r][4 + c];
	return true;
}
// Where the object's origin is in the world: only used to tell copies of one mesh apart.
void origin(const double inverse[16], const float *matrix, double out[3])
{
	for (int r = 0; r < 3; ++r) { out[r] = 0; for (int k = 0; k < 4; ++k) out[r] += inverse[r * 4 + k] * double(matrix[k * 4 + 3]); }
}

// Draws the moved meshes into the motion texture. depth is this frame's depth at render size; the
// viewport carries the same jitter as the game's draws, the vectors do not. The caller restores the
// GL state it saved (program, vertex array, framebuffer, viewport, texture unit 15, enables).
template <typename Source>
void replay(uint64_t frame, GLuint depth, GLuint motion, UINT w, UINT h, const float jitter[2], const float vp_now[16], const float vp_then[16], Source source, void (*log)(const char *, ...))
{
	if (!enabled || now_frame != frame || then_frame + 1 != frame || now.empty() || then.empty()) return;
	const double begin = clock_us();
	double inverse_now[16], inverse_then[16];
	if (!invert(vp_now, inverse_now) || !invert(vp_then, inverse_then)) return;
	// World geometry is placed by the camera matrix alone: the camera motion is exact there.
	std::vector<Draw *> match(now.size(), nullptr);
	std::vector<char> world(now.size(), 0);
	for (Draw &d : then) d.claimed = false;
	for (size_t i = 0; i < now.size(); ++i) world[i] = now[i].bones < 0 && !memcmp(now[i].constants.data() + programs[now[i].source].row, vp_now, 64);
	std::unordered_multimap<uint64_t, Draw *> before; before.reserve(then.size());
	for (Draw &d : then) before.emplace(d.key(), &d);
	for (size_t i = 0; i < now.size(); ++i)
	{
		const Draw &d = now[i];
		if (match[i] || world[i]) continue;
		const int row = programs[d.source].row;
		const auto range = before.equal_range(d.key());
		if (range.first == range.second) continue;
		const bool alone = std::next(range.first) == range.second;
		double here[3], nearest = 1e300;
		if (!alone) origin(inverse_now, d.constants.data() + row, here);
		for (auto it = range.first; it != range.second; ++it)
		{
			if (it->second->claimed || it->second->constants.size() != d.constants.size()) continue;
			double distance = 0;
			if (!alone) { double there[3]; origin(inverse_then, it->second->constants.data() + row, there); for (int k = 0; k < 3; ++k) distance += (here[k] - there[k]) * (here[k] - there[k]); }
			if (distance < nearest) { nearest = distance; match[i] = it->second; }
		}
		if (match[i] && !alone && nearest > 100.0 * 100.0) match[i] = nullptr;
		if (match[i]) match[i]->claimed = true;
	}

	// Animated models not found in the same place: first by the same indices, then by shape if only one has it.
	for (int pass = 0; pass < 2; ++pass)
	{
		std::unordered_map<uint64_t, std::pair<int, Draw *>> old; std::unordered_map<uint64_t, int> fresh;
		for (Draw &d : then) if (!d.claimed && programs[d.source].bones) { auto &o = old[d.loose_key(pass == 0)]; ++o.first; o.second = &d; }
		for (size_t i = 0; i < now.size(); ++i) if (!match[i] && !world[i] && programs[now[i].source].bones) ++fresh[now[i].loose_key(pass == 0)];
		for (size_t i = 0; i < now.size(); ++i)
		{
			if (match[i] || world[i] || !programs[now[i].source].bones) continue;
			const uint64_t key = now[i].loose_key(pass == 0);
			const auto o = old.find(key);
			if (o == old.end() || o->second.first != 1 || fresh[key] != 1 || o->second.second->constants.size() != now[i].constants.size()) continue;
			if ((o->second.second->bones < 0) != (now[i].bones < 0)) continue;
			match[i] = o->second.second; match[i]->claimed = true;
		}
	}

	const GLboolean old_restart = glIsEnabled(0x8F9D), old_fixed = glIsEnabled(0x8D69);
	GLint old_buffer[2] = {}, old_generic = 0; long long old_offset[2] = {}, old_size[2] = {};
	glGetIntegerv(0x8A28, &old_generic);
	for (int i = 0; i < 2; ++i) { interop::glGetIntegeri_v(0x8A28, kNowBinding + i, &old_buffer[i]); interop::glGetInteger64i_v(0x8A29, kNowBinding + i, &old_offset[i]); interop::glGetInteger64i_v(0x8A2A, kNowBinding + i, &old_size[i]); }
	if (!fbo) interop::glCreateFramebuffers(1, &fbo);
	interop::glNamedFramebufferTexture(fbo, interop::GL_COLOR_ATTACHMENT0_, motion, 0);
	interop::glBindFramebuffer(interop::GL_FRAMEBUFFER_, fbo);
	interop::glViewportIndexedf(0, jitter[0], jitter[1], float(w), float(h));
	interop::glActiveTexture(interop::GL_TEXTURE0_ + kDepthUnit);
	glBindTexture(GL_TEXTURE_2D, depth);

	GLuint bound = 0; const unsigned built_before = builds;
	for (size_t i = 0; i < now.size(); ++i)
	{
		const Draw &d = now[i];
		Program &p = programs[d.source];
		if (!p.usable) continue;
		if (world[i]) { ++stats.still; continue; }
		const float *matrix = d.constants.data() + p.row;
		const Draw *last = match[i];
		if (!last) // new this frame: camera motion is the best guess
		{
			++stats.fresh; continue;
		}
		if (!p.program)
		{
			if (builds > built_before) { ++stats.fresh; continue; } // one new shader per frame: the rest get camera motion until then
			if (!build(p, d.source, source(d.source), log)) { p.usable = false; ++stats.failed; continue; }
		}
		if (bound != p.program) { bound = p.program; interop::glUseProgram(bound); interop::glUniform1i(p.u_depth, kDepthUnit); interop::glUniform2f(p.u_size, float(w), float(h)); }
		size_t at = 0;
		for (const Uniform &u : p.uniforms)
		{
			if (u.now >= 0) interop::glUniform4fv(u.now, u.size, d.constants.data() + at);
			if (u.then >= 0) interop::glUniform4fv(u.then, u.size, last->constants.data() + at);
			at += size_t(u.size) * 4;
		}
		if (p.bones)
		{
			// Posed by the game: the shader does not read the bones, but the block still needs some buffer.
			if (!ring) { interop::glCreateBuffers(1, &ring); interop::glNamedBufferData(ring, kRegion * kRegions + kBlock, nullptr, 0x88EA /* GL_DYNAMIC_COPY */); }
			interop::glBindBufferRange(0x8A11, kNowBinding, ring, d.bones < 0 ? 0 : d.bones, kBlock);
			interop::glBindBufferRange(0x8A11, kThenBinding, ring, last->bones < 0 ? 0 : last->bones, kBlock);
		}
		interop::glBindVertexArray(d.vao);
		if (d.mode != 4) { d.restart ? glEnable(0x8F9D) : glDisable(0x8F9D); d.restart_fixed ? glEnable(0x8D69) : glDisable(0x8D69); }
		interop::glDrawElementsBaseVertex(d.mode, GLsizei(d.count), d.index_size == 4 ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT,
			reinterpret_cast<const void *>(size_t(d.first) * d.index_size), d.base);
		++stats.drawn;
	}
	for (int i = 0; i < 2; ++i)
	{
		if (old_buffer[i] && old_size[i]) interop::glBindBufferRange(0x8A11, kNowBinding + i, GLuint(old_buffer[i]), ptrdiff_t(old_offset[i]), ptrdiff_t(old_size[i]));
		else interop::glBindBufferBase(0x8A11, kNowBinding + i, GLuint(old_buffer[i]));
	}
	interop::glBindBuffer(0x8A11, GLuint(old_generic));
	old_restart ? glEnable(0x8F9D) : glDisable(0x8F9D); old_fixed ? glEnable(0x8D69) : glDisable(0x8D69);
	interop::glNamedFramebufferTexture(fbo, interop::GL_COLOR_ATTACHMENT0_, 0, 0);
	stats.draw_us += clock_us() - begin;
}

// Builds the motion program for a game program ahead of its first use. False if it cannot be used.
bool prepare(GLuint game, uint32_t vs, const std::string &source, void (*log)(const char *, ...))
{
	Program p; p.vs = vs; parse(p, game, source);
	return p.usable && build(p, game, source, log);
}

void end_frame() { last_stats = stats; stats = {}; }

void stop()
{
	for (const auto &it : shared) interop::glDeleteProgram(it.second);
	shared.clear(); programs.clear(); now.clear(); then.clear(); seen.clear(); now_frame = then_frame = 0;
	if (fbo) interop::glDeleteFramebuffers(1, &fbo);
	if (ring) interop::glDeleteBuffers(1, &ring);
	fbo = ring = 0;
}
}
