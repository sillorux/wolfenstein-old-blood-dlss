// Included by core.cpp. OpenGL <-> Direct3D 11 sharing through WGL_NV_DX_interop2. DLSS (NGX) runs
// on a private D3D11 device; GL textures of the game are copied into shared textures and back.
// Everything here runs on the render thread with the game's GL context current.
#pragma once

namespace interop {
using Microsoft::WRL::ComPtr;

#define TOB_GL_FUNCTIONS(X) \
	X(HANDLE, wglDXOpenDeviceNV, void *) \
	X(BOOL, wglDXCloseDeviceNV, HANDLE) \
	X(HANDLE, wglDXRegisterObjectNV, HANDLE, void *, GLuint, GLenum, GLenum) \
	X(BOOL, wglDXUnregisterObjectNV, HANDLE, HANDLE) \
	X(BOOL, wglDXLockObjectsNV, HANDLE, GLint, HANDLE *) \
	X(BOOL, wglDXUnlockObjectsNV, HANDLE, GLint, HANDLE *) \
	X(void, glGenFramebuffers, GLsizei, GLuint *) \
	X(void, glBindBuffer, GLenum, GLuint) \
	X(void, glClearBufferfv, GLenum, GLint, const GLfloat *) \
	X(void, glGenerateTextureMipmap, GLuint) \
	X(void, glProgramUniform4fv, GLuint, GLint, GLsizei, const GLfloat *) \
	X(void, glCreateBuffers, GLsizei, GLuint *) \
	X(void, glNamedBufferData, GLuint, ptrdiff_t, const void *, GLenum) \
	X(void, glCreateVertexArrays, GLsizei, GLuint *) \
	X(void, glVertexArrayVertexBuffer, GLuint, GLuint, GLuint, ptrdiff_t, GLsizei) \
	X(void, glEnableVertexArrayAttrib, GLuint, GLuint) \
	X(void, glVertexArrayAttribFormat, GLuint, GLuint, GLint, GLenum, GLboolean, GLuint) \
	X(void, glVertexArrayAttribBinding, GLuint, GLuint, GLuint) \
	X(GLint, glGetAttribLocation, GLuint, const char *) \
	X(void, glClearTexImage, GLuint, GLint, GLenum, GLenum, const void *) \
	X(void, glCreateTextures, GLenum, GLsizei, GLuint *) \
	X(void, glTextureStorage2D, GLuint, GLsizei, GLenum, GLsizei, GLsizei) \
	X(void, glCreateFramebuffers, GLsizei, GLuint *) \
	X(void, glNamedFramebufferTexture, GLuint, GLenum, GLuint, GLint) \
	X(void, glBlitNamedFramebuffer, GLuint, GLuint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum) \
	X(void, glGetUniformfv, GLuint, GLint, GLfloat *) \
	X(void, glGetTextureImage, GLuint, GLint, GLenum, GLenum, GLsizei, void *) \
	X(void, glGetTextureSubImage, GLuint, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei, GLenum, GLenum, GLsizei, void *) \
	X(void, glDeleteFramebuffers, GLsizei, const GLuint *) \
	X(void, glBindFramebuffer, GLenum, GLuint) \
	X(void, glFramebufferTexture2D, GLenum, GLenum, GLenum, GLuint, GLint) \
	X(void, glBlitFramebuffer, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum) \
	X(GLenum, glCheckFramebufferStatus, GLenum) \
	X(GLint, glGetUniformLocation, GLuint, const char *) \
	X(void, glGetUniformiv, GLuint, GLint, GLint *) \
	X(void, glActiveTexture, GLenum) \
	X(void, glGetTextureLevelParameteriv, GLuint, GLint, GLenum, GLint *) \
	X(GLuint, glCreateShader, GLenum) \
	X(void, glShaderSource, GLuint, GLsizei, const char *const *, const GLint *) \
	X(void, glCompileShader, GLuint) \
	X(void, glGetShaderiv, GLuint, GLenum, GLint *) \
	X(void, glGetShaderInfoLog, GLuint, GLsizei, GLsizei *, char *) \
	X(GLuint, glCreateProgram, void) \
	X(void, glAttachShader, GLuint, GLuint) \
	X(void, glLinkProgram, GLuint) \
	X(void, glGetProgramiv, GLuint, GLenum, GLint *) \
	X(void, glGetProgramInfoLog, GLuint, GLsizei, GLsizei *, char *) \
	X(void, glDeleteShader, GLuint) \
	X(void, glUseProgram, GLuint) \
	X(void, glUniform1i, GLint, GLint) \
	X(void, glUniform2f, GLint, GLfloat, GLfloat) \
	X(void, glUniform1f, GLint, GLfloat) \
	X(void, glUniform3f, GLint, GLfloat, GLfloat, GLfloat) \
	X(void, glUniform4fv, GLint, GLsizei, const GLfloat *) \
	X(void, glGenVertexArrays, GLsizei, GLuint *) \
	X(void, glBindVertexArray, GLuint) \
	X(void, glGenSamplers, GLsizei, GLuint *) \
	X(void, glBindSampler, GLuint, GLuint) \
	X(void, glSamplerParameteri, GLuint, GLenum, GLint) \
	X(void, glDrawBuffers, GLsizei, const GLenum *) \
	X(void, glCopyImageSubData, GLuint, GLenum, GLint, GLint, GLint, GLint, GLuint, GLenum, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei) \
	X(void, glViewportIndexedf, GLuint, GLfloat, GLfloat, GLfloat, GLfloat) \
	X(void, glGetFloati_v, GLenum, GLuint, GLfloat *) \
	X(void, glTextureView, GLuint, GLenum, GLuint, GLenum, GLuint, GLuint, GLuint, GLuint) \
	X(void, glTextureParameteri, GLuint, GLenum, GLint) \
	X(void, glTexStorage2D, GLenum, GLsizei, GLenum, GLsizei, GLsizei) \
	X(void, glBindAttribLocation, GLuint, GLuint, const char *) \
	X(GLuint, glGetUniformBlockIndex, GLuint, const char *) \
	X(void, glUniformBlockBinding, GLuint, GLuint, GLuint) \
	X(void, glGetActiveUniformBlockiv, GLuint, GLuint, GLenum, GLint *) \
	X(void, glBindBufferRange, GLenum, GLuint, GLuint, ptrdiff_t, ptrdiff_t) \
	X(void, glBindBufferBase, GLenum, GLuint, GLuint) \
	X(void, glCopyNamedBufferSubData, GLuint, GLuint, ptrdiff_t, ptrdiff_t, ptrdiff_t) \
	X(void, glGetIntegeri_v, GLenum, GLuint, GLint *) \
	X(void, glGetInteger64i_v, GLenum, GLuint, long long *) \
	X(void, glDrawElementsBaseVertex, GLenum, GLsizei, GLenum, const void *, GLint) \
	X(void, glDeleteProgram, GLuint) \
	X(GLboolean, glIsProgram, GLuint) \
	X(void, glDeleteBuffers, GLsizei, const GLuint *) \
	X(void, glGetQueryiv, GLenum, GLenum, GLint *) \
	X(void, glGetQueryObjectuiv, GLuint, GLenum, GLuint *) \
	X(void *, glFenceSync, GLenum, GLbitfield) \
	X(GLenum, glClientWaitSync, void *, GLbitfield, unsigned long long) \
	X(void, glDeleteSync, void *) \
	X(void *, glMapNamedBufferRange, GLuint, ptrdiff_t, ptrdiff_t, GLbitfield) \
	X(GLboolean, glUnmapNamedBuffer, GLuint) \
	X(void, glClearNamedFramebufferfv, GLuint, GLenum, GLint, const GLfloat *)

#define X(ret, name, ...) inline ret (WINAPI *name)(__VA_ARGS__) = nullptr;
TOB_GL_FUNCTIONS(X)
#undef X

constexpr GLenum GL_READ_FRAMEBUFFER_ = 0x8CA8, GL_DRAW_FRAMEBUFFER_ = 0x8CA9, GL_READ_FRAMEBUFFER_BINDING_ = 0x8CAA;
constexpr GLenum GL_FRAMEBUFFER_ = 0x8D40, GL_DRAW_FRAMEBUFFER_BINDING_ = 0x8CA6, GL_COLOR_ATTACHMENT0_ = 0x8CE0,
	GL_FRAMEBUFFER_COMPLETE_ = 0x8CD5;
using GLchar_ = char;
constexpr GLenum GL_FRAGMENT_SHADER_ = 0x8B30, GL_VERTEX_SHADER_ = 0x8B31, GL_COMPILE_STATUS_ = 0x8B81, GL_LINK_STATUS_ = 0x8B82,
	GL_CURRENT_PROGRAM_ = 0x8B8D, GL_VERTEX_ARRAY_BINDING_ = 0x85B5, GL_SAMPLER_BINDING_ = 0x8919, GL_VIEWPORT_ = 0x0BA2,
	GL_COLOR_ATTACHMENT1_ = 0x8CE1, GL_TEXTURE_MIN_FILTER_ = 0x2801, GL_TEXTURE_MAG_FILTER_ = 0x2800, GL_NEAREST_ = 0x2600,
	GL_TEXTURE_WRAP_S_ = 0x2802, GL_TEXTURE_WRAP_T_ = 0x2803, GL_CLAMP_TO_EDGE_ = 0x812F, GL_TRIANGLES_ = 0x0004,
	GL_R32F_ = 0x822E, GL_RG16F_ = 0x822F, GL_RGBA8_ = 0x8058, GL_FRAMEBUFFER_SRGB_ = 0x8DB9, GL_DEPTH_STENCIL_TEXTURE_MODE_ = 0x90EA,
	GL_STENCIL_TEST_ = 0x0B90, GL_BLEND_ = 0x0BE2, GL_CULL_FACE_ = 0x0B44, GL_DEPTH_TEST_ = 0x0B71, GL_SCISSOR_TEST_ = 0x0C11;
constexpr GLenum GL_DEPTH24_STENCIL8_ = 0x88F0, GL_STENCIL_INDEX_ = 0x1901;
constexpr GLenum GL_ACTIVE_TEXTURE_ = 0x84E0, GL_TEXTURE0_ = 0x84C0;
constexpr GLenum WGL_ACCESS_READ_WRITE_NV_ = 0x0001;

inline bool load_functions(void (*log)(const char *, ...))
{
	bool ok = true;
#define X(ret, name, ...) \
	name = reinterpret_cast<decltype(name)>(wglGetProcAddress(#name)); \
	if (!name) { log("interop: missing %s", #name); ok = false; }
	TOB_GL_FUNCTIONS(X)
#undef X
	return ok;
}
}
