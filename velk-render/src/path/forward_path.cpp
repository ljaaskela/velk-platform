#include "path/forward_path.h"
#include "path/material_pipeline.h"

#include <velk-render/api/cached_view_pass.h>

#include <velk/api/velk.h>
#include <velk/string.h>

#include <velk-render/frame/debug_switches.h>
#include <velk-render/frame/draw_call_emit.h>
#include <velk-render/frame/raster_shaders.h>
#include <velk-render/gpu_data.h>
#include <velk-render/interface/intf_render_context.h>
#include <velk-render/interface/intf_render_pass.h>
#include <velk-render/interface/intf_render_target.h>
#include <velk-render/interface/intf_shader_source.h>
#include <velk-render/interface/intf_surface.h>
#include <velk-render/interface/material/intf_material.h>
#include <velk-render/plugin.h>

namespace velk {

#ifdef VELK_RENDER_DEBUG
#define RENDER_LOG(...) VELK_LOG(I, __VA_ARGS__)
#else
#define RENDER_LOG(...) ((void)0)
#endif

ForwardPath::~ForwardPath()
{
    // Detach from every view we observed. The renderer's destruction
    // order keeps IViewEntry::Ptrs alive past path destruction, so
    // these calls are safe.
    for (auto& [view, _] : cached_passes_) {
        view->remove_render_state_observer(this);
    }
}

void ForwardPath::on_render_state_changed(IRenderState* source,
                                          RenderStateChange flags)
{
    auto* view = interface_cast<IViewEntry>(source);
    if (!view) return;
    auto it = cached_passes_.find(view);
    if (resources_log_switch() && flags != RenderStateChange::Camera) {
        VELK_LOG(I, "render state: forward view %p flags 0x%x%s", static_cast<const void*>(view),
                 static_cast<uint32_t>(flags), it != cached_passes_.end() ? "" : " (no view state)");
    }
    if (it != cached_passes_.end()) {
        it->second.dirty = true;
        // A resource leaves the batches, and so the culling, as they are.
        if (flags != RenderStateChange::Resources) {
            it->second.instance_cull.dirty = true;
        }
    }
}

void ForwardPath::on_view_removed(IViewEntry& view, FrameContext& /*ctx*/)
{
    auto it = cached_passes_.find(&view);
    if (it == cached_passes_.end()) return;
    view.remove_render_state_observer(this);
    cached_passes_.erase(it);
}

void ForwardPath::reserve(IViewEntry& entry, const RenderView& render_view, FrameContext& ctx)
{
    if (!ctx.backend || !ctx.frame_buffer || !ctx.render_ctx) {
        return;
    }
    if (render_view.width <= 0 || render_view.height <= 0) return;
    auto [it, inserted] = cached_passes_.try_emplace(&entry);
    if (inserted) {
        entry.add_render_state_observer(this);
    }
    trace_pixel_from_env(it->second.instance_cull.trace_x, it->second.instance_cull.trace_y);
    reserve_instance_cull(it->second.instance_cull, render_view.batches, ctx);
}

void ForwardPath::build_passes(IViewEntry& entry,
                               const RenderView& render_view,
                               IRenderTarget::Ptr color_target,
                               FrameContext& ctx,
                               IRenderGraph& graph)
{
    if (!ctx.backend || !ctx.frame_buffer || !ctx.render_ctx) {
        return;
    }
    if (render_view.width <= 0 || render_view.height <= 0) return;

    // Get-or-create the per-view cache slot + first-sight subscription.
    // The pass rebuilds only when `dirty` is set (by on_render_state_changed
    // or the resize check below); steady-state frames re-add the same Ptr.
    auto [it, inserted] = cached_passes_.try_emplace(&entry);
    auto& cache = it->second;
    if (inserted) {
        entry.add_render_state_observer(this);
    }

    // color_target may be the per-surface composite (a real
    // IGpuTexture-castable wrapper) or a RenderTexture proxy from
    // RenderTargetCache (not IGpuTexture; needs find_texture lookup).
    IGpuTexture* target_texture = nullptr;
    if (color_target) {
        target_texture = interface_cast<IGpuTexture>(color_target.get());
        if (!target_texture) {
            target_texture = graph.resources().find_texture(color_target.get());
            if (!target_texture && ctx.resources) {
                target_texture = ctx.resources->find_texture(color_target.get());
            }
        }
    }
    if (!target_texture) return;

    // Resize detection: if the target's IGpuTexture* changed (e.g.,
    // surface composite recreated on resize, RTT resized), the cached
    // cmd buffer's baked VkImage handles are stale and must re-record.
    if (target_texture != cache.last_target_texture) {
        cache.dirty = true;
        cache.last_target_texture = target_texture;
    }

    // Draws by cluster name the culling arena's buffer, which growing it replaces.
    const uint32_t culling_generation = cache.instance_cull.arena_generation;
    emit_instance_cull_pass(cache.instance_cull, render_view.batches, render_view.view_globals_base, ctx, graph);
    publish_trace(cache.instance_cull, render_view.view_globals_base, ctx);
    if (cache.instance_cull.arena_generation != culling_generation) {
        cache.dirty = true;
    }
    // Likewise the mesh-word arena's, which loading detail grows at any frame. A grown buffer
    // can have the old one's address, so its size counts too.
    {
        IGpuBuffer* buffers[2] = {ctx.resources ? ctx.resources->shared_buffer(IRenderBackend::kGlobalCulling) : nullptr,
                                  ctx.resources ? ctx.resources->shared_buffer(IRenderBackend::kGlobalMeshWords) : nullptr};
        for (uint32_t k = 0; k < 2; ++k) {
            const size_t size = buffers[k] ? buffers[k]->size_bytes() : 0;
            if (buffers[k] != cache.draw_buffers[k] || size != cache.draw_buffer_sizes[k]) {
                cache.draw_buffers[k] = buffers[k];
                cache.draw_buffer_sizes[k] = size;
                cache.dirty = true;
            }
        }
    }
    // The draws name the view's quad list and the culling's records of batches drawn by their
    // own pass, which culling makes again when batches change.
    if (update_cut_draw_words(cache.cut_draw_words, cache.instance_cull)) {
        cache.dirty = true;
    }

    emit_cached_view_pass(
        cache.pass, cache.dirty, "forward", graph,
        [&](CachedPassRecording& rec) {
            const ::velk::render::Frustum* frustum_ptr =
                render_view.has_frustum ? &render_view.frustum : nullptr;
            const DefaultStreams default_stream_buffers = default_streams(*ctx.render_ctx);
            auto target_format = ctx.target_format;

            // Pair-depth allocation: only when the color_target is tagged
            // with a depth format (CameraPipeline does this for its
            // path_color). RTT cache leaves depth_format=None.
            const DepthFormat target_depth_format = color_target
                ? color_target->get_depth_format()
                : DepthFormat::None;
            const uvec2 target_size = target_texture->get_dimensions();
            if (target_depth_format != DepthFormat::None) {
                if (!cache.depth_texture || cache.depth_size != target_size) {
                    cache.depth_texture = ctx.backend->create_depth_attachment_texture(
                        static_cast<int>(target_size.x),
                        static_cast<int>(target_size.y),
                        target_depth_format);
                    cache.depth_size = target_size;
                }
            } else if (cache.depth_texture) {
                cache.depth_texture.reset();
                cache.depth_size = uvec2{};
            }
            IGpuTexture* depth_texture = cache.depth_texture.get();

            // Hold strong refs to every pipeline this pass binds (cache is
            // weak). resolve runs before set_held_pipelines replaces the
            // pass's old set, so reused pipelines never drop to zero refs.
            // The culling's trace notes fragments where fragment shaders can write buffers.
            string driver;
            if (ctx.backend->supports_fragment_stores()) {
                driver.append(string_view("#define VELK_FRAGMENT_STORES 1\n"));
            }
            driver.append(forward_fragment_driver_template);
            auto resolve = [&](const IBatch& b) -> IGpuPipeline* {
                auto p = resolve_or_compile_forward(*ctx.render_ctx, b, target_format,
                                                    target_depth_format, string_view(driver));
                if (!p) return nullptr;
                IGpuPipeline* raw = p.get();
                rec.held.push_back(std::move(p));
                return raw;
            };

            vector<DrawCall> draw_calls;

            // Env first (no frustum cull — fullscreen). Null env_batch
            // means no env on this view's camera.
            if (render_view.env_batch && render_view.env_batch->material()) {
                vector<IBatch::Ptr> env_batches{render_view.env_batch};
                emit_draw_calls(
                    draw_calls,
                    env_batches, *ctx.frame_buffer, *ctx.resources,
                    default_stream_buffers, render_view.view_globals_base,
                    resolve, /*frustum=*/nullptr);
            }

            // Main scene batches.
            if (render_view.batches && !render_view.batches->empty()) {
                emit_draw_calls(
                    draw_calls,
                    *render_view.batches, *ctx.frame_buffer, *ctx.resources,
                    default_stream_buffers, render_view.view_globals_base,
                    resolve, frustum_ptr, nullptr, nullptr, false, &cache.cut_draw_words);
            }

            RENDER_LOG("forward.rebuild view=%p draws=%zu depth=%d",
                       (void*)&entry, draw_calls.size(), depth_texture ? 1 : 0);

            // Self-contained dynamic-rendering secondary: attachments bound
            // inline at record time, executor doesn't wrap in begin_pass.
            IGpuCommandBuffer::Ptr cmd = ctx.backend->create_command_buffer();
            if (cmd) {
                ColorAttachment color{};
                color.texture = target_texture;
                color.clear = true;
                color.clear_color[0] = 0.f;
                color.clear_color[1] = 0.f;
                color.clear_color[2] = 0.f;
                color.clear_color[3] = 0.f;

                DepthAttachment depth_att{};
                if (depth_texture) {
                    depth_att.texture = depth_texture;
                    depth_att.clear = true;
                    depth_att.clear_stencil = 0;
                }

                cmd->begin_recording();
                cmd->push_label("ForwardPath");
                cmd->record_begin_rendering(
                    array_view<const ColorAttachment>(&color, 1),
                    depth_texture ? &depth_att : nullptr);
                cmd->set_viewport(render_view.viewport);
                cmd->record_draws({draw_calls.data(), draw_calls.size()});
                cmd->record_end_rendering();
                cmd->pop_label();
                cmd->end_recording();
                rec.cmd = std::move(cmd);
            }

            if (color_target) {
                rec.writes.push_back(interface_pointer_cast<IGpuResource>(color_target));
            }
        });
    // After the draw emission: culling writes the draw record words it names.
    publish_draw_links(cache.instance_cull, cache.cut_draw_words, ctx);
}

} // namespace velk
