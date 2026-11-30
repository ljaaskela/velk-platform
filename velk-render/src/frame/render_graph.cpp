#include "frame/render_graph.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <velk/api/perf.h>
#include <velk/api/velk.h>
#include <velk/interface/intf_interface.h>

#include <velk-render/plugin.h>

namespace velk::impl {

#ifdef VELK_RENDER_DEBUG
#define RENDER_LOG(...) VELK_LOG(I, __VA_ARGS__)
#else
#define RENDER_LOG(...) ((void)0)
#endif

void RenderGraph::init(const ::velk::IGpuResourceManager::Ptr& resources)
{
    resources_ = resources;
}

::velk::IGpuResourceManager& RenderGraph::resources()
{
    // Accessing transient resources before init() is a programming
    // error. Renderer wires init() right after creating the graph.
    return *resources_;
}

void RenderGraph::clear()
{
    passes_.clear();
    imported_.clear();
}

void RenderGraph::import(const ::velk::IGpuResource::Ptr& resource)
{
    if (!resource) return;
    imported_[resource.get()] = true;
}

void RenderGraph::add_pass(::velk::IRenderPass::Ptr pass)
{
    if (!pass) return;
    passes_.push_back(std::move(pass));
}

void RenderGraph::compile()
{
    VELK_PERF_SCOPE("renderer.graph_compile");
    using ::velk::GpuWork;
    using ::velk::GpuWait;

    // For each kind of work that may wait, the kinds of earlier work no barrier has ordered it
    // after yet. The frame starts with none: execute() orders it after all of the previous
    // frame's work.
    constexpr GpuWork kKinds[4] = {GpuWork::Compute, GpuWork::Graphics, GpuWork::Indirect, GpuWork::Transfer};
    GpuWork pending[4] = {GpuWork::None, GpuWork::None, GpuWork::None, GpuWork::None};
    const GpuWait kWaitAll{GpuWork::All, GpuWork::All};

    // VELK_FULL_BARRIERS_GRAPH (debug): "1" every pass waits for all earlier work with full
    // barriers; "s" full barriers where the declarations place them; "u" every pass waits for all
    // earlier work with the usual barriers.
    const char* full_env = std::getenv("VELK_FULL_BARRIERS_GRAPH");
    const bool full = full_env != nullptr && (full_env[0] == '1' || full_env[0] == 'u');
    barriers_.assign(passes_.size(), Barrier{});
    for (size_t i = 0; i < passes_.size(); ++i) {
        const ::velk::IRenderPass& gp = *passes_[i];
        // VELK_GRAPH_UNDECLARE=TEXT (debug): passes whose name contains TEXT wait for all.
        const char* undeclare = std::getenv("VELK_GRAPH_UNDECLARE");
        const bool named = undeclare != nullptr && undeclare[0] != '\0' && gp.name() != nullptr
                        && std::strstr(gp.name(), undeclare) != nullptr;
        const bool declared = gp.declared() && !full && !named;
        const ::velk::array_view<const GpuWait> waits =
            declared ? gp.waits() : ::velk::array_view<const GpuWait>(&kWaitAll, 1);
        const GpuWork work = declared ? gp.work() : GpuWork::All;

        // One barrier for all of the pass's waits: the earlier work still pending for any
        // kind it waits with, before every kind that waits for some of it.
        Barrier& barrier = barriers_[i];
        for (const GpuWait& w : waits) {
            GpuWork needed = GpuWork::None;
            for (uint32_t k = 0; k < 4; ++k) {
                if (any(w.after & kKinds[k])) needed |= pending[k] & w.before;
            }
            if (!any(needed)) continue;
            barrier.before |= needed;
            barrier.after |= w.after;
        }
        if (any(barrier.before)) {
            for (uint32_t k = 0; k < 4; ++k) {
                if (any(barrier.after & kKinds[k])) pending[k] &= ~barrier.before;
            }
        }

        // What this pass runs is pending again for every kind that may wait for it.
        for (uint32_t k = 0; k < 4; ++k) pending[k] |= work;
    }

    // VELK_GRAPH_DUMP=1 (debug): the schedule of the first few graphs compiled.
    static int dumps = 0;
    const char* dump_env = std::getenv("VELK_GRAPH_DUMP");
    if (dump_env != nullptr && dump_env[0] == '1' && dumps < 6) {
        ++dumps;
        VELK_LOG(I, "graph %d: %zu passes (work and barrier kinds: 1 compute, 2 graphics, 4 indirect, 8 transfer)", dumps,
                 passes_.size());
        for (size_t i = 0; i < passes_.size(); ++i) {
            const ::velk::IRenderPass& gp = *passes_[i];
            char waits[96] = "all";
            if (gp.declared()) {
                size_t at = 0;
                waits[0] = '\0';
                for (const GpuWait& w : gp.waits()) {
                    at += static_cast<size_t>(std::snprintf(waits + at, sizeof(waits) - at, "%u>%u ",
                                                            static_cast<unsigned>(w.before), static_cast<unsigned>(w.after)));
                    if (at >= sizeof(waits)) break;
                }
            }
            VELK_LOG(I, "  %2zu %-34s work %2u waits %-14s barrier %2u>%2u", i, gp.name() ? gp.name() : "?",
                     static_cast<unsigned>(gp.declared() ? gp.work() : GpuWork::All), waits,
                     static_cast<unsigned>(barriers_[i].before), static_cast<unsigned>(barriers_[i].after));
        }
    }
}

void RenderGraph::execute(::velk::IRenderBackend& backend)
{
    VELK_PERF_SCOPE("renderer.graph_execute");

    RENDER_LOG("graph.execute passes=%zu", passes_.size());

    // The frame's work waits for the previous frame's: one barrier for every hazard across
    // frames (reused arena words, histories, indirect arguments).
    if (!passes_.empty()) backend.barrier(::velk::GpuWork::All, ::velk::GpuWork::All);

    for (size_t i = 0; i < passes_.size(); ++i) {
        const ::velk::IRenderPass& gp = *passes_[i];
        auto& barrier = barriers_[i];

        if (any(barrier.before)) {
            RENDER_LOG("graph.barrier before=%u after=%u", (unsigned)barrier.before, (unsigned)barrier.after);
            backend.barrier(barrier.before, barrier.after);
        }

        RENDER_LOG("graph.pass[%zu] has_cmd=%d", i, gp.command_buffer() ? 1 : 0);

        // Time the pass's own GPU work (after the inter-pass barrier so
        // sync cost isn't attributed to it).
        backend.begin_gpu_timer(gp.name());

        if (auto cmd = gp.command_buffer()) {
            // Every cmd-buffer pass is self-contained — raster passes
            // call record_begin_rendering / record_end_rendering
            // internally; compute / blit passes leave the rendering
            // scope alone. Executor never wraps in begin_pass/end_pass.
            backend.execute(cmd);
        }

        backend.end_gpu_timer();
    }
}

} // namespace velk::impl
