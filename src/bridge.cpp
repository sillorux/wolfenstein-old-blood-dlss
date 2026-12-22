// Compiled with --target=x86_64-pc-windows-msvc and no C++ library. See bridge.h.
#include <reshade_api.hpp>
using namespace reshade::api;
extern "C" {
bool bridge_is_opengl(void *d) { return static_cast<device *>(d)->get_api() == device_api::opengl; }
device *bridge_device(void *c) { return static_cast<command_list *>(c)->get_device(); }
device *bridge_runtime_device(void *r) { return static_cast<effect_runtime *>(r)->get_device(); }
void bridge_view_size(void *c, uint64_t view, uint32_t *w, uint32_t *h)
{
	device *dev = static_cast<command_list *>(c)->get_device();
	const resource_desc d = dev->get_resource_desc(dev->get_resource_from_view({ view }));
	*w = d.texture.width; *h = d.texture.height;
}
void bridge_viewport(void *c, const viewport *v) { static_cast<command_list *>(c)->bind_viewports(0, 1, v); }

// Pieces of the Microsoft runtime that NVIDIA's link library expects to be linked in statically.
uintptr_t __security_cookie = 0x00002B992DDFA232ull;
void __security_check_cookie(uintptr_t) {}
int __GSHandlerCheck(void *, void *, void *, void *) { return 1; } // ExceptionContinueSearch
int __CxxFrameHandler3(void *, void *, void *, void *);
int __GSHandlerCheck_EH(void *a, void *b, void *c, void *d) { return __CxxFrameHandler3(a, b, c, d); }
static void allow(uintptr_t) {}
void (*__guard_check_icall_fptr)(uintptr_t) = allow;
void bridge_static_lock(void); void bridge_static_unlock(void);
// Thread-safe function statics, as the Microsoft runtime does them.
int _Init_global_epoch = int(0x80000000);
__declspec(thread) int _Init_thread_epoch = int(0x80000000);
void bridge_wait(void);
void _Init_thread_header(int *once)
{
	bridge_static_lock();
	if (*once == 0) *once = -1;
	else { while (*once == -1) { bridge_static_unlock(); bridge_wait(); bridge_static_lock(); if (*once == 0) { *once = -1; bridge_static_unlock(); return; } } _Init_thread_epoch = _Init_global_epoch; }
	bridge_static_unlock();
}
void _Init_thread_footer(int *once) { bridge_static_lock(); *once = ++_Init_global_epoch; _Init_thread_epoch = _Init_global_epoch; bridge_static_unlock(); }
}
