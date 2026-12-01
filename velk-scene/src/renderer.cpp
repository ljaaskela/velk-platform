#include "renderer.h"

#include "scene_bvh.h"
#include "scene_collector.h"

#include <velk-render/api/cached_view_pass.h>
#include <velk-render/frame/raster_shaders.h>
#include <velk-render/interface/intf_render_pass.h>
#include <velk-render/interface/intf_render_texture_group.h>
#include <velk-render/plugin.h>

#include <velk/api/any.h>
#include <velk/api/perf.h>
#include <velk/api/state.h>
#include <velk/api/velk.h>
#include <velk/interface/intf_object_storage.h>

#include <velk-render/frame/compute_shaders.h>
#include <velk-render/frame/debug_switches.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <velk-render/interface/material/intf_material.h>
#include <velk-render/interface/intf_camera.h>
#include <velk-render/interface/intf_draw_data.h>
#include <velk-render/interface/intf_image.h>
#include <velk-render/interface/intf_mesh.h>
#include <velk-scene/interface/intf_environment.h>
#include <velk-scene/interface/intf_visual.h>

#ifdef VELK_RENDER_DEBUG
#define RENDER_LOG(...) VELK_LOG(I, __VA_ARGS__)
#else
#define RENDER_LOG(...) ((void)0)
#endif

namespace velk {

namespace {

/// Runs @p element's mesh deformer, if it has one and a mesh built for it. A run on the
/// GPU is added to @p gpu_runs, to go in the frame's graph.
void run_deformer(IElement& element, IGpuResourceManager& resources, vector<IDeformingMesh::Ptr>& gpu_runs)
{
    auto* storage = interface_cast<IObjectStorage>(&element);
    if (!storage) {
        return;
    }
    auto deformer = storage->template find_attachment<IMeshDeformer>();
    auto gpu_deformer = deformer ? nullptr : storage->template find_attachment<IComputeMeshDeformer>();
    if (!deformer && !gpu_deformer) {
        return;
    }
    auto state = read_state<IVisual3D>(storage->template find_attachment<IVisual3D>());
    auto mesh = state ? state->mesh.get<IDeformingMesh>() : nullptr;
    if (!mesh) {
        return;
    }
    if (deformer) {
        mesh->deform(*deformer, resources);
        return;
    }
    mesh->deform_on_gpu(*gpu_deformer, resources);
    if (std::find(gpu_runs.begin(), gpu_runs.end(), mesh) == gpu_runs.end()) {
        gpu_runs.push_back(mesh);
    }
}

} // namespace

constexpr string_view velk_ui_glsl = R"(
// Universal per-instance record shared by every visual (rect,
// rounded rect, text glyphs, textures, images, env, cube, sphere,
// meshes, and future glTF primitives).
//
//   world_matrix — element transform, filled by batch_builder.
//   offset.xyz   — local offset (glyph pos for text; 0 otherwise).
//   size.xyz     — extents (size.z = 0 for 2D visuals).
//   color        — visual tint.
//   params.x     — shape_param (glyph index / material slot);
//                  yzw reserved.
//
// Vertex shaders compute:
//   gl_Position = vp * world_matrix * vec4(offset + v.position * size, 1);
struct ElementInstance {
    mat4 world_matrix;
    vec4 offset;
    vec4 size;
    vec4 color;
    uvec4 params;
};

// The shared instance arena (set = 1 slot 3), typed as ElementInstance (the
// universal per-instance record). Every velk-ui shader reads its draw's
// instance via velk_instance(root); fragment shaders that don't touch
// instances simply never reference it.
VELK_INSTANCES(ElementInstance)

// The instance of the unit quad that the quad at word `quad` of the culling arena is
// (VELK_QUAD_NODE): its 0 to 1 corners across the quad's two half axes, centred on its
// centre, facing along their cross product, in its colour, of no object, its surface word
// (VELK_QUAD_NODE_SURFACE) in params.y.
ElementInstance velk_quad_instance(uint quad)
{
    vec3 c = vec3(uintBitsToFloat(velk_culling.data[quad + VELK_QUAD_NODE_CENTER]),
                  uintBitsToFloat(velk_culling.data[quad + VELK_QUAD_NODE_CENTER + 1u]),
                  uintBitsToFloat(velk_culling.data[quad + VELK_QUAD_NODE_CENTER + 2u]));
    vec3 u = vec3(uintBitsToFloat(velk_culling.data[quad + VELK_QUAD_NODE_U]),
                  uintBitsToFloat(velk_culling.data[quad + VELK_QUAD_NODE_U + 1u]),
                  uintBitsToFloat(velk_culling.data[quad + VELK_QUAD_NODE_U + 2u]));
    vec3 v = vec3(uintBitsToFloat(velk_culling.data[quad + VELK_QUAD_NODE_V]),
                  uintBitsToFloat(velk_culling.data[quad + VELK_QUAD_NODE_V + 1u]),
                  uintBitsToFloat(velk_culling.data[quad + VELK_QUAD_NODE_V + 2u]));
    vec3 n = cross(u, v);
    n = dot(n, n) > 0.0 ? normalize(n) : vec3(0.0, 1.0, 0.0);
    ElementInstance inst;
    inst.world_matrix = mat4(vec4(2.0 * u, 0.0), vec4(2.0 * v, 0.0), vec4(n, 0.0), vec4(c - u - v, 1.0));
    inst.offset = vec4(0.0);
    inst.size = vec4(1.0, 1.0, 1.0, 0.0);
    inst.color = unpackUnorm4x8(velk_culling.data[quad + VELK_QUAD_NODE_COLOR]);
    inst.params = uvec4(0u, velk_culling.data[quad + VELK_QUAD_NODE_SURFACE], 0u, 0xFFFFFFFFu);
    return inst;
}

// Instance `slot` of draw `d`: from the instance arena, or for a draw of quads
// (VELK_DRAW_QUADS) the quad at word `slot` of the culling arena.
ElementInstance velk_draw_instance(VelkDrawData d, uint slot)
{
#ifdef VELK_VERTEX_CHECK
    if ((d.flags & VELK_DRAW_QUADS) != 0u) {
        velk_raster_check_in(d.globals_base, VELK_CHECK_QUAD, slot,
                             velk_check_limit(uint(velk_culling.data.length()), VELK_QUAD_NODE_WORDS), d.instances_base, slot);
    }
#endif
    if ((d.flags & VELK_DRAW_QUADS) != 0u) return velk_quad_instance(slot);
#ifdef VELK_VERTEX_CHECK
    velk_raster_check_in(d.globals_base, VELK_CHECK_SLOT, d.instances_base + slot, uint(velk_instances.data.length()),
                         d.instances_base, slot);
#endif
    return velk_instances.data[d.instances_base + slot];
}

// What a vertex gives the surface. A material moving its vertices supplies a function
// returning this, usually velk_default_varyings of a changed vertex.
struct VelkVaryings {
    vec4 color;
    vec2 local_uv;
    vec2 size;
    vec3 rel_pos;
    vec3 world_normal;
    uint shape_param;
    vec4 world_tangent;
};

VelkVaryings velk_default_varyings(VelkVertex3D v, ElementInstance inst, GlobalData globals)
{
    VelkVaryings s;
    s.color = inst.color;
    s.local_uv = v.uv;
    s.size = inst.size.xy;
    s.rel_pos = velk_rel_position(inst.world_matrix, inst.offset.xyz + v.position * inst.size.xyz, globals);
    s.world_normal = normalize(mat3(inst.world_matrix) * v.normal);
    s.shape_param = inst.params.x;
    // Tangent dir to world space (upper 3x3); handedness (w) passes through.
    s.world_tangent = vec4(mat3(inst.world_matrix) * v.tangent.xyz, v.tangent.w);
    return s;
}

// ===== Material evaluation types =====
// Shared across raster (forward / deferred fragment drivers) and RT
// (compute shader `velk_resolve_fill` dispatch). Every material
// provides a `velk_eval_<name>(EvalContext) -> MaterialEval` function;
// per-path drivers convert the MaterialEval into the output shape
// required by that path (frag_color / G-buffer attachments / BrdfSample).

const uint VELK_LIGHTING_UNLIT   = 0u;  // Pass color straight through, no shading.
const uint VELK_LIGHTING_STANDARD = 1u; // Full PBR lighting via velk_pbr_shade.

// Everything a material eval function receives. Bundles instance + hit
// context so adding a new per-hit input stays cheap. View-level state
// (camera position, viewport, BVH, present_counter) is deliberately NOT
// here: reaching for it would tie the body to one path, since each path
// gets at GlobalData differently.
struct EvalContext {
    uint material_base;    // material record index into the set = 1 material arena
    uint texture_id;       // bindless texture slot (0 if unused)
    uint shape_param;      // per-shape material slot (e.g. glyph index)
    vec2 uv;               // hit / fragment uv (TEXCOORD_0, 0..1 across the shape)
    vec2 uv1;              // TEXCOORD_1; equals `uv` when the primitive has no second UV set or the shading point is on an analytic RT shape
    vec4 base;             // shape base color (instance tint)
    vec3 ray_dir;          // incoming ray / view direction (0 if unavailable)
    vec3 normal;           // surface normal at hit (world space)
    vec3 hit_pos;          // world-space hit point (or frag world position)
    vec3 rel_pos;          // that point relative to the camera, for lighting and rays
    vec4 tangent;          // world-space surface tangent (xyz) + handedness (w) for normal mapping; xyz=0 means no tangent basis (e.g. the RT path)
};

// Material data access. A snippet declares its value struct T, then:
//   VELK_MATERIAL(T)
//   T d = VELK_LOAD_MATERIAL(T, ctx);
// Both paths reach the record by index out of the set = 1 material arena.
// A raster pipeline compiles for one material, so VELK_MATERIAL(T) binds the
// arena as a typed block and the load is a direct read. The compute composer
// serves many materials from one shader, so it replaces the VELK_MATERIAL(T)
// line with a generated velk_unpack_<T> that rebuilds the struct from the
// arena's raw words, and defines the load to call it. The snippet is
// identical either way.
#define VELK_LOAD_MATERIAL(T, ctx) (velk_materials.data[(ctx).material_base])

// Canonical material output. Produced by velk_eval_<name> once per
// shading point and consumed by every path-specific driver.
struct MaterialEval {
    vec4 color;                   // base rgb + alpha (post factor*texture)
    vec3 normal;                  // world-space shading normal (default: ctx.normal)
    float metallic;               // 0..1
    float roughness;               // 0..1
    vec3 emissive;                // emissive contribution, added unlit
    float occlusion;              // 0..1, modulates ambient/diffuse
    vec3 specular_color_factor;   // KHR_materials_specular: dielectric F0 tint
    float specular_factor;        // KHR_materials_specular: Fresnel weight
    uint lighting_mode;           // VELK_LIGHTING_*
    float transmission;           // 0..1: of its diffuse light, the share a thin sheet (a leaf) passes to its other side
};

// Returns a MaterialEval prefilled with spec-correct defaults. Materials
// build on top of this so newly added fields get sensible values without
// every material needing to track them explicitly.
MaterialEval velk_default_material_eval() {
    MaterialEval e;
    e.color = vec4(1.0);
    e.normal = vec3(0.0, 0.0, 1.0);
    e.metallic = 0.0;
    e.roughness = 1.0;
    e.emissive = vec3(0.0);
    e.occlusion = 1.0;
    e.specular_color_factor = vec3(1.0);
    e.specular_factor = 1.0;
    e.lighting_mode = VELK_LIGHTING_UNLIT;
    e.transmission = 0.0;
    return e;
}
)";

Renderer::Renderer()
{
    view_preparer_.add_render_state_observer(this);
}

Renderer::~Renderer()
{
    view_preparer_.remove_render_state_observer(this);
    Renderer::shutdown();
}

void Renderer::on_render_state_changed(IRenderState* /*source*/,
                                       RenderStateChange /*flags*/)
{
    // Receives the bubbled-up notification chain
    // (Batch -> View -> ViewPreparer -> Renderer). Today this just
    // marks the renderer as having seen a change since the last frame
    // start; future work that wants to skip per-frame setup
    // (e.g. an idle-frame fast path) can read + clear the flag.
    scene_state_dirty_ = true;
}

uint64_t Renderer::consume_last_prepare_gpu_wait_ns()
{
    uint64_t v = last_prepare_gpu_wait_ns_;
    last_prepare_gpu_wait_ns_ = 0;
    return v;
}

void Renderer::set_backend(const IRenderBackend::Ptr& backend, IRenderContext* ctx)
{
    backend_ = backend;
    render_ctx_ = ctx;

    if (!backend_) {
        return;
    }

    diag_enabled_ = false;

    // Instantiate the per-renderer plumbing through the type registry so
    // allocation participates in the hive. Held via interface Ptr; raw
    // typed pointers cache the concrete cast for slot/management methods
    // not on the interface (FrameDataManager) and for stable raw access.
    resources_ = instance().create<IGpuResourceManager>(ClassId::GpuResourceManager);
    if (auto internal = interface_cast<IGpuResourceManagerInternal>(resources_)) {
        internal->init(backend_.get());
    }
    // The transient pool routes destroyed shells onto a free-list, with LRU
    // eviction folding back into the deferred-destroy queue. The persistent
    // manager above never enables this mode.
    frame_resources_ = instance().create<IGpuResourceManager>(ClassId::GpuResourceManager);
    if (auto internal = interface_cast<IGpuResourceManagerInternal>(frame_resources_)) {
        internal->init(backend_.get());
        internal->enable_transient_pool();
    }
    // Plugins reach the manager through the render context (to claim a
    // shared set = 1 arena); the renderer owns it.
    if (render_ctx_) render_ctx_->set_resource_manager(resources_.get());
    snippets_ = instance().create<IFrameSnippetRegistry>(ClassId::FrameSnippetRegistry);

    frame_buffer_ = instance().create<IFrameDataManager>(ClassId::FrameDataManager);

    // Register velk-ui shader include for UI instance types

    ctx->shaders().register_include("velk-ui.glsl", velk_ui_glsl);
    ctx->shaders().register_include("velk_intersect.glsl", velk_intersect_src);
    ctx->shaders().register_include("velk_trace.glsl", velk_trace_src);

    // Register default shaders. Visuals and materials that do not provide
    // their own shader sources fall back to these (see compile_pipeline:
    // empty source -> registered default). Built-in UI pipelines are now
    // compiled lazily by batch_builder on first sight of a new visual type.
    auto& shaders = ctx->shaders();
    shaders.set_default_vertex_shader(shaders.compile(default_vertex_src, ShaderStage::Vertex));
    shaders.set_default_fragment_shader(shaders.compile(default_fragment_src, ShaderStage::Fragment));

    frame_buffer_->init();
    for (auto& slot : frame_slots_) {
        frame_buffer_->init_slot(slot.buffer, *backend_, *resources_);
    }

    // One-shot upload of every context-owned default buffer. Draws
    // whose primitive does not supply a given optional vertex stream
    // point their DrawData slot at the corresponding default so the
    // shader can always dereference it safely.
    auto upload_default = [&](IBuffer::Ptr buf_ptr) {
        auto* buf = buf_ptr.get();
        if (!buf) return;
        size_t bsize = buf->get_data_size();
        const uint8_t* bytes = buf->get_data();
        if (!bytes || bsize == 0 || resources_->find_buffer(buf)) return;
        // The UV1 fallback is itself an IMeshBuffer, so it publishes into the
        // mesh-word arena like any other geometry; its address (which the
        // draw header still carries) comes from its region there.
        if (auto* mbi = interface_cast<IMeshBufferInternal>(buf)) {
            if (mbi->ensure_geometry(*resources_)) buf->clear_dirty();
            return;
        }
        GpuBufferDesc bdesc{};
        bdesc.size = bsize;
        bdesc.cpu_writable = true;
        auto* be = resources_->ensure_buffer_storage(buf, bdesc);
        if (!be) return;
        if (auto gb = be->buffer.lock()) {
            if (auto* dst = gb->map()) {
                std::memcpy(dst, bytes, bsize);
            }
        }
        buf->clear_dirty();
    };
    upload_default(render_ctx_->get_default_buffer(DefaultBufferType::Uv1));
    upload_default(render_ctx_->get_default_buffer(DefaultBufferType::Color));
    // The unit quad, which the quad batch draws even where no element uses it.
    if (auto quad = render_ctx_->get_mesh_builder().get_unit_quad(); quad && !quad->get_primitives().empty()) {
        upload_default(interface_pointer_cast<IBuffer>(quad->get_primitives()[0]->get_buffer()));
    }
}

void Renderer::add_view(const IElement::Ptr& camera_element, const IWindowSurface::Ptr& surface,
                        const rect& viewport)
{
    if (!(camera_element && surface)) {
        VELK_LOG(E, "Renderer::add_view: camera_element and surface must be valid");
        return;
    }

    // Create the backend surface if this is the first view using it
    if (get_render_target_id(surface) == 0 && backend_) {
        auto state = read_state<IWindowSurface>(surface);
        if (state) {
            SurfaceDesc desc{};
            desc.width = state->size.x;
            desc.height = state->size.y;
            desc.update_rate = state->update_rate;
            desc.target_fps = state->target_fps;
            desc.color_format = state->color_format;
            if (auto* rt = interface_cast<IRenderTarget>(surface)) {
                desc.depth = rt->get_depth_format();
            }
            uint64_t sid = backend_->create_surface(desc);
            if (auto* rt = interface_cast<IRenderTarget>(surface)) {
                rt->set_gpu_handle(GpuResourceKey::Default, sid);
            }
        }
    }
    auto entry = ::velk::instance().create<IViewEntry>(ClassId::ViewEntry);
    entry->set_surface(surface);
    entry->set_viewport(viewport);
    views_.push_back(ViewSlot{camera_element, std::move(entry)});
}

void Renderer::remove_view(const IElement::Ptr& camera_element, const IWindowSurface::Ptr& surface)
{
    for (auto it = views_.begin(); it != views_.end(); ++it) {
        if (it->camera_element == camera_element && it->entry->surface() == surface) {
            if (backend_) {
                FrameContext ctx = make_frame_context();
                auto cam_trait = ::velk::find_attachment<ICamera>(it->camera_element);
                ctx.view_camera_trait = cam_trait.get();
                for (auto& [raw, pipeline] : seen_pipelines_) {
                    pipeline->on_view_removed(*it->entry, ctx);
                }
                ctx.view_camera_trait = nullptr;
                view_preparer_.on_view_removed(*it->entry);
            }
            auto scene_ptr = camera_element->get_scene();
            views_.erase(it);
            // The camera's pipelines no remaining view's camera has too are shut down and let go,
            // so that none outlives its camera in the list.
            const auto pipelines_of = [](const IElement::Ptr& element) {
                vector<IViewPipeline::Ptr> out;
                auto trait = ::velk::find_attachment<ICamera>(element);
                if (auto* storage = interface_cast<IObjectStorage>(trait.get())) {
                    AttachmentQuery q;
                    q.interfaceUid = IViewPipeline::UID;
                    for (auto& a : storage->find_attachments(q)) {
                        if (auto p = interface_pointer_cast<IViewPipeline>(a)) out.push_back(std::move(p));
                    }
                }
                return out;
            };
            for (auto& pipeline : pipelines_of(camera_element)) {
                const bool shared = std::any_of(views_.begin(), views_.end(), [&](const ViewSlot& v) {
                    const auto others = pipelines_of(v.camera_element);
                    return std::find(others.begin(), others.end(), pipeline) != others.end();
                });
                auto seen = seen_pipelines_.find(pipeline.get());
                if (shared || seen == seen_pipelines_.end()) continue;
                if (backend_) {
                    FrameContext ctx = make_frame_context();
                    pipeline->shutdown(ctx);
                }
                seen_pipelines_.erase(seen);
            }
            // A scene no view shows any more leaves nothing cached of its elements: it may go
            // away, and an element made later where one of them was is not taken for it.
            auto* scene = interface_cast<IScene>(scene_ptr);
            const bool scene_shown = std::any_of(views_.begin(), views_.end(), [&](const ViewSlot& v) {
                return interface_cast<IScene>(v.camera_element->get_scene()) == scene;
            });
            if (scene && !scene_shown) {
                scene_bvh_cache_.erase(scene);
                FrameContext ctx = make_frame_context();
                walk_scene_preorder(scene, scene->root(), [&](IElement* element) {
                    batch_builder_.evict(element);
                    render_target_cache_.on_element_removed(element, ctx);
                });
            }
            // The backend surface goes with the last view on it; a view added later makes it again.
            const bool still_used = std::any_of(views_.begin(), views_.end(),
                                                [&](const ViewSlot& v) { return v.entry->surface() == surface; });
            if (backend_ && !still_used) {
                backend_->destroy_surface(get_render_target_id(surface));
                if (auto* rt = interface_cast<IRenderTarget>(surface)) {
                    rt->set_gpu_handle(GpuResourceKey::Default, 0);
                }
            }
            return;
        }
    }
}

FrameContext Renderer::make_frame_context()
{
    // Shared arenas, created from the resource manager (which allocates their
    // buffers and drives their deferred region reclaim). One per set = 1 slot,
    // shared by every producer of that data so their regions never collide.
    if (resources_ && !globals_arena_) {
        globals_arena_ = resources_->shared_arena(IRenderBackend::kGlobalGlobals, "renderer", sizeof(FrameGlobals));
    }
    if (resources_ && !instance_arena_) {
        instance_arena_ = resources_->shared_arena(IRenderBackend::kGlobalInstances, "renderer", kMaxInstanceDataSize);
    }
    // Byte-granular (element_size 1): material records vary in size by
    // material type, so each alloc aligns its offset to its own record size.
    if (resources_ && !material_arena_) {
        material_arena_ = resources_->shared_arena(IRenderBackend::kGlobalMaterials, "renderer", 1);
    }
    // Homogeneous GpuLight records; element_size = stride so lights_base =
    // region offset / sizeof(GpuLight).
    if (resources_ && !lights_arena_) {
        lights_arena_ = resources_->shared_arena(IRenderBackend::kGlobalLights, "renderer", sizeof(GpuLight));
    }

    FrameContext ctx{};
    ctx.backend = backend_.get();
    ctx.render_ctx = render_ctx_;
    ctx.frame_buffer = frame_buffer_.get();
    ctx.resources = resources_.get();
    ctx.snippets = snippets_.get();
    ctx.globals_arena = globals_arena_.get();
    ctx.instance_arena = instance_arena_.get();
    ctx.material_arena = material_arena_.get();
    ctx.lights_arena = lights_arena_.get();
    ctx.defer_marker = backend_ ? backend_->pending_frame_completion_marker() : 0;
    ctx.present_counter = present_counter_;
    // ctx.target_format is set per-camera by IViewPipeline::emit before
    // the path runs; the renderer-level FrameContext leaves it at the
    // FrameContext default (Surface). Pre-emit consumers (snippet
    // resolution etc.) don't compile pipelines so the field is unused
    // there.
    return ctx;
}

bool Renderer::view_matches(const ViewSlot& slot, const FrameDesc& desc) const
{
    if (desc.views.empty()) {
        return true;
    }
    for (auto& vd : desc.views) {
        if (vd.surface != slot.entry->surface()) {
            continue;
        }
        if (vd.cameras.empty()) {
            return true;
        }
        for (auto& cam : vd.cameras) {
            if (cam == slot.camera_element) {
                return true;
            }
        }
    }
    return false;
}

Renderer::FrameSlot* Renderer::claim_frame_slot()
{
    auto is_slot_free = [&](const FrameSlot& s) {
        return !s.ready;
    };

    FrameSlot* slot = nullptr;
    {
        std::unique_lock<std::mutex> lock(slot_mutex_);
        slot_cv_.wait(lock, [&] {
            for (auto& s : frame_slots_) {
                if (is_slot_free(s)) {
                    return true;
                }
            }
            return false;
        });
        // Oldest first. The newest slot's frame may only just have been
        // submitted, so reusing it would wait for the whole frame and CPU and
        // GPU would never overlap.
        for (auto& s : frame_slots_) {
            if (is_slot_free(s) && (!slot || s.presented_at < slot->presented_at)) {
                slot = &s;
            }
        }
    }

    // Block until the GPU has actually finished this slot's previous
    // use. Replaces the prior CPU-counter heuristic that broke at
    // unlimited frame rates (CPU outran GPU and trampled live buffers).
    // The wait can be substantial under vsync; time it so the perf
    // overlay can charge it as GPU wait, not CPU work.
    if (backend_ && slot->gpu_completion_marker != 0) {
        VELK_PERF_SCOPE("renderer.wait_gpu");
        auto wait_start = std::chrono::steady_clock::now();
        backend_->wait_for_frame_completion(slot->gpu_completion_marker);
        auto wait_end = std::chrono::steady_clock::now();
        last_prepare_gpu_wait_ns_ += static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                wait_end - wait_start).count());
    }

    slot->id = next_frame_id_++;
    if (!slot->graph) {
        slot->graph = instance().create<IRenderGraph>(ClassId::RenderGraph);
        if (auto internal = interface_cast<IRenderGraphInternal>(slot->graph)) {
            internal->init(frame_resources_);
        }
    }
    slot->graph->clear();
    return slot;
}

std::unordered_map<IScene*, SceneState> Renderer::consume_scenes(const FrameDesc& desc)
{
    VELK_PERF_SCOPE("renderer.consume_scenes");
    std::unordered_map<IScene*, SceneState> consumed;
    for (auto& slot : views_) {
        if (!view_matches(slot, desc)) {
            continue;
        }
        auto& entry = *slot.entry;

        auto scene_ptr = slot.camera_element->get_scene();
        auto* scene = interface_cast<IScene>(scene_ptr);
        if (!scene || consumed.count(scene)) {
            continue;
        }

        // Handle surface native-window swap + resize. The platform swaps the
        // native handle on suspend/resume (Android), which needs a full
        // surface recreate; a plain dimension change only needs a swapchain
        // resize. Callers gate the frame loop so this runs with no frame in
        // flight on the platforms where it fires.
        auto sstate = read_state<IWindowSurface>(entry.surface());
        if (sstate) {
            if (entry.cached_native_handle() == UINT64_MAX) {
                // First prepare for this view: adopt the current handle
                // without recreating (initial surface already exists).
                entry.set_cached_native_handle(sstate->native_handle);
            } else if (sstate->native_handle != entry.cached_native_handle()) {
                entry.set_cached_native_handle(sstate->native_handle);
                entry.set_cached_size(sstate->size.x, sstate->size.y);
                backend_->recreate_surface(
                    get_render_target_id(entry.surface()),
                    reinterpret_cast<void*>(static_cast<uintptr_t>(sstate->native_handle)),
                    sstate->size.x, sstate->size.y);
                entry.set_batches_dirty(true);
                RENDER_LOG("render: surface recreated %dx%d", sstate->size.x, sstate->size.y);
            }
            if (sstate->size.x != entry.cached_width() || sstate->size.y != entry.cached_height()) {
                entry.set_cached_size(sstate->size.x, sstate->size.y);
                backend_->resize_surface(get_render_target_id(entry.surface()), sstate->size.x, sstate->size.y);
                entry.set_batches_dirty(true);
                RENDER_LOG("render: surface resized to %dx%d", sstate->size.x, sstate->size.y);
            }
        }

        auto state = scene->consume_state();
        bool has_changes = !state.redraw_list.empty() || !state.removed_list.empty();

        // A change only warrants a batch rebuild if a visual-bearing
        // element actually changed. Non-visual changes (camera
        // transform, lights, etc.) legitimately land in redraw_list
        // but don't affect any rendered batch, so flagging views
        // dirty for them would force a full rebuild_batches every pan
        // frame.
        bool has_visual_changes = !state.removed_list.empty();
        if (!has_visual_changes) {
            for (auto* elem : state.redraw_list) {
                if (::velk::has_attachment<IVisual>(elem)) {
                    has_visual_changes = true;
                    break;
                }
            }
        }

        // Evict removed elements
        {
            FrameContext ctx = make_frame_context();
            for (auto& removed : state.removed_list) {
                batch_builder_.evict(removed.get());
                render_target_cache_.on_element_removed(removed.get(), ctx);
            }
        }

        // Deformers run first, since the BVH and the upload pass below read what they
        // change.
        if ((state.flags & DirtyFlags::Deform) != DirtyFlags::None) {
            VELK_PERF_SCOPE("renderer.deform");
            for (size_t i = 0; i < state.redraw_list.size(); ++i) {
                if ((state.redraw_flags[i] & DirtyFlags::Deform) != DirtyFlags::None) {
                    run_deformer(*state.redraw_list[i], *resources_, gpu_deforms_);
                }
            }
        }

        // Instanced visuals keep their own raster instance data. This runs before the
        // batches read their regions.
        if (auto arena = instance_arena_) {
            for (auto* element : state.redraw_list) {
                if (auto instanced = ::velk::find_attachment<IInstancedMeshInternal>(element)) {
                    if (auto element_state = read_state<IElement>(element)) {
                        instanced->flush_instances(*arena, *resources_, element_state->world_matrix);
                    }
                }
            }
        }

        // Rebuild draw commands for changed elements. Pipelines are
        // not pre-compiled here; build_draw_calls / build_gbuffer_draw_calls
        // compile lazily on cache miss against the path's target_format.
        for (auto* element : state.redraw_list) {
            batch_builder_.rebuild_commands(element, render_ctx_);
        }

        // Upload dirty GPU resources. Bracketed as one batch so a scene load
        // does not stall the GPU once per texture; the batch flushes itself
        // when its staging budget fills, and end_upload_batch blocks until
        // every upload has completed.
        //
        // The sweep also runs without scene changes while images are still
        // decoding: an image that finishes loading does not change the scene
        // (e.g. a glTF material texture), so nothing else would upload it.
        bool resources_uploaded = false;
        // How many resources became resident or had their storage replaced. Draws recorded
        // before left them out, unlike new bytes in storage that stays.
        uint32_t resources_resident = 0;
        // A resource whose bytes changed since the last sweep (heard_resources_) wakes it too.
        const bool woken = uploads_woken_->exchange(false);
        const bool pending_only = !has_changes && (uploads_pending_ || woken);
        if (has_changes || uploads_pending_ || woken) {
            ++resources_log_sweeps_;
            bool still_pending = false;
            // Mesh buffers whose bytes reached the GPU for the first time in this sweep.
            vector<IBuffer*> arrived;
            backend_->begin_upload_batch();
            // Those heard of that are gone.
            for (auto it = heard_resources_.begin(); it != heard_resources_.end();) {
                it = it->second.resource.lock() ? std::next(it) : heard_resources_.erase(it);
            }
            for (auto& [elem, cache] : batch_builder_.element_cache()) {
                for (auto& weak : cache.gpu_resources) {
                    auto buf_ptr = weak.lock();
                    auto* buf = buf_ptr.get();
                    if (!buf) {
                        continue;
                    }
                    // Heard from from now on, once however many elements share it.
                    if (heard_resources_.find(buf) == heard_resources_.end()) {
                        heard_resources_.emplace(
                            buf, HeardResource{buf_ptr, ScopedHandler(buf->on_data_changed(), [woken = uploads_woken_]() {
                                                   woken->store(true);
                                               })});
                    }
                    if (auto* img = interface_cast<IImage>(buf); img && img->status() == ImageStatus::Loading) {
                        still_pending = true;
                        continue;
                    }
                    if (!buf->is_dirty()) {
                        continue;
                    }

                    if (auto* surf = interface_cast<ISurface>(buf)) {
                        auto sz = surf->get_dimensions();
                        int tw = static_cast<int>(sz.x);
                        int th = static_cast<int>(sz.y);
                        const uint8_t* pixels = buf->get_data();
                        if (pixels && tw > 0 && th > 0) {
                            TextureDesc tdesc{};
                            tdesc.width = tw;
                            tdesc.height = th;
                            tdesc.format = surf->format();
                            tdesc.sampler = surf->get_sampler_desc();
                            // An image with levels of its own (a KTX file) has
                            // exactly those. Otherwise a full mip chain:
                            // minified material textures, notably normal maps on
                            // receding surfaces (the road, distant facades),
                            // alias into per-pixel shading sparkle without it.
                            // The sampler defaults to linear mipmap mode +
                            // unlimited LOD, so trilinear engages once the mips
                            // exist; upload_texture generates them by blit.
                            auto* image = interface_cast<IImage>(buf);
                            const uint32_t given = image ? image->get_mip_levels() : 0u;
                            int mip_levels = 1;
                            if (given > 0) {
                                mip_levels = static_cast<int>(given);
                            } else if (!is_block_compressed(tdesc.format)) {
                                int mip_side = tw > th ? tw : th;
                                while (mip_side > 1) { mip_side >>= 1; ++mip_levels; }
                            }
                            tdesc.mip_levels = mip_levels;
                            const bool was_resident = resources_->find_texture(surf) != nullptr;
                            IGpuTexture* tex = resources_->ensure_texture_storage(surf, tdesc);
                            if (tex) {
                                backend_->upload_texture(*tex, pixels, tw, th, given > 0 ? given : 1u);
                                buf->clear_dirty();
                                resources_uploaded = true;
                                resources_resident += was_resident ? 0u : 1u;
                            } else {
                                // No storage for it now: still dirty, so tried again in the next sweep.
                                still_pending = true;
                            }
                        } else {
                            // Dirty but no pixels yet; try again next frame.
                            still_pending = true;
                        }
                    } else {
                        size_t bsize = buf->get_data_size();
                        const uint8_t* bytes = buf->get_data();
                        // An empty buffer has nothing to upload: its dirtiness is taken, and its
                        // bytes, when it is written, wake the sweep (heard_resources_). One with a
                        // size but no bytes yet is waiting for them.
                        if (bsize == 0) {
                            buf->clear_dirty();
                            if (auto heard = heard_resources_.find(buf); heard != heard_resources_.end()) heard->second.empty = true;
                            continue;
                        }
                        if (!bytes) {
                            still_pending = true;
                            continue;
                        }
                        // Mesh geometry lives in the shared mesh-word arena
                        // (its backing buffer carries INDEX_BUFFER usage for
                        // the indexed draws) rather than in an allocation of
                        // its own, so RT can index the vertices and indices.
                        if (auto* mbi = interface_cast<IMeshBufferInternal>(buf)) {
                            // VELK_HOLD_MESH: the mesh buffer it names stays off the GPU until
                            // its release frame, as one whose upload comes late.
                            const HoldMeshSwitch& hold = hold_mesh_switch();
                            if (hold.triangles != 0u) {
                                auto* mesh = interface_cast<IMeshBuffer>(buf);
                                if (!held_mesh_.lock() && held_mesh_seen_ < hold.nth && mesh
                                    && mesh->get_ibo_size() / 12u == hold.triangles && ++held_mesh_seen_ == hold.nth) {
                                    held_mesh_ = buf_ptr;
                                    VELK_LOG(I, "hold mesh: buffer %p of %u triangles held from frame %llu to %llu",
                                             static_cast<const void*>(buf), hold.triangles,
                                             static_cast<unsigned long long>(present_counter_),
                                             static_cast<unsigned long long>(hold.release));
                                }
                                if (held_mesh_.lock().get() == buf) {
                                    if (present_counter_ < hold.release) {
                                        if (held_mesh_logged_frame_ != present_counter_ + 1u) {
                                            held_mesh_logged_frame_ = present_counter_ + 1u;
                                            VELK_LOG(I, "hold mesh: frame %llu buffer %p held",
                                                     static_cast<unsigned long long>(present_counter_), static_cast<const void*>(buf));
                                        }
                                        still_pending = true;
                                        continue;
                                    }
                                    if (!held_mesh_logged_release_) {
                                        held_mesh_logged_release_ = true;
                                        VELK_LOG(I, "hold mesh: frame %llu buffer %p released",
                                                 static_cast<unsigned long long>(present_counter_), static_cast<const void*>(buf));
                                    }
                                }
                            }
                            const GpuRef before = get_gpu_ref(buf);
                            if (mbi->ensure_geometry(*resources_)) {
                                buf->clear_dirty();
                                resources_uploaded = true;
                                const GpuRef after = get_gpu_ref(buf);
                                if (before.kind != after.kind || before.index.base != after.index.base
                                    || before.index.slot != after.index.slot) {
                                    ++resources_resident;
                                }
                                // Its first bytes on the GPU after the sweep saw it empty: what was
                                // made of its mesh without them (its ray tree, its clusters, its place
                                // in the scene's tree) is made again, below.
                                auto heard = heard_resources_.find(buf);
                                if (heard != heard_resources_.end() && heard->second.empty
                                    && after.kind == GpuRef::Kind::Index) {
                                    heard->second.empty = false;
                                    arrived.push_back(buf);
                                }
                            } else {
                                // Still dirty, so tried again in the next sweep.
                                still_pending = true;
                            }
                            continue;
                        }

                        GpuBufferDesc bdesc{};
                        bdesc.size = bsize;
                        bdesc.cpu_writable = true;
                        // Held until compared, so a replacement cannot take its address.
                        IGpuBuffer::Ptr stored;
                        if (auto* old = resources_->find_buffer(buf)) {
                            stored = old->buffer.lock();
                        }
                        auto* be = resources_->ensure_buffer_storage(buf, bdesc);
                        if (!be) continue;
                        auto gb = be->buffer.lock();
                        if (gb) {
                            backend_->queue_buffer_write(gb, 0, bytes, bsize);
                        }
                        buf->clear_dirty();
                        resources_uploaded = true;
                        resources_resident += (gb != stored) ? 1u : 0u;
                    }
                }
            }
            backend_->end_upload_batch();
            uploads_pending_ = still_pending;
            // Every element drawing a mesh whose bytes just arrived changes, in whichever scene it
            // is: its scene lists it the next frame, as for any change to it.
            if (!arrived.empty()) {
                for (auto& [elem, cache] : batch_builder_.element_cache()) {
                    for (auto& weak : cache.gpu_resources) {
                        auto res = weak.lock();
                        if (res && std::find(arrived.begin(), arrived.end(), res.get()) != arrived.end()) {
                            elem->mark_dirty(DirtyFlags::Visual);
                            break;
                        }
                    }
                }
            }
        }

        if (has_visual_changes || resources_uploaded) {
            for (auto& s : views_) {
                auto sp = s.camera_element->get_scene();
                // The sweep covers every scene's resources, so an upload made
                // only because of pending images may belong to any view.
                if (pending_only || interface_cast<IScene>(sp) == scene) {
                    s.entry->set_batches_dirty(true);
                }
            }
        }
        // A resource is shared by every element and scene that uses it, and the sweep uploads it
        // once, for whichever came first. Every view records its draws again.
        if (resources_resident != 0u) {
            for (auto& s : views_) {
                s.entry->set_resources_pending(true);
            }
            ++resources_log_frames_;
            resources_log_count_ += resources_resident;
        }

        consumed[scene] = std::move(state);
    }
    if (resources_log_switch()) {
        log_resources();
    }
    return consumed;
}

void Renderer::log_resources()
{
    const auto now = std::chrono::steady_clock::now();
    if (resources_log_time_ == std::chrono::steady_clock::time_point{}) {
        resources_log_time_ = now;
        return;
    }
    if (now - resources_log_time_ < std::chrono::seconds(1)) {
        return;
    }
    const double seconds = std::chrono::duration<double>(now - resources_log_time_).count();
    VELK_LOG(I, "resources: frame %llu, %.2f s: %u sweeps, %u with resources newly resident (%u resources), %zu views",
             static_cast<unsigned long long>(present_counter_), seconds, resources_log_sweeps_, resources_log_frames_,
             resources_log_count_, views_.size());
    resources_log_time_ = now;
    resources_log_frames_ = 0;
    resources_log_count_ = 0;
    resources_log_sweeps_ = 0;
}

void Renderer::emit_gpu_deforms(FrameContext& ctx, IRenderGraph& graph)
{
    vector<IDeformingMesh::Ptr> ready;
    bool dirty = false;
    for (auto& mesh : gpu_deforms_) {
        if (mesh->prepare_gpu_commands(ctx)) {
            dirty = mesh->take_gpu_commands_dirty() || dirty;
            ready.push_back(mesh);
        }
    }
    gpu_deforms_recorded_.clear();
    if (ready.empty()) {
        return;
    }
    // The commands recorded for a set of meshes stay good while the same meshes run.
    std::sort(ready.begin(), ready.end(),
              [](const IDeformingMesh::Ptr& a, const IDeformingMesh::Ptr& b) { return a.get() < b.get(); });
    bool same = ready.size() == gpu_deform_pass_meshes_.size();
    for (size_t i = 0; same && i < ready.size(); ++i) {
        same = ready[i] == gpu_deform_pass_meshes_[i];
    }
    dirty = dirty || !same;

    // Asked for only now, since preparing the meshes can grow the arena, which replaces
    // its buffer. The commands name it, so a new one means recording them again; a grown buffer
    // can have the old one's address, so its size counts too.
    IGpuBuffer* culling_buffer = resources_->shared_buffer(IRenderBackend::kGlobalCulling);
    if (!culling_buffer) {
        return;
    }
    const size_t culling_size = culling_buffer->size_bytes();
    dirty = dirty || culling_buffer != gpu_deform_culling_buffer_ || culling_size != gpu_deform_culling_size_;
    gpu_deform_culling_buffer_ = culling_buffer;
    gpu_deform_culling_size_ = culling_size;

    emit_cached_view_pass(gpu_deform_pass_, dirty, "mesh.deform", graph, [&](CachedPassRecording& rec) {
        auto cmd = ctx.backend->create_command_buffer();
        if (!cmd) {
            return;
        }
        cmd->begin_recording();
        cmd->push_label("Mesh deform");
        for (auto& mesh : ready) {
            mesh->record_gpu_clears(*cmd, culling_buffer);
        }
        for (auto& mesh : ready) {
            mesh->record_gpu_vertices(*cmd, rec.held);
        }
        // The refits read the new vertices and the cleared counters.
        cmd->record_barrier(GpuWork::Compute | GpuWork::Transfer, GpuWork::Compute);
        for (auto& mesh : ready) {
            mesh->record_gpu_refits(*cmd, rec.held);
        }
        cmd->pop_label();
        cmd->end_recording();
        rec.cmd = std::move(cmd);
        // Earlier work, this frame's or the last, may still be reading what this writes.
        rec.declare(GpuWork::Compute | GpuWork::Transfer, {{GpuWork::All, GpuWork::Compute | GpuWork::Transfer}});
    });
    gpu_deform_pass_meshes_ = ready;
    gpu_deforms_recorded_ = std::move(ready);
}

void Renderer::build_frame_passes(const FrameDesc& desc,
                                  std::unordered_map<IScene*, SceneState>& consumed_scenes, FrameSlot& slot)
{
    static constexpr int kMaxRecordRetries = 3;
    for (int attempt = 0;; ++attempt) {
        frame_buffer_->begin_frame(slot.buffer);
        if (!slot.graph) {
            slot.graph = instance().create<IRenderGraph>(ClassId::RenderGraph);
            if (auto internal = interface_cast<IRenderGraphInternal>(slot.graph)) {
                internal->init(frame_resources_);
            }
        }
        slot.graph->clear();

        // The retry loop reuses caches that hold per-frame_data
        // addresses. Attempt 1's cached addresses point into the OLD
        // frame_data buffer; after grow, those addresses still resolve
        // to OLD memory (which is deferred-destroyed but alive until
        // the submit completes). Strictly correct, but skipping the
        // retry-side reset hides bugs and wastes the OLD buffer's
        // contents. Clear them so attempt 2 re-uploads cleanly into
        // the NEW frame_data.
        snippets_->begin_frame();

        FrameContext ctx = make_frame_context();

        // Scene-wide BVH. Each scene has a SceneBvh attachment on its
        // root (installed lazily on first frame); every view on that
        // scene reads addresses from the same attachment. The shape
        // callback resolves material + texture + custom intersect via
        // the shared snippet registry so primary-buffer shapes and
        // BVH shapes carry identical ids.
        std::unordered_map<IScene*, impl::SceneBvh*> scene_bvhs;
        for (auto& [scene, state] : consumed_scenes) {
            // Only rays read the tree, and the code of its shapes goes into the shaders that
            // trace them, so a scene no view traces stays out of those shaders.
            bool traced = false;
            for (const auto& view_slot : views_) {
                auto view_scene = view_slot.camera_element->get_scene();
                if (interface_cast<IScene>(view_scene) != scene) {
                    continue;
                }
                auto camera_trait = ::velk::find_attachment<ICamera>(view_slot.camera_element);
                auto* camera_storage = interface_cast<IObjectStorage>(camera_trait.get());
                if (!camera_storage) {
                    continue;
                }
                AttachmentQuery pipeline_query;
                pipeline_query.interfaceUid = IViewPipeline::UID;
                ctx.view_camera_trait = camera_trait.get();
                for (auto& attachment : camera_storage->find_attachments(pipeline_query)) {
                    if (auto pipeline = interface_pointer_cast<IViewPipeline>(attachment)) {
                        const auto pipeline_needs = pipeline->needs(ctx);
                        traced = traced || pipeline_needs.lights;
                    }
                }
                ctx.view_camera_trait = nullptr;
            }
            auto* root = interface_cast<IObjectStorage>(scene->root().get());
            if (!root) {
                continue;
            }
            auto cit = scene_bvh_cache_.find(scene);
            // An entry is this scene's only while its tree is the one on the scene's root: a
            // scene made where a gone one was gets a tree of its own.
            if (cit != scene_bvh_cache_.end()) {
                auto attached = root->find_attachment<IBvh>();
                if (!attached || interface_cast<IObject>(attached.get()) != cit->second.owner) {
                    scene_bvh_cache_.erase(cit);
                    cit = scene_bvh_cache_.end();
                }
            }
            if (!traced) {
                // Its tree, if it has one, takes the removals while this state still holds them.
                if (cit != scene_bvh_cache_.end()) {
                    cit->second.bvh->skip_update(state);
                }
                continue;
            }

            impl::SceneBvh* bvh = nullptr;
            if (cit != scene_bvh_cache_.end()) {
                bvh = cit->second.bvh;
            } else {
                // First time we see this scene. Create + attach a
                // SceneBvh on the scene root, then cache the typed
                // pointer here so future frames skip the interface
                // round-trip.
                auto new_bvh_obj = ::velk::ext::make_object<impl::SceneBvh>();
                // The make_object signature returns IObject::Ptr whose
                // raw bytes alias the concrete SceneBvh allocation (see
                // ext::make_object). The void*-roundtrip mirrors what
                // make_object itself used to construct the pointer.
                bvh = static_cast<impl::SceneBvh*>(
                    static_cast<void*>(new_bvh_obj.get()));
                root->add_attachment(new_bvh_obj);
                scene_bvh_cache_[scene] = {bvh, new_bvh_obj.get()};
            }

            // Where each view is, and how many pixels a unit covers at a unit from it.
            vector<impl::SceneBvh::ViewPoint> view_points;
            for (const auto& view_slot : views_) {
                if (interface_cast<IScene>(view_slot.camera_element->get_scene()) != scene) {
                    continue;
                }
                auto camera_state = read_state<IElement>(view_slot.camera_element);
                auto camera = ::velk::find_attachment<ICamera>(view_slot.camera_element);
                if (!camera_state || !camera || !view_slot.entry) {
                    continue;
                }
                const float height = static_cast<float>(std::max(view_slot.entry->cached_height(), 1));
                const float width = static_cast<float>(std::max(view_slot.entry->cached_width(), 1));
                const mat4 vp = camera->get_view_projection(camera_state->world_matrix, width, height);
                const float row1 = std::sqrt(vp(1, 0) * vp(1, 0) + vp(1, 1) * vp(1, 1) + vp(1, 2) * vp(1, 2));
                view_points.push_back({{camera_state->world_matrix(0, 3), camera_state->world_matrix(1, 3),
                                        camera_state->world_matrix(2, 3)},
                                       row1 * height * 0.5f});
            }
            bvh->set_view_points({view_points.data(), view_points.size()});
            bvh->update(state, ctx);
            scene_bvhs[scene] = bvh;
        }

        // Two-phase view processing so RTT passes can sit ahead of view
        // passes in the single slot.graph without shuffling between two
        // graphs. Phase 1 prepares each view (rebuild_batches accumulates
        // RTT subtrees into render_target_passes_); Phase 2 emits view
        // pipelines into the graph after RTT passes are already in.
        prepared_views_.clear();

        // Phase 1: prepare each matching view.
        for (auto& view_slot : views_) {
            if (!view_matches(view_slot, desc)) {
                continue;
            }
            // VELK_SKIP_VIEW: the view it names is left out of its frames, as a view that is not
            // drawn for a while; what it keeps stays.
            const SkipViewSwitch& skip = skip_view_switch();
            if (skip.on && present_counter_ >= skip.from && present_counter_ <= skip.to) {
                const auto index = static_cast<uint32_t>(&view_slot - &views_[0]);
                if (present_counter_ == skip.from && attempt == 0) {
                    VELK_LOG(I, "skip view: frame %llu view %u entry %p %s to frame %llu",
                             static_cast<unsigned long long>(present_counter_), index,
                             static_cast<const void*>(view_slot.entry.get()), index == skip.view ? "left out" : "drawn",
                             static_cast<unsigned long long>(skip.to));
                }
                if (index == skip.view) {
                    continue;
                }
            }

            auto scene_ptr = view_slot.camera_element->get_scene();
            auto* scene = interface_cast<IScene>(scene_ptr);
            if (!scene) {
                continue;
            }
            auto sit = consumed_scenes.find(scene);
            if (sit == consumed_scenes.end()) {
                continue;
            }

            // Discover view pipelines attached to the camera trait.
            auto camera_trait = ::velk::find_attachment<ICamera>(view_slot.camera_element);
            pipelines_scratch_.clear();
            if (auto* storage = interface_cast<IObjectStorage>(camera_trait.get())) {
                AttachmentQuery q;
                q.interfaceUid = IViewPipeline::UID;
                for (auto& a : storage->find_attachments(q)) {
                    if (auto p = interface_pointer_cast<IViewPipeline>(a)) {
                        pipelines_scratch_.emplace_back(std::move(p));
                    }
                }
            }
            if (pipelines_scratch_.empty()) {
                continue;
            }

            // BVH state for this view's scene. Set on ctx temporarily so
            // pipeline `needs()` and view_preparer that read it observe
            // the correct values for this view.
            auto bit = scene_bvhs.find(scene);
            if (bit != scene_bvhs.end() && bit->second) {
                auto* b = bit->second;
                ctx.bvh.changed = b->changed_bounds(ctx.bvh.changed_all);
                ctx.bvh.object_transforms = b->get_object_transforms(ctx.bvh.object_slots);
                ctx.bvh.plain_partitions = b->get_plain_partitions(ctx.bvh.plain_partition_count);
                ctx.bvh.quad_nodes = b->get_quad_nodes();
                // The BVH writes its node/shape data into the shared set = 1
                // arenas during rebuild; nothing to bind here.
            } else {
                ctx.bvh = {};
            }
            ctx.view_camera_trait = camera_trait.get();

            IRenderPath::Needs needs;
            for (auto& p : pipelines_scratch_) {
                auto n = p->needs(ctx);
                needs.batches |= n.batches;
                needs.lights  |= n.lights;
            }

            prepared_views_.emplace_back();
            auto& pv = prepared_views_.back();
            pv.slot = &view_slot;
            pv.camera_trait = camera_trait;
            pv.pipelines = std::move(pipelines_scratch_);
            pv.bvh = ctx.bvh;
            pv.render_view = view_preparer_.prepare(*view_slot.entry,
                                                    view_slot.camera_element,
                                                    sit->second, ctx,
                                                    batch_builder_,
                                                    needs);

            ctx.view_camera_trait = nullptr;
        }

        // RTT textures must exist + carry the right render_target_id
        // BEFORE any draw_calls bake those ids into draw data. Run once
        // on the union of all views' render_target_passes_ now that
        // every view's batches have been rebuilt above.
        render_target_cache_.ensure(ctx, batch_builder_);

        // Every allocation the frame's passes need, for every render target and view, before any
        // pass is emitted: growing a shared arena replaces its buffer, which recorded passes name.
        render_target_cache_.reserve(ctx, batch_builder_);
        for (auto& pv : prepared_views_) {
            ctx.bvh = pv.bvh;
            ctx.view_camera_trait = pv.camera_trait.get();
            for (auto& p : pv.pipelines) {
                p->reserve(*pv.slot->entry, pv.render_view, ctx);
            }
            ctx.view_camera_trait = nullptr;
        }
        IGpuBuffer* reserved_buffer = resources_ ? resources_->shared_buffer(IRenderBackend::kGlobalCulling) : nullptr;
        const size_t reserved_size = reserved_buffer ? reserved_buffer->size_bytes() : 0u;
        IGpuBuffer* reserved_light = resources_ ? resources_->shared_buffer(IRenderBackend::kGlobalLight) : nullptr;
        const size_t reserved_light_size = reserved_light ? reserved_light->size_bytes() : 0u;

        // Instance motion and mesh deforms come first of all, since every view and render
        // target reads them.
        for (auto& [scene, bvh] : scene_bvhs) {
            bvh->emit_instance_motion(ctx, *slot.graph);
            bvh->emit_quad_trees(ctx, *slot.graph);
        }
        emit_gpu_deforms(ctx, *slot.graph);

        // RTT subtree passes go into slot.graph first. Bindless texture
        // reads from materials are graph-invisible (Tier 1), so the
        // RTT-before-views ordering is enforced by emit order here.
        render_target_cache_.emit_passes(ctx, batch_builder_, *slot.graph);

        // Phase 2: emit each prepared view's pipelines into slot.graph.
        for (auto& pv : prepared_views_) {
            ctx.bvh = pv.bvh;
            ctx.view_camera_trait = pv.camera_trait.get();

            IRenderTarget::Ptr color_target =
                interface_pointer_cast<IRenderTarget>(pv.slot->entry->surface());
            for (auto& p : pv.pipelines) {
                seen_pipelines_.try_emplace(p.get(), p);
                p->emit(*pv.slot->entry, pv.render_view, color_target, ctx, *slot.graph);
            }
            ctx.view_camera_trait = nullptr;
        }
        // Passes recorded before the culling arena grew name its old buffer: something allocated
        // while emitting instead of in reserve.
        IGpuBuffer* emitted_buffer = resources_ ? resources_->shared_buffer(IRenderBackend::kGlobalCulling) : nullptr;
        if (reserved_buffer && (emitted_buffer != reserved_buffer || emitted_buffer->size_bytes() != reserved_size)) {
            VELK_LOG(E, "Renderer: the culling arena grew while the frame's passes were emitted; allocate in reserve");
        }
        IGpuBuffer* emitted_light = resources_ ? resources_->shared_buffer(IRenderBackend::kGlobalLight) : nullptr;
        if (reserved_light && (emitted_light != reserved_light || emitted_light->size_bytes() != reserved_light_size)) {
            VELK_LOG(E, "Renderer: the light arena grew while the frame's passes were emitted; allocate in reserve");
        }

        // Debug overlays: tail-appended so they blit on top of whatever
        // the view passes produced on the target surface composite.
        // Backend's end_frame composite-to-swap blit picks up whatever
        // we left in the composite.
        for (auto& ov : debug_overlays_) {
            if (!ov.surface || !backend_) continue;
            // Re-resolve the live texture by name every frame so the overlay
            // survives texture recreation on resize (no stored raw pointer).
            auto out = get_named_output(ov.camera_element, ov.surface, ov.name);
            if (!out) continue;
            IGpuTexture* tex = nullptr;
            if (auto* group = out->get_interface<IRenderTextureGroup>()) {
                tex = group->attachment_texture(ov.attachment_index);
            } else {
                tex = interface_cast<IGpuTexture>(out.get());
            }
            if (!tex) continue;
            auto swap_target = backend_->acquire_swapchain_texture(
                ov.surface->get_gpu_handle(GpuResourceKey::Default));
            if (!swap_target) continue;
            auto* swap_tex = interface_cast<IGpuTexture>(swap_target.get());
            if (!swap_tex) continue;
            // Normalized [0,1] rect -> pixels against the CURRENT surface size,
            // so the overlay relocates / rescales on resize.
            auto dim = swap_tex->get_dimensions();
            rect px{ov.dst_rect.x * static_cast<float>(dim.x),
                    ov.dst_rect.y * static_cast<float>(dim.y),
                    ov.dst_rect.width * static_cast<float>(dim.x),
                    ov.dst_rect.height * static_cast<float>(dim.y)};
            auto gp = instance().create<IRenderPass>(ClassId::DefaultRenderPass);
            if (!gp) continue;
            gp->set_name("debug.overlay");
            if (auto cmd = backend_->create_command_buffer()) {
                cmd->begin_recording();
                cmd->push_label("DebugOverlay");
                cmd->record_blit_to_texture(*tex, *swap_tex, px);
                cmd->pop_label();
                cmd->end_recording();
                gp->set_command_buffer(std::move(cmd));
            }
            slot.graph->add_pass(std::move(gp));
        }

        if (!frame_buffer_->overflowed()) {
            break;
        }
        if (attempt >= kMaxRecordRetries) {
            VELK_LOG(
                E, "Renderer: frame buffer overflow after %d retries, dropping frame", kMaxRecordRetries);
            break;
        }
        frame_buffer_->grow(*backend_, *resources_);
    } // retry loop
}

Frame Renderer::prepare(const FrameDesc& desc)
{
    if (!backend_) {
        return {};
    }
    VELK_PERF_EVENT(Render);
    VELK_PERF_SCOPE("renderer.prepare");

    last_prepare_gpu_wait_ns_ = 0;

    // Drain any GPU resources whose safe window has elapsed. Both the
    // persistent and transient managers get a chance to release handles whose
    // GPU completion markers have resolved.
    drain_deferred(resources_.get(), *backend_);
    drain_deferred(frame_resources_.get(), *backend_);

    auto* slot = claim_frame_slot();
    active_slot_ = slot;

    // Begin the backend frame here so anything that runs during
    // `build_frame_passes` (e.g. `IGpuBuffer::update` from
    // `prepare_frame_globals`) sees an open frame.
    {
        VELK_PERF_SCOPE("renderer.wait_vsync");
        backend_->begin_frame();
    }

    // If this slot's buffer is undersized (it was in-flight during a
    // previous regrow and was skipped), grow it now that it's safe.
    frame_buffer_->ensure_slot(slot->buffer, *backend_, *resources_);

    // Prepare the staging buffer once for all views
    frame_buffer_->ensure_capacity(*backend_, *resources_);

    // Meshes load the levels of detail the last frames asked for, before anything reads them.
    {
        VELK_PERF_SCOPE("renderer.geometry");
        resources_->update_geometry(static_cast<uint32_t>(present_counter_));
    }

    if ((slot->id % 10000) == 0) {
        VELK_LOG(I,
                 "Renderer: frame %llu, frame buffer %zu KB, peak usage %zu KB",
                 static_cast<unsigned long long>(slot->id),
                 frame_buffer_->get_buffer_size() / 1024,
                 frame_buffer_->get_peak_usage() / 1024);
    }

    auto consumed_scenes = consume_scenes(desc);

    batch_builder_.reset_frame_state();
    snippets_->begin_frame();
    {
        VELK_PERF_SCOPE("renderer.build_frame_passes");
        build_frame_passes(desc, consumed_scenes, *slot);
        // A mesh not ready to run yet stays for the next frame.
        for (const auto& mesh : gpu_deforms_recorded_) {
            gpu_deforms_.erase(std::remove(gpu_deforms_.begin(), gpu_deforms_.end(), mesh), gpu_deforms_.end());
        }
    }

    // Record the whole frame on this (prepare / main) thread: compile the
    // graph, execute it into the backend's primary command buffer, and close
    // recording. The returned Frame is then fully recorded and immutable, so
    // `present` can submit it from the render thread without recording
    // anything — no command buffer or pool is touched by two threads.
    if (slot->graph) {
        VELK_PERF_SCOPE("renderer.record");
        // Before any pass, since every pass may read what these write.
        backend_->flush_buffer_writes();
        slot->graph->compile();
        slot->graph->execute(*backend_);
    }
    backend_->close_frame();

    active_slot_ = nullptr;
    slot->ready = true;
    return Frame{slot->id};
}

void Renderer::present(Frame frame)
{
    if (!backend_ || frame.id == 0) {
        VELK_PERF_EVENT(Present);
        return;
    }
    {
        VELK_PERF_SCOPE("renderer.present");

        std::lock_guard<std::mutex> lock(slot_mutex_);

        // Find the frame being presented to determine which surfaces it targets
        FrameSlot* target = nullptr;
        for (auto& s : frame_slots_) {
            if (s.ready && s.id == frame.id) {
                target = &s;
                break;
            }
        }
        if (!target) {
            slot_cv_.notify_one();
            return;
        }

        // Discard older unpresented frames that target overlapping
        // surfaces. Compares the writes lists: if any write Ptr in a
        // pending slot's pass matches a write in the frame being
        // presented, the slot's pass is dropped. Tier 2 graph deps will
        // subsume this.
        //
        // Inert in both current runtimes: desktop presents synchronously and
        // Android drains frames in FIFO order, so by the time a frame is
        // presented every older frame has already been presented (not ready).
        // Since each frame is now fully recorded in `prepare`, dropping a
        // superseded frame's passes here no longer cancels its GPU work — a
        // skip-to-newest presentation model would need to gate `submit_frame`
        // instead. Deferred until such a model exists.
        auto pass_writes_target = [](const IRenderPass& pass) -> uint64_t {
            for (auto& w : pass.writes()) {
                if (!w) continue;
                uint64_t id = get_render_target_id(w);
                if (id != 0) return id;
            }
            return 0;
        };
        for (auto& s : frame_slots_) {
            if (!s.ready || s.id >= frame.id) {
                continue;
            }
            if (!s.graph || !target->graph) continue;
            auto& s_passes = s.graph->passes();
            auto& t_passes = target->graph->passes();
            for (auto it = s_passes.begin(); it != s_passes.end();) {
                bool overlaps = false;
                if (!*it) { it = s_passes.erase(it); continue; }
                uint64_t it_id = pass_writes_target(**it);
                if (it_id != 0) {
                    for (auto& tp : t_passes) {
                        if (tp && pass_writes_target(*tp) == it_id) {
                            overlaps = true;
                            break;
                        }
                    }
                }
                if (overlaps) {
                    it = s_passes.erase(it);
                } else {
                    ++it;
                }
            }
            // If all passes were removed, mark slot as not ready but preserve presented_at
            // so the buffer isn't reused before the GPU is done with it
            if (s_passes.empty()) {
                s.ready = false;
                s.presented_at = present_counter_ + 1;
            }
        }

        // The frame was fully recorded by `prepare` (compile + execute +
        // close_frame). Here we only submit the already-recorded command
        // buffers to the GPU and present — no recording on this thread.
        {
            VELK_PERF_SCOPE("renderer.submit");
            backend_->submit_frame();
        }
        present_counter_++;
        target->ready = false;
        target->presented_at = present_counter_;
        target->gpu_completion_marker = backend_->frame_completion_marker();
        target->graph->clear();

        slot_cv_.notify_one();
    }
    VELK_PERF_EVENT(Present);

    if (diag_enabled_) {
        ++diag_.frames;
        constexpr uint64_t kDiagPeriod = 60;  // ~1s at 60fps
        if (diag_.frames % kDiagPeriod == 0) log_diagnostics();
    }
}

void Renderer::log_diagnostics()
{
    // Pull rebuild/fast-path counters out of the view preparer for this
    // window and reset them — those are accumulated across all views.
    uint64_t rebuilds   = view_preparer_.diag_rebuild_count;
    uint64_t fast_paths = view_preparer_.diag_fast_path_count;
    view_preparer_.diag_rebuild_count   = 0;
    view_preparer_.diag_fast_path_count = 0;

    // Resource manager / frame data sizes — anything that monotonically
    // grows over time will surface here as a steadily-increasing number.
    auto* mgr_internal = interface_cast<IGpuResourceManagerInternal>(resources_.get());
    size_t deferred_textures = mgr_internal ? mgr_internal->deferred_texture_count() : 0;
    size_t deferred_groups = mgr_internal ? mgr_internal->deferred_group_count() : 0;

    size_t fd_buffer_kb = frame_buffer_ ? frame_buffer_->get_buffer_size() / 1024 : 0;
    size_t fd_peak_kb = frame_buffer_ ? frame_buffer_->get_peak_usage() / 1024 : 0;

    size_t total_passes = 0;
    for (auto& s : frame_slots_) {
        if (s.graph) total_passes += s.graph->passes().size();
    }

    VELK_LOG(I,
             "render.diag frames=%llu rebuilds=%llu fast_path=%llu "
             "views=%zu batches=%zu element_slots=%zu "
             "fd_size_kb=%zu fd_peak_kb=%zu "
             "deferred(t=%zu g=%zu) "
             "graph_passes=%zu seen_pipelines=%zu "
             "scratch=%zu views=%zu ",

             static_cast<unsigned long long>(diag_.frames),
             static_cast<unsigned long long>(rebuilds),
             static_cast<unsigned long long>(fast_paths),
             view_preparer_.view_count(),
             view_preparer_.total_batches(),
             view_preparer_.total_element_slots(),
             fd_buffer_kb,
             fd_peak_kb,
             deferred_textures,
             deferred_groups,
             total_passes,
             seen_pipelines_.size(),
             pipelines_scratch_.size(),
             prepared_views_.size());
    VELK_LOG(I, "bvh=%zu", scene_bvh_cache_.size());
}

void Renderer::render()
{
    present(prepare({}));
}

void Renderer::set_max_frames_in_flight(uint32_t count)
{
    if (count < 1) {
        count = 1;
    }
    std::lock_guard<std::mutex> lock(slot_mutex_);
    auto old_size = frame_slots_.size();
    frame_slots_.resize(count);
    for (auto i = old_size; i < count; ++i) {
        frame_buffer_->init_slot(frame_slots_[i].buffer, *backend_, *resources_);
    }
    slot_cv_.notify_all();
}

void Renderer::add_debug_overlay(const IWindowSurface::Ptr& surface,
                                  const IElement::Ptr& camera_element,
                                  string_view name,
                                  uint32_t attachment_index,
                                  const rect& dst_rect)
{
    debug_overlays_.push_back({surface, camera_element, string(name), attachment_index, dst_rect});
}

void Renderer::clear_debug_overlays()
{
    debug_overlays_.clear();
}

IGpuResource::Ptr Renderer::get_named_output(const IElement::Ptr& camera_element,
                                              const IWindowSurface::Ptr& surface,
                                              string_view name) const
{
    for (auto& s : views_) {
        if (s.camera_element.get() != camera_element.get()) continue;
        if (s.entry->surface().get() != surface.get()) continue;
        auto cam_trait = ::velk::find_attachment<ICamera>(s.camera_element);
        auto path = cam_trait
                        ? ::velk::find_attachment<IRenderPath>(cam_trait.get())
                        : IRenderPath::Ptr{};
        if (!path) return {};
        return path->find_named_output(name, s.entry.get());
    }
    return {};
}


void Renderer::shutdown()
{
    if (backend_) {
        // Drain the GPU before destroying anything: subsequent
        // backend->destroy_* calls assume nothing is still in use.
        backend_->wait_idle();

        gpu_deforms_.clear();
        gpu_deforms_recorded_.clear();
        gpu_deform_pass_meshes_.clear();
        gpu_deform_pass_ = nullptr;

        // Detach the resource manager from every GPU resource still
        // observing it so their dtors (which may run later, on any
        // thread) cannot reach a manager whose backend is gone.
        // Env resources are unregistered inside the manager's own
        // shutdown(); element-cache resources are unregistered here
        // since the manager doesn't track that set itself.
        auto* obs = interface_cast<IGpuResourceObserver>(resources_.get());
        if (obs) {
            for (auto& [elem, cache] : batch_builder_.element_cache()) {
                for (auto& weak : cache.gpu_resources) {
                    if (auto res = weak.lock()) {
                        if (auto* gr = interface_cast<IGpuResource>(res.get())) {
                            gr->remove_gpu_resource_observer(obs);
                        }
                    }
                }
            }
        }

        // Cleanup the resource manager (destroys backing GPU resources, unsubscribes IGpuResource objects)
        resources_.reset();

        // Per-sub-renderer cleanup (RTT textures, RT storage textures, etc.).
        {
            FrameContext ctx = make_frame_context();
            for (auto& s : views_) {
                auto cam_trait = ::velk::find_attachment<ICamera>(s.camera_element);
                ctx.view_camera_trait = cam_trait.get();
                for (auto& [raw, pipeline] : seen_pipelines_) {
                    pipeline->on_view_removed(*s.entry, ctx);
                }
                ctx.view_camera_trait = nullptr;
            }
            for (auto& [raw, pipeline] : seen_pipelines_) {
                pipeline->shutdown(ctx);
            }
            seen_pipelines_.clear();
            render_target_cache_.shutdown(ctx);
            view_preparer_.clear();
        }

        for (auto& s : views_) {
            backend_->destroy_surface(get_render_target_id(s.entry->surface()));
        }

        for (auto& slot : frame_slots_) {
            slot.buffer.buffer.reset();
        }

        backend_ = nullptr;
    }

    views_.clear();
    batch_builder_.clear();
}


} // namespace velk
