#include "path/deferred_path.h"

#include <velk-render/api/cached_view_pass.h>
#include <velk-render/frame/light_map_layout.h>
#include <velk-render/frame/light_pool_shaders.h>
#include <velk-render/gpu_data.h>
#include <velk-render/interface/intf_camera.h>
#include <velk-render/interface/intf_gpu_command_buffer.h>
#include <velk-render/interface/intf_light.h>
#include <velk-render/interface/intf_pipeline_manager.h>

#include <velk/api/velk.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace velk {

namespace {

/// Whether @p a and @p b differ in where a light is, which way it shines or its range, cone or
/// size: what moves its shadows. Its colour and brightness do not, nor a directional light's place.
bool light_moved(const GpuLight& a, const GpuLight& b)
{
    const bool directional = b.flags[0] == static_cast<uint32_t>(LightType::Directional);
    for (int k = 0; k < 3; ++k) {
        const float scale = 1.f + std::abs(b.position[k]);
        if (!directional && std::abs(a.position[k] - b.position[k]) > 1e-5f * scale) return true;
        if (std::abs(a.direction[k] - b.direction[k]) > 1e-5f) return true;
    }
    return a.flags[0] != b.flags[0] || std::memcmp(a.params, b.params, sizeof(a.params)) != 0;
}

/// Whether a light of @p kind can have a shadow map: all of them, an area light's a cube's from its
/// middle, its penumbra widened from there as its points' is (shadow_soften).
bool mapped_kind(uint32_t kind)
{
    return kind == static_cast<uint32_t>(LightType::Directional) || kind == static_cast<uint32_t>(LightType::Point)
        || kind == static_cast<uint32_t>(LightType::Spot) || kind == static_cast<uint32_t>(LightType::Area);
}

/// The box a cascade of a directional light's map covers (light_map_face.glsl's
/// velk_light_map_sun_clip): its middle in the world, half its width across the light and half its
/// depth along it.
struct SunBox
{
    float middle[3];
    float half_height;
    float half_depth;
};

/// The box of directional light @p light around @p around (in the world): `reach` from it across
/// the light and beyond it along the light, and toward the light max(2 reach, @p far) so that what
/// stands between it and the view still casts. Its middle on its tile's texel grid across the
/// light, so that its shadows keep still as the camera moves.
SunBox sun_box(const GpuLight& light, const vec3& around, float reach, float far)
{
    const float f[3] = {light.direction[0], light.direction[1], light.direction[2]};
    // light_map_face.glsl's velk_light_map_frame.
    const float up[3] = {std::abs(f[1]) < 0.99f ? 0.f : 1.f, std::abs(f[1]) < 0.99f ? 1.f : 0.f, 0.f};
    float r[3] = {up[1] * f[2] - up[2] * f[1], up[2] * f[0] - up[0] * f[2], up[0] * f[1] - up[1] * f[0]};
    const float rl = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
    for (float& c : r) c /= std::max(rl, 1e-12f);
    const float u[3] = {f[1] * r[2] - f[2] * r[1], f[2] * r[0] - f[0] * r[2], f[0] * r[1] - f[1] * r[0]};
    const float toward = std::max(2.f * reach, far);
    SunBox box{};
    box.half_height = reach;
    box.half_depth = 0.5f * (toward + reach);
    const float at[3] = {around.x, around.y, around.z};
    const float texel = 2.f * reach / static_cast<float>(kLightMapTilePixels);
    const auto dot = [](const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
    const float across_r = std::round(dot(at, r) / texel) * texel;
    const float across_u = std::round(dot(at, u) / texel) * texel;
    const float along = dot(at, f) + 0.5f * (reach - toward);
    for (int k = 0; k < 3; ++k) box.middle[k] = r[k] * across_r + u[k] * across_u + f[k] * along;
    return box;
}

/// The cascades of directional light @p light for the view @p render_view: cascade k (of
/// kLightMapFaces, the nearest first) holds the slice of the view's frustum between two splits of
/// the distance along the view from @p near to @p reach, the splits a kLightMapCascadeSplit blend
/// of steps alike in ratio and alike in length, as the box (sun_box) around the sphere around
/// that slice.
void sun_cascades(const GpuLight& light, const RenderView& render_view, float near, float reach, float far,
                  SunBox (&boxes)[kLightMapFaces])
{
    // The view's middle and corner ways from the camera.
    vec3 ways[5];
    const float ndc[5][2] = {{0.f, 0.f}, {-1.f, -1.f}, {1.f, -1.f}, {-1.f, 1.f}, {1.f, 1.f}};
    for (int c = 0; c < 5; ++c) {
        const vec4 at = render_view.inverse_relative_view_projection * vec4{ndc[c][0], ndc[c][1], 0.5f, 1.f};
        const float w = std::abs(at.w) > 1e-12f ? at.w : 1e-12f;
        vec3 way{at.x / w, at.y / w, at.z / w};
        const float length = std::sqrt(way.x * way.x + way.y * way.y + way.z * way.z);
        ways[c] = length > 0.f ? vec3{way.x / length, way.y / length, way.z / length} : vec3{0.f, 0.f, -1.f};
    }
    const vec3& ahead = ways[0];
    near = std::max(std::min(near, reach * 0.5f), 1e-3f);
    const float count = static_cast<float>(kLightMapFaces);
    const auto split = [&](uint32_t i) {
        const float t = static_cast<float>(i) / count;
        return kLightMapCascadeSplit * near * std::pow(reach / near, t) + (1.f - kLightMapCascadeSplit) * (near + (reach - near) * t);
    };
    for (uint32_t k = 0; k < kLightMapFaces; ++k) {
        // The slice's eight corners at its two splits along the view, and a sphere around them.
        vec3 corners[8];
        vec3 sum{};
        for (int c = 0; c < 8; ++c) {
            const vec3& way = ways[1 + (c & 3)];
            const float out = split(k + (c >> 2));
            const float along = std::max(way.x * ahead.x + way.y * ahead.y + way.z * ahead.z, 1e-3f);
            corners[c] = vec3{way.x * out / along, way.y * out / along, way.z * out / along};
            sum = vec3{sum.x + corners[c].x, sum.y + corners[c].y, sum.z + corners[c].z};
        }
        const vec3 middle{sum.x * 0.125f, sum.y * 0.125f, sum.z * 0.125f};
        float radius = 0.f;
        for (const vec3& corner : corners) {
            const vec3 d{corner.x - middle.x, corner.y - middle.y, corner.z - middle.z};
            radius = std::max(radius, std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z));
        }
        const vec3 around{render_view.cam_pos.x + middle.x, render_view.cam_pos.y + middle.y, render_view.cam_pos.z + middle.z};
        boxes[k] = sun_box(light, around, std::max(radius, 1e-3f), far);
    }
}

/// How far along the view depth @p depth is, from the camera: the view's middle at it.
float view_distance(const RenderView& render_view, float depth)
{
    const vec4 at = render_view.inverse_relative_view_projection * vec4{0.f, 0.f, depth, 1.f};
    if (std::abs(at.w) < 1e-12f) return 0.f;
    const float x = at.x / at.w;
    const float y = at.y / at.w;
    const float z = at.z / at.w;
    return std::sqrt(x * x + y * y + z * z);
}

/// What a directional light's cascades hold, along the view from the camera, and the camera's far
/// clip: from the nearest to the farthest pixel that is not sky as the depth pyramid last found
/// them (kDepthPyramidNearestKept, kDepthPyramidFarthestKept, a frame or so late), the farthest
/// ICamera::sun_map_distance instead where it is set and at most the far clip; the far clip, and a
/// thousandth of it near, while there are none. @p pyramid is in @p arena, the depth pyramid arena.
void sun_reach(const ArenaRegion& pyramid, const IGpuArena* arena, const RenderView& render_view, FrameContext& ctx, float& near,
               float& reach, float& far)
{
    far = 1000.f;
    auto* camera = interface_cast<ICamera>(ctx.view_camera_trait);
    auto state = camera ? read_state<ICamera>(camera) : decltype(read_state<ICamera>(camera)){};
    if (state) far = std::max(state->far_clip, 1e-3f);
    reach = far;
    near = far * 1e-3f;
    if (arena && pyramid.valid()) {
        uint32_t kept[2] = {~0u, 0u};
        arena->read_at(pyramid.offset() + uint64_t(kDepthPyramidFarthestKept) * sizeof(uint32_t), &kept[0], sizeof(uint32_t));
        arena->read_at(pyramid.offset() + uint64_t(kDepthPyramidNearestKept) * sizeof(uint32_t), &kept[1], sizeof(uint32_t));
        float farthest = 0.f;
        float nearest = 0.f;
        std::memcpy(&farthest, &kept[0], sizeof(float));
        std::memcpy(&nearest, &kept[1], sizeof(float));
        if (kept[0] != ~0u && farthest > 0.f && nearest >= farthest) {
            reach = std::min(std::max(view_distance(render_view, farthest), 1e-3f), far);
            near = std::min(std::max(view_distance(render_view, nearest), 1e-3f), reach);
        }
    }
    if (state && state->sun_map_distance > 0.f) reach = state->sun_map_distance;
}

uint32_t float_word(float f)
{
    uint32_t w;
    std::memcpy(&w, &f, sizeof(w));
    return w;
}

/// The cosine below which a spot light's cone is too wide for one face: it is drawn as a cube.
constexpr float kLightMapSpotLeast = 0.2f;
/// The face a spot light is drawn with (VELK_LIGHT_MAP_SPOT in light_map_face.glsl), and a
/// directional light (VELK_LIGHT_MAP_SUN).
constexpr uint32_t kLightMapSpotFace = 6;
constexpr uint32_t kLightMapSunFace = 7;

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
    vs.light_handing_back.clear();
    // The table and the caster lists are the light's, in the light arena.
    auto arena = ctx.resources->shared_arena(IRenderBackend::kGlobalLight, "light", sizeof(uint32_t));
    if (!arena) return;

    const auto& lights = render_view.lights;
    // Lights came or went, or everything changed (another scene): every light starts still, its
    // shadows the light points'.
    if (vs.light_motion.size() != lights.size() || render_view.bvh.changed_all) {
        vs.light_motion.clear();
        vs.light_motion.resize(lights.size());
        vs.light_motion_lights.resize(lights.size());
        if (!lights.empty()) std::memcpy(vs.light_motion_lights.data(), lights.data(), lights.size() * sizeof(GpuLight));
    }

    using State = LightMotion::State;
    // A directional light's map's reach, once for the frame: its table entry and its draw both
    // take this one.
    sun_reach(vs.depth_pyramid, ctx.resources->shared_view(IRenderBackend::kGlobalDepthPyramid), render_view, ctx,
              vs.sun_near, vs.sun_reach, vs.sun_far);
    const float near = vs.sun_near;
    const float reach = vs.sun_reach;
    const float far = vs.sun_far;
    vector<uint32_t> table(kLightMapTableHeaderWords + kLightMapLights * kLightMapEntryWords, 0u);
    const uint32_t indexed = static_cast<uint32_t>(std::min<size_t>(lights.size(), kLightMapIndexCapacity));
    vector<uint32_t> index(indexed, kCullNoSlot);
    for (size_t i = 0; i < lights.size(); ++i) {
        const GpuLight& light = lights[i];
        LightMotion& motion = vs.light_motion[i];
        // Another light in its place (another kind): it starts still, as a light that came.
        if (vs.light_motion_lights[i].flags[0] != light.flags[0]) {
            motion = LightMotion{};
            vs.light_motion_lights[i] = light;
        }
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
                // Its points made due once, as a small move, so that they follow it from here.
                vs.light_handing_back.push_back(static_cast<uint32_t>(i));
            } else if (motion.state == State::HandingBack && motion.still_frames > kLightStillFrames + kLightHandBackFrames) {
                motion.state = State::Still;
                ++vs.light_motion_static;
            }
        }
        if (motion.state == State::Still || vs.light_map_count >= kLightMapLights || i >= indexed) continue;
        const bool releasing = motion.state == State::HandingBack && motion.still_frames == kLightStillFrames + kLightHandBackFrames;
        index[i] = vs.light_map_count | (motion.state == State::Moving ? kLightMapMoving
                                         : releasing                   ? kLightMapReleasing
                                                                       : kLightMapHandingBack);
        uint32_t entry[kLightMapEntryWords] = {};
        entry[kLightMapEntryLight] = static_cast<uint32_t>(i);
        entry[kLightMapEntryKind] = light.flags[0];
        for (int k = 0; k < 3; ++k) {
            entry[kLightMapEntryPosition + k] = float_word(light.position[k]);
            entry[kLightMapEntryDirection + k] = float_word(light.direction[k]);
        }
        entry[kLightMapEntryRange] = float_word(light.params[0]);
        entry[kLightMapEntryCosOuter] = float_word(light.params[2]);
        // A directional light's: the boxes its cascades cover.
        if (light.flags[0] == static_cast<uint32_t>(LightType::Directional)) {
            SunBox boxes[kLightMapFaces];
            sun_cascades(light, render_view, near, reach, far, boxes);
            for (uint32_t c = 0; c < kLightMapFaces; ++c) {
                uint32_t* at = entry + kLightMapEntryCascades + c * kLightMapCascadeWords;
                for (int k = 0; k < 3; ++k) at[k] = float_word(boxes[c].middle[k]);
                at[3] = float_word(boxes[c].half_height);
                at[4] = float_word(boxes[c].half_depth);
            }
        }
        std::memcpy(table.data() + kLightMapTableHeaderWords + vs.light_map_count * kLightMapEntryWords, entry, sizeof(entry));
        vs.light_map_lights.push_back(static_cast<uint32_t>(i));
        ++vs.light_map_count;
    }
    // The table and the caster lists, made once a light first moves, here in reserve: no light
    // has moved in this view yet, nothing to make or write.
    if (vs.light_map_count == 0 && !vs.light_map_table.valid()) return;
    if (!vs.light_map_table.valid()) {
        vs.light_map_table = arena->alloc(uint64_t(kLightMapTableWords) * sizeof(uint32_t));
        if (vs.light_map_table.valid()) {
            const uint32_t header[kLightMapTableHeaderWords] = {0u, kCullNoSlot, 0u, 0u};
            arena->update_at(vs.light_map_table.offset(), header, sizeof(header));
        }
    }
    if (!vs.light_casters.valid()) {
        vs.light_casters = arena->alloc(uint64_t(kLightMapLights) * kLightCastersWords * sizeof(uint32_t));
    }
    if (!vs.light_map_table.valid() || !vs.light_casters.valid()) {
        vs.light_map_count = 0;
        vs.light_map_lights.clear();
        return;
    }
    // Each listed light's caster list, which starts empty this frame.
    const uint32_t casters_word = static_cast<uint32_t>(vs.light_casters.offset() / sizeof(uint32_t));
    for (uint32_t l = 0; l < vs.light_map_count; ++l) {
        const uint32_t casters = casters_word + l * kLightCastersWords;
        table[kLightMapTableHeaderWords + l * kLightMapEntryWords + kLightMapEntryCasters] = casters;
        const uint32_t empty[kLightCastersHeaderWords] = {};
        arena->update_at(uint64_t(casters) * sizeof(uint32_t), empty, sizeof(empty));
    }
    table[kLightMapTableCount] = vs.light_map_count;
    table[kLightMapTableLights] = indexed;
    // The count and the index's length, the entries after the pending count, which the lighting
    // adds to and the log takes, and the index; the atlas's id the maps' pass writes.
    const uint64_t at = vs.light_map_table.offset();
    arena->update_at(at + kLightMapTableCount * sizeof(uint32_t), &table[kLightMapTableCount], sizeof(uint32_t));
    arena->update_at(at + kLightMapTableLights * sizeof(uint32_t), &table[kLightMapTableLights], sizeof(uint32_t));
    arena->update_at(at + kLightMapTableHeaderWords * sizeof(uint32_t), table.data() + kLightMapTableHeaderWords,
                     uint64_t(vs.light_map_count) * kLightMapEntryWords * sizeof(uint32_t));
    if (indexed != 0) {
        arena->update_at(at + kLightMapTableIndex * sizeof(uint32_t), index.data(), index.size() * sizeof(uint32_t));
    }
}

void DeferredPath::emit_light_cull_pass(ViewState& vs, const RenderView& render_view, FrameContext& ctx, IRenderGraph& graph)
{
    auto arena = ctx.resources->shared_arena(IRenderBackend::kGlobalLight, "light", sizeof(uint32_t));
    IGpuBuffer* arena_buffer = arena ? arena->buffer() : nullptr;
    const uint32_t top = instance_ray_top_word(vs.instance_cull);
    const uint32_t partitions = render_view.bvh.plain_partition_count;

    // Now and then: how lights moved, and what the last frame's caster lists held.
    if (arena && ctx.present_counter >= vs.light_motion_log_frame + 120u) {
        if (vs.light_motion_started + vs.light_motion_stopped + vs.light_motion_static != 0 || vs.light_map_count != 0) {
            uint32_t pending = 0;
            if (vs.light_map_table.valid()) {
                arena->read_at(vs.light_map_table.offset() + kLightMapTablePending * sizeof(uint32_t), &pending, sizeof(pending));
                const uint32_t zero = 0;
                arena->update_at(vs.light_map_table.offset() + kLightMapTablePending * sizeof(uint32_t), &zero, sizeof(zero));
            }
            VELK_LOG(I, "light maps: %u lights with a map; since the last log %u started moving, %u stood still, %u back on the "
                        "light points, %u pixels still pending as they gave their maps back",
                     vs.light_map_count, vs.light_motion_started, vs.light_motion_stopped, vs.light_motion_static, pending);
            // A directional light's cascades (sun_cascades): how far each reaches across, by its texel.
            for (uint32_t l = 0; l < vs.light_map_count; ++l) {
                const GpuLight& light = render_view.lights[vs.light_map_lights[l]];
                if (light.flags[0] != static_cast<uint32_t>(LightType::Directional)) continue;
                SunBox boxes[kLightMapFaces];
                sun_cascades(light, render_view, vs.sun_near, vs.sun_reach, vs.sun_far, boxes);
                char texels[128];
                int used = 0;
                for (uint32_t c = 0; c < kLightMapFaces && used < int(sizeof(texels)); ++c) {
                    used += std::snprintf(texels + used, sizeof(texels) - size_t(used), " %.2f",
                                          2.f * boxes[c].half_height / static_cast<float>(kLightMapTilePixels));
                }
                VELK_LOG(I, "light maps: directional light %u holds %.1f to %.1f along the view (far clip %.1f); its cascades' texels:%s",
                         vs.light_map_lights[l], vs.sun_near, vs.sun_reach, vs.sun_far, texels);
            }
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
                submitted += h[kLightCastersSubmitted];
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

    vs.light_cull_ran = false;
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
        DispatchCall dc{};
        dc.pipeline = pipeline.get();
        dc.groups_x = partitions;
        dc.groups_y = lights;
        dc.groups_z = 1;
        dc.root_constants_size = sizeof(pc);
        std::memcpy(dc.root_constants, pc, sizeof(pc));
        cmd->record_dispatch(dc);
        cmd->pop_label();
        cmd->end_recording();
        rec.cmd = std::move(cmd);
        rec.held.push_back(pipeline);
        // It reads what the culling chose and wrote.
        rec.declare(GpuWork::Compute, {{GpuWork::Compute | GpuWork::Transfer, GpuWork::Compute}});
    });
    vs.light_cull_ran = vs.light_cull_pass != nullptr;
}

void DeferredPath::emit_light_maps_pass(ViewState& vs, const RenderView& render_view, FrameContext& ctx, IRenderGraph& graph)
{
    // The maps' draws take their arguments from the caster lists, in the light arena.
    auto arena = ctx.resources->shared_arena(IRenderBackend::kGlobalLight, "light", sizeof(uint32_t));
    IGpuBuffer* arena_buffer = arena ? arena->buffer() : nullptr;
    if (!arena || vs.light_map_count == 0 || !vs.light_map_table.valid()) return;
    // No maps drawn this frame: no light reads one, its shadows the light points'.
    const auto none = [&] {
        const uint32_t zero = 0;
        arena->update_at(vs.light_map_table.offset() + kLightMapTableLights * sizeof(uint32_t), &zero, sizeof(zero));
    };
    if (!arena_buffer || !vs.light_casters.valid() || !vs.light_cull_ran || instance_ray_top_word(vs.instance_cull) == kCullNoSlot
        || render_view.bvh.plain_partition_count == 0) {
        none();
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
        if (!vs.light_atlas) {
            none();
            return;
        }
    }
    // Where the lighting reads the maps.
    const uint32_t atlas_id = vs.light_atlas->attachment(0);
    arena->update_at(vs.light_map_table.offset() + kLightMapTableAtlas * sizeof(uint32_t), &atlas_id, sizeof(atlas_id));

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
    if (!pipeline) {
        none();
        return;
    }

    // Each light's faces, a draw a face: the push constants and the tile.
    struct Face
    {
        LightMapPushC pc;
        uint32_t slot;
        uint32_t face;             ///< Its tile in the slot's block.
        uint32_t list;             ///< Which face's commands it draws (light_caster_commands).
    };
    vector<Face> faces;
    const uint32_t casters_word = static_cast<uint32_t>(vs.light_casters.offset() / sizeof(uint32_t));
    const float near = vs.sun_near;
    const float reach = vs.sun_reach;
    const float far = vs.sun_far;
    for (uint32_t l = 0; l < vs.light_map_count; ++l) {
        const GpuLight& light = render_view.lights[vs.light_map_lights[l]];
        Face face{};
        for (int k = 0; k < 3; ++k) {
            face.pc.light[k] = light.position[k];
            face.pc.axis[k] = light.direction[k];
        }
        face.pc.casters = casters_word + l * kLightCastersWords;
        face.slot = l;
        // A directional light's: a map a cascade, of the boxes update_light_motion gave it.
        if (light.flags[0] == static_cast<uint32_t>(LightType::Directional)) {
            SunBox boxes[kLightMapFaces];
            sun_cascades(light, render_view, near, reach, far, boxes);
            for (uint32_t c = 0; c < kLightMapFaces; ++c) {
                for (int k = 0; k < 3; ++k) face.pc.light[k] = boxes[c].middle[k];
                face.pc.light[3] = boxes[c].half_height;
                face.pc.axis[3] = boxes[c].half_depth;
                face.pc.face = kLightMapSunFace;
                face.face = c;
                face.list = c;
                faces.push_back(face);
            }
            continue;
        }
        const bool one = spot_face(light);
        face.pc.scale = one ? light.params[2] / std::sqrt(std::max(1.f - light.params[2] * light.params[2], 1e-6f)) : 1.f;
        for (uint32_t f = 0; f < (one ? 1u : 6u); ++f) {
            face.pc.face = one ? kLightMapSpotFace : f;
            face.face = f;
            face.list = f;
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
        // Only the draws themselves test against it.
        depth.store = false;
        cmd->begin_recording();
        cmd->push_label("DeferredPath: light maps");
        cmd->record_begin_rendering(array_view<const ColorAttachment>(&color, 1), depth.texture ? &depth : nullptr);
        for (const Face& face : faces) {
            const float x = static_cast<float>(light_map_tile_x(face.slot, face.face) * kLightMapTilePixels);
            const float y = static_cast<float>(light_map_tile_y(face.slot, face.face) * kLightMapTilePixels);
            cmd->set_viewport(rect{x, y, static_cast<float>(kLightMapTilePixels), static_cast<float>(kLightMapTilePixels)});
            DrawCall dc{};
            dc.pipeline = pipeline.get();
            dc.indexed = false;
            dc.args_buffer = arena_buffer;
            dc.args_buffer_offset = uint64_t(face.pc.casters + light_caster_commands(face.list)) * sizeof(uint32_t);
            dc.args_stride = kLightCasterCommandWords * sizeof(uint32_t);
            dc.count_buffer = arena_buffer;
            dc.count_buffer_offset = uint64_t(face.pc.casters + kLightCastersFaceCounts + face.list) * sizeof(uint32_t);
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
        // It draws the casters the light lists name, from arguments compute wrote.
        rec.declare(GpuWork::Graphics | GpuWork::Indirect,
                    {{GpuWork::Compute | GpuWork::Transfer, GpuWork::Graphics | GpuWork::Indirect}});
    });
}

} // namespace velk
