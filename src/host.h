#pragma once
// ABI between the permanent loader and the hot-swappable core. A change here needs a game restart.
#include <imgui.h>
#include <reshade.hpp>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>

namespace tob {
// GLSL stage slots follow reshade::api::pipeline_subobject_type (1 vertex .. 7 compute).
struct Program { uint32_t hash[8] = {}; std::string source[8]; };
// CPU data only, kept by the loader so a reloaded core knows programs linked earlier.
// Key is the ReShade pipeline handle. Never call into a core while mutex is held.
struct Metadata {
    std::mutex mutex;
    std::unordered_map<uint64_t, Program> programs;
};
struct Host {
    HMODULE owner, reshade;
    const wchar_t *dir;
    const imgui_function_table *imgui;
    Metadata *metadata;
};
template <reshade::addon_event Event>
using Callback = typename reshade::addon_event_traits<Event>::decl;
constexpr uint32_t kVersion = 4;
// Event callbacks may be null. start, stop, present and overlay are required.
struct Core {
    uint32_t version, size;
    bool (*start)(const Host *);
    void (*stop)();
    Callback<reshade::addon_event::bind_pipeline> bind_pipeline;
    Callback<reshade::addon_event::bind_viewports> bind_viewports;
    Callback<reshade::addon_event::bind_render_targets_and_depth_stencil> bind_targets;
    Callback<reshade::addon_event::draw> draw;
    Callback<reshade::addon_event::draw_indexed> draw_indexed;
    Callback<reshade::addon_event::dispatch> dispatch;
    Callback<reshade::addon_event::push_constants> push_constants;
    Callback<reshade::addon_event::reshade_present> present;
    void (*overlay)(reshade::api::effect_runtime *);
    // For object motion vectors.
    Callback<reshade::addon_event::bind_index_buffer> bind_index_buffer;
    Callback<reshade::addon_event::bind_vertex_buffers> bind_vertex_buffers;
    Callback<reshade::addon_event::push_descriptors> push_descriptors;
    Callback<reshade::addon_event::bind_pipeline_states> bind_pipeline_states;
    Callback<reshade::addon_event::draw_or_dispatch_indirect> draw_or_dispatch_indirect;
    Callback<reshade::addon_event::clear_depth_stencil_view> clear_depth_stencil_view;
};
using GetCore = const Core *(*)(uint32_t, uint32_t);
}
