#include "path/deferred_path.h"
#include "path/deferred_shared.h"

#include <velk-render/api/cached_view_pass.h>

#include <velk/api/velk.h>
#include <velk/string.h>

#include <velk-render/frame/compute_shaders.h>
#include <velk-render/frame/debug_switches.h>
#include <velk-render/frame/light_pool_layout.h>
#include "path/deferred_gbuffer.h"
#include <velk-render/gpu_data.h>
#include <velk-render/interface/intf_render_target.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace velk {

namespace {

uint32_t env_uint(const char* name, long lo, long hi)
{
    const auto parse = [&](const char* v) -> uint32_t {
        if (!v || !v[0]) return 0u;
        long n = std::strtol(v, nullptr, 10);
        return (n >= lo && n <= hi) ? static_cast<uint32_t>(n) : 0u;
    };
#ifdef _WIN32
    // _dupenv_s rather than getenv, which MSVC deprecates.
    char* val = nullptr;
    size_t len = 0;
    if (_dupenv_s(&val, &len, name) != 0 || !val) return 0u;
    uint32_t r = parse(val);
    std::free(val);
    return r;
#else
    return parse(std::getenv(name));
#endif
}

// Whether the environment variable `name` is set to something starting with 1.
bool env_on(const char* name)
{
    const char* on = std::getenv(name);
    return on && on[0] == '1';
}

// The rectangle in environment variable `name`, x0,y0,x1,y1, as its corners x | y << 16,
// kLightNone for the whole image.
void direct_rect(const char* name, uint32_t (&rect)[2])
{
    rect[0] = rect[1] = 0xFFFFFFFFu;
    const char* at = std::getenv(name);
    unsigned x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    if (at && std::sscanf(at, "%u,%u,%u,%u", &x0, &y0, &x1, &y1) == 4) {
        rect[0] = x0 | (y0 << 16);
        rect[1] = x1 | (y1 << 16);
    }
}

} // namespace

DeferredSwitches DeferredPath::read_switches()
{
    DeferredSwitches s;
    // VELK_VISIBILITY_DEBUG=N: shows the visibility buffer instead of the image
    // (visibility_debug_compute_src), from frame VELK_VISIBILITY_DEBUG_FROM on, so that a run is lit
    // and settled before it.
    s.visibility_debug = env_uint("VELK_VISIBILITY_DEBUG", 1, static_cast<uint32_t>(DebugView::Record));
    s.visibility_debug_from = env_uint("VELK_VISIBILITY_DEBUG_FROM", 1, 1000000000);
    // VELK_TINY_PIXELS=N: the cut-off for clusters drawn in compute, in pixels, in place of the
    // camera's tiny_cluster_pixels. VELK_TINY_TWO_PASS=1 draws them in two dispatches even where the
    // device has 64-bit buffer atomics, to see that path run.
    s.tiny_pixels = env_uint("VELK_TINY_PIXELS", 1, 64);
    s.tiny_two_pass = env_uint("VELK_TINY_TWO_PASS", 1, 1) != 0u;
    // VELK_NO_OCCLUSION=1: draws everything the frustum holds, to compare with occlusion culling.
    s.no_occlusion = env_uint("VELK_NO_OCCLUSION", 1, 1) != 0u;
    // VELK_TEST_DIAGNOSTICS: render test measurements; VELK_TEST_FLICKER_VIEW shows what the
    // flicker measure sees instead of the image, VELK_TEST_FLICKER_SOURCE=albedo has it follow the
    // albedo, VELK_TEST_TILES_UP measures tiles only up.
    s.test_diagnostics = std::getenv("VELK_TEST_DIAGNOSTICS") != nullptr;
    s.test_flicker_view = std::getenv("VELK_TEST_FLICKER_VIEW") != nullptr;
    const char* flicker_source = std::getenv("VELK_TEST_FLICKER_SOURCE");
    s.test_flicker_albedo = flicker_source && std::strcmp(flicker_source, "albedo") == 0;
    s.test_tiles_up = std::getenv("VELK_TEST_TILES_UP") != nullptr;
    // VELK_MESH_TRACE=1: each frame the visibility pass is recorded again, its draws traced as they
    // are (draw_call_emit.h), and meshes whose ray data came are logged.
    s.mesh_trace = env_on("VELK_MESH_TRACE");
    // VELK_LIGHTING_TERM=direct, indirect, reflect or ao: that term of the lighting alone.
    if (const char* term = std::getenv("VELK_LIGHTING_TERM")) {
        s.lighting_term = term[0] == 'd' ? 1ull : term[0] == 'i' ? 2ull : term[0] == 'r' ? 3ull : term[0] == 'a' ? 4ull : 0ull;
    }
    // VELK_LIGHTING_SKIP omits a contribution from opaque shading for diagnosis.
    if (const char* skip = std::getenv("VELK_LIGHTING_SKIP")) {
        const string_view name(skip, std::strlen(skip));
        s.lighting_skip = name == string_view("probes")         ? 1ull
                        : name == string_view("transmission") ? 2ull
                        : name == string_view("direct")       ? 3ull
                        : name == string_view("indirect")     ? 4ull
                        : name == string_view("env")          ? 5ull
                        : name == string_view("probe_reflections") ? 6ull
                                                              : 0ull;
    }
    // VELK_NO_INDIRECT_STAND_IN=1: no probe cell stands in for indirect light where the probes are
    // not sure, in the lighting and on transparent surfaces.
    s.no_indirect_stand_in = env_on("VELK_NO_INDIRECT_STAND_IN");
    // VELK_NO_GTAO=1: skip short-range GTAO and bent normals (zero cost when set).
    s.no_gtao = env_on("VELK_NO_GTAO");
    // VELK_PROBE_COUNTS=1: the probes and reflections count what they did for the log
    // (VELK_PROBE_COUNTING); VELK_PROBE_PRIOR_COUNTS=1: how often the probes found the last frame's
    // probe and a cell the next width up. Otherwise that code is not built in.
    s.probe_counts = env_on("VELK_PROBE_COUNTS");
    s.probe_single_update = env_on("VELK_PROBE_SINGLE_UPDATE");
    s.probe_prior_counts = env_on("VELK_PROBE_PRIOR_COUNTS");
    // VELK_NO_PROBE_PRIOR=1: omit screen history on a cache miss and when seeding young cells.
    s.no_probe_prior = env_on("VELK_NO_PROBE_PRIOR");
    // VELK_PROBES_OWN_RAYS=1: every probe casts its own rays, none reads or adds to a cell, to tell
    // what the cells show from the rest.
    s.probes_own_rays = env_on("VELK_PROBES_OWN_RAYS");
    // VELK_LIGHT_READ=x,y;x,y;...: up to kLightReadPixels pixels whose probes the lighting and the
    // probes' passes write and the log prints, in a block of its own made only then
    // (VELK_LIGHT_DEBUG_BLOCK).
    for (uint32_t k = 0; k < kLightReadPixels; ++k) s.light_read_pixels[k] = kLightNone;
    if (const char* read = std::getenv("VELK_LIGHT_READ")) {
        uint32_t k = 0;
        for (const char* at = read; at && *at && k < kLightReadPixels;) {
            char* end = nullptr;
            const unsigned long x = std::strtoul(at, &end, 10);
            if (end && *end == ',') {
                const unsigned long y = std::strtoul(end + 1, &end, 10);
                if (x < 65536u && y < 65536u) {
                    s.light_read_pixels[k++] = uint32_t(x) | (uint32_t(y) << 16u);
                    s.light_reads = true;
                }
            }
            at = std::strchr(at, ';');
            if (at) ++at;
        }
    }
    // VELK_LIGHT_CHANGE_LOG=1: each light change, the list each frame and the reflections' still
    // count. VELK_LIGHT_CHANGES_ROOM=N: the list holds at most N changes, to make it overflow.
    s.light_change_log = env_on("VELK_LIGHT_CHANGE_LOG");
    if (const char* room = std::getenv("VELK_LIGHT_CHANGES_ROOM")) {
        s.light_changes_room = std::min<uint32_t>(static_cast<uint32_t>(std::strtoul(room, nullptr, 10)), kLightChanges);
    }
    // VELK_LIGHT_LOG_EVERY=N: every N frames, the culling's, the light's and the light changes'
    // summaries; every 30 when it is not set but the probes count (VELK_PROBE_COUNTS,
    // VELK_PROBE_PRIOR_COUNTS), whose counts those summaries show.
    if (const char* every = std::getenv("VELK_LIGHT_LOG_EVERY")) {
        const long n = std::strtol(every, nullptr, 10);
        if (n > 0) s.light_log_every = static_cast<uint64_t>(n);
    } else if (s.probe_counts || s.probe_prior_counts) {
        s.light_log_every = 30u;
    }
    // VELK_DIRECT_RAY_COUNTS=1: the direct light's passes count what they did (kDirectRaySlots).
    s.direct_ray_counts = env_on("VELK_DIRECT_RAY_COUNTS");
    // VELK_NO_DIRECT_RIS=1: fall back from 1-ray RIS to the legacy multi-ray direct loop.
    s.no_direct_ris = env_on("VELK_NO_DIRECT_RIS");
    // VELK_DIRECT_CLOSEST=1 (design-notes/direct_occlusion_reuse_trial.md): the direct rays ask for
    // the nearest blocker instead of the first the walk meets, to measure what that costs.
    s.direct_closest = env_on("VELK_DIRECT_CLOSEST");
    s.direct_receiver_cycle = env_on("VELK_DIRECT_RECEIVER_CYCLE");
    s.direct_hold_from = env_uint("VELK_DIRECT_HOLD_FROM", 1, 0x7fffffff);
    // VELK_DIRECT_ALL_MOVING=1: the filter takes every pixel as moving, its history as before the
    // static history (design-notes/direct_static_history.md).
    s.direct_all_moving = env_on("VELK_DIRECT_ALL_MOVING");
    // VELK_DIRECT_TRACE=x,y[;x,y]: what the filter read and found at up to two pixels
    // (kDirectTraceWords), as x | y << 16, 0xFFFFFFFF for none.
    if (const char* at = std::getenv("VELK_DIRECT_TRACE")) {
        unsigned x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        const int read = std::sscanf(at, "%u,%u;%u,%u", &x0, &y0, &x1, &y1);
        if (read >= 2) s.direct_trace_pixels[0] = x0 | (y0 << 16);
        if (read >= 4) s.direct_trace_pixels[1] = x1 | (y1 << 16);
        s.direct_trace = read >= 2;
    }
    // VELK_DIRECT_GRADIENT=1 (kDirectRecordWords), within VELK_DIRECT_GRADIENT_RECT; with it,
    // VELK_D1_CAMERA_PLACE=1 (a still camera only): records keep their place relative to the camera.
    s.direct_gradient = env_on("VELK_DIRECT_GRADIENT");
    direct_rect("VELK_DIRECT_GRADIENT_RECT", s.direct_gradient_rect);
    s.d1_camera_place = env_on("VELK_D1_CAMERA_PLACE");
    // VELK_DIRECT_REUSE=1 (kDirectReuseWords), within VELK_DIRECT_REUSE_RECT, summed from frame
    // VELK_DIRECT_REUSE_FROM.
    s.direct_reuse = env_on("VELK_DIRECT_REUSE");
    direct_rect("VELK_DIRECT_REUSE_RECT", s.direct_reuse_rect);
    if (const char* from = std::getenv("VELK_DIRECT_REUSE_FROM")) s.direct_reuse_from = std::strtoull(from, nullptr, 10);
    return s;
}

void DeferredPath::emit_visibility_debug_pass(ViewState& vs, const RenderView& render_view, IRenderTarget::Ptr color_target,
                                              FrameContext& ctx, uint32_t mode, IRenderGraph& graph)
{
    if (!vs.visibility || !vs.deferred_output) return;

    constexpr uint64_t kKey = 0x5649'5344'4247'0001ULL;
    auto found = ctx.render_ctx->pipelines().find(PipelineCacheKey{kKey, PixelFormat::RGBA8, DepthFormat::None, 0});
    auto pipeline = found ? found : ctx.render_ctx->pipelines().compile_compute(visibility_debug_compute_src, kKey);
    if (!pipeline) return;

    IGpuTexture* src_tex = graph.resources().find_texture(vs.deferred_output.get());
    if (!src_tex) src_tex = vs.deferred_output_tex;
    IGpuTexture* dst_tex = nullptr;
    if (color_target) {
        dst_tex = interface_cast<IGpuTexture>(color_target.get());
        if (!dst_tex) dst_tex = graph.resources().find_texture(color_target.get());
        if (!dst_tex) dst_tex = ctx.resources->find_texture(color_target.get());
    }

    bool dirty = true;
    emit_cached_view_pass(vs.visibility_debug_pass, dirty, "deferred.visibility_debug", graph, [&](CachedPassRecording& rec) {
        auto cmd = ctx.backend->create_command_buffer();
        if (!cmd) return;
        struct PushC
        {
            uint32_t ids_id, output_id, width, height, mode, pyramid_word, chooser_globals, dim_outside;
        };
        const PushC pc{pixel_ids_word(vs),
                       static_cast<uint32_t>(vs.deferred_output->get_gpu_handle(GpuResourceKey::Default)),
                       vs.visibility_size.x, vs.visibility_size.y, mode,
                       static_cast<uint32_t>(vs.depth_pyramid.offset() / sizeof(uint32_t)),
                       render_view.chosen_by_other ? render_view.cull_globals_base : render_view.view_globals_base,
                       render_view.chosen_by_other ? 1u : 0u};
        DispatchCall dc{};
        dc.pipeline = pipeline.get();
        dc.groups_x = (vs.visibility_size.x + 7u) / 8u;
        dc.groups_y = (vs.visibility_size.y + 7u) / 8u;
        dc.groups_z = 1;
        dc.root_constants_size = sizeof(pc);
        std::memcpy(dc.root_constants, &pc, sizeof(pc));

        cmd->begin_recording();
        cmd->push_label("DeferredPath: visibility debug");
        cmd->record_dispatch(dc);
        cmd->record_barrier(GpuWork::Compute, GpuWork::Transfer);
        if (src_tex && dst_tex) {
            cmd->record_blit_to_texture(*src_tex, *dst_tex, render_view.viewport);
        }
        cmd->pop_label();
        cmd->end_recording();
        rec.cmd = std::move(cmd);
        rec.reads.push_back(interface_pointer_cast<IGpuResource>(vs.visibility));
        rec.writes.push_back(interface_pointer_cast<IGpuResource>(vs.deferred_output));
        if (color_target) {
            rec.writes.push_back(interface_pointer_cast<IGpuResource>(color_target));
        }
        rec.held.push_back(pipeline);
    });
}

void DeferredPath::emit_partition_bounds_pass(ViewState& vs, const RenderView& render_view, IRenderTarget::Ptr color_target,
                                              FrameContext& ctx, IRenderGraph& graph, uint32_t tree_level, bool top)
{
    if (!vs.deferred_output || !render_view.batches) return;
    const bool trees = tree_level != kCullNoSlot;

    // The scene's partitions, with their kept cut in this view.
    struct Visual
    {
        uint32_t table_word;
        uint32_t partition_count;
        uint32_t cut_word;
        uint32_t node_capacity;
    };
    vector<Visual> visuals;
    const uint32_t plain_cut = instance_cut_word(vs.instance_cull, &kPlainCutKey);
    if (plain_cut != kCullNoSlot && render_view.bvh.plain_partitions != kCullNoSlot) {
        visuals.push_back({render_view.bvh.plain_partitions, render_view.bvh.plain_partition_count, plain_cut,
                           instance_cut_node_capacity(vs.instance_cull, &kPlainCutKey)});
    }
    if (visuals.empty()) return;

    const uint64_t key = trees ? 0x5241'5954'5245'0001ULL : 0x5041'5254'4253'0001ULL;
    auto found = ctx.render_ctx->pipelines().find(PipelineCacheKey{key, PixelFormat::RGBA8, DepthFormat::None, 0});
    auto pipeline = found ? found
                          : ctx.render_ctx->pipelines().compile_compute(trees ? ray_tree_bounds_compute_src
                                                                              : partition_bounds_compute_src,
                                                                        key);
    if (!pipeline) return;

    IGpuTexture* src_tex = graph.resources().find_texture(vs.deferred_output.get());
    if (!src_tex) src_tex = vs.deferred_output_tex;
    IGpuTexture* dst_tex = nullptr;
    if (color_target) {
        dst_tex = interface_cast<IGpuTexture>(color_target.get());
        if (!dst_tex) dst_tex = graph.resources().find_texture(color_target.get());
        if (!dst_tex) dst_tex = ctx.resources->find_texture(color_target.get());
    }

    bool dirty = true;
    emit_cached_view_pass(vs.partition_bounds_pass, dirty, "deferred.partition_bounds", graph, [&](CachedPassRecording& rec) {
        auto cmd = ctx.backend->create_command_buffer();
        if (!cmd) return;
        struct PushC
        {
            uint32_t output_id, width, height, view_globals, table_word, partition_count, cut_word;
        };
        cmd->begin_recording();
        cmd->push_label("DeferredPath: partition bounds");
        struct TreePushC
        {
            uint32_t output_id, width, height, view_globals, cut_word, level, top_word;
        };
        const auto output_id = static_cast<uint32_t>(vs.deferred_output->get_gpu_handle(GpuResourceKey::Default));
        // Or the top tree over them all.
        const uint32_t top_word = trees && top ? instance_ray_top_word(vs.instance_cull) : kCullNoSlot;
        DispatchCall top_dispatch{};
        if (top_word != kCullNoSlot) {
            uint32_t leaves = 0;
            for (const Visual& visual : visuals) {
                leaves += visual.partition_count;
            }
            const TreePushC pc{output_id, vs.visibility_size.x, vs.visibility_size.y, render_view.view_globals_base,
                               kCullNoSlot, tree_level, top_word};
            DispatchCall dc{};
            dc.pipeline = pipeline.get();
            dc.groups_x = static_cast<uint32_t>((uint64_t(top_tree_nodes(leaves)) * 24u * kRayTreeEdgeSteps + 63u) / 64u);
            dc.groups_y = 1;
            dc.groups_z = 1;
            dc.root_constants_size = sizeof(pc);
            std::memcpy(dc.root_constants, &pc, sizeof(pc));
            top_dispatch = dc;
        }
        // The partitions' bounds or trees, each visual's.
        for (const Visual& visual : top ? vector<Visual>{} : visuals) {
            DispatchCall dc{};
            dc.pipeline = pipeline.get();
            dc.groups_y = 1;
            dc.groups_z = 1;
            if (trees) {
                const TreePushC pc{output_id, vs.visibility_size.x, vs.visibility_size.y, render_view.view_globals_base,
                                   visual.cut_word, tree_level, kCullNoSlot};
                // Four children a node (VELK_CUT_WIDE), twelve edges a box.
                dc.groups_x = static_cast<uint32_t>((uint64_t(visual.node_capacity) * 48u * kRayTreeEdgeSteps + 63u) / 64u);
                dc.root_constants_size = sizeof(pc);
                std::memcpy(dc.root_constants, &pc, sizeof(pc));
            } else {
                const PushC pc{output_id, vs.visibility_size.x, vs.visibility_size.y, render_view.view_globals_base,
                               visual.table_word, visual.partition_count, visual.cut_word};
                dc.groups_x = (visual.partition_count * 12u * kPartitionEdgeSteps + 63u) / 64u;
                dc.root_constants_size = sizeof(pc);
                std::memcpy(dc.root_constants, &pc, sizeof(pc));
            }
            cmd->record_dispatch(dc);
        }
        if (top_dispatch.pipeline) {
            cmd->record_dispatch(top_dispatch);
        }
        cmd->record_barrier(GpuWork::Compute, GpuWork::Transfer);
        if (src_tex && dst_tex) {
            cmd->record_blit_to_texture(*src_tex, *dst_tex, render_view.viewport);
        }
        cmd->pop_label();
        cmd->end_recording();
        rec.cmd = std::move(cmd);
        rec.writes.push_back(interface_pointer_cast<IGpuResource>(vs.deferred_output));
        if (color_target) {
            rec.writes.push_back(interface_pointer_cast<IGpuResource>(color_target));
        }
        rec.held.push_back(pipeline);
    });
}

void DeferredPath::emit_chooser_frustum_pass(ViewState& vs, const RenderView& render_view, IRenderTarget::Ptr color_target,
                                             FrameContext& ctx, IRenderGraph& graph)
{
    if (!vs.deferred_output) return;

    constexpr uint64_t kKey = 0x4348'4F4F'5345'0001ULL;
    auto found = ctx.render_ctx->pipelines().find(PipelineCacheKey{kKey, PixelFormat::RGBA8, DepthFormat::None, 0});
    auto pipeline = found ? found : ctx.render_ctx->pipelines().compile_compute(chooser_frustum_compute_src, kKey);
    if (!pipeline) return;

    IGpuTexture* src_tex = graph.resources().find_texture(vs.deferred_output.get());
    if (!src_tex) src_tex = vs.deferred_output_tex;
    IGpuTexture* dst_tex = nullptr;
    if (color_target) {
        dst_tex = interface_cast<IGpuTexture>(color_target.get());
        if (!dst_tex) dst_tex = graph.resources().find_texture(color_target.get());
        if (!dst_tex) dst_tex = ctx.resources->find_texture(color_target.get());
    }

    // Out to twice the distance between the two cameras, so that the edges cross this view.
    const vec3 between = render_view.chooser_cam_pos - render_view.cam_pos;
    const float reach = std::max(2.f * std::sqrt(between.x * between.x + between.y * between.y + between.z * between.z), 1.f);

    bool dirty = true;
    emit_cached_view_pass(vs.chooser_frustum_pass, dirty, "deferred.chooser_frustum", graph, [&](CachedPassRecording& rec) {
        auto cmd = ctx.backend->create_command_buffer();
        if (!cmd) return;
        struct PushC
        {
            uint32_t output_id, width, height, view_globals, chooser_globals;
            float reach;
        };
        const PushC pc{static_cast<uint32_t>(vs.deferred_output->get_gpu_handle(GpuResourceKey::Default)),
                       vs.visibility_size.x, vs.visibility_size.y, render_view.view_globals_base,
                       render_view.cull_globals_base, reach};
        DispatchCall dc{};
        dc.pipeline = pipeline.get();
        dc.groups_x = (8u * kChooserEdgeSteps + 63u) / 64u;
        dc.groups_y = 1;
        dc.groups_z = 1;
        dc.root_constants_size = sizeof(pc);
        std::memcpy(dc.root_constants, &pc, sizeof(pc));

        cmd->begin_recording();
        cmd->push_label("DeferredPath: chooser frustum");
        cmd->record_dispatch(dc);
        cmd->record_barrier(GpuWork::Compute, GpuWork::Transfer);
        if (src_tex && dst_tex) {
            cmd->record_blit_to_texture(*src_tex, *dst_tex, render_view.viewport);
        }
        cmd->pop_label();
        cmd->end_recording();
        rec.cmd = std::move(cmd);
        rec.writes.push_back(interface_pointer_cast<IGpuResource>(vs.deferred_output));
        if (color_target) {
            rec.writes.push_back(interface_pointer_cast<IGpuResource>(color_target));
        }
        rec.held.push_back(pipeline);
    });
}

void DeferredPath::emit_test_diagnostics_pass(ViewState& vs, const RenderView& render_view, IRenderTarget::Ptr color_target,
                                              FrameContext& ctx, IRenderGraph& graph)
{
    if (!vs.test_words.valid() || !vs.gbuffer || !vs.deferred_output) return;
    auto debug = ctx.resources->shared_arena(IRenderBackend::kGlobalDebug, "debug", sizeof(uint32_t));
    if (!debug) return;

    if (ctx.present_counter >= kTestReadBehind) {
        const uint64_t read_frame = ctx.present_counter - kTestReadBehind;
        uint32_t w[kTestWords];
        debug->read_at(vs.test_words.offset() + (read_frame % kTestSlots) * kTestWords * sizeof(uint32_t), w, sizeof(w));
        constexpr float kScale = 256.f;
        const auto ratio = [](uint32_t part, uint32_t whole) { return whole != 0u ? static_cast<float>(part) / static_cast<float>(whole) : 0.f; };
        float tile_max = 0.f;
        for (uint32_t t = 0; t < kTestTilesX * kTestTilesY; ++t) {
            const uint32_t tile_valid = w[10 + t];
            if (tile_valid >= 64u) {
                tile_max = std::max(tile_max, ratio(w[10 + kTestTilesX * kTestTilesY + t], tile_valid) / kScale);
            }
        }
        // The largest connected group of tiles whose light changed, so that a patch changing
        // together cannot hide in an average over the screen.
        constexpr float kPatchChange = 0.01f;
        constexpr uint32_t kTiles = kTestTilesX * kTestTilesY;
        bool changed[kTiles];
        for (uint32_t t = 0; t < kTiles; ++t) {
            changed[t] = w[10 + t] >= 64u && ratio(w[10 + kTiles + t], w[10 + t]) / kScale > kPatchChange;
        }
        uint32_t patch = 0;
        uint32_t stack[kTiles];
        for (uint32_t t = 0; t < kTiles; ++t) {
            if (!changed[t]) continue;
            changed[t] = false;
            uint32_t depth = 0;
            uint32_t tiles = 0;
            stack[depth++] = t;
            while (depth > 0) {
                const uint32_t at = stack[--depth];
                ++tiles;
                const auto visit = [&](uint32_t next) {
                    if (changed[next]) {
                        changed[next] = false;
                        stack[depth++] = next;
                    }
                };
                if (at % kTestTilesX != 0u) visit(at - 1u);
                if (at % kTestTilesX != kTestTilesX - 1u) visit(at + 1u);
                if (at >= kTestTilesX) visit(at - kTestTilesX);
                if (at + kTestTilesX < kTiles) visit(at + kTestTilesX);
            }
            patch = std::max(patch, tiles);
        }
        VELK_LOG(I, "test_frame frame=%llu valid=%u mean=%.5f over5=%.5f over20=%.5f up_valid=%u up_mean=%.5f up_over5=%.5f up_over20=%.5f tile_max=%.5f tested=%u missing=%u patch=%u",
                 static_cast<unsigned long long>(read_frame), w[0], ratio(w[1], w[0]) / kScale, ratio(w[2], w[0]), ratio(w[3], w[0]), w[4],
                 ratio(w[5], w[4]) / kScale, ratio(w[6], w[4]), ratio(w[7], w[4]), tile_max, w[8], w[9], patch);
    }

    constexpr uint64_t kKey = 0x5445'5354'4449'0001ULL;
    auto found = ctx.render_ctx->pipelines().find(PipelineCacheKey{kKey, PixelFormat::RGBA8, DepthFormat::None, 0});
    auto pipeline = found ? found : ctx.render_ctx->pipelines().compile_compute(test_diagnostics_compute_src, kKey);
    if (!pipeline) return;

    const auto width = vs.gbuffer_size.x;
    const auto height = vs.gbuffer_size.y;
    if (!vs.test_history[0] || vs.test_history_size != vs.gbuffer_size) {
        TextureDesc td{};
        td.width = static_cast<int>(width);
        td.height = static_cast<int>(height);
        td.format = PixelFormat::RGBA32F;
        td.usage = TextureUsage::Storage;
        td.sampler.wrap_s = SamplerAddressMode::ClampToEdge;
        td.sampler.wrap_t = SamplerAddressMode::ClampToEdge;
        td.sampler.mag_filter = SamplerFilter::Nearest;
        td.sampler.min_filter = SamplerFilter::Nearest;
        td.sampler.mipmap_mode = SamplerMipmapMode::Nearest;
        vs.test_history[0] = graph.resources().create_render_texture(td);
        vs.test_history[1] = graph.resources().create_render_texture(td);
        vs.test_history_size = vs.gbuffer_size;
    }
    if (!vs.test_history[0] || !vs.test_history[1]) return;

    // Shows what the flicker measure sees instead of the image.
    const bool show_flicker = switches_.test_flicker_view;
    if (show_flicker && (!vs.test_view || vs.test_view_size != vs.gbuffer_size)) {
        TextureDesc td{};
        td.width = static_cast<int>(width);
        td.height = static_cast<int>(height);
        td.format = PixelFormat::RGBA16F;
        td.usage = TextureUsage::Storage;
        vs.test_view = graph.resources().create_render_texture(td);
        vs.test_view_size = vs.gbuffer_size;
    }
    IGpuTexture* view_tex = show_flicker && vs.test_view ? graph.resources().find_texture(vs.test_view.get()) : nullptr;
    IGpuTexture* view_dst = nullptr;
    if (view_tex && color_target) {
        view_dst = interface_cast<IGpuTexture>(color_target.get());
        if (!view_dst) view_dst = graph.resources().find_texture(color_target.get());
        if (!view_dst) view_dst = ctx.resources->find_texture(color_target.get());
    }

    const auto handle = [](const IRenderTarget::Ptr& t) { return static_cast<uint32_t>(t->get_gpu_handle(GpuResourceKey::Default)); };
    const uint32_t parity = static_cast<uint32_t>(ctx.present_counter & 1ull);
    auto previous = vs.test_history[parity];
    auto current = vs.test_history[1u - parity];
    const uint32_t first_word = static_cast<uint32_t>(vs.test_words.offset() / sizeof(uint32_t))
                                + static_cast<uint32_t>(ctx.present_counter % kTestSlots) * kTestWords;

    bool dirty = true;
    emit_cached_view_pass(vs.test_diagnostics_pass, dirty, "test.diagnostics", graph, [&](CachedPassRecording& rec) {
        auto cmd = ctx.backend->create_command_buffer();
        if (!cmd) return;
        VELK_GPU_STRUCT PushC
        {
            uint32_t word, words, mode, globals_base;
            uint32_t normal_id, pos_id, albedo_id, color_id, history_id, output_id, width, height, tiles_up_only, view_id;
        };
        PushC pc{};
        pc.word = first_word;
        pc.words = kTestWords;
        pc.globals_base = render_view.view_globals_base;
        pc.normal_id = vs.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::Normal));
        pc.pos_id = vs.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::WorldPos));
        pc.albedo_id = vs.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::Albedo));
        // What the flicker measure follows: the finished image unless told otherwise.
        const uint32_t measure_mode = switches_.test_flicker_albedo ? 5u : 1u;
        pc.color_id = handle(vs.deferred_output);
        pc.history_id = handle(previous);
        pc.output_id = handle(current);
        pc.width = width;
        pc.height = height;
        pc.tiles_up_only = switches_.test_tiles_up ? 1u : 0u;
        pc.view_id = view_tex ? handle(vs.test_view) : 0u;

        DispatchCall clear{};
        clear.pipeline = pipeline.get();
        clear.groups_x = (kTestWords + 63u) / 64u;
        clear.groups_y = 1;
        clear.groups_z = 1;
        clear.root_constants_size = sizeof(pc);
        std::memcpy(clear.root_constants, &pc, sizeof(pc));

        pc.mode = measure_mode;
        DispatchCall measure{};
        measure.pipeline = pipeline.get();
        measure.groups_x = (width + 7u) / 8u;
        measure.groups_y = (height + 7u) / 8u;
        measure.groups_z = 1;
        measure.root_constants_size = sizeof(pc);
        std::memcpy(measure.root_constants, &pc, sizeof(pc));

        cmd->begin_recording();
        cmd->record_dispatch(clear);
        cmd->record_barrier(GpuWork::Compute, GpuWork::Compute);
        cmd->record_dispatch(measure);
        cmd->record_barrier(GpuWork::Compute, GpuWork::Transfer);
        if (view_tex && view_dst) {
            cmd->record_blit_to_texture(*view_tex, *view_dst, render_view.viewport);
        }
        cmd->end_recording();
        rec.cmd = std::move(cmd);
        rec.reads.push_back(interface_pointer_cast<IGpuResource>(vs.gbuffer));
        rec.reads.push_back(interface_pointer_cast<IGpuResource>(vs.deferred_output));
        rec.reads.push_back(interface_pointer_cast<IGpuResource>(previous));
        rec.writes.push_back(interface_pointer_cast<IGpuResource>(current));
        rec.held.push_back(pipeline);
    });
}

} // namespace velk
