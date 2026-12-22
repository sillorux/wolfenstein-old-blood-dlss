#pragma once
// ReShade's interfaces use the Microsoft C++ calling convention. This mod is built with MinGW, whose
// classes are laid out differently, so every call into a ReShade object goes through these plain C
// functions, which bridge.cpp compiles for the Microsoft convention.
#include <cstdint>
extern "C" {
bool bridge_is_opengl(void *device);
reshade::api::device *bridge_device(void *command_list);
reshade::api::device *bridge_runtime_device(void *runtime);
void bridge_view_size(void *command_list, uint64_t view, uint32_t *w, uint32_t *h);
void bridge_viewport(void *command_list, const reshade::api::viewport *v);
}
