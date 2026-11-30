#ifndef VELK_UI_FORWARD_PATH_H
#define VELK_UI_FORWARD_PATH_H

#include <velk/vector.h>

#include <unordered_map>

#include <velk-render/frame/instance_cull.h>
#include <velk-render/interface/intf_batch.h>
#include <velk-render/frustum.h>
#include <velk-render/plugin.h>
#include <velk-render/ext/render_path.h>
#include <velk-render/render_path/frame_context.h>
#include <velk-render/interface/intf_render_path.h>
#include <velk-render/interface/intf_render_pass.h>
#include <velk-render/interface/intf_render_state.h>
#include <velk-render/interface/intf_view_entry.h>

namespace velk {

/**
 * @brief Classic forward shading path.
 *
 * Activated when no path is attached (built-in fallback) or when a
 * camera explicitly attaches a `ForwardPath`. Emits one Raster pass per
 * view with the env batch (prepended in batch rebuild) followed by
 * scene geometry. RTT subtrees are emitted from `build_shared_passes`
 * via the shared `RenderTargetCache` on `FrameContext`.
 */
class ForwardPath : public ext::RenderPath<ForwardPath, IRenderStateObserver>
{
public:
    VELK_CLASS_UID(ClassId::Path::Forward, "ForwardPath");

    ~ForwardPath() override;

    Needs needs() const override
    {
        Needs n;
        n.batches = true;
        return n;
    }

    void reserve(IViewEntry& view, const RenderView& render_view, FrameContext& ctx) override;

    void build_passes(IViewEntry& view,
                      const RenderView& render_view,
                      IRenderTarget::Ptr color_target,
                      FrameContext& ctx,
                      IRenderGraph& graph) override;

    void on_view_removed(IViewEntry& view, FrameContext& ctx) override;

    // IRenderStateObserver — view's batch set changed; invalidate
    // the cached pass for that view so the next emit rebuilds it.
    void on_render_state_changed(IRenderState* source,
                                 RenderStateChange flags) override;

private:
    /// Per-view persistent `IRenderPass::Ptr`. The pass identity is
    /// stable across frames so the graph's compile-time short-circuit
    /// can match. Only rebuilds the pass contents when `dirty` is set
    /// by `on_render_state_changed`; non-dirty frames re-add the same Ptr.
    /// **Known latent bug:** the dirty flag fires only on batch-set
    /// changes (and once camera detection lands, on camera moves).
    /// Frustum cull result depends on camera matrix; until camera
    /// detection lands, a moving camera with widely-distributed
    /// geometry can keep cached draws that exclude/include the wrong
    /// batches. Doesn't manifest for clustered scenes.
    struct CachedPass
    {
        IRenderPass::Ptr pass;
        bool dirty = true;
        InstanceCullPass instance_cull;
        /// Lazily-allocated depth attachment paired with the path's
        /// color_target. Allocated when color_target's
        /// `get_depth_format()` is non-None — typically when called
        /// from CameraPipeline. RTT callers (`RenderTargetCache`)
        /// leave depth_format=None so this stays null.
        IGpuTexture::Ptr depth_texture;
        uvec2 depth_size{};
        /// Most recently observed target IGpuTexture*. When it changes
        /// (e.g., surface composite recreated on resize), the cached
        /// cmd buffer's baked VkImage handles are stale and the pass
        /// must re-record.
        IGpuTexture* last_target_texture = nullptr;
        /// The culling arena's and the mesh-word arena's buffers, and their sizes, that the
        /// recorded draws by cluster name; another has them made again.
        IGpuBuffer* draw_buffers[2] = {};
        size_t draw_buffer_sizes[2] = {};
        /// What the culling leaves for the draws, which the recorded draws name, and what their
        /// emission tells it of the draw records (publish_draw_links).
        CutDrawWords cut_draw_words;
    };
    std::unordered_map<IViewEntry*, CachedPass> cached_passes_;
};

} // namespace velk

#endif // VELK_UI_FORWARD_PATH_H
