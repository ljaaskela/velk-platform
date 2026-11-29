#ifndef VELK_RENDER_RENDER_GRAPH_H
#define VELK_RENDER_RENDER_GRAPH_H

#include <unordered_map>

#include <velk-render/detail/intf_render_graph_internal.h>
#include <velk-render/ext/render_state.h>
#include <velk-render/interface/intf_gpu_resource_manager.h>
#include <velk-render/interface/intf_render_graph.h>
#include <velk-render/plugin.h>

namespace velk::impl {

/**
 * @brief Tier 1 RenderGraph implementation.
 *
 * Insertion-ordered. Compile assigns at most one barrier before each pass, from what the pass
 * waits for (IRenderPass::waits) and what earlier passes ran (IRenderPass::work) since a
 * barrier last ordered that work for the waiting kind. Execute replays each pass's command
 * buffer after its barrier.
 */
class RenderGraph final
    : public ::velk::ext::RenderState<RenderGraph, ::velk::IRenderGraphInternal>
{
public:
    VELK_CLASS_UID(::velk::ClassId::RenderGraph, "RenderGraph");

    // IRenderGraph
    bool empty() const override { return passes_.empty(); }
    void clear() override;
    void import(const ::velk::IGpuResource::Ptr& resource) override;
    void add_pass(::velk::IRenderPass::Ptr pass) override;
    void compile() override;
    void execute(::velk::IRenderBackend& backend) override;

    ::velk::vector<::velk::IRenderPass::Ptr>& passes() override { return passes_; }
    const ::velk::vector<::velk::IRenderPass::Ptr>& passes() const override { return passes_; }

    ::velk::IGpuResourceManager& resources() override;

    // IRenderGraphInternal
    void init(const ::velk::IGpuResourceManager::Ptr& resources) override;

private:
    /// The barrier before one pass: none when `before` is empty.
    struct Barrier
    {
        ::velk::GpuWork before = ::velk::GpuWork::None;
        ::velk::GpuWork after = ::velk::GpuWork::None;
    };

    ::velk::vector<::velk::IRenderPass::Ptr> passes_;
    ::velk::vector<Barrier> barriers_;
    std::unordered_map<::velk::IGpuResource*, bool> imported_;

    /// Per-frame transient resource manager. Distinct from the
    /// renderer's persistent manager: pool / aliasing / load-op
    /// inference (Tier 2 follow-up steps) live here and don't bleed
    /// into the persistent path. Created lazily in `init()`.
    ::velk::IGpuResourceManager::Ptr resources_;
};

} // namespace velk::impl

#endif // VELK_RENDER_RENDER_GRAPH_H
