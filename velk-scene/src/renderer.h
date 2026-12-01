#ifndef VELK_UI_RENDERER_IMPL_H
#define VELK_UI_RENDERER_IMPL_H

#include <velk/ext/object.h>
#include <velk/vector.h>
#include <velk/string.h>

#include <atomic>
#include <unordered_map>
#include <unordered_set>
#include <velk/api/event.h>
#include "batch_builder.h"
#include "render_target_cache.h"
#include "view_preparer.h"
#include <velk-render/interface/intf_render_graph.h>
#include <velk-render/interface/intf_render_state.h>
#include <velk-render/frame/render_view.h>
#include <velk-render/render_path/frame_context.h>
#include <velk-render/interface/intf_render_path.h>
#include <velk-render/interface/intf_view_pipeline.h>
#include <velk-render/interface/intf_view_entry.h>
#include <velk-render/detail/intf_gpu_resource_manager_internal.h>
#include <velk-render/detail/intf_render_graph_internal.h>
#include <velk-render/detail/intf_renderer_internal.h>
#include <velk-render/interface/intf_frame_data_manager.h>
#include <velk-render/interface/intf_frame_snippet_registry.h>
#include <velk-render/interface/intf_gpu_resource_manager.h>
#include <velk-render/gpu_data.h>
#include <velk-render/interface/intf_gpu_resource.h>
#include <velk-render/interface/intf_render_backend.h>
#include <velk-render/interface/intf_render_context.h>
#include <velk-render/interface/intf_render_target.h>
#include <velk-render/interface/intf_window_surface.h>
#include <velk-render/plugin.h>
#include <velk-render/render_types.h>
#include <velk-render/interface/intf_camera.h>
#include <velk-scene/interface/intf_render_to_texture.h>
#include <velk-scene/interface/intf_renderer.h>
#include <velk-scene/interface/intf_scene.h>
#include "scene_bvh.h"

#include <chrono>
#include <condition_variable>
#include <mutex>

namespace velk {

class Renderer : public ::velk::ext::Object<Renderer, IRendererInternal, IRenderer,
                                            IRenderStateObserver>
{
public:
    VELK_CLASS_UID(::velk::ClassId::Renderer, "Renderer");

    Renderer();
    ~Renderer() override;

    // IRenderStateObserver — receives the bubbled-up "anything in any
    // view changed" signal from `view_preparer_`. Sets a frame-level
    // dirty flag that future short-circuit work will gate on.
    void on_render_state_changed(IRenderState* source,
                                 RenderStateChange flags) override;

    // IRendererInternal
    void set_backend(const IRenderBackend::Ptr& backend, IRenderContext* ctx) override;
    uint64_t consume_last_prepare_gpu_wait_ns() override;

    // IRenderer
    void add_view(const IElement::Ptr& camera_element, const IWindowSurface::Ptr& surface,
                  const rect& viewport) override;
    void remove_view(const IElement::Ptr& camera_element, const IWindowSurface::Ptr& surface) override;
    Frame prepare(const FrameDesc& desc) override;
    void present(Frame frame) override;
    void log_gpu_memory() const override
    {
        if (resources_) {
            resources_->log_arena_memory();
        }
        if (frame_resources_) {
            frame_resources_->log_arena_memory();
        }
    }
    void render() override;
    void set_max_frames_in_flight(uint32_t count) override;
    void add_debug_overlay(const IWindowSurface::Ptr& surface,
                           const IElement::Ptr& camera_element,
                           string_view name,
                           uint32_t attachment_index,
                           const rect& dst_rect) override;
    void clear_debug_overlays() override;
    IGpuResource::Ptr get_named_output(const IElement::Ptr& camera_element,
                                       const IWindowSurface::Ptr& surface,
                                       string_view name) const override;
    void shutdown() override;

private:
    struct FrameSlot
    {
        uint64_t id = 0;
        IRenderGraph::Ptr graph;
        bool ready = false;
        uint64_t presented_at = 0;
        /// Backend-issued GPU completion marker (e.g. timeline value)
        /// stamped right after the slot's last end_frame submit. The
        /// claim path waits on this before reusing the slot, so the
        /// CPU can never trample buffers the GPU still reads. 0 means
        /// the slot has never been submitted.
        uint64_t gpu_completion_marker = 0;
        IFrameDataManager::Slot buffer;
    };

    FrameSlot* claim_frame_slot();
    /// Scene-side per-view bookkeeping. `entry` is the velk-render-pure
    /// IViewEntry handed to paths; `camera_element` is the IElement
    /// the entry was registered against (used by Renderer + ViewPreparer
    /// for camera/env lookups, never by paths).
    struct ViewSlot
    {
        IElement::Ptr camera_element;
        IViewEntry::Ptr entry;
    };

    std::unordered_map<IScene*, SceneState> consume_scenes(const FrameDesc& desc);
    void build_frame_passes(const FrameDesc& desc,
                            std::unordered_map<IScene*, SceneState>& consumed_scenes,
                            FrameSlot& slot);
    bool view_matches(const ViewSlot& slot, const FrameDesc& desc) const;
    FrameContext make_frame_context();

    IRenderBackend::Ptr backend_;
    IRenderContext* render_ctx_ = nullptr;

    /// Shared BVH node arena (set = 1 slot 0), created once and handed to
    /// every scene's BVH via FrameContext so multiple BVHs suballocate
    /// distinct regions instead of colliding on the slot.

    /// Shared per-view FrameGlobals arena (set = 1 slot 2), created once
    /// and handed to every view via FrameContext so multiple views
    /// suballocate distinct regions of one buffer.
    IGpuArena::Ptr globals_arena_;

    /// Shared instance arena (set = 1 slot 3): every batch writes its
    /// instance blob into the fenced ring each frame, so vertex shaders read
    /// velk_instances.data[instances_base + i].
    IGpuArena::Ptr instance_arena_;

    /// Meshes with a deform to run on the GPU this frame, or waiting to be ready for one.
    vector<IDeformingMesh::Ptr> gpu_deforms_;
    /// Those that went into this frame's graph.
    vector<IDeformingMesh::Ptr> gpu_deforms_recorded_;
    /// One pass runs them all, with the meshes it was recorded for.
    IRenderPass::Ptr gpu_deform_pass_;
    vector<IDeformingMesh::Ptr> gpu_deform_pass_meshes_;
    IGpuBuffer* gpu_deform_culling_buffer_ = nullptr;  ///< Compared, never used: may be gone.
    size_t gpu_deform_culling_size_ = 0;               ///< Its size then, with it.
    void emit_gpu_deforms(FrameContext& ctx, IRenderGraph& graph);

    /// Shared material arena (set = 1 slot 4): each material suballocates a
    /// persistent region for its draw data, so fragment shaders read
    /// velk_materials.data[material_base].
    IGpuArena::Ptr material_arena_;

    /// Shared light arena (set = 1 slot 5): each view suballocates a
    /// persistent region for its light array, so the RT and deferred compute
    /// shaders read velk_lights.data[lights_base + i].
    IGpuArena::Ptr lights_arena_;

    // resources_ must outlive any member that holds IProgram::Ptr
    // refs (views_, batch_builder_): material dtors invoke
    // on_gpu_resource_destroyed which calls into resources_.
    IGpuResourceManager::Ptr resources_;
    /// Transient manager behind every frame slot's `IRenderGraph::resources()`.
    IGpuResourceManager::Ptr frame_resources_;

    vector<ViewSlot> views_;

    // A debug overlay references a path output BY NAME (resolved fresh each
    // frame via get_named_output), never a raw texture pointer, so it survives
    // texture recreation on resize.
    struct DebugOverlay {
        IWindowSurface::Ptr surface;
        IElement::Ptr camera_element;
        string name;
        uint32_t attachment_index = 0;
        rect dst_rect{};
    };
    vector<DebugOverlay> debug_overlays_;

    /// Per-frame snapshot of one view's prepare-phase result. Carried
    /// from build_frame_passes' Phase 1 (rebuild_batches + pipeline
    /// discovery + BVH state capture) into Phase 2 (pipeline emit
    /// after RTT passes are in the graph). Reused across frames via
    /// `prepared_views_`'s capacity to avoid per-frame heap churn.
    struct PreparedView
    {
        ViewSlot* slot = nullptr;
        RenderView render_view{};
        IInterface::Ptr camera_trait;
        vector<IViewPipeline::Ptr> pipelines;
        BvhBinding bvh{};
    };
    vector<PreparedView> prepared_views_;

    /// Scratch buffer for per-view pipeline discovery. Cleared and
    /// reused inside the prepare loop to avoid one heap allocation
    /// per matched view.
    vector<IViewPipeline::Ptr> pipelines_scratch_;


    /// Duration the most recent claim_frame_slot() spent blocked on
    /// `wait_for_frame_completion`. Read-and-cleared by the perf
    /// overlay through `consume_last_prepare_gpu_wait_ns`.
    uint64_t last_prepare_gpu_wait_ns_ = 0;

    // Diagnostic counters (opt-in via env var VELK_RENDER_DIAG=1).
    // Every kDiagPeriod frames we dump rebuild / fast-path counts and
    // sizes of caches that could leak. Helps narrow down "CPU time
    // growing over time" symptoms without a real profiler.
    struct DiagStats
    {
        uint64_t frames = 0;
        uint64_t rebuild_count = 0;
        uint64_t fast_path_count = 0;
        uint64_t fast_path_failed = 0;
    };
    DiagStats diag_;
    bool diag_enabled_ = false;
    void log_diagnostics();

    // Shared visual-command / gpu-resource cache. Both the dirty-resource
    // upload in consume_scenes and the raster paths read from it, so it
    // lives here rather than inside a single sub-renderer.
    BatchBuilder batch_builder_;
    // Set when the last upload sweep saw images still decoding (or dirty
    // textures without pixels), so the next prepare sweeps again even if no
    // scene changed.
    bool uploads_pending_{false};
    /// Set by a resource the sweep has seen when its bytes change (IBuffer::on_data_changed), so
    /// that the next prepare sweeps even if no scene changed; taken at the sweep's start, so that
    /// a change during the sweep is not lost. Shared with the handlers, which hold it, so that a
    /// delivery still queued when the renderer goes touches only the flag.
    ::velk::shared_ptr<std::atomic<bool>> uploads_woken_ = ::velk::make_shared<std::atomic<bool>>(false);
    /// The resources the sweep has seen, each heard once: the subscription ends with the entry,
    /// which goes when its resource does or with the renderer. `empty` while the sweep has seen
    /// it without bytes and they have not reached the GPU since: what draws it was made without them.
    struct HeardResource
    {
        IBuffer::WeakPtr resource;
        ScopedHandler changed;
        bool empty = false;
    };
    std::unordered_map<const IBuffer*, HeardResource> heard_resources_;
    /// While VELK_HOLD_MESH is set (hold_mesh_switch): the mesh buffer the upload sweep keeps
    /// off the GPU, fixed the first time it is seen, and how many buffers of its triangle count
    /// the sweep has seen until then.
    IBuffer::WeakPtr held_mesh_;
    uint32_t held_mesh_seen_ = 0;
    bool held_mesh_logged_release_ = false;
    uint64_t held_mesh_logged_frame_ = 0;  ///< The frame last logged as held, plus one.
    /// While VELK_RESOURCES_LOG is set (resources_log_switch): sweeps that found a resource
    /// newly resident or with replaced storage, and how many, since the last log line.
    uint32_t resources_log_frames_ = 0;
    uint32_t resources_log_count_ = 0;
    uint32_t resources_log_sweeps_ = 0;
    std::chrono::steady_clock::time_point resources_log_time_{};
    void log_resources();

    // Frame data buffer (per-slot GPU staging). Slot lifecycle is on the
    // interface, so a single Ptr is sufficient.
    IFrameDataManager::Ptr frame_buffer_;

    FrameSlot* active_slot_ = nullptr;

    // Shared per-frame scene snippet registry (materials + shadow
    // techniques). Owned here so both the scene-wide BVH build and
    // the sub-renderers (RayTracer composer, DeferredLighter light
    // resolution) read from the same stable ids.
    IFrameSnippetRegistry::Ptr snippets_;

    // Per-scene concrete SceneBvh pointer cache. The attachment on the
    // scene root owns the lifetime; we just cache the typed pointer so
    // rebuild() can be called without a round-trip through IBvh. An entry
    // holds no references: it is used only while its tree is the one on
    // the scene's root, so that one left by a gone scene is never taken
    // for a new scene at the same address. A scene's entry goes when no
    // view shows it any more.
    struct CachedBvh
    {
        impl::SceneBvh* bvh = nullptr;
        IObject* owner = nullptr;  ///< The tree as attached, only compared.
    };
    std::unordered_map<IScene*, CachedBvh> scene_bvh_cache_;

    // Shared RTT (render-to-texture) subtree cache. Used by Forward +
    // Deferred raster paths via FrameContext.
    RenderTargetCache render_target_cache_;

    // Per-view scene-data preparer. Walks scene state once per view
    // per frame and produces a flat `RenderView` that paths consume.
    // Owns the per-view raster batch cache.
    ViewPreparer view_preparer_;

    /// Set by `on_render_state_changed` when the bubbled-up
    /// notification chain (Batch -> View -> ViewPreparer -> Renderer)
    /// fires. Consumers that want to short-circuit per-frame work on
    /// "nothing changed" frames can read + clear this flag at the top
    /// of `prepare`.
    bool scene_state_dirty_ = true;

    // Pipelines the Renderer has dispatched to, held so that none goes
    // while listed. Populated by build_frame_passes; iterated for
    // lifecycle hooks (on_view_removed, shutdown) so we don't have to
    // track which pipeline was last used by which view. A removed view's
    // camera's pipelines are shut down and dropped unless a remaining
    // view's camera has them too.
    std::unordered_map<IViewPipeline*, IViewPipeline::Ptr> seen_pipelines_;

    /// Each extra slot lets the CPU queue one more frame ahead of a slower GPU,
    /// which adds that frame to input latency. Two gives full CPU/GPU overlap.
    static constexpr uint32_t kDefaultMaxFramesInFlight = 2;
    vector<FrameSlot> frame_slots_{kDefaultMaxFramesInFlight};
    uint64_t next_frame_id_ = 1;
    uint64_t present_counter_ = 0;
    std::mutex slot_mutex_;
    std::condition_variable slot_cv_;
};

} // namespace velk

#endif // VELK_UI_RENDERER_IMPL_H
