// Support for bridge.cpp and NVIDIA's library that is easier to write on the MinGW side.
#include <windows.h>
#include <cstdlib>
extern "C" {
static SRWLOCK g_static_lock = SRWLOCK_INIT;
void bridge_static_lock(void) { AcquireSRWLockExclusive(&g_static_lock); }
void bridge_static_unlock(void) { ReleaseSRWLockExclusive(&g_static_lock); }
void bridge_wait(void) { Sleep(1); }
// operator new / delete under their Microsoft names
void *ms_new(size_t n) __asm__("??2@YAPEAX_K@Z");
void *ms_new(size_t n) { void *p = malloc(n ? n : 1); if (!p) abort(); return p; }
void ms_delete(void *p) __asm__("??3@YAXPEAX@Z");
void ms_delete(void *p) { free(p); }
}
extern "C" int _fltused = 1;
