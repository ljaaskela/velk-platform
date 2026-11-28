#include "path/deferred_path.h"

#include <velk-render/api/cached_view_pass.h>
#include <velk-render/frame/light_map_layout.h>
#include <velk-render/frame/light_pool_shaders.h>
#include <velk-render/gpu_data.h>
#include <velk-render/interface/intf_gpu_command_buffer.h>
#include <velk-render/interface/intf_light.h>
#include <velk-render/interface/intf_pipeline_manager.h>

#include <velk/api/velk.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace velk {

namespace {

/// Whether @p a and @p b differ in where a light is, which way it shines or its range, cone or
/// size: what moves its shadows. Its colour and brightness do not.
bool light_moved(const GpuLight& a, const GpuLight& b)
{
    for (int k = 0; k < 3; ++k) {
        const float scale = 1.f + std::abs(b.position[k]);
        if (std::abs(a.position[k] - b.position[k]) > 1e-5f * scale) return true;
        if (std::abs(a.direction[k] - b.direction[k]) > 1e-5f) return true;
    }
    return a.flags[0] != b.flags[0] || std::memcmp(a.params, b.params, sizeof(a.params)) != 0;
}

/// Whether a light of @p kind can have a shadow map: point and spot lights.
bool mapped_kind(uint32_t kind)
{
    return kind == static_cast<uint32_t>(LightType::Point) || kind == static_cast<uint32_t>(LightType::Spot);
}

uint32_t float_word(float f)
{
    uint32_t w;
    std::memcpy(&w, &f, sizeof(w));
    return w;
}

/// The cosine below which a spot light's cone is too wide for one face: it is drawn as a cube.
constexpr float kLightMapSpotLeast = 0.2f;
/// The face a spot light is drawn with (VELK_LIGHT_MAP_SPOT in light_map_face.glsl).
constexpr uint32_t kLightMapSpotFace = 6;

/// Whether @p light is drawn as one spot face rather than a cube's six.
bool spot_face(const GpuLight& light)
{
    return light.flags[0] == static_cast<uint32_t>(LightType::Spot) && light.params[2] > kLightMapSpotLeast;
}

/// What a face of a light's map is drawn with (light_map_vertex_src's push constants).
struct LightMapPushC
{
    float light[4];
    float axis[4];
    uint32_t casters;
    uint32_t face;
    float scale;
    uint32_t pad;
};

} // namespace

void DeferredPath::update_light_motion(ViewState& vs, const RenderView& render_view, FrameContext& ctx)
{
    vs.light_map_count = 0;
    vs.light_map_lights.clear();
    auto arena = ctx.resources->shared_arena(IRenderBackend::kGlobalCulling, sizeof(uint32_t));
    if (!arena) return;
    if (!vs.light_map_table.valid()) {
        vs.light_map_table = arena->alloc(uint64_t(kLightMapTableHeaderWords + kLightMapLights * kLightMapEntryWords) * sizeof(uint32_t));
    }
    if (!vs.light_casters.valid()) {
        vs.light_casters = arena->alloc(uint64_t(kLightMapLights) * kLightCastersWords * sizeof(uint32_t));
    }
    if (!vs.light_map_table.valid() || !vs.light_casters.valid()) return;

    const auto& lights = render_view.lights;
    // Lights came or went: every light starts still, its shadows the light points'.
    if (vs.light_motion.size() != lights.size()) {
        vs.light_motion.clear();
        vs.light_motion.resize(lights.size());
        vs.light_motion_lights.resize(lights.size());
        if (!lights.empty()) std::memcpy(vs.light_motion_lights.data(), lights.data(), lights.size() * sizeof(GpuLight));
    }

    using State = LightMotion::State;
    vector<uint32_t> table(kLightMapTableHeaderWords, 0u);
    const uint32_t casters_word = static_cast<uint32_t>(vs.light_casters.offset() / sizeof(uint32_t));
    for (size_t i = 0; i < lights.size(); ++i) {
        const GpuLight& light = lights[i];
        LightMotion& motion = vs.light_motion[i];
        const bool moved = mapped_kind(light.flags[0]) && light_moved(vs.light_motion_lights[i], light);
        vs.light_motion_lights[i] = light;
        if (moved) {
            if (motion.state != State::Moving) ++vs.light_motion_started;
            motion.state = State::Moving;
            motion.still_frames = 0;
        } else if (motion.state != State::Still) {
            ++motion.still_frames;
            if (motion.state == State::Moving && motion.still_frames >= kLightStillFrames) {
                motion.state = State::HandingBack;
                ++vs.light_motion_stopped;
            } else if (motion.state == State::HandingBack && motion.still_frames >= kLightStillFrames + kLightHandBackFrames) {
                motion.state = State::Still;
                ++vs.light_motion_static;
            }
        }
        if (motion.state == State::Still || vs.light_map_count >= kLightMapLights) continue;
        const uint32_t casters = casters_word + vs.light_map_count * kLightCastersWords;
        uint32_t entry[kLightMapEntryWords] = {};
        entry[kLightMapEntryLight] = static_cast<uint32_t>(i);
        entry[kLightMapEntryKind] = light.flags[0];
        for (int k = 0; k < 3; ++k) {
            entry[kLightMapEntryPosition + k] = float_word(light.position[k]);
            entry[kLightMapEntryDirection + k] = float_word(light.direction[k]);
        }
        entry[kLightMapEntryRange] = float_word(light.params[0]);
        entry[kLightMapEntryCosOuter] = float_word(light.params[2]);
        entry[kLightMapEntryCasters] = casters;
        table.insert(table.end(), entry, entry + kLightMapEntryWords);
        // Its caster list starts empty this frame.
        const uint32_t empty[kLightCastersHeaderWords] = {};
        arena->update_at(uint64_t(casters) * sizeof(uint32_t), empty, sizeof(empty));
        vs.light_map_lights.push_back(static_cast<uint32_t>(i));
        ++vs.light_map_count;
    }
    table[kLightMapTableCount] = vs.light_map_count;
    arena->update_at(vs.light_map_table.offset(), table.data(), table.size() * sizeof(uint32_t));
}

void DeferredPath::emit_light_cull_pass(ViewState& vs, const RenderView& render_view, FrameContext& ctx, IRenderGraph& graph)
{
    auto arena = ctx.resources->shared_arena(IRenderBackend::kGlobalCulling, sizeof(uint32_t));
    IGpuBuffer* arena_buffer = arena ? arena->buffer() : nullptr;
    const uint32_t top = instance_ray_top_word(vs.instance_cull);
    const uint32_t partitions = render_view.bvh.plain_partition_count;

    // Now and then: how lights moved, and what the last frame's caster lists held.
    if (arena && ctx.present_counter >= vs.light_motion_log_frame + 120u) {
        if (vs.light_motion_started + vs.light_motion_stopped + vs.light_motion_static != 0 || vs.light_map_count != 0) {
            VELK_LOG(I, "light maps: %u lights with a map; since the last log %u started moving, %u stood still, %u back on the light points",
                     vs.light_map_count, vs.light_motion_started, vs.light_motion_stopped, vs.light_motion_static);
        }
        if (vs.light_casters.valid() && vs.light_map_count != 0) {
            uint32_t sum[kLightCastersHeaderWords] = {};
            uint32_t most = 0;
            uint32_t short_lists = 0;
            uint64_t submitted = 0;
            for (uint32_t l = 0; l < vs.light_map_count; ++l) {
                uint32_t h[kLightCastersHeaderWords] = {};
                arena->read_at(vs.light_casters.offset() + uint64_t(l) * kLightCastersWords * sizeof(uint32_t), h, sizeof(h));
                for (uint32_t k = 0; k < kLightCastersHeaderWords; ++k) sum[k] += h[k];
                most = std::max(most, h[kLightCastersCount]);
                short_lists += h[kLightCastersOverflow];
                const uint32_t light = vs.light_map_lights[l];
                const bool one_face = light < render_view.lights.size() && spot_face(render_view.lights[light]);
                submitted += uint64_t(h[kLightCastersTriangles]) * (one_face ? 1u : 6u);
            }
            VELK_LOG(I, "light casters: %u records listed (most %u a light, %u lists short), %u triangles, %llu drawn over the "
                        "faces; in reach %u clusters, %u quads, %u patches, %u whole meshes, %u shapes",
                     sum[kLightCastersCount], most, short_lists, sum[kLightCastersTriangles],
                     static_cast<unsigned long long>(submitted), sum[kLightCastersClusters], sum[kLightCastersQuads],
                     sum[kLightCastersPatches], sum[kLightCastersMeshes], sum[kLightCastersShapes]);
        }
        vs.light_motion_log_frame = ctx.present_counter;
        vs.light_motion_started = vs.light_motion_stopped = vs.light_motion_static = 0;
    }

    if (!arena_buffer || vs.light_map_count == 0 || top == kCullNoSlot || partitions == 0 || !vs.light_map_table.valid()) return;
    constexpr uint64_t kKey = 0x4c69'6768'7443'756cULL;
    auto found = ctx.render_ctx->pipelines().find(PipelineCacheKey{kKey, PixelFormat::RGBA8, DepthFormat::None, 0});
    auto pipeline = found ? found : ctx.render_ctx->pipelines().compile_compute(light_cull_main_src, kKey);
    if (!pipeline) return;
    const uint32_t pc[2] = {top, static_cast<uint32_t>(vs.light_map_table.offset() / sizeof(uint32_t))};
    const uint32_t lights = vs.light_map_count;
    bool dirty = true;
    emit_cached_view_pass(vs.light_cull_pass, dirty,
                          vs.instance_cull.chosen_by_other ? "other:deferred.light_cull" : "deferred.light_cull", graph,
                          [&](CachedPassRecording& rec) {
        auto cmd = ctx.backend->create_command_buffer();
        if (!cmd) return;
        cmd->begin_recording();
        cmd->push_label("DeferredPath: light cull");
        cmd->record_global_barrier();
        DispatchCall dc{};
        dc.pipeline = pipeline.get();
        dc.groups_x = partitions;
        dc.groups_y = lights;
        dc.groups_z = 1;
        dc.root_constants_size = sizeof(pc);
        std::memcpy(dc.root_constants, pc, sizeof(pc));
        cmd->record_dispatch(dc);
        cmd->record_global_barrier();
        cmd->pop_label();
        cmd->end_recording();
        rec.cmd = std::move(cmd);
        rec.held.push_back(pipeline);
    });
}

void DeferredPath::emit_light_maps_pass(ViewState& vs, const RenderView& render_view, FrameContext& ctx, IRenderGraph& graph)
{
    auto arena = ctx.resources->shared_arena(IRenderBackend::kGlobalCulling, sizeof(uint32_t));
    IGpuBuffer* arena_buffer = arena ? arena->buffer() : nullptr;
    if (!arena_buffer || vs.light_map_count == 0 || !vs.light_casters.valid()
        || instance_ray_top_word(vs.instance_cull) == kCullNoSlot || render_view.bvh.plain_partition_count == 0) {
        return;
    }
    static constexpr PixelFormat kAtlasFormats[] = {PixelFormat::R32F};
    const auto formats = array_view<const PixelFormat>(kAtlasFormats, 1);
    if (!vs.light_atlas) {
        TextureGroupDesc desc{};
        desc.formats = formats;
        desc.width = static_cast<int>(kLightMapAtlasColumns * kLightMapTilePixels);
        desc.height = static_cast<int>(kLightMapAtlasRows * kLightMapTilePixels);
        desc.depth = DepthFormat::Default;
        vs.light_atlas = graph.resources().create_render_texture_group(desc);
        if (!vs.light_atlas) return;
    }

    // Both sides, the nearest to the light kept: depth is reversed, so Less keeps the larger.
    constexpr uint64_t kKey = 0x4c69'6768'744d'6170ULL;
    PipelineOptions po;
    po.cull_mode = CullMode::None;
    po.blend_mode = BlendMode::Opaque;
    po.depth_test = CompareOp::Less;
    po.depth_write = true;
    auto pipeline = ctx.render_ctx->pipelines().find(PipelineCacheKey{kKey, PixelFormat::R32F, DepthFormat::Default, 0});
    if (!pipeline) {
        pipeline = ctx.render_ctx->pipelines().compile_dynamic(light_map_fragment_src, light_map_vertex_src, kKey, formats,
                                                               DepthFormat::Default, po);
    }
    if (!pipeline) return;

    // Each light's faces, a draw a face: the push constants and the tile.
    struct Face
    {
        LightMapPushC pc;
        uint32_t tile;
    };
    vector<Face> faces;
    const uint32_t casters_word = static_cast<uint32_t>(vs.light_casters.offset() / sizeof(uint32_t));
    for (uint32_t l = 0; l < vs.light_map_count; ++l) {
        const GpuLight& light = render_view.lights[vs.light_map_lights[l]];
        const bool one = spot_face(light);
        Face face{};
        for (int k = 0; k < 3; ++k) {
            face.pc.light[k] = light.position[k];
            face.pc.axis[k] = light.direction[k];
        }
        face.pc.casters = casters_word + l * kLightCastersWords;
        face.pc.scale = one ? light.params[2] / std::sqrt(std::max(1.f - light.params[2] * light.params[2], 1e-6f)) : 1.f;
        for (uint32_t f = 0; f < (one ? 1u : 6u); ++f) {
            face.pc.face = one ? kLightMapSpotFace : f;
            face.tile = l * 6u + f;
            faces.push_back(face);
        }
    }

    bool dirty = true;
    emit_cached_view_pass(vs.light_maps_pass, dirty,
                          vs.instance_cull.chosen_by_other ? "other:deferred.light_maps" : "deferred.light_maps", graph,
                          [&](CachedPassRecording& rec) {
        auto cmd = ctx.backend->create_command_buffer();
        if (!cmd) return;
        ColorAttachment color{};
        color.texture = vs.light_atlas->attachment_texture(0);
        color.clear = true;
        color.clear_color[0] = kLightMapNothing;
        DepthAttachment depth{};
        depth.texture = vs.light_atlas->depth_attachment();
        depth.clear = true;
        cmd->begin_recording();
        cmd->push_label("DeferredPath: light maps");
        cmd->record_global_barrier();
        cmd->record_begin_rendering(array_view<const ColorAttachment>(&color, 1), depth.texture ? &depth : nullptr);
        for (const Face& face : faces) {
            const float x = static_cast<float>((face.tile % kLightMapAtlasColumns) * kLightMapTilePixels);
            const float y = static_cast<float>((face.tile / kLightMapAtlasColumns) * kLightMapTilePixels);
            cmd->set_viewport(rect{x, y, static_cast<float>(kLightMapTilePixels), static_cast<float>(kLightMapTilePixels)});
            DrawCall dc{};
            dc.pipeline = pipeline.get();
            dc.indexed = false;
            dc.args_buffer = arena_buffer;
            dc.args_buffer_offset = uint64_t(face.pc.casters + kLightCastersHeaderWords) * sizeof(uint32_t);
            dc.args_stride = kLightCasterCommandWords * sizeof(uint32_t);
            dc.count_buffer = arena_buffer;
            dc.count_buffer_offset = uint64_t(face.pc.casters + kLightCastersCount) * sizeof(uint32_t);
            dc.max_draw_count = kLightCasterCapacity;
            dc.root_constants_size = sizeof(face.pc);
            std::memcpy(dc.root_constants, &face.pc, sizeof(face.pc));
            cmd->record_draws({&dc, 1});
        }
        cmd->record_end_rendering();
        cmd->pop_label();
        cmd->end_recording();
        rec.cmd = std::move(cmd);
        rec.held.push_back(pipeline);
        rec.writes.push_back(interface_pointer_cast<IGpuResource>(vs.light_atlas));
    });
}

} // namespace velk
