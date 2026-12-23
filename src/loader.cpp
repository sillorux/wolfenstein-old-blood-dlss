// The add-on's entry point: registers with ReShade, keeps the text of every shader program the game links,
// and passes the events on to the core.
#define ImTextureID ImU64
#include "host.h"
#include "bridge.h"
#include <cstdio>
#include <memory>
#include <shared_mutex>
#include <string>

extern "C" const tob::Core *tob_get_core_api(uint32_t version, uint32_t size);

void tob_texture_created(uint64_t handle, uint32_t w, uint32_t h, uint32_t kind); void tob_texture_destroyed(uint64_t handle);
using namespace reshade::api;
namespace {
HMODULE g_module;
std::wstring g_dir;
std::shared_ptr<tob::Metadata> g_metadata = std::make_shared<tob::Metadata>();
std::shared_mutex g_gate;
std::mutex g_reload;
// This thread holds g_gate for a swap. The cores' start and stop make GL calls, ReShade turns those
// into events on the same thread, and waiting for the gate there would hang the game.
thread_local bool t_swapping = false;
const tob::Core *g_core = nullptr;
FILETIME g_stamp{};
unsigned g_attempt = 0, g_generation = 0, g_frame = 0;
// The standalone core lives as long as this DLL: there is no replacement to synchronize with.
struct CallbackGate {
};

void log(const char *text, unsigned value = 0) {
    if (FILE *f = _wfopen((g_dir + L"\\tobdlss-loader.log").c_str(), L"a")) {
        fprintf(f, "%s %u\n", text, value); fclose(f);
    }
}
void try_load() {
    if (g_core) return;
    const auto *next = tob_get_core_api(tob::kVersion, sizeof(tob::Core));
    const tob::Host host{g_module, reshade::internal::get_reshade_module_handle(), g_dir.c_str(),
        imgui_function_table_instance(), g_metadata.get()};
    if (next && next->start(&host)) g_core = next;
    else log("Core start failed");
}
bool gl(device *owner) { return bridge_is_opengl(owner); }

void init_pipeline(device *owner, pipeline_layout, uint32_t count, const pipeline_subobject *objects, pipeline handle) {
    if (!gl(owner)) return;
    tob::Program program;
    for (uint32_t i = 0; i < count; ++i) {
        const auto type = static_cast<uint32_t>(objects[i].type);
        if (type < 1 || type > 7 || !objects[i].count) continue;
        const auto *desc = static_cast<const shader_desc *>(objects[i].data);
        if (!desc || !desc->code || !desc->code_size) continue;
        const auto *bytes = static_cast<const uint8_t *>(desc->code);
        uint32_t hash = 2166136261u;
        for (size_t j = 0; j < desc->code_size; ++j) hash = (hash ^ bytes[j]) * 16777619u;
        program.hash[type] = hash;
        program.source[type].assign(reinterpret_cast<const char *>(bytes), desc->code_size);
    }
    const std::lock_guard lock(g_metadata->mutex);
    g_metadata->programs[handle.handle] = std::move(program);
}
void init_device(device *owner) { if (gl(owner)) try_load(); }

#define ENTER(dev, result) \
    if (t_swapping || !gl(dev)) return result; \
    [[maybe_unused]] const CallbackGate gate

void bind_pipeline(command_list *cmd, pipeline_stage stages, pipeline handle) {
    ENTER(bridge_device(cmd), ); if (g_core && g_core->bind_pipeline) g_core->bind_pipeline(cmd, stages, handle);
}
void bind_viewports(command_list *cmd, uint32_t first, uint32_t count, const viewport *viewports) {
    ENTER(bridge_device(cmd), ); if (g_core && g_core->bind_viewports) g_core->bind_viewports(cmd, first, count, viewports);
}
void bind_targets(command_list *cmd, uint32_t count, const resource_view *rtvs, resource_view dsv) {
    ENTER(bridge_device(cmd), ); if (g_core && g_core->bind_targets) g_core->bind_targets(cmd, count, rtvs, dsv);
}
bool draw(command_list *cmd, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    ENTER(bridge_device(cmd), false); return g_core && g_core->draw && g_core->draw(cmd, a, b, c, d);
}
bool draw_indexed(command_list *cmd, uint32_t a, uint32_t b, uint32_t c, int32_t d, uint32_t e) {
    ENTER(bridge_device(cmd), false); return g_core && g_core->draw_indexed && g_core->draw_indexed(cmd, a, b, c, d, e);
}
bool dispatch(command_list *cmd, uint32_t x, uint32_t y, uint32_t z) {
    ENTER(bridge_device(cmd), false); return g_core && g_core->dispatch && g_core->dispatch(cmd, x, y, z);
}
void push_constants(command_list *cmd, shader_stage stages, pipeline_layout layout, uint32_t param, uint32_t first, uint32_t count, const void *values) {
    ENTER(bridge_device(cmd), ); if (g_core && g_core->push_constants) g_core->push_constants(cmd, stages, layout, param, first, count, values);
}
void bind_index_buffer(command_list *c, resource b, uint64_t o, uint32_t s) {
    ENTER(bridge_device(c), ); if (g_core && g_core->bind_index_buffer) g_core->bind_index_buffer(c, b, o, s);
}
void bind_vertex_buffers(command_list *c, uint32_t f, uint32_t n, const resource *b, const uint64_t *o, const uint32_t *s) {
    ENTER(bridge_device(c), ); if (g_core && g_core->bind_vertex_buffers) g_core->bind_vertex_buffers(c, f, n, b, o, s);
}
void push_descriptors(command_list *c, shader_stage s, pipeline_layout l, uint32_t p, const descriptor_table_update &u) {
    ENTER(bridge_device(c), ); if (g_core && g_core->push_descriptors) g_core->push_descriptors(c, s, l, p, u);
}
void bind_pipeline_states(command_list *c, uint32_t n, const dynamic_state *s, const uint32_t *v) {
    ENTER(bridge_device(c), ); if (g_core && g_core->bind_pipeline_states) g_core->bind_pipeline_states(c, n, s, v);
}
bool draw_or_dispatch_indirect(command_list *c, indirect_command t, resource b, uint64_t o, uint32_t n, uint32_t s) {
    ENTER(bridge_device(c), false); return g_core && g_core->draw_or_dispatch_indirect && g_core->draw_or_dispatch_indirect(c, t, b, o, n, s);
}
bool clear_depth_stencil_view(command_list *c, resource_view v, const float *d, const uint8_t *s, uint32_t n, const rect *r) {
    ENTER(bridge_device(c), false); return g_core && g_core->clear_depth_stencil_view && g_core->clear_depth_stencil_view(c, v, d, s, n, r);
}
// Large textures of the game: tells which size its texture pool really has.
void init_resource(device *d, const resource_desc &desc, const subresource_data *, resource_usage, resource r) {
    if (desc.type != resource_type::texture_2d || !gl(d)) return;
    if (desc.texture.width < 4096) return;
    const uint32_t n = uint32_t(desc.texture.format);
    ::tob_texture_created(r.handle, desc.texture.width, desc.texture.height, n >= uint32_t(format::r8g8b8a8_typeless) && n <= uint32_t(format::r8g8b8a8_snorm) ? 1 :
        n >= uint32_t(format::bc1_typeless) && n <= uint32_t(format::bc3_unorm_srgb) ? 2 : 0);
}
void destroy_resource(device *d, resource r) { if (gl(d)) ::tob_texture_destroyed(r.handle); }
void present(effect_runtime *runtime) {
    if (!gl(bridge_runtime_device(runtime))) return;
    if (!g_core) try_load();
    [[maybe_unused]] const CallbackGate gate;
    if (g_core) g_core->present(runtime);
}
void overlay(effect_runtime *runtime) {
    ENTER(bridge_runtime_device(runtime), );
    if (g_core) g_core->overlay(runtime);
    else ImGui::TextUnformatted("Waiting for the core.");
}
}
extern "C" __declspec(dllexport) const char *NAME = "Wolfenstein Old Blood DLSS";
extern "C" __declspec(dllexport) const char *DESCRIPTION = "DLAA and DLSS Super Resolution for Wolfenstein: The Old Blood.";
void tob_detach(bool process_ending);
BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        if (!reshade::register_addon(module)) return FALSE;
        g_module = module;
        wchar_t path[MAX_PATH]; GetModuleFileNameW(module, path, MAX_PATH);
        g_dir = path; g_dir.resize(g_dir.find_last_of(L'\\'));
        reshade::register_event<reshade::addon_event::init_device>(init_device);
        reshade::register_event<reshade::addon_event::init_pipeline>(init_pipeline);
        reshade::register_event<reshade::addon_event::bind_pipeline>(bind_pipeline);
        reshade::register_event<reshade::addon_event::bind_viewports>(bind_viewports);
        reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(bind_targets);
        reshade::register_event<reshade::addon_event::draw>(draw);
        reshade::register_event<reshade::addon_event::draw_indexed>(draw_indexed);
        reshade::register_event<reshade::addon_event::dispatch>(dispatch);
        reshade::register_event<reshade::addon_event::push_constants>(push_constants);
        reshade::register_event<reshade::addon_event::bind_index_buffer>(bind_index_buffer);
        reshade::register_event<reshade::addon_event::bind_vertex_buffers>(bind_vertex_buffers);
        reshade::register_event<reshade::addon_event::push_descriptors>(push_descriptors);
        reshade::register_event<reshade::addon_event::bind_pipeline_states>(bind_pipeline_states);
        reshade::register_event<reshade::addon_event::draw_or_dispatch_indirect>(draw_or_dispatch_indirect);
        reshade::register_event<reshade::addon_event::clear_depth_stencil_view>(clear_depth_stencil_view);
        reshade::register_event<reshade::addon_event::reshade_present>(present);
        reshade::register_event<reshade::addon_event::init_resource>(init_resource);
        reshade::register_event<reshade::addon_event::destroy_resource>(destroy_resource);
        reshade::register_overlay("Wolfenstein Old Blood DLSS", overlay);
    } else if (reason == DLL_PROCESS_DETACH) { tob_detach(reserved != nullptr); reshade::unregister_addon(module); }
    return TRUE;
}
