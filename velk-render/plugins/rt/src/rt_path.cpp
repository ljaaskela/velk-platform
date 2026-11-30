#include "rt_path.h"

#include <velk/api/perf.h>
#include <velk/api/velk.h>
#include <velk/string.h>

#include <velk-render/api/cached_view_pass.h>
#include <velk-render/frame/compute_shaders.h>
#include <velk-render/frame/draw_call_emit.h>
#include <velk-render/gpu_data.h>
#include <velk-render/interface/intf_render_pass.h>
#include <velk-render/plugin.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace velk {

IGpuPipeline::Ptr RtPath::ensure_pipeline(FrameContext& ctx)
{
    if (!ctx.render_ctx || !ctx.snippets) {
        return {};
    }

    const auto& material_ids = ctx.snippets->frame_materials();
    const auto& shadow_tech_ids = ctx.snippets->frame_shadow_techs();
    const auto& intersect_ids = ctx.snippets->frame_intersects();

    // Pipeline cache key: FNV-1a across the sorted material / shadow /
    // intersect id lists. Different snippet combos compose to
    // different shaders, so they need distinct cache entries.
    constexpr uint64_t kFnvBasis = 0xcbf29ce484222325ULL;
    constexpr uint64_t kFnvPrime = 0x100000001b3ULL;
    constexpr uint64_t kRtTag = 0x5274436f6d702000ULL;
    uint64_t key = kFnvBasis ^ kRtTag;
    for (auto id : material_ids) {
        key = (key ^ static_cast<uint64_t>(id)) * kFnvPrime;
    }
    key = (key ^ 0xdeadbeefULL) * kFnvPrime;
    for (auto id : shadow_tech_ids) {
        key = (key ^ static_cast<uint64_t>(id)) * kFnvPrime;
    }
    key = (key ^ 0xfeedfaceULL) * kFnvPrime;
    for (auto id : intersect_ids) {
        key = (key ^ static_cast<uint64_t>(id)) * kFnvPrime;
    }
    key |= 0x8000000000000000ULL;

    // The weak pipeline cache is the source of truth: reuse the live
    // pipeline for this snippet combo if it's still held by a live RT pass,
    // otherwise compose + compile a fresh one.
    if (auto p = ctx.render_ctx->pipelines().find(
            PipelineCacheKey{key, PixelFormat::RGBA8, DepthFormat::None, 0})) {
        return p;
    }

    string src = compose_rt_compute(*ctx.snippets, {}, {});

    return ctx.render_ctx->pipelines().compile_compute(string_view(src), key);
}

void RtPath::reserve(IViewEntry& entry, const RenderView& render_view, FrameContext& ctx)
{
    if (!ctx.backend || !ctx.render_ctx || !ctx.frame_buffer || !ctx.resources) {
        return;
    }
    if (render_view.width <= 0 || render_view.height <= 0) {
        return;
    }
    auto [it, inserted] = view_states_.try_emplace(&entry);
    if (inserted) {
        entry.add_render_state_observer(this);
    }
    reserve_instance_cull(it->second.instance_cull, render_view.batches, ctx, render_view.bvh.plain_partitions,
                          render_view.bvh.plain_partition_count);
}

void RtPath::build_passes(IViewEntry& entry,
                             const RenderView& render_view,
                             IRenderTarget::Ptr color_target,
                             FrameContext& ctx,
                             IRenderGraph& graph)
{
    if (!ctx.backend || !ctx.render_ctx || !ctx.frame_buffer || !ctx.resources) {
        return;
    }
    if (render_view.width <= 0 || render_view.height <= 0) {
        return;
    }
    int vp_w = render_view.width;
    int vp_h = render_view.height;

    auto [it, inserted] = view_states_.try_emplace(&entry);
    auto& vs = it->second;
    if (inserted) {
        entry.add_render_state_observer(this);
    }

    // Persistent allocation: keep the same Ptr across frames so
    // downstream PushC bindless ids and `add_write` resource refs stay
    // stable. Recreate only on size change (or first-time). Recreation
    // invalidates the cached RT pass (image_index in PushC changes).
    uvec2 want{static_cast<uint32_t>(vp_w), static_cast<uint32_t>(vp_h)};
    if (!vs.rt_output || vs.output_size != want) {
        TextureDesc td{};
        td.width = vp_w;
        td.height = vp_h;
        td.format = PixelFormat::RGBA8;
        td.usage = TextureUsage::Storage;
        vs.rt_output = graph.resources().create_render_texture(td);
        vs.output_size = want;
        vs.rt_dirty = true;
    }
    if (!vs.rt_output) {
        return;
    }

    // What rays walk: the view's kept cut, as every path has it.
    emit_instance_cull_pass(vs.instance_cull, render_view.batches, render_view.view_globals_base, ctx, graph, kCullNoSlot,
                            false, render_view.bvh.plain_partitions, render_view.bvh.plain_partition_count);
    publish_ray_top(vs.instance_cull, render_view.view_globals_base, ctx);
    // Rays name draws, whose records a path that draws would write. That also makes their
    // materials known, which the pipeline below is composed with.
    if (render_view.batches) {
        const FrameResolveContext resolve_ctx = ctx.make_resolve_context();
        CutDrawWords cut_words = instance_cut_draw_words(vs.instance_cull);
        write_draw_data(*render_view.batches, *ctx.resources, default_streams(*ctx.render_ctx), render_view.view_globals_base,
                        ctx.snippets, &resolve_ctx, &cut_words);
        // Culling writes the draw record words the records name.
        publish_draw_links(vs.instance_cull, cut_words, ctx);
    }

    auto rt_pipeline = ensure_pipeline(ctx);
    if (!rt_pipeline) {
        return;
    }
    // Another set of materials, intersects or shadow techniques makes another pipeline.
    if (rt_pipeline.get() != vs.last_pipeline) {
        vs.last_pipeline = rt_pipeline.get();
        vs.rt_dirty = true;
    }

    // Per-dispatch root struct mirroring the GLSL `PC` push-constant block
    // (compute_shaders.h). Pushed inline (memcpy'd into the dispatch's root
    // constants), no device address. Camera matrices, the view's top tree for
    // rays and present_counter are read from the bound FrameGlobals record
    // (globals_base) rather than duplicated here.
    VELK_GPU_STRUCT RtRoot {
        uint32_t shapes_base;      // unused here
        uint32_t globals_base;     // FrameGlobals index (set = 1 slot 2)
        uint32_t light_count;
        uint32_t lights_base;      // light array index (set = 1 slot 5)
        float    env_params[2];    // x = intensity, y = rotation_rad (inline)
        uint32_t extras[4];        // image_index, width, height, _
        uint32_t env[4];           // env_material_id, env_texture_id, _, _
    };

    RtRoot root{};
    root.env_params[0] = render_view.env.intensity;
    root.env_params[1] = render_view.env.rotation_rad;
    root.globals_base = render_view.view_globals_base;
    root.light_count = static_cast<uint32_t>(render_view.lights.size());
    root.lights_base = render_view.lights_base;
    root.extras[0] = static_cast<uint32_t>(vs.rt_output->get_gpu_handle(GpuResourceKey::Default));
    root.extras[1] = static_cast<uint32_t>(vp_w);
    root.extras[2] = static_cast<uint32_t>(vp_h);
    root.env[0] = render_view.env.material_id;
    root.env[1] = render_view.env.texture_id;
    root.env[2] = 0;
    root.env[3] = 0;

    // color_target is always an IGpuTexture-castable wrapper.
    IGpuTexture* rt_tex = graph.resources().find_texture(vs.rt_output.get());
    IGpuTexture* dst_tex = nullptr;
    if (color_target) {
        dst_tex = interface_cast<IGpuTexture>(color_target.get());
        if (!dst_tex) {
            dst_tex = graph.resources().find_texture(color_target.get());
            if (!dst_tex && ctx.resources) {
                dst_tex = ctx.resources->find_texture(color_target.get());
            }
        }
    }
    // Resize detection: stale-VkImage in cached cmd buffer.
    if (dst_tex != vs.last_dst_texture) {
        vs.rt_dirty = true;
        vs.last_dst_texture = dst_tex;
    }

    emit_cached_view_pass(
        vs.cached_rt_pass, vs.rt_dirty, "rt.lighting", graph,
        [&](CachedPassRecording& rec) {
            DispatchCall dc{};
            dc.pipeline = rt_pipeline.get();
            dc.groups_x = (vp_w + 7) / 8;
            dc.groups_y = (vp_h + 7) / 8;
            dc.groups_z = 1;
            // RtRoot pushed inline (no device address). Baked into this cached
            // secondary; re-recorded on rt_dirty (view / shape-count change).
            static_assert(sizeof(RtRoot) <= sizeof(dc.root_constants),
                          "RtRoot exceeds the push-constant budget");
            dc.root_constants_size = sizeof(RtRoot);
            std::memcpy(dc.root_constants, &root, sizeof(RtRoot));

            if (auto cmd = ctx.backend->create_command_buffer()) {
                cmd->begin_recording();
                cmd->push_label("RtPath");
                cmd->record_dispatch(dc);
                if (rt_tex && dst_tex) {
                    cmd->record_blit_to_texture(*rt_tex, *dst_tex, render_view.viewport);
                }
                cmd->pop_label();
                cmd->end_recording();
                rec.cmd = std::move(cmd);
            }
            rec.writes.push_back(interface_pointer_cast<IGpuResource>(vs.rt_output));
            if (color_target) {
                rec.writes.push_back(interface_pointer_cast<IGpuResource>(color_target));
            }
            // Hold the RT compute pipeline strong (cache is weak).
            rec.held.push_back(std::move(rt_pipeline));
        });
}

RtPath::~RtPath()
{
    // Detach from every view we observed. The renderer's destruction
    // order keeps IViewEntry::Ptrs alive past path destruction, so
    // these calls are safe.
    for (auto& [view, _] : view_states_) {
        view->remove_render_state_observer(this);
    }
}

void RtPath::on_render_state_changed(::velk::IRenderState* source,
                                     ::velk::RenderStateChange flags)
{
    auto* view = interface_cast<IViewEntry>(source);
    if (!view) return;
    auto it = view_states_.find(view);
    if (it != view_states_.end()) {
        it->second.rt_dirty = true;
        // Culling records nothing that follows the camera: only another set of batches
        // records it again.
        if (has_change(flags, RenderStateChange::Batches)) {
            it->second.instance_cull.dirty = true;
        }
    }
}

void RtPath::on_view_removed(IViewEntry& entry, FrameContext& /*ctx*/)
{
    auto it = view_states_.find(&entry);
    if (it == view_states_.end()) return;
    entry.remove_render_state_observer(this);
    // Erase the view state; vs.rt_output's Ptr drops, resource
    // manager auto-defers the backend handle.
    view_states_.erase(it);
}

void RtPath::shutdown(FrameContext& /*ctx*/)
{
    for (auto& [view, _] : view_states_) {
        view->remove_render_state_observer(this);
    }
    view_states_.clear();
}

} // namespace velk
