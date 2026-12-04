#include "path/deferred_path.h"
#include "path/material_pipeline.h"

#include <velk-render/api/cached_view_pass.h>

#include <velk/api/perf.h>
#include <velk/api/velk.h>
#include <velk/string.h>

#include <velk-render/interface/intf_render_pass.h>
#include <velk-render/plugin.h>

#include <velk-render/frame/compute_shaders.h>
#include <velk-render/frame/debug_switches.h>
#include <velk-render/frame/draw_call_emit.h>
#include <velk-render/frame/light_map_layout.h>
#include <velk-render/frame/light_pool_pass.h>
#include <velk-render/frame/raster_shaders.h>
#include "path/deferred_gbuffer.h"
#include "path/ltc_table.h"
#include <velk-render/gpu_data.h>
#include <velk-render/interface/intf_camera.h>
#include <velk-render/interface/intf_light.h>
#include <velk-render/interface/intf_render_target.h>
#include <velk-render/interface/intf_shader_source.h>
#include <velk-render/interface/material/intf_material.h>

#include <velk/api/state.h>
#include <velk/interface/intf_object.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace velk {

namespace {

// What a pipeline's key takes in for its variant that reads moving lights' shadow maps
// (VELK_LIGHT_MAPS).
constexpr uint64_t kLightMapsVariant = 0x4d41'5053'0000'0001ULL;

/// Whether @p batch is drawn by cluster, as emit_draw_calls decides it: by its culling's
/// clusters, or, not culled and one of @p own, by the clusters laid out for its rays.
bool drawn_by_cluster(const IBatch& batch, const vector<const IBatch*>& own)
{
    InstanceCullInfo info{};
    if (batch.get_instance_cull(info)) {
        return info.cluster_count != 0;
    }
    return std::find(own.begin(), own.end(), &batch) != own.end() && batch.get_ray_cull(info) && info.cluster_count != 0;
}

/// Where the fragments of @p batch, drawn by cluster or not, take their triangle from
/// (VELK_VISIBILITY_PRIMITIVE): 1 three corners a triangle (a list without indices, as every
/// cluster draw is), 2 one a triangle (a strip without indices), 0 gl_PrimitiveID (a draw with
/// indices, or a vertex shader @p vsrc not made from the element vertex body, which alone passes
/// its corner on and marks itself with VELK_PASSES_CORNER).
uint8_t triangle_source(const IBatch& batch, bool by_cluster, string_view vsrc)
{
    if (vsrc.find(string_view("VELK_PASSES_CORNER")) == string_view::npos) return 0u;
    if (by_cluster) return 1u;
    const auto primitive = batch.primitive();
    if (!primitive || primitive->get_index_count() != 0) return 0u;
    return primitive->get_topology() == MeshTopology::TriangleStrip ? 2u : 1u;
}

/// The define that picks @p source (triangle_source) in velk.glsl, or none for gl_PrimitiveID.
string_view triangle_define(uint8_t source)
{
    return source == 1u ? string_view("#define VELK_LIST_TRIANGLE 1\n")
         : source == 2u ? string_view("#define VELK_STRIP_TRIANGLE 1\n")
                        : string_view{};
}

/// @p shader with @p define said after its #version line.
string with_define(string_view shader, string_view define)
{
    string out;
    const size_t version = shader.find(string_view("#version"));
    const size_t line_end = version != string_view::npos ? shader.find('\n', version) : string_view::npos;
    if (define.empty() || line_end == string_view::npos) {
        out.append(shader);
        return out;
    }
    out.append(string_view(shader.data(), line_end + 1));
    out.append(define);
    out.append(string_view(shader.data() + line_end + 1, shader.size() - line_end - 1));
    return out;
}

/// The pipeline writing a batch's pixels to the visibility buffer. Only a material with an
/// eval has a vertex shader that writes the varyings the fragment reads. Everything shares
/// one fragment shader but what is cut out, by its visual or its material's alpha.
IGpuPipeline::Ptr resolve_or_compile_visibility(IRenderContext& ctx, const IBatch& batch, const vector<const IBatch*>& own)
{
    auto material_ptr = batch.material();
    auto shader_source_ptr = batch.shader_source();
    auto* mat = material_ptr ? interface_cast<IMaterial>(material_ptr.get()) : nullptr;
    auto* src = material_ptr ? interface_cast<IShaderSource>(material_ptr.get()) : nullptr;
    string_view eval_src;
    string_view eval_fn;
    string_view vsrc;
    if (mat && src) {
        eval_src = src->get_source(shader_role::kEval);
        eval_fn = src->get_fn_name(shader_role::kEval);
    }
    if (!eval_src.empty()) {
        vsrc = src->get_source(shader_role::kVertex);
    }
    if (vsrc.empty()) {
        vsrc = ext::element_vertex_src;
    }
    // The GPU check of what the vertex shader reads (VELK_VERTEX_CHECK in velk.glsl), where
    // vertex shaders can write buffers: said after the #version line.
    auto backend = ctx.backend();
    string checked_vsrc;
    if (gpu_check_from_env() && backend && backend->supports_vertex_stores()) {
        const size_t version = vsrc.find(string_view("#version"));
        const size_t line_end = version != string_view::npos ? vsrc.find('\n', version) : string_view::npos;
        if (line_end != string_view::npos) {
            checked_vsrc.append(string_view(vsrc.data(), line_end + 1));
            checked_vsrc.append(string_view("#define VELK_VERTEX_CHECK 1\n"));
            checked_vsrc.append(string_view(vsrc.data() + line_end + 1, vsrc.size() - line_end - 1));
            vsrc = string_view(checked_vsrc);
        }
    }
    const string_view discard_src =
        shader_source_ptr ? shader_source_ptr->get_source(shader_role::kDiscard) : string_view{};
    // VELK_VISIBILITY_NO_MASK=1: a material cut out by its alpha is drawn whole, without its eval,
    // to tell a fault in the masked fragment path from others.
    const char* no_mask = std::getenv("VELK_VISIBILITY_NO_MASK");
    const float threshold = !(no_mask && no_mask[0] == '1') && !eval_src.empty() && !eval_fn.empty()
                                ? mat->get_discard_threshold()
                                : 0.f;

    const uint8_t source = triangle_source(batch, drawn_by_cluster(batch, own), vsrc);

    PipelineOptions po = batch.pipeline_options();
    po.blend_mode = BlendMode::Opaque;
    PipelineContentHasher hasher(kVisibilityContentTag);
    hasher.str(vsrc);
    hasher.str(discard_src);
    hasher.f32(threshold);
    hasher.byte(source);
    if (threshold > 0.f) {
        hasher.str(eval_src);
        hasher.str(eval_fn);
    }
    hasher.options(po);
    const uint64_t key = hasher.key();

    const auto formats = array_view<const PixelFormat>(kVisibilityFormats, kVisibilityAttachments);
    PipelineCacheKey cache_key{key, kVisibilityFormats[0], DepthFormat::Default, pipeline_target_layout(formats)};
    if (auto pipeline = ctx.pipelines().find(cache_key)) {
        return pipeline;
    }

    string composed;
    if (threshold > 0.f) {
        composed = compose_eval_fragment(visibility_masked_fragment_template, eval_src, eval_fn, threshold);
    } else {
        composed.append(discard_src.empty() ? visibility_fragment_src : visibility_discard_fragment_src);
    }
    if (threshold > 0.f && discard_src.empty()) {
        composed.append(string_view("void velk_visual_discard() {}\n", 30));
    } else {
        composed.append(discard_src);
    }
    // Where its triangle comes from (VELK_VISIBILITY_PRIMITIVE), see triangle_source; or nowhere,
    // with VELK_VISIBILITY_NO_PRIMITIVE_ID=1.
    const char* no_id = std::getenv("VELK_VISIBILITY_NO_PRIMITIVE_ID");
    const string_view define = source != 0u ? triangle_define(source)
                             : (no_id && no_id[0] == '1') ? string_view("#define VELK_NO_PRIMITIVE_ID 1\n")
                                                          : string_view{};
    composed = with_define(string_view(composed), define);
    // The culling's trace notes fragments where fragment shaders can write buffers
    // (VELK_TRACE_FRAGMENT_GLSL), and the GPU check what they read (VELK_FRAGMENT_CHECK): said
    // after the #version line.
    if (backend && backend->supports_fragment_stores()) {
        const size_t version = composed.find(string_view("#version"));
        const size_t line_end = version != string::npos ? composed.find('\n', version) : string::npos;
        if (line_end != string::npos) {
            string with;
            with.append(string_view(composed.data(), line_end + 1));
            with.append(string_view("#define VELK_FRAGMENT_STORES 1\n"));
            if (gpu_check_from_env()) {
                with.append(string_view("#define VELK_FRAGMENT_CHECK 1\n"));
            }
            with.append(string_view(composed.data() + line_end + 1, composed.size() - line_end - 1));
            composed = std::move(with);
        }
    }
    auto compiled = ctx.pipelines().compile_dynamic(string_view(composed), vsrc, key, formats, DepthFormat::Default, po);
    // VELK_DRAW_MARKERS=1: which kind of visibility pipeline each is, for the draw a lost device names.
    if (const char* marks = std::getenv("VELK_DRAW_MARKERS"); marks && marks[0] == '1') {
        VELK_LOG(I, "draw markers: visibility pipeline %p: %s", static_cast<const void*>(compiled.get()),
                 threshold > 0.f ? "masked" : (discard_src.empty() ? "plain" : "discard"));
        VELK_LOG(I, "draw markers: visibility pipeline %p takes its triangle from %s", static_cast<const void*>(compiled.get()),
                 source == 1u ? "corners, three a triangle" : source == 2u ? "corners, a strip" : "gl_PrimitiveID");
    }
    return compiled;
}

/// The pipeline the claim's pass over blended surfaces (light_claim_blended_src) draws a blended
/// batch with: its vertices as its own pass has them, no colour, tested against the visibility
/// buffer's depth without writing it.
IGpuPipeline::Ptr resolve_or_compile_blended_claim(IRenderContext& ctx, const IBatch& batch,
                                                   const vector<const IBatch*>& own)
{
    constexpr uint64_t kBlendedClaimContentTag = 0x426c6e64'436c6d73ULL; // "BlndClms"
    auto material_ptr = batch.material();
    auto* src = material_ptr ? interface_cast<IShaderSource>(material_ptr.get()) : nullptr;
    string_view vsrc = src ? src->get_source(shader_role::kVertex) : string_view{};
    if (vsrc.empty()) {
        vsrc = ext::element_vertex_src;
    }
    const uint8_t source = triangle_source(batch, drawn_by_cluster(batch, own), vsrc);
    PipelineOptions po = batch.pipeline_options();
    po.blend_mode = BlendMode::Opaque;
    po.depth_write = false;
    PipelineContentHasher hasher(kBlendedClaimContentTag);
    hasher.str(vsrc);
    hasher.byte(source);
    hasher.options(po);
    const uint64_t key = hasher.key();

    const auto formats = array_view<const PixelFormat>();
    PipelineCacheKey cache_key{key, PixelFormat::RGBA8, DepthFormat::Default, pipeline_target_layout(formats)};
    if (auto pipeline = ctx.pipelines().find(cache_key)) {
        return pipeline;
    }
    const string fragment = with_define(light_claim_blended_src, triangle_define(source));
    return ctx.pipelines().compile_dynamic(string_view(fragment), vsrc, key, formats, DepthFormat::Default, po);
}

} // namespace

namespace {

// CPU mirror of the deferred lighting push-constant block
// (`layout(push_constant) PC` in deferred_compute_prelude_src).
VELK_GPU_STRUCT DeferredComputePushC {
    uint32_t globals_base;     // FrameGlobals arena index, GLSL pc.globals_base
    uint32_t spare0;
    float    cam_pos[4];
    uint32_t output_image_id;
    uint32_t albedo_tex_id;
    uint32_t normal_tex_id;
    uint32_t worldpos_tex_id;
    uint32_t material_tex_id;
    uint32_t emissive_tex_id;
    uint32_t width;
    uint32_t height;
    uint32_t light_count;
    uint32_t env_texture_id;
    uint32_t cells_header;     // word of the light header in the culling arena
    uint32_t ltc_matrix_id;    // LTC transform table; 0 = area specular off
    uint32_t lights_base;      // light array index (set = 1 slot 5)
    uint32_t ltc_magnitude_id; // LTC energy / Fresnel table
    float    env_params[2];    // x = intensity, y = rotation_rad (inline)
    uint32_t spare6;
    uint32_t spare1;
    uint32_t mode;             // what a pass is to do, for passes that do more than one thing
    uint32_t spare3;
    uint32_t spare4;
    uint32_t spare2;
    uint32_t spare5;
};
static_assert(sizeof(DeferredComputePushC) == 128, "Deferred compute PushC layout mismatch");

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

// Diagnostic: shows the visibility buffer instead of the image. See visibility_debug_compute_src.
uint32_t visibility_debug_mode() { return env_uint("VELK_VISIBILITY_DEBUG", 1, static_cast<uint32_t>(DebugView::Light)); }

// Diagnostic: the frame VELK_VISIBILITY_DEBUG starts at, so that a run is lit and settled
// before it. 0 when not set: from the first frame.
uint32_t visibility_debug_from() { return env_uint("VELK_VISIBILITY_DEBUG_FROM", 1, 1000000000); }

// Diagnostic: the cut-off for clusters drawn in compute, in pixels, in place of the camera's
// tiny_cluster_pixels. 0 when not set.
uint32_t tiny_pixels_override() { return env_uint("VELK_TINY_PIXELS", 1, 64); }


// A development aid: VELK_TINY_TWO_PASS=1 draws clusters in compute in two dispatches even
// where the device has 64-bit buffer atomics, to see that path run.
bool tiny_one_pass(FrameContext& ctx)
{
    return ctx.backend && ctx.backend->supports_buffer_int64_atomics() && env_uint("VELK_TINY_TWO_PASS", 1, 1) == 0;
}

uint32_t float_bits(float f)
{
    uint32_t bits = 0;
    std::memcpy(&bits, &f, sizeof(bits));
    return bits;
}

// Render test measurements, while VELK_TEST_DIAGNOSTICS is set.
bool test_diagnostics_enabled() { return std::getenv("VELK_TEST_DIAGNOSTICS") != nullptr; }

// Diagnostic: draws everything the frustum holds, to compare with occlusion culling.
bool no_occlusion_culling() { return env_uint("VELK_NO_OCCLUSION", 1, 1) != 0u; }

// The node light snapshots while VELK_QUAD_REBUILD is set (light_node_snapshot_src): two words
// the CPU writes each frame, the frame's tag and its ring slot, then the ring of kNodeSnapSlots
// snapshots, each its tag, the partitions recorded and three words for each of kNodeSnapRoom
// partitions (the generation seen, the tree's nodes, the entries set).
constexpr uint32_t kNodeSnapSlots = DeferredPath::ViewState::kNodeSnapshotSlots;
constexpr uint32_t kNodeSnapRoom = 64;
constexpr uint32_t kNodeSnapSlotWords = 2u + 3u * kNodeSnapRoom;
constexpr uint32_t kNodeSnapWords = 2u + kNodeSnapSlots * kNodeSnapSlotWords;

// The soft shadows' words (VELK_SHADOW_SOFT_GLSL): a header of kShadowHeaderWords, whose words are
// the pixels a row, the rows, the softening's dispatch (three words from kShadowArgs), the tiles
// listed, the tiles listed to ray (6), the last frame's count of them as the tiles found it
// (kShadowRayLogged) and the rays' dispatch (three words from 8); kShadowLights words (and with
// VELK_SHADOW_KEY the surface key) and one more a pixel; and three words a tile of kShadowTile by
// kShadowTile pixels, its edge flags, the list of tiles to soften and the list of tiles to ray.
constexpr uint32_t kShadowHeaderWords = 12;
constexpr uint32_t kShadowArgs = 2;
constexpr uint32_t kShadowRayLogged = 7;
constexpr uint32_t kShadowRayArgs = 8;
constexpr uint32_t kShadowLights = 4;
constexpr uint32_t kShadowTile = 8;
// VELK_SHADOW_KEY=1 (debug, opt in): the soft shadows keep a surface key a pixel, which the
// softening tests its taps with in place of their two fetches (velk_shadow_key_alike), so a pixel
// has kShadowLights + 1 words. counts: also how the softening decided its taps' tests, added up
// in the debug arena and logged every kShadowKeyLogFrames frames: by the key, for a FETCH key, for
// a normal in the band, for a position in the band. 0 off, 1 the key, 2 the key and the counts.
constexpr uint32_t kShadowKeyCounts = 4;
constexpr uint64_t kShadowKeyLogFrames = 60;
// VELK_DIRECT_RAYS=1 (debug, direct_rays.glsl): one shadow ray per 4x4 pixel block, only counted,
// in a pass of its own. Its counts: kDirectRaySlots slots of kDirectRaySlotWords words, the frame
// then kDirectRayCounts counts, frame F's in slot F % kDirectRaySlots.
constexpr uint32_t kDirectRaySlots = 8;
constexpr uint32_t kDirectRaySlotWords = 16;
constexpr uint32_t kDirectRayCounts = 8;
// In a frame's slot, the transparent fragments' rays and lit fragments, of one pixel in 16
// (transparent_lit_main.glsl, VELK_TRANSPARENT_DIRECT_RAYS).
constexpr uint32_t kDirectRayTransparentRays = 12;
// In a frame's slot, the lighting's pixels the probes are not sure of and those a probe cell stood
// in for, of one pixel in 16 (deferred_lighting_main.glsl, VELK_LIGHTING_DIRECT_RAYS).
constexpr uint32_t kDirectRayStandIns = 14;
// Its words in the light arena (VELK_DIRECT_LIGHT_GLSL): a block's, then a pixel's in a history.
constexpr uint32_t kDirectBlockWords = 3;
constexpr uint32_t kDirectPixelWords = 4;
bool direct_rays_enabled()
{
    const char* on = std::getenv("VELK_DIRECT_RAYS");
    return on && on[0] == '1';
}
// The probes' and reflections' pipeline key bit for VELK_PROBE_DIRECT_RAYS.
constexpr uint64_t kProbeDirectRaysVariant = 0x4452'5052'0000'0001ULL;
// VELK_DIRECT_TRACE=x,y[;x,y] (debug, with VELK_DIRECT_RAYS=1): what the direct light's filter read
// and found at up to two pixels, logged each frame (direct_filter.glsl, VELK_TRACE_WORDS words a
// pixel, in the counts' frame slots). The pixels as x | y << 16, 0xFFFFFFFF for none.
constexpr uint32_t kDirectTraceWords = 176;
constexpr uint32_t kDirectTracePixels = 2;
bool direct_trace_pixels(uint32_t (&pixels)[kDirectTracePixels])
{
    pixels[0] = pixels[1] = 0xFFFFFFFFu;
    const char* at = std::getenv("VELK_DIRECT_TRACE");
    if (!at || !direct_rays_enabled()) return false;
    unsigned x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    const int read = std::sscanf(at, "%u,%u;%u,%u", &x0, &y0, &x1, &y1);
    if (read >= 2) pixels[0] = x0 | (y0 << 16);
    if (read >= 4) pixels[1] = x1 | (y1 << 16);
    return read >= 2;
}
uint32_t shadow_key_mode()
{
    const char* mode = std::getenv("VELK_SHADOW_KEY");
    if (!mode) return 0u;
    if (std::strcmp(mode, "1") == 0) return 1u;
    if (std::strcmp(mode, "counts") == 0) return 2u;
    return 0u;
}
// The define the passes that include VELK_SHADOW_SOFT_GLSL take with the key (`on`), and the bit
// their pipeline tags take for it.
const char* shadow_key_defines(uint32_t on)
{
    return on != 0u ? "#define VELK_SHADOW_KEY\n" : "";
}
uint64_t shadow_key_tag(uint32_t on)
{
    return on != 0u ? 1ull << 52 : 0ull;
}

// Composes a deferred-family compute pipeline: the shared prelude
// (deferred_compute_prelude_src) + the given main() + the intersect_shape
// and velk_eval_shadow switches built from the frame's snippet set. Shaders
// composed this way differ only by `main_src` + `variant_tag` (the tag keeps
// their weak-cache entries distinct).
IGpuPipeline::Ptr compose_deferred_compute_pipeline(FrameContext& ctx,
                                                    string_view main_src,
                                                    uint64_t variant_tag,
                                                    bool with_area_lights = false,
                                                    uint32_t cells = 0,
                                                    string_view main_tail = {})
{
    // `main_tail` follows `main_src`, for a main past what one string literal may hold.
    // `cells` 5 builds the shader with the light grid's code, for the points of light
    // (light_grid_src); 0 without it.
    if (!ctx.render_ctx || !ctx.snippets) return {};

    const auto& intersect_ids = ctx.snippets->frame_intersects();
    const auto& intersect_info_by_id = ctx.snippets->intersect_info_by_id();
    const auto& shadow_tech_ids = ctx.snippets->frame_shadow_techs();
    const auto& shadow_tech_info = ctx.snippets->shadow_tech_info_by_id();

    constexpr uint64_t kFnvBasis = 0xcbf29ce484222325ULL;
    constexpr uint64_t kFnvPrime = 0x100000001b3ULL;
    constexpr uint64_t kDeferredTag = 0x44665232'44666572ULL;
    constexpr uint64_t kShadowTag = 0x53686477'54656368ULL;
    uint64_t key = kFnvBasis ^ kDeferredTag;
    key = (key ^ variant_tag) * kFnvPrime;
    for (auto id : intersect_ids) {
        key = (key ^ static_cast<uint64_t>(id)) * kFnvPrime;
    }
    key = (key ^ kShadowTag) * kFnvPrime;
    for (auto id : shadow_tech_ids) {
        key = (key ^ static_cast<uint64_t>(id)) * kFnvPrime;
    }
    // Distinct variants: the two differ in source, so they must not share a
    // cache entry.
    key = (key ^ (with_area_lights ? 0x41726561ULL : 0x4e6f6e65ULL)) * kFnvPrime;
    key = (key ^ (0x43656c6cULL + cells)) * kFnvPrime;
    key |= 0x4000000000000000ULL;

    // The weak pipeline cache is the source of truth: if the pipeline for
    // this snippet combo is still alive (held by a live pass), reuse it;
    // otherwise compose + compile a fresh one.
    if (auto p = ctx.render_ctx->pipelines().find(
            PipelineCacheKey{key, PixelFormat::RGBA8, DepthFormat::None, 0})) {
        return p;
    }

    // Its users are the light passes (lighting, changes, trace, soft shadows), which write the
    // light arena.
    string src = with_defines(deferred_compute_prelude_src, "#define VELK_LIGHT_WRITE\n");
    // The analytic area-light path is compiled in only for views that have an
    // area light. It never executes elsewhere, but its polygon arrays claim
    // registers in every branch the compiler must allocate for, and the lost
    // occupancy is paid by the whole pass: including it unconditionally cost
    // bistro (which has no area lights) roughly 3x on deferred.lighting.
    src += with_area_lights ? deferred_area_light_src : deferred_area_light_stub_src;
    if (cells == 5) {
        src += light_grid_src;
    }
    src += main_src;
    src += main_tail;
    for (auto id : intersect_ids) {
        if (id < 3 || id - 3 >= intersect_info_by_id.size()) continue;
        const auto& ii = intersect_info_by_id[id - 3];
        src += string_view("#include \"", 10);
        src += ii.include_name;
        src += string_view("\"\n", 2);
    }

    auto append_literal = [&src](const char* s) {
        src += string_view(s, std::strlen(s));
    };

    append_literal("bool intersect_shape(Ray ray, RtShape shape, out RayHit hit) {\n");
    append_literal("    switch (shape.shape_kind) {\n");
    append_literal("        case 1u: return intersect_cube(ray, shape, hit);\n");
    append_literal("        case 2u: return intersect_sphere(ray, shape, hit);\n");
    char buf[128];
    for (auto id : intersect_ids) {
        if (id < 3 || id - 3 >= intersect_info_by_id.size()) continue;
        const auto& ii = intersect_info_by_id[id - 3];
        int n = std::snprintf(buf, sizeof(buf), "        case %uu: return ", id);
        if (n > 0) src += string_view(static_cast<const char*>(buf), static_cast<size_t>(n));
        src += ii.fn_name;
        append_literal("(ray, shape, hit);\n");
    }
    append_literal("        default: return intersect_rect(ray, shape, hit);\n");
    append_literal("    }\n");
    append_literal("}\n");

    for (auto id : shadow_tech_ids) {
        if (id == 0 || id > shadow_tech_info.size()) continue;
        const auto& ti = shadow_tech_info[id - 1];
        src += string_view("#include \"", 10);
        src += ti.include_name;
        src += string_view("\"\n", 2);
    }

    append_literal("float velk_eval_shadow(uint tech_id, uint light_idx, vec3 world_pos, vec3 world_normal) {\n");
    append_literal("    switch (tech_id) {\n");
    for (auto id : shadow_tech_ids) {
        if (id == 0 || id > shadow_tech_info.size()) continue;
        const auto& ti = shadow_tech_info[id - 1];
        int n = std::snprintf(buf, sizeof(buf), "        case %uu: return ", id);
        if (n > 0) {
            src += string_view(static_cast<const char*>(buf), static_cast<size_t>(n));
        }
        src += ti.fn_name;
        append_literal("(light_idx, world_pos, world_normal);\n");
    }
    append_literal("        default: return 1.0;\n");
    append_literal("    }\n");
    append_literal("}\n");

    return ctx.render_ctx->pipelines().compile_compute(string_view(src), key);
}

} // namespace

IGpuPipeline::Ptr DeferredPath::ensure_pipeline(FrameContext& ctx, bool with_area_lights, bool reads, bool maps)
{
    // While VELK_LIGHT_READ names pixels, the lighting that also counts the pixels' lights still
    // waiting for their points' rays (VELK_LIGHT_CODES, the debug block's PENDING); with a moving
    // light's shadow map this frame, the lighting that reads it (VELK_LIGHT_MAPS); otherwise none of
    // either is built in.
    // VELK_NO_INDIRECT_STAND_IN=1: the probes' indirect light as they have it where they are not
    // sure, without the record's kept value, to tell what the stand-in shows from the rest.
    const char* no_stand_in_env = std::getenv("VELK_NO_INDIRECT_STAND_IN");
    const bool no_stand_in = no_stand_in_env && no_stand_in_env[0] == '1';
    string head;
    if (reads) head.append(string_view("#define VELK_LIGHT_CODES\n"));
    if (maps) head.append(string_view("#define VELK_LIGHT_MAPS\n"));
    if (no_stand_in) head.append(string_view("#define VELK_NO_INDIRECT_STAND_IN\n"));
    // The soft shadows' layout with VELK_SHADOW_KEY, which the lighting reads (velk_shadow_apply).
    const uint32_t key_mode = shadow_key_mode() != 0u ? 1u : 0u;
    if (key_mode) head.append(string_view(shadow_key_defines(key_mode), std::strlen(shadow_key_defines(key_mode))));
    // VELK_LIGHTING_TERM=direct, indirect or reflect: that term of the lighting alone.
    const char* term = std::getenv("VELK_LIGHTING_TERM");
    const uint64_t term_tag = !term ? 0ull : term[0] == 'd' ? 1ull : term[0] == 'i' ? 2ull : term[0] == 'r' ? 3ull : 0ull;
    if (term_tag == 1ull) head.append(string_view("#define VELK_LIGHTING_TERM_DIRECT\n"));
    if (term_tag == 2ull) head.append(string_view("#define VELK_LIGHTING_TERM_INDIRECT\n"));
    if (term_tag == 3ull) head.append(string_view("#define VELK_LIGHTING_TERM_REFLECT\n"));
    // VELK_LIGHTING_SKIP=probes, transmission, direct, maps, env, points, record or walk (debug):
    // that part of the lighting left out, to tell what it costs; points: the lights evaluated in
    // the slots the points would fill, without reading the points; record: the points read up to
    // the pixel's record's light only; walk: up to the way down its pieces, not its points.
    const char* skip = std::getenv("VELK_LIGHTING_SKIP");
    const string_view skip_name = skip ? string_view(skip, std::strlen(skip)) : string_view{};
    const uint64_t skip_tag = skip_name == string_view("probes")         ? 1ull
                            : skip_name == string_view("transmission") ? 2ull
                            : skip_name == string_view("direct")       ? 3ull
                            : skip_name == string_view("maps")         ? 4ull
                            : skip_name == string_view("env")          ? 5ull
                            : skip_name == string_view("points")       ? 6ull
                            : skip_name == string_view("record")       ? 7ull
                            : skip_name == string_view("walk")         ? 8ull
                                                                       : 0ull;
    if (skip_tag == 1ull) head.append(string_view("#define VELK_LIGHTING_SKIP_PROBES\n"));
    if (skip_tag == 2ull) head.append(string_view("#define VELK_LIGHTING_SKIP_TRANSMISSION\n"));
    if (skip_tag == 3ull) head.append(string_view("#define VELK_LIGHTING_SKIP_DIRECT\n"));
    if (skip_tag == 4ull) head.append(string_view("#define VELK_LIGHTING_SKIP_MAPS\n"));
    if (skip_tag == 5ull) head.append(string_view("#define VELK_LIGHTING_SKIP_ENV\n"));
    if (skip_tag == 6ull) head.append(string_view("#define VELK_LIGHTING_SKIP_POINTS\n"));
    if (skip_tag == 7ull) head.append(string_view("#define VELK_LIGHTING_SKIP_RECORD\n"));
    if (skip_tag == 8ull) head.append(string_view("#define VELK_LIGHTING_SKIP_WALK\n"));
    // VELK_LIGHT_RECEIVERS=1 (debug): the lit pixels counted by what they read and their
    // receiver's size on screen (the light pool's debug block).
    const bool receivers = light_receivers();
    if (receivers) head.append(string_view("#define VELK_LIGHT_RECEIVERS\n"));
    // VELK_DIRECT_RAYS=1 (debug): the direct light from the blocks' rays (direct_filter.glsl).
    const bool direct_rays = direct_rays_enabled();
    if (direct_rays) head.append(string_view("#define VELK_LIGHTING_DIRECT_RAYS\n"));
    if (head.empty()) return compose_deferred_compute_pipeline(ctx, deferred_lighting_main_src, 0ull, with_area_lights, 5u);
    const uint64_t tag = (reads ? 0x4c52'4541'4400'0001ULL : 0ull) ^ (maps ? kLightMapsVariant : 0ull)
                       ^ (no_stand_in ? 0x4e53'5449'4e00'0001ULL : 0ull) ^ (term_tag << 40) ^ (skip_tag << 44)
                       ^ shadow_key_tag(key_mode) ^ (receivers ? 0x5245'4356'0000'0001ULL : 0ull)
                       ^ (direct_rays ? 0x4452'4159'0000'0001ULL : 0ull);
    return compose_deferred_compute_pipeline(ctx, string_view(head), tag, with_area_lights, 5u, deferred_lighting_main_src);
}

namespace {

// The words of the light header, whose word 18 is where the light grid is and word 19 the moving
// lights' map table (kLightHeaderMapTable). See CELLS_HEADER.
constexpr uint32_t kLightHeaderWords = 20;
// The most grid cubes a light is listed in, as 4 a side; a light that reaches further is
// listed everywhere. See VELK_LIGHT_GRID_GLSL.
constexpr int32_t kGridSpan = 4;
// How often the counters are printed, in frames.
constexpr uint64_t kCellStatFrames = 60;

// Mirror the tile grid and layout in test_diagnostics_compute_src. A slot is one frame's words.
constexpr uint32_t kTestTilesX = 16;
constexpr uint32_t kTestTilesY = 9;
constexpr uint32_t kTestWords = 10 + kTestTilesX * kTestTilesY * 2;
constexpr uint32_t kTestSlots = 16;
// How many frames back a slot is read, so that no frame still in flight is writing it.
constexpr uint64_t kTestReadBehind = 8;

// CPU mirror of the RT push-constant block (RtRoot in rt_path.cpp), for passes composed by
// compose_rt_compute, such as the light probes pass.
// A pass's name for the GPU timer: `other` in a view chosen as another camera, so that the
// two views' times are told apart. Both static.
const char* view_pass_name(bool chosen_by_other, const char* own, const char* other)
{
    return chosen_by_other ? other : own;
}

VELK_GPU_STRUCT RtPushC {
    uint32_t shapes_base;
    uint32_t globals_base;
    uint32_t light_count;
    uint32_t lights_base;
    float    env_params[2];
    uint32_t extras[4];        // what the pass's main() takes
    uint32_t env[4];           // x = env material, y = env texture
    uint32_t more[4];          // what the pass's main() takes past extras
};

} // namespace

namespace {

// The light arena (IRenderBackend::kGlobalLight), which the light owns.
IGpuArena::Ptr light_arena(FrameContext& ctx)
{
    return ctx.resources ? ctx.resources->shared_arena(IRenderBackend::kGlobalLight, "light", sizeof(uint32_t)) : nullptr;
}

// A grid cube's bucket, before masking to the buckets there are. Mirrors velk_light_grid_hash.
uint32_t light_grid_hash(int32_t x, int32_t y, int32_t z)
{
    uint32_t h = (static_cast<uint32_t>(x) * 0x8da6b343u) ^ (static_cast<uint32_t>(y) * 0xd8163841u)
               ^ (static_cast<uint32_t>(z) * 0xcb1ab31fu);
    h ^= h >> 16; h *= 0x7feb352du;
    h ^= h >> 15; h *= 0x846ca68bu;
    h ^= h >> 16;
    return h;
}

} // namespace

void DeferredPath::build_light_grid(ViewState& vs, const RenderView& render_view, FrameContext& ctx)
{
    auto arena = light_arena(ctx);
    if (!arena) return;
    const auto& lights = render_view.lights;
    const auto ranged = [](const GpuLight& l) {
        return l.flags[0] == static_cast<uint32_t>(LightType::Point) || l.flags[0] == static_cast<uint32_t>(LightType::Spot);
    };
    // The cubes are as large as the middle one of the point and spot lights' ranges, up to a
    // power of two, so that most of those are listed in at most two cubes a side.
    vector<float> ranges;
    for (const auto& l : lights) {
        if (ranged(l)) ranges.push_back(std::max(l.params[0], 1e-3f));
    }
    float size = 1.f;
    if (!ranges.empty()) {
        float* middle = ranges.begin() + ranges.size() / 2;
        std::nth_element(ranges.begin(), middle, ranges.end());
        size = std::exp2(std::ceil(std::log2(*middle)));
    }
    // Each light in the cubes its range's box covers; one without a range, or reaching
    // further than kGridSpan cubes a side, everywhere.
    const auto cubes = [&](const GpuLight& l, int32_t lo[3], int32_t hi[3]) {
        bool fits = ranged(l);
        for (int k = 0; fits && k < 3; ++k) {
            lo[k] = static_cast<int32_t>(std::floor((l.position[k] - l.params[0]) / size));
            hi[k] = static_cast<int32_t>(std::floor((l.position[k] + l.params[0]) / size));
            fits = hi[k] - lo[k] < kGridSpan;
        }
        return fits;
    };
    vector<uint32_t> everywhere;
    size_t listings = 0;
    for (uint32_t i = 0; i < lights.size(); ++i) {
        int32_t lo[3];
        int32_t hi[3];
        if (!cubes(lights[i], lo, hi)) {
            everywhere.push_back(i);
            continue;
        }
        listings += size_t(hi[0] - lo[0] + 1) * size_t(hi[1] - lo[1] + 1) * size_t(hi[2] - lo[2] + 1);
    }
    uint32_t buckets = 1;
    while (buckets < listings) buckets <<= 1;
    // Each listing as its bucket in the high half and its light in the low, sorted by bucket.
    vector<uint64_t> listed;
    for (uint32_t i = 0; i < lights.size(); ++i) {
        int32_t lo[3];
        int32_t hi[3];
        if (!cubes(lights[i], lo, hi)) continue;
        for (int32_t z = lo[2]; z <= hi[2]; ++z) {
            for (int32_t y = lo[1]; y <= hi[1]; ++y) {
                for (int32_t x = lo[0]; x <= hi[0]; ++x) {
                    const uint64_t bucket = light_grid_hash(x, y, z) & (buckets - 1u);
                    listed.push_back((bucket << 32) | i);
                }
            }
        }
    }
    std::sort(listed.begin(), listed.end());
    // Two cubes of one light can share a bucket: listed once.
    size_t kept = 0;
    for (size_t k = 0; k < listed.size(); ++k) {
        if (kept == 0 || listed[k] != listed[kept - 1]) listed[kept++] = listed[k];
    }
    vector<uint32_t> words;
    const size_t at_buckets = 4 + everywhere.size();
    const size_t at_lights = at_buckets + size_t(buckets) * 2;
    words.resize(at_lights + kept, 0u);
    words[0] = buckets;
    words[1] = float_bits(size);
    words[2] = static_cast<uint32_t>(everywhere.size());
    for (size_t k = 0; k < everywhere.size(); ++k) words[4 + k] = everywhere[k];
    for (size_t k = 0; k < kept; ++k) {
        const auto bucket = static_cast<uint32_t>(listed[k] >> 32);
        uint32_t* entry = words.data() + at_buckets + size_t(bucket) * 2;
        if (entry[1] == 0) entry[0] = static_cast<uint32_t>(at_lights + k);
        ++entry[1];
        words[at_lights + k] = static_cast<uint32_t>(listed[k] & 0xFFFFFFFFu);
    }
    const uint64_t bytes = uint64_t(words.size()) * sizeof(uint32_t);
    if (!vs.light_grid.valid() || vs.light_grid.size() < bytes) vs.light_grid = arena->alloc(bytes);
    if (vs.light_grid.valid()) arena->update_at(vs.light_grid.offset(), words.data(), bytes);
    // Where the grid is, word 18 of the light header (CELLS_HEADER in the shaders).
    if (!vs.light_header.valid()) {
        vs.light_header = arena->alloc(uint64_t(kLightHeaderWords) * sizeof(uint32_t));
    }
    if (vs.light_header.valid()) {
        const uint32_t grid = vs.light_grid.valid() ? static_cast<uint32_t>(vs.light_grid.offset() / sizeof(uint32_t)) : 0xFFFFFFFFu;
        arena->update_at(vs.light_header.offset() + 18u * sizeof(uint32_t), &grid, sizeof(grid));
        const uint32_t maps = vs.light_map_table.valid() ? static_cast<uint32_t>(vs.light_map_table.offset() / sizeof(uint32_t)) : kCullNoSlot;
        arena->update_at(vs.light_header.offset() + kLightHeaderMapTable * sizeof(uint32_t), &maps, sizeof(maps));
    }
}

void DeferredPath::ensure_shadow_soft(ViewState& vs, const RenderView& render_view, FrameContext& ctx, uvec2 size)
{
    bool sized = false;
    for (size_t i = 0; i < render_view.lights.size() && !sized; ++i) {
        const GpuLight& l = render_view.lights[i];
        sized = l.flags[0] <= static_cast<uint32_t>(LightType::Area) && l.params[3] > 0.f;
    }
    if (!sized || (vs.shadow_soft.valid() && vs.shadow_soft_size == size)) return;
    auto arena = light_arena(ctx);
    if (!arena) return;
    const uint32_t tiles_x = (size.x + kShadowTile - 1u) / kShadowTile;
    const uint32_t tiles_y = (size.y + kShadowTile - 1u) / kShadowTile;
    const uint64_t pixels = uint64_t(size.x) * size.y;
    const uint64_t tiles = uint64_t(tiles_x) * tiles_y;
    const uint32_t pixel_words = kShadowLights + (shadow_key_mode() != 0u ? 1u : 0u);
    vs.shadow_soft = arena->alloc((kShadowHeaderWords + pixels * (pixel_words + 1u) + 3u * tiles) * sizeof(uint32_t));
    vs.shadow_soft_size = size;
    if (vs.shadow_soft.valid()) {
        const uint32_t header[kShadowHeaderWords] = {size.x, size.y, 0u, 1u, 1u, 0u, 0u, 0u, 0u, 1u, 1u, 0u};
        arena->write_at(vs.shadow_soft.offset(), header, sizeof(header));
    }
}

void DeferredPath::ensure_arena_words(ViewState& vs, FrameContext& ctx, uvec2 size)
{
    if (test_diagnostics_enabled() && !vs.test_words.valid()) {
        if (auto debug = ctx.resources->shared_arena(IRenderBackend::kGlobalDebug, "debug", sizeof(uint32_t))) {
            vs.test_words = debug->alloc(uint64_t(kTestWords) * kTestSlots * sizeof(uint32_t));
        }
    }
    if (direct_rays_enabled() && !vs.direct_ray_counts.valid()) {
        if (auto debug = ctx.resources->shared_arena(IRenderBackend::kGlobalDebug, "debug", sizeof(uint32_t))) {
            vs.direct_ray_counts = debug->alloc(uint64_t(kDirectRaySlots) * kDirectRaySlotWords * sizeof(uint32_t));
            if (vs.direct_ray_counts.valid()) {
                const uint32_t zero[kDirectRaySlots * kDirectRaySlotWords] = {};
                debug->write_at(vs.direct_ray_counts.offset(), zero, sizeof(zero));
            }
        }
    }
    uint32_t trace_pixels[kDirectTracePixels];
    if (direct_trace_pixels(trace_pixels) && !vs.direct_trace_words.valid()) {
        if (auto debug = ctx.resources->shared_arena(IRenderBackend::kGlobalDebug, "debug", sizeof(uint32_t))) {
            vs.direct_trace_words = debug->alloc(uint64_t(kDirectRaySlots) * kDirectTracePixels * kDirectTraceWords * sizeof(uint32_t));
            if (vs.direct_trace_words.valid()) {
                const uint32_t zero[kDirectTracePixels * kDirectTraceWords] = {};
                for (uint32_t slot = 0; slot < kDirectRaySlots; ++slot) {
                    debug->write_at(vs.direct_trace_words.offset() + uint64_t(slot) * sizeof(zero), zero, sizeof(zero));
                }
            }
        }
    }
    // The blocks' words and two histories (VELK_DIRECT_LIGHT_GLSL), made again for a new size,
    // with no history.
    if (direct_rays_enabled() && (!vs.direct_words.valid() || vs.direct_size != size)) {
        if (auto arena = light_arena(ctx)) {
            const uint64_t blocks = uint64_t((size.x + 3u) / 4u) * ((size.y + 3u) / 4u);
            const uint64_t pixels = uint64_t(size.x) * size.y;
            vs.direct_words = arena->alloc((blocks * kDirectBlockWords + 2u * pixels * kDirectPixelWords) * sizeof(uint32_t));
            vs.direct_size = size;
            vs.direct_frames = 0;
        }
    }
    if (shadow_key_mode() == 2u && !vs.shadow_key_counts.valid()) {
        if (auto debug = ctx.resources->shared_arena(IRenderBackend::kGlobalDebug, "debug", sizeof(uint32_t))) {
            vs.shadow_key_counts = debug->alloc(kShadowKeyCounts * sizeof(uint32_t));
            if (vs.shadow_key_counts.valid()) {
                const uint32_t zero[kShadowKeyCounts] = {};
                debug->write_at(vs.shadow_key_counts.offset(), zero, sizeof(zero));
            }
        }
    }
    if (quad_rebuild_switch().on && !vs.node_snapshot.valid()) {
        if (auto debug = ctx.resources->shared_arena(IRenderBackend::kGlobalDebug, "debug", sizeof(uint32_t))) {
            vs.node_snapshot = debug->alloc(uint64_t(kNodeSnapWords) * sizeof(uint32_t));
            if (vs.node_snapshot.valid()) {
                vector<uint32_t> empty;
                empty.resize(kNodeSnapWords, 0u);
                // Slot kNodeSnapSlots names none until a frame names its own.
                empty[1] = kNodeSnapSlots;
                debug->write_at(vs.node_snapshot.offset(), empty.data(), empty.size() * sizeof(uint32_t));
            }
        }
    }
    auto arena = ctx.resources->shared_arena(IRenderBackend::kGlobalCulling, "culling", sizeof(uint32_t));
    auto light = light_arena(ctx);
    if (!arena || !light) return;
    if (!vs.light_changes.valid()) {
        vs.light_changes = light->alloc(uint64_t(kLightChangeHeaderWords + kLightChanges * kLightChangeWords) * sizeof(uint32_t));
    }
    // The screen probes' two stores and their ray store, a probe per kLightProbePixels square of
    // the G-buffer.
    const uint32_t probes = ((size.x + kLightProbePixels - 1u) / kLightProbePixels)
                          * ((size.y + kLightProbePixels - 1u) / kLightProbePixels);
    if (probes != vs.light_probe_count) {
        vs.light_probe_count = 0;
        ArenaRegion* stores[3] = {&vs.light_probes[0], &vs.light_probes[1], &vs.light_probe_rays};
        for (ArenaRegion* store : stores) {
            *store = probes != 0 ? light->alloc(uint64_t(probes) * kLightProbeWords * sizeof(uint32_t)) : ArenaRegion{};
            if (store->valid()) {
                vector<uint32_t> empty;
                empty.resize(size_t(probes) * kLightProbeWords, 0u);
                light->write_at(store->offset(), empty.data(), empty.size() * sizeof(uint32_t));
            }
        }
        // The list of probes that cast rays, empty, its trace's dispatch one group high and deep.
        vs.light_probe_list = probes != 0 ? light->alloc(uint64_t(kProbeListHeaderWords + probes * kProbeListEntryWords) * sizeof(uint32_t)) : ArenaRegion{};
        if (vs.light_probe_list.valid()) {
            const uint32_t header[kProbeListHeaderWords] = {0u, 0u, 1u, 1u, 0u, 0u, 0u, 0u};
            light->write_at(vs.light_probe_list.offset(), header, sizeof(header));
        }
        if (vs.light_probes[0].valid() && vs.light_probes[1].valid() && vs.light_probe_rays.valid() && vs.light_probe_list.valid()) {
            vs.light_probe_count = probes;
        }
    }
    // The probes' cells, once, all free.
    if (!vs.probe_cells.valid()) {
        vs.probe_cells = light->alloc(uint64_t(kProbeCellSlots) * kProbeCellWords * sizeof(uint32_t));
        if (vs.probe_cells.valid()) {
            vector<uint32_t> empty;
            empty.resize(size_t(kProbeCellSlots) * kProbeCellWords, 0u);
            light->write_at(vs.probe_cells.offset(), empty.data(), empty.size() * sizeof(uint32_t));
        }
    }

    // The list of clusters drawn in compute, in the culling arena, and the words of each pixel,
    // in the pixels arena, made again when the frame's size changes. The depth plane compute
    // raster draws to starts clear, and the resolve clears it again after it.
    auto pixel_arena = ctx.resources->shared_arena(IRenderBackend::kGlobalPixels, "pixels", sizeof(uint32_t));
    const uint64_t pixels = uint64_t(size.x) * size.y;
    if (pixel_arena && pixels > 0 && (!vs.pixel_words.valid() || vs.pixel_words_size != size)) {
        vs.pixel_words = pixel_arena->alloc(pixels * (1u + kPixelRecordWords) * sizeof(uint32_t));
        vs.pixel_words_size = size;
        if (vs.pixel_words.valid()) {
            vector<uint32_t> clear;
            clear.resize(size_t(pixels));
            pixel_arena->write_at(vs.pixel_words.offset(), clear.data(), clear.size() * sizeof(uint32_t));
        }
        // In one pass, as many clusters as its 64-bit words can tell apart, and those words, a
        // pixel each from an even word, clear.
        const bool one_pass = tiny_one_pass(ctx);
        vs.tiny_capacity = static_cast<uint32_t>(one_pass ? std::min<uint64_t>(pixels, kTinyOnePassRecords) : pixels);
        vs.tiny_list = arena->alloc((uint64_t(kTinyHeaderWords) + uint64_t(vs.tiny_capacity) * kTinyRecordWords) * sizeof(uint32_t));
        if (vs.tiny_list.valid()) {
            const uint32_t none[kTinyHeaderWords] = {};
            arena->write_at(vs.tiny_list.offset(), none, sizeof(none));
        } else {
            vs.tiny_capacity = 0;
        }
        vs.tiny_wide = {};
        if (one_pass) {
            vs.tiny_wide = pixel_arena->alloc((2u * pixels + 1u) * sizeof(uint32_t));
            if (vs.tiny_wide.valid()) {
                vector<uint32_t> clear;
                clear.resize(size_t(2u * pixels + 1u));
                pixel_arena->write_at(vs.tiny_wide.offset(), clear.data(), clear.size() * sizeof(uint32_t));
            }
        }
    }
}

uint32_t DeferredPath::light_pool_word(const ViewState& vs)
{
    return vs.light_ready ? vs.light_pool.word() : kLightNone;
}

void DeferredPath::reserve_light(ViewState& vs, const RenderView& render_view, FrameContext& ctx)
{
    vs.light_ready = false;
    reserve_light_pool(vs.light_pool, vs.instance_cull, ctx);
    auto arena = light_arena(ctx);
    if (!arena) return;
    // The light of the records: a word holding how many entries, an entry a place of the cut's
    // pool, and one for a record outside it; made again with the cut, each without light, which
    // the carry pass gives the places the cut writes.
    const InstanceCullPass::Cut* cut = instance_plain_cut(vs.instance_cull);
    const uint32_t cut_word = cut ? static_cast<uint32_t>(cut->region.offset() / sizeof(uint32_t)) : kCullNoSlot;
    if (!cut) {
        vs.record_light = {};
        vs.record_light_entries = 0;
        vs.record_light_cut = kCullNoSlot;
    } else if (!vs.record_light.valid() || cut_word != vs.record_light_cut || cut->capacity != vs.record_light_entries) {
        const uint32_t entries = cut->capacity;
        vector<uint32_t> words;
        words.resize(1u + size_t(entries + 1u) * kRecordLightWords, 0u);
        words[0] = entries;
        for (uint32_t e = 0; e <= entries; ++e) {
            uint32_t* at = words.data() + 1u + size_t(e) * kRecordLightWords;
            at[kRecordLightValue] = kLightNone;
            at[kRecordLightRadiance] = kLightNone;
            at[kRecordLightRadianceDir] = 0u;
        }
        vs.record_light = arena->alloc(words.size() * sizeof(uint32_t));
        vs.record_light_entries = vs.record_light.valid() ? entries : 0u;
        vs.record_light_cut = vs.record_light.valid() ? cut_word : kCullNoSlot;
        if (vs.record_light.valid()) {
            arena->write_at(vs.record_light.offset(), words.data(), words.size() * sizeof(uint32_t));
        }
    }
    // The light of the quad trees' nodes: room for the scene's nodes and a quarter more, an entry
    // for a node outside them, and a seen generation for each entry of the partition table, 0,
    // which no tree has: the light pass starts every tree's nodes over in its first frame.
    const uint32_t nodes = render_view.bvh.quad_nodes;
    const uint32_t partitions = render_view.bvh.plain_partitions != kCullNoSlot ? render_view.bvh.plain_partition_count : 0u;
    if (!vs.node_light.valid() || nodes > vs.node_light_entries || partitions != vs.node_light_partitions) {
        const uint32_t entries = nodes + nodes / 4u + 64u;
        const uint64_t spare = 1u + uint64_t(entries) * kNodeLightWords;
        vs.node_light = arena->alloc((spare + kNodeLightWords + partitions) * sizeof(uint32_t));
        vs.node_light_entries = vs.node_light.valid() ? entries : 0u;
        vs.node_light_partitions = vs.node_light.valid() ? partitions : 0u;
        if (vs.node_light.valid()) {
            arena->write_at(vs.node_light.offset(), &entries, sizeof(entries));
            vector<uint32_t> tail;
            tail.resize(kNodeLightWords + size_t(partitions), 0u);
            tail[kNodeLightValue] = kLightNone;
            tail[kNodeLightRadiance] = kLightNone;
            arena->write_at(vs.node_light.offset() + spare * sizeof(uint32_t), tail.data(), tail.size() * sizeof(uint32_t));
        }
    }
    vs.light_ready = !vs.light_pool.segments.empty() && vs.record_light.valid() && vs.node_light.valid();
}

void DeferredPath::publish_light(ViewState& vs, const RenderView& render_view, FrameContext& ctx)
{
    if (!ctx.globals_arena) return;
    const uint32_t tables[2] = {
        vs.light_ready ? static_cast<uint32_t>(vs.record_light.offset() / sizeof(uint32_t)) : kLightNone,
        vs.light_ready ? static_cast<uint32_t>(vs.node_light.offset() / sizeof(uint32_t)) : kLightNone};
    static_assert(offsetof(FrameGlobals, node_light) == offsetof(FrameGlobals, record_light) + sizeof(uint32_t),
                  "written as one run");
    // The view's globals, and its chooser's, which its culling and the light's pass after it read.
    const uint32_t bases[2] = {render_view.view_globals_base, render_view.cull_globals_base};
    const uint32_t count = render_view.chosen_by_other && render_view.cull_globals_base != render_view.view_globals_base ? 2u : 1u;
    for (uint32_t k = 0; k < count; ++k) {
        publish_record_pool(vs.instance_cull, bases[k], ctx);
        ctx.globals_arena->update_at(uint64_t(bases[k]) * sizeof(FrameGlobals) + offsetof(FrameGlobals, record_light), tables,
                                     sizeof(tables));
    }
}

void DeferredPath::emit_light_records_pass(ViewState& vs, const RenderView& render_view, FrameContext& ctx, IRenderGraph& graph,
                                           uint32_t cull_globals)
{
    const InstanceCullPass::Cut* cut = instance_plain_cut(vs.instance_cull);
    if (!vs.light_ready || !cut || !ctx.backend || !ctx.render_ctx || !ctx.resources) return;
    // The carry and the mark take their sizes from the cut, in the culling arena.
    IGpuBuffer* culling_buffer = ctx.resources->shared_buffer(IRenderBackend::kGlobalCulling);
    if (!culling_buffer) return;
    const auto pipeline_for = [&](string_view src, uint64_t key) {
        auto found = ctx.render_ctx->pipelines().find(PipelineCacheKey{key, PixelFormat::RGBA8, DepthFormat::None, 0});
        return found ? found : ctx.render_ctx->pipelines().compile_compute(src, key);
    };
    auto reset_pipeline = pipeline_for(light_node_reset_src, 0x4c69'6768'744e'5273ULL);
    auto carry_pipeline = pipeline_for(light_carry_src, 0x4c69'6768'7443'7279ULL);
    auto mark_pipeline = pipeline_for(light_mark_src, 0x4c69'6768'744d'726bULL);
    auto sweep_pipeline = pipeline_for(light_sweep_src, 0x4c69'6768'7453'7770ULL);
    auto pieces_pipeline = pipeline_for(light_pieces_src, 0x4c69'6768'7450'6363ULL);
    if (!reset_pipeline || !carry_pipeline || !mark_pipeline || !sweep_pipeline || !pieces_pipeline) return;

    LightPool& pool = vs.light_pool;
    const uint32_t cut_word = static_cast<uint32_t>(cut->region.offset() / sizeof(uint32_t));
    const uint32_t partitions = render_view.bvh.plain_partitions != kCullNoSlot ? vs.node_light_partitions : 0u;
    // VELK_QUAD_REBUILD: the node light as the reset leaves it, recorded in the debug arena.
    IGpuPipeline::Ptr snapshot_pipeline;
    if (quad_rebuild_switch().on && vs.node_snapshot.valid() && partitions != 0u) {
        snapshot_pipeline = pipeline_for(light_node_snapshot_src, 0x4c69'6768'744e'536eULL);
    }
    const uint32_t snapshot_word = snapshot_pipeline ? static_cast<uint32_t>(vs.node_snapshot.offset() / sizeof(uint32_t)) : 0u;
    // What the recording names: the cut, its carry list and items, the pool and its pages, the
    // partition table, the globals, the snapshot words, and the culling arena's buffer the
    // dispatches' sizes are in.
    const uint32_t recorded[10] = {cut_word,  cut->carry_word, instance_items_word(vs.instance_cull), pool.word(),
                                   pool.pages(), render_view.bvh.plain_partitions, partitions, cull_globals, snapshot_word, 0u};
    static_assert(sizeof(recorded) == sizeof(vs.light_records_recorded), "What the pass was recorded with");
    bool dirty = std::memcmp(recorded, vs.light_records_recorded, sizeof(recorded)) != 0 || culling_buffer != vs.light_records_buffer
              || culling_buffer->size_bytes() != vs.light_records_buffer_size;
    std::memcpy(vs.light_records_recorded, recorded, sizeof(recorded));
    vs.light_records_buffer = culling_buffer;
    vs.light_records_buffer_size = culling_buffer->size_bytes();
    pool.recorded_pages = pool.pages();
    emit_cached_view_pass(vs.light_records_pass, dirty,
                          view_pass_name(vs.instance_cull.chosen_by_other, "deferred.light_records", "other:deferred.light_records"),
                          graph, [&](CachedPassRecording& rec) {
        auto cmd = ctx.backend->create_command_buffer();
        if (!cmd) return;
        const auto dispatch = [&](IGpuPipeline* used, const void* pc, uint32_t pc_size, uint32_t groups, uint32_t args_word) {
            DispatchCall dc{};
            dc.pipeline = used;
            dc.groups_x = groups;
            dc.groups_y = 1;
            dc.groups_z = 1;
            dc.root_constants_size = pc_size;
            std::memcpy(dc.root_constants, pc, pc_size);
            if (args_word != kCullNoSlot) {
                cmd->record_dispatch_indirect(dc, culling_buffer, uint64_t(args_word) * sizeof(uint32_t));
            } else {
                cmd->record_dispatch(dc);
            }
        };
        const auto order = [&]() { cmd->record_barrier(GpuWork::Compute, GpuWork::Compute | GpuWork::Indirect); };
        const uint32_t pool_word = pool.word();
        cmd->begin_recording();
        cmd->push_label("DeferredPath: light records");
        // The nodes of trees built or numbered again start over, before anything reads them.
        if (partitions != 0u) {
            const uint32_t reset_pc[3] = {render_view.bvh.plain_partitions, partitions, cull_globals};
            dispatch(reset_pipeline.get(), reset_pc, sizeof(reset_pc), partitions, kCullNoSlot);
            order();
            if (snapshot_pipeline) {
                const uint32_t recorded_partitions = std::min(partitions, kNodeSnapRoom);
                const uint32_t snapshot_pc[6] = {render_view.bvh.plain_partitions, recorded_partitions, cull_globals,
                                                 snapshot_word, kNodeSnapSlots, kNodeSnapRoom};
                dispatch(snapshot_pipeline.get(), snapshot_pc, sizeof(snapshot_pc), recorded_partitions, kCullNoSlot);
                order();
            }
        }
        // The places the cut wrote this frame take the light of the records they were.
        const uint32_t carry_pc[2] = {cut_word, cull_globals};
        dispatch(carry_pipeline.get(), carry_pc, sizeof(carry_pc), 1u, cut->carry_word + kCarryListGroups);
        order();
        // The records are what they are this frame: the light pages none of them names are free
        // again.
        const uint32_t begin_pc[2] = {pool_word, 1u};
        dispatch(sweep_pipeline.get(), begin_pc, sizeof(begin_pc), 1u, kCullNoSlot);
        order();
        const uint32_t mark_pc[5] = {cut_word, pool_word, 0u, instance_items_word(vs.instance_cull), cull_globals};
        dispatch(mark_pipeline.get(), mark_pc, sizeof(mark_pc), 1u, cut_word + kCutDrawGroups);
        order();
        // The pieces: what no pixel reads unlinked, then those still linked marked.
        const uint32_t piece_groups = (pool.pages() + 63u) / 64u;
        const uint32_t unlink_pc[2] = {pool_word, 0u};
        dispatch(pieces_pipeline.get(), unlink_pc, sizeof(unlink_pc), piece_groups, kCullNoSlot);
        order();
        const uint32_t keep_pc[2] = {pool_word, 1u};
        dispatch(pieces_pipeline.get(), keep_pc, sizeof(keep_pc), piece_groups, kCullNoSlot);
        order();
        const uint32_t sweep_pc[2] = {pool_word, 0u};
        dispatch(sweep_pipeline.get(), sweep_pc, sizeof(sweep_pc), (pool.pages() / 32u + 63u) / 64u, kCullNoSlot);
        cmd->pop_label();
        cmd->end_recording();
        rec.cmd = std::move(cmd);
        rec.held.push_back(std::move(reset_pipeline));
        rec.held.push_back(std::move(carry_pipeline));
        rec.held.push_back(std::move(mark_pipeline));
        rec.held.push_back(std::move(sweep_pipeline));
        rec.held.push_back(std::move(pieces_pipeline));
        if (snapshot_pipeline) rec.held.push_back(std::move(snapshot_pipeline));
        // It reads what the culling wrote and the sizes it left, and the headers written for the
        // frame; it writes only the light arena.
        rec.declare(GpuWork::Compute | GpuWork::Indirect, {{GpuWork::Compute | GpuWork::Transfer, GpuWork::Compute | GpuWork::Indirect}});
    });
}

void DeferredPath::log_node_snapshots(ViewState& vs, IViewEntry& entry, FrameContext& ctx)
{
    if (!vs.node_snapshot.valid() || !ctx.resources || !ctx.backend) return;
    auto debug = ctx.resources->shared_arena(IRenderBackend::kGlobalDebug, "debug", sizeof(uint32_t));
    if (!debug) return;
    // The snapshots of frames the GPU has finished, oldest first, each slot read only once its
    // frame's completion marker has resolved. A tag is its frame plus one, 0 for none.
    vector<uint32_t> ready;
    for (uint32_t s = 0; s < kNodeSnapSlots; ++s) {
        if (vs.node_snapshot_tags[s] != 0u && ctx.backend->is_frame_complete(vs.node_snapshot_markers[s])) {
            ready.push_back(s);
        }
    }
    std::sort(ready.begin(), ready.end(),
              [&](uint32_t a, uint32_t b) { return vs.node_snapshot_tags[a] < vs.node_snapshot_tags[b]; });
    vector<uint32_t> slot;
    slot.resize(kNodeSnapSlotWords);
    for (uint32_t s : ready) {
        const uint32_t tag = vs.node_snapshot_tags[s];
        vs.node_snapshot_tags[s] = 0u;
        debug->read_at(vs.node_snapshot.offset() + (2u + uint64_t(s) * kNodeSnapSlotWords) * sizeof(uint32_t), slot.data(),
                       slot.size() * sizeof(uint32_t));
        // Not written by its frame: the light pass did not run then.
        if (slot[0] != tag) continue;
        string line;
        char part[96];
        const uint32_t recorded = std::min(slot[1], kNodeSnapRoom);
        for (uint32_t p = 0; p < recorded; ++p) {
            const uint32_t* at = slot.data() + 2u + 3u * p;
            if (at[1] == 0u) continue;
            std::snprintf(part, sizeof(part), " [%u] seen %u nodes %u set %u;", p, at[0], at[1], at[2]);
            line.append(static_cast<const char*>(part));
        }
        VELK_LOG(I, "node snapshot: frame %u entry %p partitions %u:%s", tag - 1u, static_cast<const void*>(&entry),
                 slot[1], line.c_str());
    }
    // This frame's tag and slot, in order with its passes. A slot whose frame is still on the
    // GPU is not written over: this frame then takes no snapshot (slot kNodeSnapSlots).
    uint32_t s = static_cast<uint32_t>(ctx.present_counter % kNodeSnapSlots);
    const uint32_t tag = static_cast<uint32_t>(ctx.present_counter + 1u);
    // A frame recorded again names its slot again.
    if (vs.node_snapshot_tags[s] != 0u && vs.node_snapshot_tags[s] != tag) {
        VELK_LOG(W, "node snapshot: frame %llu entry %p skipped, its slot is still in flight",
                 static_cast<unsigned long long>(ctx.present_counter), static_cast<const void*>(&entry));
        s = kNodeSnapSlots;
    } else {
        vs.node_snapshot_tags[s] = tag;
        vs.node_snapshot_markers[s] = ctx.defer_marker;
    }
    const uint32_t control[2] = {tag, s};
    debug->update_at(vs.node_snapshot.offset(), control, sizeof(control));
}

uint32_t DeferredPath::pixel_ids_word(const ViewState& vs)
{
    return static_cast<uint32_t>(vs.pixel_words.offset() / sizeof(uint32_t)) + vs.pixel_words_size.x * vs.pixel_words_size.y;
}

void DeferredPath::emit_tiny_cluster_pass(ViewState& vs, FrameContext& ctx, IRenderGraph& graph, float tiny_pixels)
{
    if (!vs.visibility || !vs.tiny_list.valid() || !vs.pixel_words.valid() || vs.instance_cull.tiny_word == kCullNoSlot) {
        return;
    }
    auto arena = ctx.resources->shared_arena(IRenderBackend::kGlobalCulling, "culling", sizeof(uint32_t));
    IGpuBuffer* arena_buffer = arena ? arena->buffer() : nullptr;
    if (!arena_buffer) return;
    const auto pipeline_for = [&](string_view src, uint64_t key) {
        auto found = ctx.render_ctx->pipelines().find(PipelineCacheKey{key, PixelFormat::RGBA8, DepthFormat::None, 0});
        return found ? found : ctx.render_ctx->pipelines().compile_compute(src, key);
    };
    auto args_pipeline = pipeline_for(instance_tiny_args_src, 0x5469'6e79'4172'6773ULL);
    // With 64-bit buffer atomics, one dispatch and the step that unpacks it; else two.
    const bool one_pass = vs.tiny_wide.valid();
    auto draw_pipeline = one_pass ? pipeline_for(instance_tiny_draw_one_pass_src, 0x5469'6e79'4472'6131ULL)
                                  : pipeline_for(instance_tiny_draw_src, 0x5469'6e79'4472'6177ULL);
    auto unpack_pipeline = one_pass ? pipeline_for(instance_tiny_unpack_src, 0x5469'6e79'556e'706bULL) : IGpuPipeline::Ptr{};
    if (!args_pipeline || !draw_pipeline || (one_pass && !unpack_pipeline)) return;

    // How many there were in some recent frame, now and then.
    if (ctx.present_counter >= vs.tiny_log_frame + kCellStatFrames) {
        vs.tiny_log_frame = ctx.present_counter;
        uint32_t header[kTinyHeaderWords];
        arena->read_at(vs.tiny_list.offset(), header, sizeof(header));
        VELK_LOG(I, "clusters drawn in compute: %u, room for %u", header[kTinyListDrawn], vs.tiny_capacity);
    }

    bool dirty = true;
    emit_cached_view_pass(vs.tiny_pass, dirty, view_pass_name(vs.instance_cull.chosen_by_other, "deferred.tiny", "other:deferred.tiny"),
                          graph, [&](CachedPassRecording& rec) {
        auto cmd = ctx.backend->create_command_buffer();
        if (!cmd) return;
        const auto list_word = static_cast<uint32_t>(vs.tiny_list.offset() / sizeof(uint32_t));
        cmd->begin_recording();
        cmd->push_label("DeferredPath: compute raster");
        {
            const uint32_t pc[2] = {list_word, vs.tiny_capacity};
            DispatchCall dc{};
            dc.pipeline = args_pipeline.get();
            dc.root_constants_size = sizeof(pc);
            std::memcpy(dc.root_constants, pc, sizeof(pc));
            cmd->record_dispatch(dc);
        }
        // The draws take their size from what the args wrote.
        cmd->record_barrier(GpuWork::Compute, GpuWork::Compute | GpuWork::Indirect);
        // A triangle covers at most a few cut-offs in each direction.
        const auto most = static_cast<uint32_t>(std::max(std::ceil(4.f * tiny_pixels), 1.f));
        const auto planes_word = static_cast<uint32_t>(vs.pixel_words.offset() / sizeof(uint32_t));
        // The 64-bit words from an even word.
        uint32_t wide_word = one_pass ? static_cast<uint32_t>(vs.tiny_wide.offset() / sizeof(uint32_t)) : 0u;
        wide_word += wide_word & 1u;
        for (uint32_t mode = 0; mode < (one_pass ? 1u : 2u); ++mode) {
            // The second mode reads what the first wrote.
            if (mode != 0u) cmd->record_barrier(GpuWork::Compute, GpuWork::Compute);
            struct PushC
            {
                uint32_t list_word, planes_word, width, height, depth_id, mode, most, wide_word;
            };
            const PushC pc{list_word, planes_word, vs.pixel_words_size.x, vs.pixel_words_size.y, vs.visibility->attachment(1), mode,
                           most, wide_word};
            DispatchCall dc{};
            dc.pipeline = draw_pipeline.get();
            dc.root_constants_size = sizeof(pc);
            std::memcpy(dc.root_constants, &pc, sizeof(pc));
            cmd->record_dispatch_indirect(dc, arena_buffer, uint64_t(list_word + 1u) * sizeof(uint32_t));
        }
        if (one_pass) {
            // The unpacking reads the 64-bit words the draw wrote.
            cmd->record_barrier(GpuWork::Compute, GpuWork::Compute);
            const uint32_t pc[5] = {list_word, planes_word, vs.pixel_words_size.x, vs.pixel_words_size.y, wide_word};
            DispatchCall dc{};
            dc.pipeline = unpack_pipeline.get();
            dc.groups_x = (vs.pixel_words_size.x + 7u) / 8u;
            dc.groups_y = (vs.pixel_words_size.y + 7u) / 8u;
            dc.groups_z = 1;
            dc.root_constants_size = sizeof(pc);
            std::memcpy(dc.root_constants, pc, sizeof(pc));
            cmd->record_dispatch(dc);
        }
        cmd->pop_label();
        cmd->end_recording();
        rec.cmd = std::move(cmd);
        rec.reads.push_back(interface_pointer_cast<IGpuResource>(vs.visibility));
        rec.held.push_back(std::move(args_pipeline));
        rec.held.push_back(std::move(draw_pipeline));
        if (unpack_pipeline) rec.held.push_back(std::move(unpack_pipeline));
        // It draws into the visibility buffer after its raster passes, the clusters the culling
        // and the retest listed.
        rec.declare(GpuWork::Compute | GpuWork::Indirect,
                    {{GpuWork::Compute | GpuWork::Graphics | GpuWork::Transfer, GpuWork::Compute | GpuWork::Indirect}});
    });
}

bool DeferredPath::ensure_ltc_tables(FrameContext& ctx, IRenderGraph& graph)
{
    if (ltc_matrix_ && ltc_magnitude_) return true;
    if (ltc_upload_failed_ || !ctx.backend) return false;

    TextureDesc td;
    td.width = ltc::kLtcSize;
    td.height = ltc::kLtcSize;
    td.format = PixelFormat::RGBA32F;
    td.usage = TextureUsage::Sampled;
    // Clamp: the fit is defined only on [0,1]^2, and wrapping would fold
    // grazing angles back onto head-on ones. Linear between texel centres,
    // which is what the generator's (i + 0.5) / N sampling assumes.
    td.sampler.wrap_s = SamplerAddressMode::ClampToEdge;
    td.sampler.wrap_t = SamplerAddressMode::ClampToEdge;
    td.sampler.wrap_r = SamplerAddressMode::ClampToEdge;
    td.sampler.mag_filter = SamplerFilter::Linear;
    td.sampler.min_filter = SamplerFilter::Linear;
    td.sampler.mipmap_mode = SamplerMipmapMode::Nearest;

    auto upload = [&](const float* src, int channels) -> IRenderTarget::Ptr {
        auto rt = graph.resources().create_render_texture(td);
        if (!rt) return {};
        auto* gt = graph.resources().find_texture(rt.get());
        if (!gt) return {};
        // The tables are 4- and 2-channel; the texture is RGBA32F either way,
        // so the 2-channel one is widened here rather than burning a second
        // format on it.
        vector<float> rgba(static_cast<size_t>(ltc::kLtcSize) * ltc::kLtcSize * 4, 0.f);
        for (size_t i = 0; i < static_cast<size_t>(ltc::kLtcSize) * ltc::kLtcSize; ++i) {
            for (int c = 0; c < channels; ++c) rgba[i * 4 + c] = src[i * channels + c];
        }
        ctx.backend->upload_texture(*gt, reinterpret_cast<const uint8_t*>(rgba.data()),
                                    ltc::kLtcSize, ltc::kLtcSize);
        return rt;
    };

    ltc_matrix_ = upload(ltc::kLtcMatrix, 4);
    ltc_magnitude_ = upload(ltc::kLtcMagnitude, 2);
    if (!ltc_matrix_ || !ltc_magnitude_) {
        ltc_matrix_ = {};
        ltc_magnitude_ = {};
        ltc_upload_failed_ = true;  // do not retry every frame
        VELK_LOG(W, "deferred: LTC table upload failed; area lights stay diffuse-only");
        return false;
    }
    return true;
}

IRenderTextureGroup* DeferredPath::ensure_gbuffer(ViewState& vs, int width, int height,
                                                  FrameContext& /*ctx*/,
                                                  IRenderGraph& graph)
{
    if (width <= 0 || height <= 0) return nullptr;

    uvec2 want{static_cast<uint32_t>(width), static_cast<uint32_t>(height)};
    if (vs.gbuffer && vs.gbuffer_size == want) {
        return vs.gbuffer.get();
    }

    TextureGroupDesc gdesc{};
    gdesc.formats = array_view<const PixelFormat>(
        kGBufferFormats, static_cast<uint32_t>(GBufferAttachment::Count));
    gdesc.width = width;
    gdesc.height = height;
    gdesc.usage = TextureUsage::Storage;
    vs.gbuffer = graph.resources().create_render_texture_group(gdesc);
    if (!vs.gbuffer) return nullptr;

    vs.gbuffer_size = want;
    vs.lighting_dirty = true;
    vs.transparent_dirty = true;

    if (!vs.worldpos_alias) {
        vs.worldpos_alias = instance().create<IRenderTarget>(ClassId::RenderTexture);
    }
    if (vs.worldpos_alias) {
        auto wp_id = vs.gbuffer->attachment(
            static_cast<uint32_t>(GBufferAttachment::WorldPos));
        vs.worldpos_alias->set_gpu_handle(
            GpuResourceKey::Default, static_cast<uint64_t>(wp_id));
        vs.worldpos_alias->set_size(static_cast<uint32_t>(width),
                                    static_cast<uint32_t>(height));
    }
    return vs.gbuffer.get();
}

void DeferredPath::reserve(IViewEntry& entry, const RenderView& render_view, FrameContext& ctx)
{
    if (!ctx.backend || !ctx.frame_buffer || !ctx.render_ctx || !ctx.resources) {
        return;
    }
    if (render_view.width <= 0 || render_view.height <= 0) return;

    if (!ctx.backend->supports_primitive_id()) {
        if (!forward_fallback_) {
            forward_fallback_ = instance().create<IRenderPath>(ClassId::Path::Forward);
        }
        if (forward_fallback_) {
            forward_fallback_->reserve(entry, render_view, ctx);
        }
        return;
    }

    auto [it, inserted] = view_states_.try_emplace(&entry);
    auto& vs = it->second;
    if (inserted) {
        entry.add_render_state_observer(this);
    }
    // The frame's size, which the G-buffer build_passes makes has.
    const uvec2 size{static_cast<uint32_t>(render_view.width), static_cast<uint32_t>(render_view.height)};
    ensure_arena_words(vs, ctx, size);
    ensure_shadow_soft(vs, render_view, ctx, size);
    update_light_motion(vs, render_view, ctx);
    build_light_grid(vs, render_view, ctx);
    ensure_depth_pyramid(vs, ctx, size);
    trace_pixel_from_env(vs.instance_cull.trace_x, vs.instance_cull.trace_y);
    vs.instance_cull.trace_entry = trace_entry_from_env();
    reserve_instance_cull(vs.instance_cull, render_view.batches, ctx, render_view.bvh.plain_partitions,
                          render_view.bvh.plain_partition_count);
    reserve_light(vs, render_view, ctx);
}

void DeferredPath::build_passes(IViewEntry& entry,
                                const RenderView& render_view,
                                IRenderTarget::Ptr color_target,
                                FrameContext& ctx,
                                IRenderGraph& graph)
{
    if (!ctx.backend || !ctx.frame_buffer || !ctx.render_ctx) {
        return;
    }
    if (render_view.width <= 0 || render_view.height <= 0) return;

    if (!ctx.backend->supports_primitive_id()) {
        if (!forward_fallback_) {
            forward_fallback_ = instance().create<IRenderPath>(ClassId::Path::Forward);
        }
        if (forward_fallback_) {
            forward_fallback_->build_passes(entry, render_view, color_target, ctx, graph);
        }
        return;
    }

    auto [it, inserted] = view_states_.try_emplace(&entry);
    auto& vs = it->second;
    if (inserted) {
        entry.add_render_state_observer(this);
    }

    auto* gbuffer_handle = ensure_gbuffer(vs, render_view.width, render_view.height, ctx, graph);
    if (!gbuffer_handle) return;
    // While VELK_LIGHT_READ is set: the frame recorded for this view, the view by its state as the
    // light log's `light frame` lines name it.
    if (std::getenv("VELK_LIGHT_READ")) {
        VELK_LOG(I, "light submit %p,%llu", static_cast<const void*>(&vs.instance_cull),
                 static_cast<unsigned long long>(ctx.present_counter));
    }

    // Draws by cluster name the culling arena's buffer, which growing it replaces.
    const uint32_t culling_generation = vs.instance_cull.arena_generation;
    auto* camera = interface_cast<ICamera>(ctx.view_camera_trait);
    auto camera_state = camera ? read_state<ICamera>(camera) : decltype(read_state<ICamera>(camera)){};
    // Chosen as another camera: culling and levels of detail follow that camera, and what
    // holds only for the camera that chooses (occlusion, compute raster, far instances) is off.
    const bool chosen = render_view.chosen_by_other;
    vs.instance_cull.chosen_by_other = chosen;
    vs.light_pool.target_ms = camera_state ? camera_state->light_trace_ms : 4.f;
    // Traced reflections switched on or off: off, the lighting reads none; on again, they start
    // over rather than from what was traced before.
    const bool traced_reflections = !camera_state || camera_state->traced_reflections;
    if (traced_reflections != vs.traced_reflections) {
        vs.traced_reflections = traced_reflections;
        vs.reflect_fresh = true;
        vs.lighting_dirty = true;
    }
    const uint32_t cull_globals = chosen ? render_view.cull_globals_base : render_view.view_globals_base;
    const bool occlusion = !chosen && (!camera_state || camera_state->occlusion_culling) && vs.depth_pyramid.valid()
                        && !no_occlusion_culling();
    const float tiny_pixels = chosen ? 0.f
                            : tiny_pixels_override() != 0u ? static_cast<float>(tiny_pixels_override())
                            : camera_state ? std::max(camera_state->tiny_cluster_pixels, 0.f)
                                           : 2.f;
    vs.instance_cull.tiny_word = vs.tiny_list.valid() && vs.pixel_words.valid() && tiny_pixels > 0.f
        ? static_cast<uint32_t>(vs.tiny_list.offset() / sizeof(uint32_t))
        : kCullNoSlot;
    vs.instance_cull.tiny_capacity = vs.tiny_capacity;
    vs.instance_cull.tiny_pixels = tiny_pixels;
    emit_instance_cull_pass(vs.instance_cull, render_view.batches, cull_globals, ctx, graph,
                            occlusion ? static_cast<uint32_t>(vs.depth_pyramid.offset() / sizeof(uint32_t)) : kCullNoSlot,
                            chosen, render_view.bvh.plain_partitions, render_view.bvh.plain_partition_count);
    publish_ray_top(vs.instance_cull, render_view.view_globals_base, ctx);
    publish_trace(vs.instance_cull, render_view.view_globals_base, ctx);
    // The light's pass after the culling's: the records' and the nodes' light follow what the
    // culling chose, and the pages no record names are freed.
    publish_light(vs, render_view, ctx);
    if (quad_rebuild_switch().on) {
        log_node_snapshots(vs, entry, ctx);
    }
    emit_light_records_pass(vs, render_view, ctx, graph, cull_globals);
    if (vs.instance_cull.arena_generation != culling_generation) {
        vs.visibility_dirty = true;
        vs.transparent_dirty = true;
    }
    // The draws by cluster name the culling arena's buffer (their commands and counts) and the
    // mesh-word arena's (their indices), which growing replaces, as loading detail grows the
    // second at any frame: drawn from a replaced one, the recorded passes are made again. A
    // grown buffer can have the old one's address, so its size counts too.
    {
        IGpuBuffer* buffers[2] = {ctx.resources->shared_buffer(IRenderBackend::kGlobalCulling),
                                  ctx.resources->shared_buffer(IRenderBackend::kGlobalMeshWords)};
        for (uint32_t k = 0; k < 2; ++k) {
            const size_t size = buffers[k] ? buffers[k]->size_bytes() : 0;
            if (buffers[k] != vs.draw_buffers[k] || size != vs.draw_buffer_sizes[k]) {
                vs.draw_buffers[k] = buffers[k];
                vs.draw_buffer_sizes[k] = size;
                vs.visibility_dirty = true;
                vs.transparent_dirty = true;
            }
        }
    }
    // The draws name the view's quad list, the records of items drawn by their own pass and
    // which of those are drawn by their clusters, which culling makes again when batches change.
    if (update_cut_draw_words(vs.cut_draw_words, vs.instance_cull)) {
        vs.visibility_dirty = true;
        vs.transparent_dirty = true;
    }
    emit_visibility_pass(vs, render_view, ctx, graph, false);
    emit_depth_pyramid_pass(vs, ctx, graph, false);
    if (occlusion && vs.instance_cull.pyramid_word != kCullNoSlot) {
        emit_instance_retest_pass(vs.instance_cull, render_view.batches, cull_globals, ctx, graph);
        emit_visibility_pass(vs, render_view, ctx, graph, true);
    }
    emit_tiny_cluster_pass(vs, ctx, graph, tiny_pixels);
    // Built again with what compute raster drew, for the next frame's culling. The retest
    // above had only the hardware's first pass to go by.
    if (vs.instance_cull.tiny_word != kCullNoSlot) emit_depth_pyramid_pass(vs, ctx, graph, true);
    emit_visibility_resolve_pass(vs, render_view, ctx, graph);
    const bool debug_by_env = visibility_debug_mode() != 0u && ctx.present_counter >= visibility_debug_from();
    const uint32_t visibility_mode = debug_by_env ? visibility_debug_mode()
                                   : camera_state ? static_cast<uint32_t>(camera_state->debug_view)
                                                  : 0u;
    // The maps' casters and readiness first: the light changes leave the points of a light whose
    // map is ready as they are.
    emit_light_cull_pass(vs, render_view, ctx, graph);
    emit_light_changes_pass(vs, render_view, ctx, graph);
    emit_light_maps_pass(vs, render_view, ctx, graph);
    emit_light_claim_pass(vs, render_view, ctx, graph);

    if (vs.gbuffer_size.x == 0 || vs.gbuffer_size.y == 0) {
        publish_draw_links(vs.instance_cull, vs.cut_draw_words, ctx);
        return;
    }
    ensure_deferred_output(vs, static_cast<int>(vs.gbuffer_size.x), static_cast<int>(vs.gbuffer_size.y), graph);
    // A debug view covers every pixel, so nothing is lit under it.
    if (visibility_mode == 0) {
        emit_light_probes_pass(vs, render_view, ctx, graph);
        emit_reflection_pass(vs, render_view, ctx, graph);
        emit_shadow_soft_passes(vs, render_view, ctx, graph);
        if (direct_rays_enabled()) emit_direct_rays_pass(vs, render_view, ctx, graph);
        emit_lighting_pass(entry, vs, render_view, color_target, ctx,
                           static_cast<int>(vs.gbuffer_size.x),
                           static_cast<int>(vs.gbuffer_size.y), graph);
    }
    if (test_diagnostics_enabled()) {
        emit_test_diagnostics_pass(vs, render_view, color_target, ctx, graph);
    }
    if (visibility_mode != 0) {
        emit_visibility_debug_pass(vs, render_view, color_target, ctx, visibility_mode, graph);
    }
    if (visibility_mode == static_cast<uint32_t>(DebugView::Partition)) {
        emit_partition_bounds_pass(vs, render_view, color_target, ctx, graph);
    } else if (visibility_mode == static_cast<uint32_t>(DebugView::RayTree)
               || visibility_mode == static_cast<uint32_t>(DebugView::RayTop)) {
        emit_partition_bounds_pass(vs, render_view, color_target, ctx, graph, camera_state ? camera_state->debug_level : 0u,
                                   visibility_mode == static_cast<uint32_t>(DebugView::RayTop));
    }
    if (chosen) {
        emit_chooser_frustum_pass(vs, render_view, color_target, ctx, graph);
    }
    // Blended geometry draws forward, over the lit composite, against the
    // retained gbuffer depth.
    if (visibility_mode == 0) {
        emit_transparent_pass(entry, vs, render_view, color_target, ctx, graph);
    }
    // Every draw emission is done: culling writes the draw record words it names.
    publish_draw_links(vs.instance_cull, vs.cut_draw_words, ctx);
}

void DeferredPath::emit_visibility_pass(ViewState& vs, const RenderView& render_view, FrameContext& ctx,
                                        IRenderGraph& graph, bool second_phase)
{
    if (!render_view.batches || vs.gbuffer_size.x == 0 || vs.gbuffer_size.y == 0) return;

    if (!vs.visibility || vs.visibility_size != vs.gbuffer_size) {
        TextureGroupDesc desc{};
        desc.formats = array_view<const PixelFormat>(kVisibilityFormats, kVisibilityAttachments);
        desc.width = static_cast<int>(vs.gbuffer_size.x);
        desc.height = static_cast<int>(vs.gbuffer_size.y);
        desc.depth = DepthFormat::Default;
        vs.visibility = graph.resources().create_render_texture_group(desc);
        if (!vs.visibility) return;
        vs.visibility_size = vs.gbuffer_size;
        vs.visibility_dirty = true;
    }

    if (!second_phase && vs.visibility_dirty) {
        vs.visibility_second_dirty = true;
    }
    emit_cached_view_pass(
        second_phase ? vs.cached_visibility_second_pass : vs.cached_visibility_pass,
        second_phase ? vs.visibility_second_dirty : vs.visibility_dirty,
        second_phase ? view_pass_name(vs.instance_cull.chosen_by_other, "deferred.visibility2", "other:deferred.visibility2")
                     : view_pass_name(vs.instance_cull.chosen_by_other, "deferred.visibility", "other:deferred.visibility"),
        graph, [&](CachedPassRecording& rec) {
            const DefaultStreams default_stream_buffers = default_streams(*ctx.render_ctx);
            auto resolve = [&](const IBatch& b) -> IGpuPipeline* {
                if (b.pipeline_options().blend_mode == BlendMode::Alpha) {
                    return nullptr;
                }
                auto p = resolve_or_compile_visibility(*ctx.render_ctx, b, vs.cut_draw_words.own_clusters);
                if (!p) return nullptr;
                IGpuPipeline* raw = p.get();
                rec.held.push_back(std::move(p));
                return raw;
            };
            vector<DrawCall> draw_calls;
            const FrameResolveContext resolve_ctx = ctx.make_resolve_context();
            // VELK_MESH_TRACE=1 (debug): each frame the pass is recorded again, its draws traced
            // as they are (draw_call_emit.h).
            const char* mesh_trace = std::getenv("VELK_MESH_TRACE");
            if (mesh_trace && mesh_trace[0] == '1') {
                VELK_LOG(I, "mesh trace: %s recorded at frame %llu", second_phase ? "deferred.visibility2" : "deferred.visibility",
                         static_cast<unsigned long long>(ctx.present_counter));
            }
            emit_draw_calls(draw_calls, *render_view.batches, *ctx.frame_buffer, *ctx.resources, default_stream_buffers,
                            render_view.view_globals_base, resolve,
                            render_view.has_frustum ? &render_view.frustum : nullptr, ctx.snippets, &resolve_ctx, second_phase,
                            &vs.cut_draw_words);
            // A draw whose arguments are in the frame's buffer keeps their offset in this
            // recording, which later frames write other data at.
            for (const DrawCall& dc : draw_calls) {
                if (dc.args_buffer == ctx.frame_buffer->active_buffer()
                    || dc.count_buffer == ctx.frame_buffer->active_buffer()) {
                    VELK_LOG(W, "deferred: a visibility draw takes its arguments from the frame's buffer (%s phase)",
                             second_phase ? "second" : "first");
                    break;
                }
            }

            auto cmd = ctx.backend->create_command_buffer();
            if (!cmd) return;
            ColorAttachment colors[kVisibilityAttachments]{};
            for (uint32_t i = 0; i < kVisibilityAttachments; ++i) {
                colors[i].texture = vs.visibility->attachment_texture(i);
                colors[i].clear = !second_phase;
            }
            DepthAttachment depth{};
            depth.texture = vs.visibility->depth_attachment();
            depth.clear = !second_phase;
            depth.clear_stencil = 0;

            cmd->begin_recording();
            cmd->push_label(second_phase ? "DeferredPath: visibility, second phase" : "DeferredPath: visibility");
            cmd->record_begin_rendering(array_view<const ColorAttachment>(colors, kVisibilityAttachments),
                                        depth.texture ? &depth : nullptr);
            cmd->set_viewport(rect{0, 0, static_cast<float>(vs.gbuffer_size.x), static_cast<float>(vs.gbuffer_size.y)});
            cmd->record_draws({draw_calls.data(), draw_calls.size()});
            cmd->record_end_rendering();
            cmd->pop_label();
            cmd->end_recording();
            rec.cmd = std::move(cmd);
            rec.writes.push_back(interface_pointer_cast<IGpuResource>(vs.visibility));
            // It draws what the culling or the retest listed, from arguments they wrote and
            // copied; the second phase into what the pyramid read.
            rec.declare(GpuWork::Graphics | GpuWork::Indirect,
                        {{GpuWork::Compute | GpuWork::Graphics | GpuWork::Transfer, GpuWork::Graphics | GpuWork::Indirect}});
        });
}

void DeferredPath::ensure_depth_pyramid(ViewState& vs, FrameContext& ctx, uvec2 size)
{
    if (size.x == 0 || size.y == 0 || (vs.depth_pyramid_size == size && vs.depth_pyramid.valid())) return;
    auto arena = ctx.resources->shared_arena(IRenderBackend::kGlobalDepthPyramid, "depth_pyramid", sizeof(uint32_t));
    if (!arena) return;
    // Starting from half the frame, down to a single texel: the farthest depth's levels, then
    // the nearest's twice.
    uint32_t chain = 0;
    uint32_t width = std::max(size.x / 2u, 1u);
    uint32_t height = std::max(size.y / 2u, 1u);
    for (uint32_t level = 0; level < kDepthPyramidMaxLevels; ++level) {
        chain += std::max(width >> level, 1u) * std::max(height >> level, 1u);
        if ((width >> level) <= 1u && (height >> level) <= 1u) break;
    }
    vs.depth_pyramid = arena->alloc((uint64_t(kDepthPyramidHeaderWords) + 3u * uint64_t(chain)) * sizeof(uint32_t));
    if (!vs.depth_pyramid.valid()) return;
    vs.depth_pyramid_size = size;
    vs.depth_nearest_frame = ~0ull;

    uint32_t header[kDepthPyramidHeaderWords]{};
    header[1] = width;
    header[2] = height;
    header[kDepthPyramidFarthest] = ~0u;
    header[kDepthPyramidFarthestKept] = ~0u;
    header[kDepthPyramidNearest] = 0u;
    header[kDepthPyramidNearestKept] = 0u;
    header[kDepthPyramidChainWords] = chain;
    header[kDepthPyramidNearestNow] = chain;
    header[kDepthPyramidNearestLast] = kCullNoSlot;
    uint32_t at = static_cast<uint32_t>(vs.depth_pyramid.offset() / sizeof(uint32_t)) + kDepthPyramidHeaderWords;
    uint32_t levels = 0;
    for (; levels < kDepthPyramidMaxLevels; ++levels) {
        header[3 + levels] = at;
        at += std::max(width >> levels, 1u) * std::max(height >> levels, 1u);
        if ((width >> levels) <= 1u && (height >> levels) <= 1u) {
            ++levels;
            break;
        }
    }
    // Left at no levels until the first one has been built, so nothing reads it empty.
    vs.depth_pyramid_levels = levels;
    arena->write_at(vs.depth_pyramid.offset(), header, sizeof(header));
}

void DeferredPath::emit_depth_pyramid_pass(ViewState& vs, FrameContext& ctx, IRenderGraph& graph, bool with_compute)
{
    if (!vs.visibility) return;
    // Compute raster's depth, where it covers the whole frame.
    const bool compute = with_compute && vs.pixel_words.valid() && vs.pixel_words_size == vs.visibility_size;
    if (with_compute && !compute) return;
    auto arena = ctx.resources->shared_arena(IRenderBackend::kGlobalDepthPyramid, "depth_pyramid", sizeof(uint32_t));
    if (!arena) return;

    // Its region is ensure_depth_pyramid's, for the frame's size.
    if (vs.depth_pyramid_size != vs.visibility_size || !vs.depth_pyramid.valid()) return;

    constexpr uint64_t kKey = 0x4450'5952'414d'0001ULL;
    auto found = ctx.render_ctx->pipelines().find(PipelineCacheKey{kKey, PixelFormat::RGBA8, DepthFormat::None, 0});
    auto pipeline = found ? found : ctx.render_ctx->pipelines().compile_compute(depth_pyramid_compute_src, kKey);
    if (!pipeline) return;

    // The frame's first build takes the other chain of the nearest depth, leaving last frame's to
    // read; the second, with compute raster's, writes the same again.
    uint32_t chain = 0;
    arena->read_at(vs.depth_pyramid.offset() + uint64_t(kDepthPyramidChainWords) * sizeof(uint32_t), &chain, sizeof(chain));
    if (!compute) {
        const bool last_whole = vs.depth_nearest_frame != ~0ull && vs.depth_nearest_frame + 1u == ctx.present_counter;
        const uint32_t last = last_whole ? chain * (1u + vs.depth_nearest_parity) : kCullNoSlot;
        vs.depth_nearest_parity ^= 1u;
        const uint32_t now = chain * (1u + vs.depth_nearest_parity);
        arena->update_at(vs.depth_pyramid.offset() + uint64_t(kDepthPyramidNearestNow) * sizeof(uint32_t), &now, sizeof(now));
        arena->update_at(vs.depth_pyramid.offset() + uint64_t(kDepthPyramidNearestLast) * sizeof(uint32_t), &last, sizeof(last));
        vs.depth_nearest_frame = ctx.present_counter;
    }
    const uint32_t nearest_shift = chain * (1u + vs.depth_nearest_parity);

    bool dirty = true;
    auto& pass = compute ? vs.depth_pyramid_compute_pass : vs.depth_pyramid_pass;
    const bool other = vs.instance_cull.chosen_by_other;
    emit_cached_view_pass(pass, dirty,
                          compute ? view_pass_name(other, "deferred.pyramid2", "other:deferred.pyramid2")
                                  : view_pass_name(other, "deferred.pyramid", "other:deferred.pyramid"),
                          graph, [&](CachedPassRecording& rec) {
        auto cmd = ctx.backend->create_command_buffer();
        if (!cmd) return;
        struct PushC
        {
            uint32_t depth_id, source_word, source_width, source_height, target_word, width, height, compute_word;
            uint32_t farthest_word, farthest_step, nearest_shift;
        };
        const uint32_t base = static_cast<uint32_t>(vs.depth_pyramid.offset() / sizeof(uint32_t));
        const uint32_t first_width = std::max(vs.visibility_size.x / 2u, 1u);
        const uint32_t first_height = std::max(vs.visibility_size.y / 2u, 1u);
        uint32_t words[kDepthPyramidHeaderWords];
        arena->read_at(vs.depth_pyramid.offset(), words, sizeof(words));

        cmd->begin_recording();
        cmd->push_label("DeferredPath: depth pyramid");
        const uint32_t compute_word = compute ? static_cast<uint32_t>(vs.pixel_words.offset() / sizeof(uint32_t)) : 0xFFFFFFFFu;
        for (uint32_t level = 0; level < vs.depth_pyramid_levels; ++level) {
            // Each level reads the one before.
            if (level != 0u) cmd->record_barrier(GpuWork::Compute, GpuWork::Compute);
            const uint32_t width = std::max(first_width >> level, 1u);
            const uint32_t height = std::max(first_height >> level, 1u);
            const PushC pc{vs.visibility->attachment(1),
                           level == 0 ? 0xFFFFFFFFu : words[3 + level - 1],
                           level == 0 ? vs.visibility_size.x : std::max(first_width >> (level - 1), 1u),
                           level == 0 ? vs.visibility_size.y : std::max(first_height >> (level - 1), 1u),
                           words[3 + level], width, height, compute_word, base + kDepthPyramidFarthest,
                           level < 2u ? level : 2u, nearest_shift};
            DispatchCall dc{};
            dc.pipeline = pipeline.get();
            dc.groups_x = (width + 7u) / 8u;
            dc.groups_y = (height + 7u) / 8u;
            dc.groups_z = 1;
            dc.root_constants_size = sizeof(pc);
            std::memcpy(dc.root_constants, &pc, sizeof(pc));
            cmd->record_dispatch(dc);
        }
        const uint32_t levels = vs.depth_pyramid_levels;
        cmd->pop_label();
        cmd->end_recording();
        arena->update_at(uint64_t(base) * sizeof(uint32_t), &levels, sizeof(levels));
        rec.cmd = std::move(cmd);
        rec.reads.push_back(interface_pointer_cast<IGpuResource>(vs.visibility));
        rec.held.push_back(std::move(pipeline));
        // It reads the visibility depth the raster wrote, with compute raster's after it.
        rec.declare(GpuWork::Compute, {{GpuWork::Compute | GpuWork::Graphics | GpuWork::Transfer, GpuWork::Compute}});
    });
}

void DeferredPath::emit_visibility_resolve_pass(ViewState& vs, const RenderView& render_view, FrameContext& ctx,
                                                IRenderGraph& graph)
{
    if (!vs.visibility || !render_view.batches || !ctx.snippets || !vs.pixel_words.valid()) return;

    // The frame's list of materials decides which evals the shader composes.
    const FrameResolveContext resolve_ctx = ctx.make_resolve_context();
    for (const auto& batch : *render_view.batches) {
        if (batch && batch->material() && batch->pipeline_options().blend_mode != BlendMode::Alpha) {
            ctx.snippets->resolve_material(batch->material().get(), resolve_ctx);
        }
    }

    constexpr uint64_t kFnvBasis = 0xcbf29ce484222325ULL;
    constexpr uint64_t kFnvPrime = 0x100000001b3ULL;
    uint64_t key = kFnvBasis ^ 0x5649'53526573ULL;
    for (auto id : ctx.snippets->frame_materials()) {
        key = (key ^ static_cast<uint64_t>(id)) * kFnvPrime;
    }
    for (auto id : ctx.snippets->frame_shadow_techs()) {
        key = (key ^ static_cast<uint64_t>(id)) * kFnvPrime;
    }
    for (auto id : ctx.snippets->frame_intersects()) {
        key = (key ^ static_cast<uint64_t>(id)) * kFnvPrime;
    }
    key |= 0x1000000000000000ULL;
    auto pipeline = ctx.render_ctx->pipelines().find(PipelineCacheKey{key, PixelFormat::RGBA8, DepthFormat::None, 0});
    if (!pipeline) {
        pipeline = ctx.render_ctx->pipelines().compile_compute(
            string_view(compose_rt_compute(*ctx.snippets, visibility_resolve_main_src, "#define VELK_PIXELS_WRITE\n")), key);
    }
    if (!pipeline) return;

    const auto handle = [&](GBufferAttachment a) { return vs.gbuffer->attachment(static_cast<uint32_t>(a)); };
    struct PushC
    {
        uint32_t shapes_base, globals_base, light_count, lights_base;
        float env_params[2];
        uint32_t extras[4];
        uint32_t env[4];
        uint32_t more[4];
    };
    // No lights here, so their count carries the words of each pixel. See RESOLVE_TINY.
    const PushC pc{0u, render_view.view_globals_base, static_cast<uint32_t>(vs.pixel_words.offset() / sizeof(uint32_t)),
                   0u, {0.f, 0.f},
                   {vs.visibility->attachment(0), vs.visibility_size.x, vs.visibility_size.y, handle(GBufferAttachment::Albedo)},
                   {handle(GBufferAttachment::Normal), handle(GBufferAttachment::WorldPos),
                    handle(GBufferAttachment::MaterialParams), handle(GBufferAttachment::Emissive)},
                   {handle(GBufferAttachment::Specular), 0u, 0u, 0u}};

    bool dirty = true;
    emit_cached_view_pass(vs.visibility_resolve_pass, dirty,
                          view_pass_name(vs.instance_cull.chosen_by_other, "deferred.resolve", "other:deferred.resolve"), graph,
                          [&](CachedPassRecording& rec) {
        auto cmd = ctx.backend->create_command_buffer();
        if (!cmd) return;
        DispatchCall dc{};
        dc.pipeline = pipeline.get();
        dc.groups_x = (vs.visibility_size.x + 7u) / 8u;
        dc.groups_y = (vs.visibility_size.y + 7u) / 8u;
        dc.groups_z = 1;
        dc.root_constants_size = sizeof(pc);
        std::memcpy(dc.root_constants, &pc, sizeof(pc));
        cmd->begin_recording();
        cmd->push_label("DeferredPath: visibility resolve");
        cmd->record_dispatch(dc);
        cmd->pop_label();
        cmd->end_recording();
        rec.cmd = std::move(cmd);
        rec.reads.push_back(interface_pointer_cast<IGpuResource>(vs.visibility));
        rec.writes.push_back(interface_pointer_cast<IGpuResource>(vs.gbuffer));
        rec.held.push_back(std::move(pipeline));
        // It reads the visibility buffer the raster passes and compute raster wrote.
        rec.declare(GpuWork::Compute, {{GpuWork::Compute | GpuWork::Graphics | GpuWork::Transfer, GpuWork::Compute}});
    });
}

void DeferredPath::emit_light_changes_pass(ViewState& vs, const RenderView& render_view, FrameContext& ctx, IRenderGraph& graph)
{
    const LightPool& pool = vs.light_pool;
    const vector<uint32_t>& cuts = vs.instance_cull.ray_top_cuts;
    // What moved comes a frame at a time (render_view.bvh.changed): frames this view made no list
    // for went by unseen, so after any, everything is taken as changed.
    const bool missed = vs.light_changes_frame != kNoLightChangesFrame && vs.light_changes_frame + 1u < ctx.present_counter;
    vs.lights_moved = false;
    vs.light_changes_all = false;
    vs.light_changes_sun = false;
    vs.light_changes_listed = false;
    if (!vs.light_ready || !vs.light_changes.valid() || !vs.light_header.valid() || cuts.empty()
        || !vs.instance_cull.ray_top.valid()) {
        return;
    }
    // The change list is in the light arena; the dispatch over each cut's records takes its size
    // from the cut, in the culling arena.
    auto arena = light_arena(ctx);
    IGpuBuffer* arena_buffer = ctx.resources->shared_buffer(IRenderBackend::kGlobalCulling);
    if (!arena || !arena_buffer) return;
    // From here this frame's list is made, changes or none.
    vs.light_changes_frame = ctx.present_counter;

    vector<uint32_t> words(kLightChangeHeaderWords, 0u);
    uint32_t count = 0;
    bool all = render_view.bvh.changed_all || missed;
    const auto add = [&](const float lo[3], const float hi[3], uint32_t light, uint32_t wakes) {
        uint32_t change[kLightChangeWords] = {};
        std::memcpy(change + kChangeMin, lo, sizeof(float) * 3);
        change[kChangeLight] = light;
        std::memcpy(change + kChangeMax, hi, sizeof(float) * 3);
        change[kChangeWakes] = wakes;
        words.insert(words.end(), change, change + kLightChangeWords);
        ++count;
    };
    // What moved, came or went, as boxes; under a pixel on screen it changes no light that shows.
    vector<WorldBox> boxes;
    if (!all) {
        const mat4& vp = render_view.view_projection;
        const float row = std::sqrt(vp(1, 0) * vp(1, 0) + vp(1, 1) * vp(1, 1) + vp(1, 2) * vp(1, 2));
        const float pixel = row > 0.f && render_view.height > 0 ? 2.f / (row * static_cast<float>(render_view.height)) : 0.f;
        const float cam[3] = {render_view.cam_pos.x, render_view.cam_pos.y, render_view.cam_pos.z};
        for (const auto& box : render_view.bvh.changed) {
            float extent = 0.f;
            float distance = 0.f;
            for (int k = 0; k < 3; ++k) {
                extent = std::max(extent, box.max[k] - box.min[k]);
                const float out = std::max(std::max(box.min[k] - cam[k], cam[k] - box.max[k]), 0.f);
                distance += out * out;
            }
            if (extent < pixel * std::sqrt(distance)) continue;
            boxes.push_back(box);
        }
        // Meshes whose ray data came this frame, after their place was listed without it: rays
        // through them found nothing before.
        const char* mesh_trace = std::getenv("VELK_MESH_TRACE");
        for (const aabb& b : vs.instance_cull.ray_data_arrived) {
            WorldBox box;
            box.min[0] = b.position.x;
            box.min[1] = b.position.y;
            box.min[2] = b.position.z;
            box.max[0] = b.position.x + b.extent.width;
            box.max[1] = b.position.y + b.extent.height;
            box.max[2] = b.position.z + b.extent.depth;
            boxes.push_back(box);
            if (mesh_trace && mesh_trace[0] == '1') {
                VELK_LOG(I, "mesh trace: frame %llu a mesh's ray data came, its box listed as a light change",
                         static_cast<unsigned long long>(ctx.present_counter));
            }
        }
    }
    // Lights, compared with how each was when last listed, so that one drifting a little each
    // frame is listed once the drift adds up to something a shadow could show: a quarter of its
    // size, or for one without a size a five-hundredth of its range; or its brightness by a
    // sixteenth. One without a place that moved changes everything.
    const auto& lights = render_view.lights;
    auto& listed = vs.light_changes_lights;
    bool all_lights = lights.size() != listed.size();
    bool sun_listed = false;
    const auto brightness = [](const GpuLight& l) {
        return (0.2126f * l.color_intensity[0] + 0.7152f * l.color_intensity[1] + 0.0722f * l.color_intensity[2])
             * l.color_intensity[3];
    };
    vector<uint32_t> changed_lights;
    vector<uint32_t> changed_kind;
    for (size_t i = 0; !all_lights && i < lights.size(); ++i) {
        const GpuLight& a = listed[i];
        const GpuLight& b = lights[i];
        const bool same_kind = a.flags[0] == b.flags[0] && std::memcmp(a.direction, b.direction, sizeof(a.direction)) == 0
                            && std::memcmp(a.params, b.params, sizeof(a.params)) == 0;
        float moved = 0.f;
        for (int k = 0; k < 3; ++k) moved += (a.position[k] - b.position[k]) * (a.position[k] - b.position[k]);
        const float least = std::max(0.25f * b.params[3], 0.002f * b.params[0]);
        const bool still = same_kind && moved <= least * least;
        const float was = brightness(a);
        const float now = brightness(b);
        // A light with a shadow map that moves is listed every frame, however little it moved, and
        // once more as it stops: the light changes make its points due wherever its map is not
        // ready, and once it stops, everywhere (LightMotion).
        const bool followed = (i < vs.light_motion.size() && vs.light_motion[i].state == LightMotion::State::Moving)
                           || std::find(vs.light_handing_back.begin(), vs.light_handing_back.end(), uint32_t(i))
                                  != vs.light_handing_back.end();
        if (still && !followed && std::abs(now - was) <= std::max(was, now) / 16.f) continue;
        // Dark before and after, it changes no light wherever it goes (a light switched off
        // still swaying): not listed, so neither shadows nor the probes' history start over.
        if (was <= 0.f && now <= 0.f) {
            listed[i] = b;
            continue;
        }
        // A directional light that moved changes everything, unless its map follows it: then it is
        // listed as any light, and changes only what its map does not cover (velk_change_slots);
        // the bounce changes everywhere, every cell woken.
        const bool directional = a.flags[0] == static_cast<uint32_t>(LightType::Directional)
                              || b.flags[0] == static_cast<uint32_t>(LightType::Directional);
        if (!still && directional && !followed) {
            all_lights = true;
            break;
        }
        if (directional) sun_listed = true;
        // Only moved, by less than its size: points keep what they have of it until their next
        // rays, even where it is all the light a record has (kLightChangeSmall).
        const bool small = same_kind && ((b.params[3] > 0.f && moved < b.params[3] * b.params[3]) || (followed && still))
                        && std::abs(now - was) <= std::max(was, now) / 16.f;
        changed_lights.push_back(static_cast<uint32_t>(i) | (small ? kLightChangeSmall : 0u));
        if (!same_kind) changed_kind.push_back(static_cast<uint32_t>(i));
        listed[i] = b;
    }
    vs.lights_moved = all_lights || !changed_lights.empty();
    // The lights first, then the boxes in what is left, those past it in one box around them all:
    // only what that box could shadow changes, not everything. Everything only when the lights
    // alone leave no room.
    if (all_lights || changed_lights.size() > kLightChanges || (changed_lights.size() == kLightChanges && !boxes.empty())) {
        all = true;
    }
    // The probes' cells each light wakes (kProbeCellLevels): those a width it moved by since it
    // last woke them, or all of them when its brightness changed by a sixteenth or it changed kind.
    auto& wake_at = vs.probe_wake_at;
    auto& wake_brightness = vs.probe_wake_brightness;
    const auto wake_all_at = [&](size_t i) {
        for (uint32_t k = 0; k < kProbeCellLevels; ++k) std::memcpy(&wake_at[(i * kProbeCellLevels + k) * 3], lights[i].position, sizeof(float) * 3);
        wake_brightness[i] = brightness(lights[i]);
    };
    if (all || wake_brightness.size() != lights.size()) {
        wake_at.resize(lights.size() * kProbeCellLevels * 3);
        wake_brightness.resize(lights.size());
        for (size_t i = 0; i < lights.size(); ++i) wake_all_at(i);
    }
    const auto wakes_of = [&](size_t i) -> uint32_t {
        const GpuLight& b = lights[i];
        const float was = wake_brightness[i];
        const float now = brightness(b);
        bool kind = false;
        for (uint32_t c : changed_kind) kind = kind || c == i;
        if (kind || std::abs(now - was) > std::max(was, now) / 16.f) {
            wake_all_at(i);
            return ~0u;
        }
        uint32_t wakes = 0;
        for (uint32_t k = 0; k < kProbeCellLevels; ++k) {
            float* at = &wake_at[(i * kProbeCellLevels + k) * 3];
            float moved = 0.f;
            for (int c = 0; c < 3; ++c) moved += (at[c] - b.position[c]) * (at[c] - b.position[c]);
            const float width = std::ldexp(1.f, static_cast<int>(k) - 3);
            if (moved < width * width) continue;
            wakes |= 1u << k;
            std::memcpy(at, b.position, sizeof(float) * 3);
        }
        return wakes;
    };
    if (!all) {
        for (uint32_t i : changed_lights) {
            const uint32_t index = i & ~kLightChangeSmall;
            const GpuLight& light = lights[index];
            add(light.position, light.position, i, wakes_of(index));
        }
        const uint32_t room = kLightChanges - count;
        for (size_t b = 0; b < boxes.size(); ++b) {
            if (b < room) {
                add(boxes[b].min, boxes[b].max, kLightNone, ~0u);
                continue;
            }
            uint32_t* last = words.data() + kLightChangeHeaderWords + (count - 1u) * kLightChangeWords;
            for (int k = 0; k < 3; ++k) {
                float lo;
                float hi;
                std::memcpy(&lo, last + kChangeMin + k, sizeof(float));
                std::memcpy(&hi, last + kChangeMax + k, sizeof(float));
                lo = std::min(lo, boxes[b].min[k]);
                hi = std::max(hi, boxes[b].max[k]);
                std::memcpy(last + kChangeMin + k, &lo, sizeof(float));
                std::memcpy(last + kChangeMax + k, &hi, sizeof(float));
            }
            last[kChangeWakes] = ~0u;
        }
    }
    // Everything changed: every light counts as listed as it is now.
    if (all) {
        listed.resize(lights.size());
        if (!lights.empty()) std::memcpy(listed.data(), lights.data(), lights.size() * sizeof(GpuLight));
    }
    // Now and then, how often light changed.
    if (all || count != 0) {
        ++vs.light_change_frames;
        vs.light_change_count += all ? 0u : count;
        vs.light_change_all += all ? 1u : 0u;
    }
    if (ctx.present_counter >= vs.light_change_log_frame + 120u) {
        if (vs.light_change_frames != 0) {
            VELK_LOG(I, "light changes: in %u of the last %u frames, %u boxes and lights, %u times everything",
                     vs.light_change_frames, static_cast<unsigned>(ctx.present_counter - vs.light_change_log_frame),
                     vs.light_change_count, vs.light_change_all);
        }
        vs.light_change_log_frame = ctx.present_counter;
        vs.light_change_frames = vs.light_change_count = vs.light_change_all = 0;
    }
    // For the probes' cells: everything changed wakes them all, else the list names what wakes
    // those near it.
    vs.light_changes_all = all;
    vs.light_changes_sun = sun_listed && !all;
    vs.light_changes_listed = !all && count != 0;
    // Nothing changed: no light is traced again.
    if (!all && count == 0) return;
    words[kChangeListCount] = all ? 0u : count;
    words[kChangeListAll] = all ? 1u : 0u;
    if (all) words.resize(kLightChangeHeaderWords);
    arena->update_at(vs.light_changes.offset(), words.data(), words.size() * sizeof(uint32_t));

    auto pipeline = compose_deferred_compute_pipeline(ctx, light_changes_main_src, 0x4c43'4847'4553ULL, false, 5u);
    if (!pipeline) return;
    DeferredComputePushC pc{};
    pc.globals_base = render_view.view_globals_base;
    pc.cam_pos[0] = render_view.cam_pos.x;
    pc.cam_pos[1] = render_view.cam_pos.y;
    pc.cam_pos[2] = render_view.cam_pos.z;
    pc.light_count = static_cast<uint32_t>(lights.size());
    pc.cells_header = static_cast<uint32_t>(vs.light_header.offset() / sizeof(uint32_t));
    pc.lights_base = render_view.lights_base;
    pc.spare1 = instance_ray_top_word(vs.instance_cull);
    pc.spare3 = pool.word();
    pc.spare4 = static_cast<uint32_t>(vs.light_changes.offset() / sizeof(uint32_t));
    bool dirty = true;
    emit_cached_view_pass(vs.light_changes_pass, dirty,
                          view_pass_name(vs.instance_cull.chosen_by_other, "deferred.light_changes", "other:deferred.light_changes"),
                          graph, [&](CachedPassRecording& rec) {
        auto cmd = ctx.backend->create_command_buffer();
        if (!cmd) return;
        cmd->begin_recording();
        cmd->push_label("DeferredPath: light changes");
        // Each kept cut's placed records, a group per 64 as the drawing counts them.
        for (uint32_t c = 0; c < cuts.size(); ++c) {
            DispatchCall dc{};
            dc.pipeline = pipeline.get();
            dc.groups_y = 1;
            dc.groups_z = 1;
            DeferredComputePushC cut_pc = pc;
            cut_pc.spare2 = c;
            dc.root_constants_size = sizeof(cut_pc);
            std::memcpy(dc.root_constants, &cut_pc, sizeof(cut_pc));
            cmd->record_dispatch_indirect(dc, arena_buffer, uint64_t(cuts[c] + 8u) * sizeof(uint32_t));
        }
        // Then the pieces of the records it altered, a thread a page of the pool: stale only where
        // the change is in their own way.
        if (pool.pages() != 0) {
            cmd->record_barrier(GpuWork::Compute, GpuWork::Compute);
            DispatchCall pieces{};
            pieces.pipeline = pipeline.get();
            pieces.groups_x = (pool.pages() + 63u) / 64u;
            pieces.groups_y = 1;
            pieces.groups_z = 1;
            DeferredComputePushC pieces_pc = pc;
            pieces_pc.mode = 1u;
            pieces.root_constants_size = sizeof(pieces_pc);
            std::memcpy(pieces.root_constants, &pieces_pc, sizeof(pieces_pc));
            cmd->record_dispatch(pieces);
        }
        cmd->pop_label();
        cmd->end_recording();
        rec.cmd = std::move(cmd);
        rec.held.push_back(pipeline);
        // It reads the culling's records and draw counts, and the light lists.
        rec.declare(GpuWork::Compute | GpuWork::Indirect,
                    {{GpuWork::Compute | GpuWork::Transfer, GpuWork::Compute | GpuWork::Indirect}});
    });
}

void DeferredPath::emit_light_claim_pass(ViewState& vs, const RenderView& render_view, FrameContext& ctx, IRenderGraph& graph)
{
    const LightPool& pool = vs.light_pool;
    if (!vs.visibility || !vs.gbuffer || !vs.light_ready || !vs.pixel_words.valid()) return;

    // Where the device has subgroup ballot in compute, the marks of pages read are taken once a
    // subgroup for each page (velk_light_mark_read, VELK_CLAIM_SUBGROUP); else an atomic a pixel.
    // VELK_NO_CLAIM_SUBGROUP=1: an atomic a pixel even where the device has ballot.
    const char* no_subgroup = std::getenv("VELK_NO_CLAIM_SUBGROUP");
    const bool ballot = ctx.backend->supports_compute_subgroup_ballot() && !(no_subgroup && no_subgroup[0] == '1');
    const uint64_t kKey = ballot ? 0x4c69'6768'7443'6c6eULL : 0x4c69'6768'7443'6c6dULL;
    auto found = ctx.render_ctx->pipelines().find(PipelineCacheKey{kKey, PixelFormat::RGBA8, DepthFormat::None, 0});
    IGpuPipeline::Ptr pipeline = found;
    if (!pipeline) {
        const string source = with_define(light_claim_src, ballot ? string_view("#extension GL_KHR_shader_subgroup_ballot : require\n"
                                                                              "#define VELK_CLAIM_SUBGROUP 1\n")
                                                                  : string_view{});
        pipeline = ctx.render_ctx->pipelines().compile_compute(string_view(source), kKey);
    }
    constexpr uint64_t kSearchKey = 0x4c69'6768'7453'7263ULL;
    auto found_search = ctx.render_ctx->pipelines().find(PipelineCacheKey{kSearchKey, PixelFormat::RGBA8, DepthFormat::None, 0});
    auto search_pipeline = found_search ? found_search : ctx.render_ctx->pipelines().compile_compute(light_search_src, kSearchKey);
    // The lights listed for tracing, built on the deferred prelude, which has the lights and the
    // walk, and the light grid. Without the light header there is no grid yet: nothing is traced.
    const bool trace = vs.light_header.valid();
    // Its three shaders: the sizes, a shader of its own without the walk; the one values and the
    // points, on the deferred prelude.
    constexpr uint64_t kArgsKey = 0x4c69'6768'7454'4172ULL;
    IGpuPipeline::Ptr args_pipeline;
    if (trace) {
        auto found_args = ctx.render_ctx->pipelines().find(PipelineCacheKey{kArgsKey, PixelFormat::RGBA8, DepthFormat::None, 0});
        args_pipeline = found_args ? found_args : ctx.render_ctx->pipelines().compile_compute(light_trace_args_src, kArgsKey);
    }
    // VELK_LIGHT_RECEIVERS=1 (debug): both count their rays and steps by the size on screen of
    // what they trace for (the light pool's debug block).
    const bool receivers = trace && light_receivers();
    const string_view receivers_head = receivers ? string_view("#define VELK_LIGHT_RECEIVERS\n") : string_view{};
    const uint64_t receivers_tag = receivers ? 0x5245'4356'0000'0002ULL : 0ull;
    auto trace_pipeline = trace ? compose_deferred_compute_pipeline(ctx, receivers_head, 0x4c50'5452'4143ULL ^ receivers_tag, false,
                                                                    5u, light_trace_ones_src)
                                : IGpuPipeline::Ptr{};
    auto points_pipeline = trace ? compose_deferred_compute_pipeline(ctx, receivers_head, 0x4c50'5452'4150ULL ^ receivers_tag, false,
                                                                     5u, light_trace_points_src)
                                 : IGpuPipeline::Ptr{};
    if (!pipeline || !search_pipeline || (trace && (!args_pipeline || !trace_pipeline || !points_pipeline))) return;

    struct PushC
    {
        uint32_t ids_word, width, height, pool_word;
        float light_pixels;
        uint32_t lights;
        uint32_t position_id;
        uint32_t mode;  // 0 the screen's pixels; after the search, 1 the dispatch of 2, which claims again
    };
    // What a first trace casts a ray a point to: the scene's lit lights, as many as a point has
    // slots. A dark light takes no slot (velk_light_slots_at), so no ray either.
    uint32_t lit = 0;
    for (const GpuLight& l : render_view.lights) {
        const float bright = (0.2126f * l.color_intensity[0] + 0.7152f * l.color_intensity[1] + 0.0722f * l.color_intensity[2])
                           * l.color_intensity[3];
        if (bright > 0.f) ++lit;
    }
    const uint32_t lights = std::min(lit, kLightSlots);
    const PushC pc{pixel_ids_word(vs), vs.visibility_size.x, vs.visibility_size.y, pool.word(), kLightPixels, lights,
                   vs.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::WorldPos)), 0u};
    PushC replay_args_pc = pc;
    replay_args_pc.mode = 1u;
    PushC replay_pc = pc;
    replay_pc.mode = 2u;
    static_assert(sizeof(PushC) == sizeof(vs.light_claim_recorded), "What the claim was recorded with");
    DeferredComputePushC trace_pc{};
    trace_pc.globals_base = render_view.view_globals_base;
    trace_pc.cam_pos[0] = render_view.cam_pos.x;
    trace_pc.cam_pos[1] = render_view.cam_pos.y;
    trace_pc.cam_pos[2] = render_view.cam_pos.z;
    trace_pc.light_count = static_cast<uint32_t>(render_view.lights.size());
    trace_pc.cells_header = trace ? static_cast<uint32_t>(vs.light_header.offset() / sizeof(uint32_t)) : 0u;
    trace_pc.lights_base = render_view.lights_base;
    trace_pc.spare3 = pool.word();
    // The light's level, as the culling's error on screen, for the log.
    const float light_level = kLodMaxErrorPixels * kLightPixels / kLodElementPixels;
    std::memcpy(&trace_pc.spare5, &light_level, sizeof(float));
    // The lanes a point spreads its rays over when the trace spreads them (while they would not
    // fill the device): a ray each of its lights at most (velk_points_trace_point), rounded up to
    // a power of two, up to kLightSlots.
    const uint32_t point_rays = std::min(std::max(lights, 1u), kLightSlots);
    uint32_t ray_lanes = 1u;
    while (ray_lanes < point_rays) ray_lanes *= 2u;
    trace_pc.spare1 = ray_lanes;
    // Recorded every frame: the trace follows the view's globals and lights.
    std::memcpy(vs.light_claim_recorded, &pc, sizeof(pc));
    const bool other = vs.instance_cull.chosen_by_other;
    IGpuBuffer* arena_buffer = ctx.resources->shared_buffer(IRenderBackend::kGlobalLight);
    // One dispatch of a chain: of groups_x by groups_y groups, or with args_word one whose size
    // the light arena holds at that word. Each after the first reads what the one before wrote.
    // With a mark, the pass's time up to the end of this step shows under that label.
    struct Step
    {
        const IGpuPipeline::Ptr* used;
        const void* pc;
        uint32_t pc_size;
        uint32_t groups_x;
        uint32_t groups_y;
        uint32_t args_word;
        const char* mark = nullptr;
    };
    // A chain as one pass: the claim; the search; the trace.
    const auto emit_chain = [&](IRenderPass::Ptr& pass, const char* name, const char* label, bool reads_pixels,
                                std::initializer_list<Step> steps) {
        bool dirty = true;
        emit_cached_view_pass(pass, dirty, name, graph, [&](CachedPassRecording& rec) {
            auto cmd = ctx.backend->create_command_buffer();
            if (!cmd) return;
            cmd->begin_recording();
            cmd->push_label(label);
            bool first = true;
            GpuWork work = GpuWork::Compute;
            for (const Step& s : steps) {
                if (!first) cmd->record_barrier(GpuWork::Compute, GpuWork::Compute | GpuWork::Indirect);
                first = false;
                DispatchCall dc{};
                dc.pipeline = s.used->get();
                dc.groups_x = s.groups_x;
                dc.groups_y = s.groups_y;
                dc.groups_z = 1;
                dc.root_constants_size = s.pc_size;
                std::memcpy(dc.root_constants, s.pc, s.pc_size);
                if (s.args_word != 0u) {
                    cmd->record_dispatch_indirect(dc, arena_buffer, uint64_t(s.args_word) * sizeof(uint32_t));
                    work |= GpuWork::Indirect;
                } else {
                    cmd->record_dispatch(dc);
                }
                if (s.mark) cmd->record_timestamp(s.mark);
                rec.held.push_back(*s.used);
            }
            cmd->pop_label();
            cmd->end_recording();
            rec.cmd = std::move(cmd);
            if (reads_pixels) {
                rec.reads.push_back(interface_pointer_cast<IGpuResource>(vs.visibility));
                // The claim reads each pixel's position and triangle size from the G-buffer.
                rec.reads.push_back(interface_pointer_cast<IGpuResource>(vs.gbuffer));
            }
            // What the culling, the visibility buffer and its resolve, the light maps and the
            // claims of blended surfaces wrote.
            rec.declare(work, {{GpuWork::Compute | GpuWork::Graphics | GpuWork::Transfer, GpuWork::Compute | GpuWork::Indirect}});
        });
    };
    // The claim over the fragments of blended surfaces drawn by their clusters, which the
    // visibility buffer does not hold: their draws with no colour against its depth, their
    // fragments claiming as its pixels do. Their push constants: the draw's, then the claim's.
    IGpuTexture* blended_depth = vs.visibility->depth_attachment();
    const bool blended = ctx.backend->supports_fragment_stores() && render_view.batches && blended_depth
                      && !vs.cut_draw_words.own_clusters.empty();
    uint32_t blended_pc[3] = {pool.word(), 0u, lights};
    std::memcpy(&blended_pc[1], &kLightPixels, sizeof(float));
    const bool blended_changed = vs.transparent_dirty || blended_depth != vs.last_claim_blended_depth
                              || std::memcmp(blended_pc, vs.light_claim_blended_recorded, sizeof(blended_pc)) != 0;
    const auto emit_blended = [&](IRenderPass::Ptr& pass, const char* name, const char* label) {
        bool dirty = blended_changed;
        emit_cached_view_pass(pass, dirty, name, graph, [&](CachedPassRecording& rec) {
            const auto& own = vs.cut_draw_words.own_clusters;
            auto resolve = [&](const IBatch& b) -> IGpuPipeline* {
                // Only clusters of meshes: the quads' instances are not where the claim again
                // finds a fragment's instance (light_claim_src reads the instance list).
                if (b.draws_quads() || std::find(own.begin(), own.end(), &b) == own.end()) return nullptr;
                auto p = resolve_or_compile_blended_claim(*ctx.render_ctx, b, own);
                if (!p) return nullptr;
                IGpuPipeline* raw = p.get();
                rec.held.push_back(std::move(p));
                return raw;
            };
            vector<DrawCall> draw_calls;
            const FrameResolveContext resolve_ctx = ctx.make_resolve_context();
            emit_draw_calls(draw_calls, *render_view.batches, *ctx.frame_buffer, *ctx.resources,
                            default_streams(*ctx.render_ctx), render_view.view_globals_base, resolve,
                            render_view.has_frustum ? &render_view.frustum : nullptr, ctx.snippets, &resolve_ctx,
                            false, &vs.cut_draw_words);
            if (draw_calls.empty()) return;
            const uint32_t constants[3] = {blended_pc[0], blended_pc[1], blended_pc[2]};
            for (DrawCall& call : draw_calls) {
                std::memcpy(call.root_constants + sizeof(uint32_t), constants, sizeof(constants));
                call.root_constants_size = sizeof(uint32_t) + sizeof(constants);
            }
            auto cmd = ctx.backend->create_command_buffer();
            if (!cmd) return;
            DepthAttachment depth_att{};
            depth_att.texture = blended_depth;
            depth_att.clear = false;
            cmd->begin_recording();
            cmd->push_label(label);
            cmd->record_begin_rendering(array_view<const ColorAttachment>(), &depth_att);
            cmd->set_viewport(render_view.viewport);
            cmd->record_draws({draw_calls.data(), draw_calls.size()});
            cmd->record_end_rendering();
            cmd->pop_label();
            cmd->end_recording();
            rec.cmd = std::move(cmd);
            rec.reads.push_back(interface_pointer_cast<IGpuResource>(vs.visibility));
            // Its fragments claim as the claim's pixels do, against the visibility depth, from
            // draw arguments the culling wrote.
            rec.declare(GpuWork::Graphics | GpuWork::Indirect,
                        {{GpuWork::Compute | GpuWork::Graphics | GpuWork::Transfer, GpuWork::Graphics | GpuWork::Indirect}});
        });
    };
    emit_chain(vs.light_claim_pass, view_pass_name(other, "deferred.light_claim", "other:deferred.light_claim"),
               "DeferredPath: light claim", true,
               {{&pipeline, &pc, sizeof(pc), (vs.visibility_size.x + 7u) / 8u, (vs.visibility_size.y + 7u) / 8u, 0u}});
    if (blended) {
        emit_blended(vs.light_claim_blended_pass,
                     view_pass_name(other, "deferred.light_claim_blended", "other:deferred.light_claim_blended"),
                     "DeferredPath: light claim blended");
        vs.last_claim_blended_depth = blended_depth;
        std::memcpy(vs.light_claim_blended_recorded, blended_pc, sizeof(blended_pc));
    }
    // Then the records it put on the search list, a work group each.
    struct SearchPushC
    {
        uint32_t pool_word, globals_base;
        float light_pixels;
        uint32_t lights;
    };
    const SearchPushC search_pc{pool.word(), render_view.view_globals_base, kLightPixels, lights};
    // Its groups past the search list's make the pieces the claim asked for. The records it lays
    // out list their coarse light now. Then the claim again, over only the pixels and blended
    // fragments the claim listed for it (those whose record or piece the search laid out or made):
    // their points listed this frame, the coarser light showing until they are traced. Its size
    // comes from what was listed, so a frame that listed none claims nothing again.
    emit_chain(vs.light_search_pass, view_pass_name(other, "deferred.light_search", "other:deferred.light_search"),
               "DeferredPath: light search", true,
               {{&search_pipeline, &search_pc, sizeof(search_pc), kLightSearchCapacity + kLightSplitCapacity, 1u, 0u},
                {&pipeline, &replay_args_pc, sizeof(replay_args_pc), 1u, 1u, 0u},
                {&pipeline, &replay_pc, sizeof(replay_pc), 0u, 0u, pool.word() + kLightPoolReplayArgs}});
    // Then the trace: what the claims listed sizes its dispatches (a group), then the one
    // values, a work group each, then the points.
    if (trace && arena_buffer) {
        emit_chain(vs.light_trace_pass, view_pass_name(other, "deferred.light_trace", "other:deferred.light_trace"),
                   "DeferredPath: light trace", false,
                   {{&args_pipeline, &trace_pc, sizeof(trace_pc), 1u, 1u, 0u},
                    {&trace_pipeline, &trace_pc, sizeof(trace_pc), 0u, 0u, pool.word() + kLightPoolTraceArgs, "one values"},
                    {&points_pipeline, &trace_pc, sizeof(trace_pc), 0u, 0u, pool.word() + kLightPoolPointArgs, "points"}});
    }
}

void DeferredPath::emit_light_probes_pass(ViewState& vs, const RenderView& render_view, FrameContext& ctx, IRenderGraph& graph)
{
    const LightPool& pool = vs.light_pool;
    if (!vs.gbuffer || !ctx.snippets || vs.gbuffer_size.x == 0 || vs.gbuffer_size.y == 0) return;
    // Its stores come from ensure_arena_words, before anything is recorded.
    const uint32_t probes = vs.light_probe_count;
    if (probes == 0) return;
    // The probe grid the shaders work out from the G-buffer's size, which the stores must hold.
    const uint32_t across = (vs.gbuffer_size.x + kLightProbePixels - 1u) / kLightProbePixels;
    const uint32_t down = (vs.gbuffer_size.y + kLightProbePixels - 1u) / kLightProbePixels;
    if (across * down > probes) return;
    vs.light_probe_parity ^= 1u;
    const auto store_word = [&](uint32_t which) {
        return static_cast<uint32_t>(vs.light_probes[which].offset() / sizeof(uint32_t));
    };

    // A hit's albedo comes from its draw's shading summary, so the pass composes no material
    // code and depends only on the frame's intersects.
    constexpr uint64_t kFnvPrime = 0x100000001b3ULL;
    // With a moving light's shadow map this frame, the hits read it too (VELK_LIGHT_MAPS).
    const bool maps = vs.light_map_count != 0;
    // While VELK_LIGHT_READ names pixels, the probes under them log their rays (VELK_PROBE_READS).
    const bool reads = pool.reads;
    // VELK_NO_PROBE_PRIOR=1: a young cell's probe shows its cell's own rays alone, without the
    // last frame's probe at its place (VELK_NO_PROBE_PRIOR).
    const char* no_prior_env = std::getenv("VELK_NO_PROBE_PRIOR");
    const bool no_prior = no_prior_env && no_prior_env[0] == '1';
    // VELK_PROBE_PRIOR_COUNTS=1: the probes count for the log how often they found the last frame's
    // probe and a cell the next width up (VELK_PROBE_PRIOR_COUNTS).
    const char* prior_counts_env = std::getenv("VELK_PROBE_PRIOR_COUNTS");
    const bool prior_counts = prior_counts_env && prior_counts_env[0] == '1';
    // VELK_DIRECT_RAYS=1: a hit's direct light by one shadow ray (VELK_PROBE_DIRECT_RAYS).
    const bool sampled = direct_rays_enabled();
    uint64_t key = 0xcbf29ce484222325ULL ^ 0x4c50'524f'4245'0002ULL ^ (maps ? kLightMapsVariant : 0ull)
                 ^ (reads ? 0x5052'5244'0000'0001ULL : 0ull) ^ (no_prior ? 0x4e50'5249'0000'0001ULL : 0ull)
                 ^ (prior_counts ? 0x5043'4e54'0000'0001ULL : 0ull) ^ (sampled ? kProbeDirectRaysVariant : 0ull);
    for (auto id : ctx.snippets->frame_intersects()) key = (key ^ static_cast<uint64_t>(id)) * kFnvPrime;
    key |= 0x2000000000000000ULL;
    auto pipeline = ctx.render_ctx->pipelines().find(PipelineCacheKey{key, PixelFormat::RGBA8, DepthFormat::None, 0});
    if (!pipeline) {
        string main_src;
        if (maps) main_src += "#define VELK_LIGHT_MAPS\n";
        if (reads) main_src += "#define VELK_PROBE_READS\n";
        if (no_prior) main_src += "#define VELK_NO_PROBE_PRIOR\n";
        if (prior_counts) main_src += "#define VELK_PROBE_PRIOR_COUNTS\n";
        if (sampled) main_src += "#define VELK_PROBE_DIRECT_RAYS\n";
        main_src += light_probes_main_src;
        pipeline = ctx.render_ctx->pipelines().compile_compute(string_view(compose_rt_trace(*ctx.snippets, string_view(main_src), kLightProbeGroupThreads, "#define VELK_LIGHT_WRITE\n")), key);
    }
    if (!pipeline) return;
    // The filter traces nothing: the RT prelude and the filter alone.
    constexpr uint64_t kFilterKey = 0x4c50'4649'4c54'0001ULL;
    auto filter_pipeline = ctx.render_ctx->pipelines().find(PipelineCacheKey{kFilterKey, PixelFormat::RGBA8, DepthFormat::None, 0});
    if (!filter_pipeline) {
        string src = with_defines(rt_compute_prelude_src, "#define VELK_LIGHT_WRITE\n");
        src += light_probes_filter_src;
        filter_pipeline = ctx.render_ctx->pipelines().compile_compute(string_view(src), kFilterKey);
    }
    if (!filter_pipeline) return;

    RtPushC pc{};
    pc.shapes_base = light_pool_word(vs);
    pc.globals_base = render_view.view_globals_base;
    pc.light_count = static_cast<uint32_t>(render_view.lights.size());
    pc.lights_base = render_view.lights_base;
    pc.env_params[0] = render_view.env.intensity;
    pc.env_params[1] = render_view.env.rotation_rad;
    const uint32_t rays_word = static_cast<uint32_t>(vs.light_probe_rays.offset() / sizeof(uint32_t));
    pc.extras[0] = rays_word;
    pc.extras[1] = vs.gbuffer_size.x | (vs.gbuffer_size.y << 16u);
    pc.extras[2] = vs.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::WorldPos));
    pc.extras[3] = vs.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::Normal));
    pc.env[0] = render_view.env.material_id;
    pc.env[1] = render_view.env.texture_id;
    pc.env[2] = vs.light_header.valid() ? static_cast<uint32_t>(vs.light_header.offset() / sizeof(uint32_t)) : 0u;
    pc.env[3] = store_word(vs.light_probe_parity ^ 1u);
    // The cells (more.x); the frame everything last changed (more.y), from which every cell takes
    // new rays again; and this frame's change list (more.z), whose lights and boxes wake the cells
    // near them. emit_light_changes_pass runs first and sets these on every path.
    const uint32_t cells_word = vs.probe_cells.valid() ? static_cast<uint32_t>(vs.probe_cells.offset() / sizeof(uint32_t)) : kLightNone;
    if (vs.light_changes_all || vs.light_changes_sun) vs.probe_cells_woken = static_cast<uint32_t>(ctx.present_counter);
    // VELK_PROBES_OWN_RAYS=1: every probe casts its own rays, none reads or adds to a cell, to tell
    // what the cells show from the rest.
    const char* own_rays = std::getenv("VELK_PROBES_OWN_RAYS");
    pc.more[0] = own_rays && own_rays[0] == '1' ? kLightNone : cells_word;
    pc.more[1] = vs.probe_cells_woken;
    pc.more[2] = vs.light_changes_listed ? static_cast<uint32_t>(vs.light_changes.offset() / sizeof(uint32_t)) : kLightNone;
    // The probes that cast rays (more.w), which the decide fills and the trace (bit 31) reads.
    const uint32_t list_word = static_cast<uint32_t>(vs.light_probe_list.offset() / sizeof(uint32_t));
    pc.more[3] = list_word;
    RtPushC trace_pc = pc;
    trace_pc.more[3] = list_word | 0x80000000u;
    // The probe list, whose count sizes the trace, is in the light arena.
    IGpuBuffer* arena_buffer = ctx.resources->shared_buffer(IRenderBackend::kGlobalLight);
    if (!arena_buffer) return;
    // The filter: the ray store into this frame's store; then the cells no probe reads any more.
    RtPushC filter_pc = pc;
    filter_pc.extras[2] = store_word(vs.light_probe_parity);
    filter_pc.extras[3] = 0u;
    filter_pc.env[3] = cells_word;
    RtPushC age_pc = filter_pc;
    age_pc.extras[3] = 1u;

    bool dirty = true;
    emit_cached_view_pass(vs.light_probes_pass, dirty,
                          view_pass_name(vs.instance_cull.chosen_by_other, "deferred.light_probes", "other:deferred.light_probes"),
                          graph, [&](CachedPassRecording& rec) {
        auto cmd = ctx.backend->create_command_buffer();
        if (!cmd) return;
        // The decide, a thread a probe; then the trace, kLightProbeRays threads a probe, four
        // probes of the list a group, as many groups as the decide counted.
        DispatchCall dc{};
        dc.pipeline = pipeline.get();
        dc.groups_x = (across * down + kLightProbeGroupThreads - 1u) / kLightProbeGroupThreads;
        dc.groups_y = 1;
        dc.groups_z = 1;
        dc.root_constants_size = sizeof(pc);
        std::memcpy(dc.root_constants, &pc, sizeof(pc));
        DispatchCall tc = dc;
        std::memcpy(tc.root_constants, &trace_pc, sizeof(trace_pc));
        cmd->begin_recording();
        cmd->push_label("DeferredPath: light probes");
        cmd->record_dispatch(dc);
        // The trace takes the list and its size the decide wrote.
        cmd->record_barrier(GpuWork::Compute, GpuWork::Compute | GpuWork::Indirect);
        cmd->record_dispatch_indirect(tc, arena_buffer, uint64_t(list_word + 1u) * sizeof(uint32_t));
        // The filter: a thread a probe, over what the trace wrote. It empties the list the trace
        // took its size from.
        cmd->record_barrier(GpuWork::Compute | GpuWork::Indirect, GpuWork::Compute);
        DispatchCall filter{};
        filter.pipeline = filter_pipeline.get();
        filter.groups_x = (across * down + 63u) / 64u;
        filter.groups_y = 1;
        filter.groups_z = 1;
        filter.root_constants_size = sizeof(filter_pc);
        std::memcpy(filter.root_constants, &filter_pc, sizeof(filter_pc));
        cmd->record_dispatch(filter);
        // A thread a cell slot. It reads and writes only the cells, which the filter does not
        // touch, so it needs no barrier after it.
        if (cells_word != kLightNone) {
            DispatchCall age{};
            age.pipeline = filter_pipeline.get();
            age.groups_x = kProbeCellSlots / 64u;
            age.groups_y = 1;
            age.groups_z = 1;
            age.root_constants_size = sizeof(age_pc);
            std::memcpy(age.root_constants, &age_pc, sizeof(age_pc));
            cmd->record_dispatch(age);
        }
        cmd->pop_label();
        cmd->end_recording();
        rec.cmd = std::move(cmd);
        rec.reads.push_back(interface_pointer_cast<IGpuResource>(vs.gbuffer));
        rec.held.push_back(pipeline);
        rec.held.push_back(filter_pipeline);
        // What the culling, the resolve and the light trace wrote.
        rec.declare(GpuWork::Compute | GpuWork::Indirect,
                    {{GpuWork::Compute | GpuWork::Graphics | GpuWork::Transfer, GpuWork::Compute | GpuWork::Indirect}});
    });
}

void DeferredPath::emit_reflection_pass(ViewState& vs, const RenderView& render_view, FrameContext& ctx, IRenderGraph& graph)
{
    if (!vs.traced_reflections || !vs.gbuffer || !ctx.snippets || vs.gbuffer_size.x == 0 || vs.gbuffer_size.y == 0) return;
    const uint32_t width = vs.gbuffer_size.x;
    const uint32_t height = vs.gbuffer_size.y;
    if (!vs.reflect_samples || vs.reflect_size != vs.gbuffer_size) {
        TextureDesc td{};
        td.width = static_cast<int>(width);
        td.height = static_cast<int>(height);
        td.format = PixelFormat::RGBA16F;
        td.usage = TextureUsage::Storage;
        td.sampler.wrap_s = SamplerAddressMode::ClampToEdge;
        td.sampler.wrap_t = SamplerAddressMode::ClampToEdge;
        td.sampler.mag_filter = SamplerFilter::Nearest;
        td.sampler.min_filter = SamplerFilter::Nearest;
        td.sampler.mipmap_mode = SamplerMipmapMode::Nearest;
        vs.reflect_result[0] = graph.resources().create_render_texture(td);
        vs.reflect_result[1] = graph.resources().create_render_texture(td);
        // A sample a 2 by 2 block, every one written each frame.
        td.width = static_cast<int>((width + 1u) / 2u);
        td.height = static_cast<int>((height + 1u) / 2u);
        vs.reflect_samples = graph.resources().create_render_texture(td);
        vs.reflect_size = vs.gbuffer_size;
        vs.reflect_fresh = true;
    }
    if (!vs.reflect_samples || !vs.reflect_result[0] || !vs.reflect_result[1]) return;

    // Still: the camera neither moved nor turned and nothing was listed as changed
    // (emit_light_changes_pass runs first). Once the glossy blend holds all it takes and a full
    // turn of each block's four pixels more, the last result is kept as it is, nothing run.
    const bool camera_same = std::memcmp(&vs.reflect_view, &render_view.view_projection, sizeof(mat4)) == 0
                          && std::memcmp(&vs.reflect_cam, &render_view.cam_pos, sizeof(vec3)) == 0;
    vs.reflect_view = render_view.view_projection;
    vs.reflect_cam = render_view.cam_pos;
    const bool still = camera_same && !vs.reflect_fresh && !vs.light_changes_all && !vs.light_changes_listed;
    vs.reflect_still = still ? std::min(vs.reflect_still + 1u, kReflectStillFrames) : 0u;
    if (vs.reflect_still >= kReflectStillFrames) return;

    // The trace is the probes' shader with VELK_REFLECT: their hit shading, no material code.
    constexpr uint64_t kFnvPrime = 0x100000001b3ULL;
    const bool maps = vs.light_map_count != 0;
    // VELK_DIRECT_RAYS=1: a hit's direct light by one shadow ray (VELK_PROBE_DIRECT_RAYS).
    const bool sampled = direct_rays_enabled();
    uint64_t key = 0xcbf29ce484222325ULL ^ 0x5245'464c'4543'0001ULL ^ (maps ? kLightMapsVariant : 0ull)
                 ^ (sampled ? kProbeDirectRaysVariant : 0ull);
    for (auto id : ctx.snippets->frame_intersects()) key = (key ^ static_cast<uint64_t>(id)) * kFnvPrime;
    key |= 0x2000000000000000ULL;
    auto pipeline = ctx.render_ctx->pipelines().find(PipelineCacheKey{key, PixelFormat::RGBA8, DepthFormat::None, 0});
    if (!pipeline) {
        string main_src;
        main_src += "#define VELK_REFLECT 1\n";
        if (maps) main_src += "#define VELK_LIGHT_MAPS\n";
        if (sampled) main_src += "#define VELK_PROBE_DIRECT_RAYS\n";
        main_src += light_probes_main_src;
        pipeline = ctx.render_ctx->pipelines().compile_compute(string_view(compose_rt_trace(*ctx.snippets, string_view(main_src), kReflectGroupThreads, "#define VELK_LIGHT_WRITE\n")), key);
    }
    if (!pipeline) return;
    constexpr uint64_t kResolveKey = 0x5245'464c'5253'0001ULL;
    auto resolve_pipeline = ctx.render_ctx->pipelines().find(PipelineCacheKey{kResolveKey, PixelFormat::RGBA8, DepthFormat::None, 0});
    if (!resolve_pipeline) {
        string src;
        src += rt_compute_prelude_src;
        src += reflect_resolve_src;
        resolve_pipeline = ctx.render_ctx->pipelines().compile_compute(string_view(src), kResolveKey);
    }
    if (!resolve_pipeline) return;

    const auto handle = [](const IRenderTarget::Ptr& t) { return static_cast<uint32_t>(t->get_gpu_handle(GpuResourceKey::Default)); };
    vs.reflect_parity ^= 1u;
    auto previous = vs.reflect_result[vs.reflect_parity ^ 1u];
    auto current = vs.reflect_result[vs.reflect_parity];
    const uint32_t material_id = vs.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::MaterialParams));

    RtPushC pc{};
    pc.shapes_base = light_pool_word(vs);
    pc.globals_base = render_view.view_globals_base;
    pc.light_count = static_cast<uint32_t>(render_view.lights.size());
    pc.lights_base = render_view.lights_base;
    pc.env_params[0] = render_view.env.intensity;
    pc.env_params[1] = render_view.env.rotation_rad;
    pc.extras[0] = handle(vs.reflect_samples);
    pc.extras[1] = width | (height << 16u);
    pc.extras[2] = vs.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::WorldPos));
    pc.extras[3] = vs.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::Normal));
    pc.env[0] = render_view.env.material_id;
    pc.env[1] = render_view.env.texture_id;
    pc.env[2] = vs.light_header.valid() ? static_cast<uint32_t>(vs.light_header.offset() / sizeof(uint32_t)) : 0u;
    // A hit's bounce light from the last frame's probes, as a probe's ray takes it.
    pc.env[3] = vs.light_probe_count != 0 ? static_cast<uint32_t>(vs.light_probes[vs.light_probe_parity ^ 1u].offset() / sizeof(uint32_t))
                                          : kLightNone;
    pc.more[0] = material_id;
    // A hit's bounce light from the probes' cells first, as a probe's ray takes it.
    pc.more[3] = vs.probe_cells.valid() ? static_cast<uint32_t>(vs.probe_cells.offset() / sizeof(uint32_t)) : kLightNone;
    // The screen first, with the depth pyramid and last frame's lit image, where both are of this
    // size and the reflections are not starting over; the global barrier before the trace orders
    // last frame's writes to the lit image before it reads them.
    const bool screen = !vs.reflect_fresh && vs.depth_pyramid.valid() && vs.depth_pyramid_size == vs.gbuffer_size
                     && vs.depth_pyramid_levels != 0 && vs.deferred_output && vs.deferred_output_size == vs.gbuffer_size;
    pc.more[1] = screen ? static_cast<uint32_t>(vs.depth_pyramid.offset() / sizeof(uint32_t)) : kLightNone;
    pc.more[2] = screen ? handle(vs.deferred_output) : kLightNone;
    RtPushC resolve_pc = pc;
    resolve_pc.more[1] = handle(previous);
    resolve_pc.more[2] = handle(current);
    resolve_pc.more[3] = vs.reflect_fresh ? 1u : 0u;
    // The most frames a glossy reflection blends: more while the camera stands still.
    resolve_pc.env[3] = vs.reflect_still > 0u ? kReflectSettledFrames : kReflectMovingFrames;
    vs.reflect_fresh = false;

    // A thread a 2 by 2 block of pixels, a group 8 by 4 blocks.
    const uint32_t groups_across = ((width + 1u) / 2u + 7u) / 8u;
    const uint32_t groups_down = ((height + 1u) / 2u + 3u) / 4u;
    bool dirty = true;
    emit_cached_view_pass(vs.reflect_pass, dirty,
                          view_pass_name(vs.instance_cull.chosen_by_other, "deferred.reflect", "other:deferred.reflect"),
                          graph, [&](CachedPassRecording& rec) {
        auto cmd = ctx.backend->create_command_buffer();
        if (!cmd) return;
        DispatchCall dc{};
        dc.pipeline = pipeline.get();
        dc.groups_x = groups_across * groups_down;
        dc.groups_y = 1;
        dc.groups_z = 1;
        dc.root_constants_size = sizeof(pc);
        std::memcpy(dc.root_constants, &pc, sizeof(pc));
        DispatchCall resolve{};
        resolve.pipeline = resolve_pipeline.get();
        resolve.groups_x = (width + 7u) / 8u;
        resolve.groups_y = (height + 7u) / 8u;
        resolve.groups_z = 1;
        resolve.root_constants_size = sizeof(resolve_pc);
        std::memcpy(resolve.root_constants, &resolve_pc, sizeof(resolve_pc));
        cmd->begin_recording();
        cmd->push_label("DeferredPath: reflections");
        cmd->record_dispatch(dc);
        // The resolve reads the samples the trace wrote.
        cmd->record_barrier(GpuWork::Compute, GpuWork::Compute);
        cmd->record_dispatch(resolve);
        cmd->pop_label();
        cmd->end_recording();
        rec.cmd = std::move(cmd);
        rec.reads.push_back(interface_pointer_cast<IGpuResource>(vs.gbuffer));
        if (screen) rec.reads.push_back(interface_pointer_cast<IGpuResource>(vs.deferred_output));
        rec.reads.push_back(interface_pointer_cast<IGpuResource>(previous));
        rec.writes.push_back(interface_pointer_cast<IGpuResource>(vs.reflect_samples));
        rec.writes.push_back(interface_pointer_cast<IGpuResource>(current));
        rec.held.push_back(pipeline);
        rec.held.push_back(resolve_pipeline);
        // What the culling, the resolve of the visibility buffer and the probes wrote.
        rec.declare(GpuWork::Compute, {{GpuWork::Compute | GpuWork::Graphics | GpuWork::Transfer, GpuWork::Compute}});
    });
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
            uint32_t ids_id, output_id, width, height, mode, pyramid_word, chooser_globals, dim_outside, pool_word;
            float light_pixels;
        };
        const PushC pc{pixel_ids_word(vs),
                       static_cast<uint32_t>(vs.deferred_output->get_gpu_handle(GpuResourceKey::Default)),
                       vs.visibility_size.x, vs.visibility_size.y, mode,
                       static_cast<uint32_t>(vs.depth_pyramid.offset() / sizeof(uint32_t)),
                       render_view.chosen_by_other ? render_view.cull_globals_base : render_view.view_globals_base,
                       render_view.chosen_by_other ? 1u : 0u, light_pool_word(vs), kLightPixels};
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
    const bool show_flicker = std::getenv("VELK_TEST_FLICKER_VIEW") != nullptr;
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
        const char* source = std::getenv("VELK_TEST_FLICKER_SOURCE");
        const auto from = [&](const char* name) { return source && std::strcmp(source, name) == 0; };
        const uint32_t measure_mode = from("albedo") ? 5u : 1u;
        pc.color_id = handle(vs.deferred_output);
        pc.history_id = handle(previous);
        pc.output_id = handle(current);
        pc.width = width;
        pc.height = height;
        pc.tiles_up_only = std::getenv("VELK_TEST_TILES_UP") ? 1u : 0u;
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

void DeferredPath::ensure_deferred_output(ViewState& vs, int w, int h, IRenderGraph& graph)
{
    // Persistent: the same Ptr across frames, so that bindless ids recorded in cached passes
    // stay valid. Recreated only on a size change, which the lighting pass then re-records for.
    const uvec2 want{static_cast<uint32_t>(w), static_cast<uint32_t>(h)};
    if (vs.deferred_output && vs.deferred_output_size == want) return;
    TextureDesc td{};
    td.width = w;
    td.height = h;
    // The lighting pass and the debug views write raw HDR linear radiance via
    // gStorageImagesF16 (binding 3). Tonemap, if requested, is a separate post-process
    // effect attached to the camera pipeline.
    td.format = PixelFormat::RGBA16F;
    td.usage = TextureUsage::Storage;
    vs.deferred_output = graph.resources().create_render_texture(td);
    vs.deferred_output_tex = graph.resources().find_texture(vs.deferred_output.get());
    vs.deferred_output_size = want;
    vs.lighting_dirty = true;
}

void DeferredPath::emit_shadow_soft_passes(ViewState& vs, const RenderView& render_view, FrameContext& ctx, IRenderGraph& graph)
{
    vs.shadow_soft_word = kLightNone;
    if (!vs.gbuffer || vs.gbuffer_size.x == 0 || vs.gbuffer_size.y == 0 || !vs.light_ready || !vs.pixel_words.valid()
        || !vs.light_header.valid()) {
        return;
    }
    // A light with a size (a directional light's angle, a point or spot light's radius, an area
    // light's half side).
    bool sized = false;
    for (size_t i = 0; i < render_view.lights.size() && !sized; ++i) {
        const GpuLight& l = render_view.lights[i];
        sized =l.flags[0] <= static_cast<uint32_t>(LightType::Area) && l.params[3] > 0.f;
    }
    if (!sized) return;

    const uint32_t width = vs.gbuffer_size.x;
    const uint32_t height = vs.gbuffer_size.y;
    const uint32_t tiles_x = (width + kShadowTile - 1u) / kShadowTile;
    const uint32_t tiles_y = (height + kShadowTile - 1u) / kShadowTile;
    // Made in reserve (ensure_shadow_soft): growing the light arena here would leave the passes
    // recorded before this one naming the old buffer.
    if (!vs.shadow_soft.valid() || vs.shadow_soft_size != vs.gbuffer_size) return;

    // With VELK_SHADOW_KEY, the layout with the surface key in every pass (shadow_key_defines); the
    // counts only in the softening, and only with their words.
    const uint32_t key_mode = shadow_key_mode() != 0u ? 1u : 0u;
    const bool key_counts = key_mode != 0u && vs.shadow_key_counts.valid();
    const string_view key_head(shadow_key_defines(key_mode), std::strlen(shadow_key_defines(key_mode)));
    const uint64_t key_tag = shadow_key_tag(key_mode);
    // With a moving light's shadow map this frame, the packing that reads it (VELK_LIGHT_MAPS).
    string pack_defines;
    if (vs.light_map_count != 0) pack_defines.append(string_view("#define VELK_LIGHT_MAPS\n"));
    pack_defines.append(key_head);
    const uint64_t pack_tag = 0x5348'4450'4143'4b01ULL ^ (vs.light_map_count != 0 ? kLightMapsVariant : 0ull) ^ key_tag;
    auto pack_pipeline = !pack_defines.empty()
        ? compose_deferred_compute_pipeline(ctx, string_view(pack_defines), pack_tag, false, 5u, shadow_pack_main_src)
        : compose_deferred_compute_pipeline(ctx, shadow_pack_main_src, pack_tag, false, 5u);
    const uint64_t tiles_tag = 0x5348'4454'494c'4501ULL ^ key_tag;
    auto tiles_pipeline = key_mode != 0u
        ? compose_deferred_compute_pipeline(ctx, key_head, tiles_tag, false, 5u, shadow_tiles_main_src)
        : compose_deferred_compute_pipeline(ctx, shadow_tiles_main_src, tiles_tag, false, 5u);
    const uint64_t rays_tag = 0x5348'4452'4159'5301ULL ^ key_tag;
    auto rays_pipeline = key_mode != 0u
        ? compose_deferred_compute_pipeline(ctx, key_head, rays_tag, false, 5u, shadow_rays_main_src)
        : compose_deferred_compute_pipeline(ctx, shadow_rays_main_src, rays_tag, false, 5u);
    // VELK_SHADOW_SKIP=alike, search or kernel (debug): that part of the softening left out, to
    // tell what it costs. alike: every tap taken as on a surface like the pixel's, with no fetches;
    // search: the pixel's own reach only; kernel: the pixel's own value only.
    const char* soften_skip = std::getenv("VELK_SHADOW_SKIP");
    const string_view soften_skip_name = soften_skip ? string_view(soften_skip, std::strlen(soften_skip)) : string_view{};
    const uint64_t soften_skip_tag = soften_skip_name == string_view("alike")    ? 1ull
                                   : soften_skip_name == string_view("search") ? 2ull
                                   : soften_skip_name == string_view("kernel") ? 3ull
                                                                               : 0ull;
    const char* soften_head = soften_skip_tag == 1ull   ? "#define VELK_SHADOW_SKIP_ALIKE\n"
                            : soften_skip_tag == 2ull ? "#define VELK_SHADOW_SKIP_SEARCH\n"
                            : soften_skip_tag == 3ull ? "#define VELK_SHADOW_SKIP_KERNEL\n"
                                                      : nullptr;
    string soften_defines;
    if (soften_head) soften_defines.append(string_view(soften_head, std::strlen(soften_head)));
    soften_defines.append(key_head);
    if (key_counts) soften_defines.append(string_view("#define VELK_SHADOW_KEY_COUNTS\n"));
    const uint64_t soften_tag = 0x5348'4453'4f46'5401ULL ^ (soften_skip_tag << 40) ^ key_tag ^ (key_counts ? 1ull << 44 : 0ull);
    auto soften_pipeline = !soften_defines.empty()
        ? compose_deferred_compute_pipeline(ctx, string_view(soften_defines), soften_tag, false, 5u, shadow_soften_main_src)
        : compose_deferred_compute_pipeline(ctx, shadow_soften_main_src, soften_tag, false, 5u);
    if (!pack_pipeline || !tiles_pipeline || !rays_pipeline || !soften_pipeline) return;

    const auto base = static_cast<uint32_t>(vs.shadow_soft.offset() / sizeof(uint32_t));
    // VELK_SHADOW_RAY_LOG=1 (debug): the tiles listed to ray in a recent frame, logged every frame.
    const char* ray_log = std::getenv("VELK_SHADOW_RAY_LOG");
    if (ray_log && ray_log[0] == '1') {
        if (auto arena = light_arena(ctx)) {
            uint32_t listed = 0;
            arena->read_at(vs.shadow_soft.offset() + uint64_t(kShadowRayLogged) * sizeof(uint32_t), &listed, sizeof(listed));
            VELK_LOG(I, "shadow rays: frame %llu, tiles %u of %u", static_cast<unsigned long long>(ctx.present_counter), listed,
                     tiles_x * tiles_y);
        }
    }
    DeferredComputePushC pc{};
    pc.globals_base = render_view.view_globals_base;
    pc.spare0 = base;
    pc.cam_pos[0] = render_view.cam_pos.x;
    pc.cam_pos[1] = render_view.cam_pos.y;
    pc.cam_pos[2] = render_view.cam_pos.z;
    pc.normal_tex_id = vs.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::Normal));
    pc.worldpos_tex_id = vs.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::WorldPos));
    pc.material_tex_id = vs.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::MaterialParams));
    pc.emissive_tex_id = vs.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::Emissive));
    pc.width = width;
    pc.height = height;
    pc.light_count = static_cast<uint32_t>(render_view.lights.size());
    pc.lights_base = render_view.lights_base;
    pc.cells_header = static_cast<uint32_t>(vs.light_header.offset() / sizeof(uint32_t));
    // As the lighting reads the points of light: the pool, the pixel ids and kLightPixels.
    pc.spare3 = light_pool_word(vs);
    pc.spare4 = pixel_ids_word(vs);
    pc.spare2 = vs.visibility_size.x;
    std::memcpy(&pc.spare5, &kLightPixels, sizeof(float));
    if (key_counts) {
        pc.spare1 = static_cast<uint32_t>(vs.shadow_key_counts.offset() / sizeof(uint32_t));
        // What was added since the last log, as the frames in flight have added it; the shares
        // are what matters, not which frames they are of. The words wrap; a difference does not
        // while fewer than 2^32 taps come between two logs.
        if (ctx.present_counter >= vs.shadow_key_logged + kShadowKeyLogFrames) {
            vs.shadow_key_logged = ctx.present_counter;
            if (auto debug = ctx.resources->shared_arena(IRenderBackend::kGlobalDebug, "debug", sizeof(uint32_t))) {
                uint32_t now[kShadowKeyCounts] = {};
                debug->read_at(vs.shadow_key_counts.offset(), now, sizeof(now));
                uint32_t c[kShadowKeyCounts];
                for (uint32_t i = 0; i < kShadowKeyCounts; ++i) {
                    c[i] = now[i] - vs.shadow_key_last[i];
                    vs.shadow_key_last[i] = now[i];
                }
                VELK_LOG(I, "shadow key: taps by key %u, fetch key %u, normal band %u, plane band %u", c[0], c[1], c[2], c[3]);
            }
        }
    }

    const auto dispatch = [&](IGpuCommandBuffer& cmd, const IGpuPipeline::Ptr& pipeline, uint32_t groups_x, uint32_t groups_y) {
        DispatchCall dc{};
        dc.pipeline = pipeline.get();
        dc.groups_x = groups_x;
        dc.groups_y = groups_y;
        dc.groups_z = 1;
        dc.root_constants_size = sizeof(pc);
        std::memcpy(dc.root_constants, &pc, sizeof(pc));
        cmd.record_dispatch(dc);
    };
    // The light arena's buffer, which holds the softening's size.
    IGpuBuffer* arena_buffer = ctx.resources->shared_buffer(IRenderBackend::kGlobalLight);
    if (!arena_buffer) return;
    bool recorded = false;
    bool dirty = true;
    emit_cached_view_pass(vs.shadow_pass, dirty,
                          view_pass_name(vs.instance_cull.chosen_by_other, "deferred.shadow", "other:deferred.shadow"), graph,
                          [&](CachedPassRecording& rec) {
        auto cmd = ctx.backend->create_command_buffer();
        if (!cmd) return;
        cmd->begin_recording();
        cmd->push_label("DeferredPath: soft shadows");
        dispatch(*cmd, pack_pipeline, tiles_x, tiles_y);
        // The rays take their size and their tiles from what the packing wrote.
        cmd->record_barrier(GpuWork::Compute, GpuWork::Compute | GpuWork::Indirect);
        {
            DispatchCall dc{};
            dc.pipeline = rays_pipeline.get();
            dc.root_constants_size = sizeof(pc);
            std::memcpy(dc.root_constants, &pc, sizeof(pc));
            cmd->record_dispatch_indirect(dc, arena_buffer, uint64_t(base + kShadowRayArgs) * sizeof(uint32_t));
        }
        // The tiles read the lights the packing and the rays wrote, and empty the rays' list and
        // dispatch for the next frame once the rays have read them.
        cmd->record_barrier(GpuWork::Compute | GpuWork::Indirect, GpuWork::Compute);
        cmd->record_timestamp("lights and rays");
        dispatch(*cmd, tiles_pipeline, (tiles_x + 7u) / 8u, (tiles_y + 7u) / 8u);
        // The softening takes its size and its tiles from what the tiles wrote.
        cmd->record_barrier(GpuWork::Compute, GpuWork::Compute | GpuWork::Indirect);
        cmd->record_timestamp("tiles");
        DispatchCall dc{};
        dc.pipeline = soften_pipeline.get();
        dc.root_constants_size = sizeof(pc);
        std::memcpy(dc.root_constants, &pc, sizeof(pc));
        cmd->record_dispatch_indirect(dc, arena_buffer, uint64_t(base + kShadowArgs) * sizeof(uint32_t));
        cmd->record_timestamp("softening");
        cmd->pop_label();
        cmd->end_recording();
        rec.cmd = std::move(cmd);
        rec.reads.push_back(interface_pointer_cast<IGpuResource>(vs.gbuffer));
        rec.held.push_back(pack_pipeline);
        rec.held.push_back(tiles_pipeline);
        rec.held.push_back(rays_pipeline);
        rec.held.push_back(soften_pipeline);
        // What the culling, the resolve and the light trace wrote.
        rec.declare(GpuWork::Compute | GpuWork::Indirect, {{GpuWork::Compute | GpuWork::Graphics | GpuWork::Transfer, GpuWork::Compute}});
        recorded = true;
    });
    // The lighting reads the softened shadows only if the pass was recorded; else the cache's.
    if (recorded) vs.shadow_soft_word = base;
}

namespace {

// An RGB9E5 colour, as velk_rgb9e5 reads it.
void unpack_rgb9e5(uint32_t w, float (&c)[3])
{
    const float scale = std::ldexp(1.f, static_cast<int>(w >> 27) - 24);
    c[0] = static_cast<float>(w & 511u) * scale;
    c[1] = static_cast<float>((w >> 9) & 511u) * scale;
    c[2] = static_cast<float>((w >> 18) & 511u) * scale;
}

// VELK_DIRECT_TRACE (debug): the traced pixels' records of frame `frame`, in slot `slot` of the
// records from `records` in the debug arena, a line each (direct_filter.glsl's word layout).
void log_direct_trace(const IGpuArena& debug, uint64_t records, uint32_t slot, uint64_t frame)
{
    uint32_t r[kDirectTracePixels][kDirectTraceWords] = {};
    debug.read_at(records + uint64_t(slot) * sizeof(r), r, sizeof(r));
    for (uint32_t k = 0; k < kDirectTracePixels; ++k) {
        const uint32_t* w = r[k];
        if (w[0] != 1u) continue;
        const auto f = [w](uint32_t i) {
            float v;
            std::memcpy(&v, &w[i], sizeof(v));
            return v;
        };
        static const char* const kHistory[4] = {"none", "-", "rejected", "accepted"};
        char line[4096];
        int n = std::snprintf(line, sizeof(line),
                              "direct trace %u: frame %llu p (%.2f %.2f %.2f) n (%.2f %.2f %.2f) dist %.2f rough %.2f f0 %.3f | "
                              "history %s at (%.1f %.1f) then_dist %.2f want %.2f n.n %.3f age %u est %u D (%.3f %.3f %.3f) S (%.3f %.3f %.3f) | "
                              "reach %u diffuse %.0f specular %.0f fallback %u mean D (%.3f %.3f %.3f) S (%.3f %.3f %.3f) | "
                              "out D (%.3f %.3f %.3f) S (%.3f %.3f %.3f) age %u est %u | blocks",
                              k, static_cast<unsigned long long>(frame), f(1), f(2), f(3), f(4), f(5), f(6), f(7), f(8), f(9),
                              kHistory[w[10] & 3u], f(11), f(12), f(13), f(41), f(14), w[15], w[16], f(17), f(18), f(19), f(20),
                              f(21), f(22), w[23], f(24), f(25), w[26], f(27), f(28), f(29), f(30), f(31), f(32), f(33), f(34),
                              f(35), f(36), f(37), f(38), w[39] & 0xFFu, (w[39] >> 8) & 1u);
        const uint32_t blocks = std::min<uint32_t>(w[40], 25u);
        for (uint32_t b = 0; b < blocks && n > 0 && n < static_cast<int>(sizeof(line)) - 160; ++b) {
            const uint32_t* e = w + 42 + b * 5;
            float d[3], s[3];
            unpack_rgb9e5(e[2], d);
            unpack_rgb9e5(e[3], s);
            float dot;
            std::memcpy(&dot, &e[4], sizeof(dot));
            // Offset, then s sampled, a alike, h alike for highlights, i stand-in, then what blocked
            // it: r the ray through the scene, c the march on screen.
            n += std::snprintf(line + n, sizeof(line) - n, " [%d,%d %s%s%s%s%s q(%u,%u) n.n %.2f D %.3f %.3f %.3f S %.3f %.3f %.3f]",
                               static_cast<int>(e[0] & 15u) - 2, static_cast<int>((e[0] >> 4) & 15u) - 2,
                               (e[0] >> 8) & 1u ? "s" : "-", (e[0] >> 9) & 1u ? "a" : "-", (e[0] >> 10) & 1u ? "h" : "-",
                               (e[0] >> 11) & 1u ? "i" : "-",
                               (e[0] >> 12) & 1u ? "r" : (e[0] >> 13) & 1u ? "c" : "-", e[1] & 0xFFFFu, e[1] >> 16, dot, d[0], d[1],
                               d[2], s[0], s[1], s[2]);
        }
        VELK_LOG(I, "%s", line);
    }
}

} // namespace

void DeferredPath::emit_direct_rays_pass(ViewState& vs, const RenderView& render_view, FrameContext& ctx, IRenderGraph& graph)
{
    vs.direct_history_word = kLightNone;
    if (!vs.gbuffer || vs.gbuffer_size.x == 0 || vs.gbuffer_size.y == 0 || !vs.direct_ray_counts.valid() || !vs.light_header.valid()
        || !vs.direct_words.valid() || vs.direct_size != vs.gbuffer_size) {
        return;
    }
    auto debug = ctx.resources->shared_arena(IRenderBackend::kGlobalDebug, "debug", sizeof(uint32_t));
    if (!debug) return;
    constexpr uint64_t kDirectRaysTag = 0x4449'5245'4354'5201ULL;
    constexpr uint64_t kDirectFilterTag = 0x4449'5245'4354'4601ULL;
    // The rays evaluate the lights as the lighting does: area lights in closed form when there are any.
    bool has_area_light = false;
    for (const auto& l : render_view.lights) {
        has_area_light = has_area_light || l.flags[0] == static_cast<uint32_t>(LightType::Area);
    }
    auto pipeline = compose_deferred_compute_pipeline(ctx, direct_rays_main_src, kDirectRaysTag, has_area_light, 5u);
    uint32_t trace_pixels[kDirectTracePixels];
    const bool tracing = direct_trace_pixels(trace_pixels) && vs.direct_trace_words.valid();
    auto filter_pipeline = tracing ? compose_deferred_compute_pipeline(ctx, string_view("#define VELK_DIRECT_TRACE\n"),
                                                                       kDirectFilterTag ^ 0x5452'4143'4500'0000ULL, false, 5u,
                                                                       direct_filter_main_src)
                                   : compose_deferred_compute_pipeline(ctx, direct_filter_main_src, kDirectFilterTag, false, 5u);
    if (!pipeline || !filter_pipeline) return;

    const uint32_t width = vs.gbuffer_size.x;
    const uint32_t height = vs.gbuffer_size.y;
    const uint32_t blocks_x = (width + 3u) / 4u;
    const uint32_t blocks_y = (height + 3u) / 4u;
    // This frame's slot. The frame it held is logged once that frame's GPU work has finished;
    // then the slot is this frame's, its counts emptied before the frame is submitted.
    const uint32_t slot = static_cast<uint32_t>(ctx.present_counter % kDirectRaySlots);
    const uint64_t slot_at = vs.direct_ray_counts.offset() + uint64_t(slot) * kDirectRaySlotWords * sizeof(uint32_t);
    if (vs.direct_ray_frame[slot] != ~0ull) {
        ctx.backend->wait_for_frame_completion(vs.direct_ray_marker[slot]);
        uint32_t w[kDirectRaySlotWords] = {};
        debug->read_at(slot_at, w, sizeof(w));
        VELK_LOG(I,
                 "direct rays: frame %llu (stamp %u), extent %ux%u, blocks %u dispatched %u, receivers %u, rays %u, blocked %u, "
                 "steps %u, nodes top %u partition %u mesh %u; transparent rays %u, lit fragments %u; pixels the probes "
                 "are not sure of %u, a cell stood in %u (one pixel in 16 counted, times 16)",
                 static_cast<unsigned long long>(vs.direct_ray_frame[slot]), w[0], w[1 + kDirectRayCounts],
                 w[2 + kDirectRayCounts], w[1], w[3 + kDirectRayCounts], w[2], w[3], w[4], w[5], w[6], w[7], w[8],
                 w[kDirectRayTransparentRays] * 16u, w[kDirectRayTransparentRays + 1] * 16u,
                 w[kDirectRayStandIns] * 16u, w[kDirectRayStandIns + 1] * 16u);
        if (tracing) log_direct_trace(*debug, vs.direct_trace_words.offset(), slot, vs.direct_ray_frame[slot]);
    }
    if (tracing) {
        const uint32_t zero[kDirectTracePixels * kDirectTraceWords] = {};
        debug->write_at(vs.direct_trace_words.offset() + uint64_t(slot) * sizeof(zero), zero, sizeof(zero));
    }
    // The frame, its counts at zero, and its extent and blocks dispatched after them.
    uint32_t fresh[kDirectRaySlotWords] = {};
    fresh[0] = static_cast<uint32_t>(ctx.present_counter);
    fresh[1 + kDirectRayCounts] = width;
    fresh[2 + kDirectRayCounts] = height;
    fresh[3 + kDirectRayCounts] = blocks_x * blocks_y;
    debug->write_at(slot_at, fresh, sizeof(fresh));
    vs.direct_ray_frame[slot] = ctx.present_counter;
    vs.direct_ray_marker[slot] = ctx.defer_marker;

    DeferredComputePushC pc{};
    pc.globals_base = render_view.view_globals_base;
    pc.spare1 = static_cast<uint32_t>(slot_at / sizeof(uint32_t));
    pc.cam_pos[0] = render_view.cam_pos.x;
    pc.cam_pos[1] = render_view.cam_pos.y;
    pc.cam_pos[2] = render_view.cam_pos.z;
    pc.normal_tex_id = vs.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::Normal));
    pc.worldpos_tex_id = vs.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::WorldPos));
    pc.material_tex_id = vs.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::MaterialParams));
    pc.emissive_tex_id = vs.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::Emissive));
    pc.albedo_tex_id = vs.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::Albedo));
    // The reflectance, as the lighting reads it.
    pc.spare6 = vs.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::Specular));
    const bool ltc_ready = has_area_light && ensure_ltc_tables(ctx, graph);
    pc.ltc_matrix_id = ltc_ready ? get_texture_id(ltc_matrix_) : 0u;
    pc.ltc_magnitude_id = ltc_ready ? get_texture_id(ltc_magnitude_) : 0u;
    pc.width = width;
    pc.height = height;
    pc.light_count = static_cast<uint32_t>(render_view.lights.size());
    pc.lights_base = render_view.lights_base;
    pc.cells_header = static_cast<uint32_t>(vs.light_header.offset() / sizeof(uint32_t));
    pc.spare3 = light_pool_word(vs);
    pc.spare4 = pixel_ids_word(vs);
    pc.spare2 = vs.visibility_size.x;
    std::memcpy(&pc.spare5, &kLightPixels, sizeof(float));
    // The blocks' words, then the two histories: this frame's written, the last frame's read
    // once a frame has written it.
    const uint32_t blocks_word = static_cast<uint32_t>(vs.direct_words.offset() / sizeof(uint32_t));
    const uint32_t history_words = width * height * kDirectPixelWords;
    const uint32_t first_history = blocks_word + blocks_x * blocks_y * kDirectBlockWords;
    vs.direct_parity ^= 1u;
    const uint32_t history_word = first_history + vs.direct_parity * history_words;
    const uint32_t last_word = vs.direct_frames != 0 ? first_history + (vs.direct_parity ^ 1u) * history_words : kLightNone;
    ++vs.direct_frames;
    vs.direct_history_word = history_word;
    pc.spare0 = blocks_word;

    bool dirty = true;
    emit_cached_view_pass(vs.direct_rays_pass, dirty,
                          view_pass_name(vs.instance_cull.chosen_by_other, "deferred.direct_rays", "other:deferred.direct_rays"),
                          graph, [&](CachedPassRecording& rec) {
        auto cmd = ctx.backend->create_command_buffer();
        if (!cmd) return;
        cmd->begin_recording();
        cmd->push_label("DeferredPath: direct rays");
        DispatchCall dc{};
        dc.pipeline = pipeline.get();
        dc.groups_x = (blocks_x + 7u) / 8u;
        dc.groups_y = (blocks_y + 7u) / 8u;
        dc.groups_z = 1;
        dc.root_constants_size = sizeof(pc);
        std::memcpy(dc.root_constants, &pc, sizeof(pc));
        cmd->record_dispatch(dc);
        cmd->pop_label();
        cmd->end_recording();
        rec.cmd = std::move(cmd);
        rec.reads.push_back(interface_pointer_cast<IGpuResource>(vs.gbuffer));
        rec.held.push_back(pipeline);
        // What the culling, the resolve and the passes before it wrote.
        rec.declare(GpuWork::Compute, {{GpuWork::Compute | GpuWork::Graphics | GpuWork::Transfer, GpuWork::Compute}});
    });

    // The filter, a thread a pixel (direct_filter.glsl).
    DeferredComputePushC fpc = pc;
    fpc.spare1 = history_word;
    fpc.mode = last_word;
    if (tracing) {
        fpc.spare3 = static_cast<uint32_t>(
            (vs.direct_trace_words.offset() + uint64_t(slot) * kDirectTracePixels * kDirectTraceWords * sizeof(uint32_t)) / sizeof(uint32_t));
        fpc.spare4 = trace_pixels[0];
        fpc.spare2 = trace_pixels[1];
    }
    bool filter_dirty = true;
    emit_cached_view_pass(vs.direct_filter_pass, filter_dirty,
                          view_pass_name(vs.instance_cull.chosen_by_other, "deferred.direct_filter", "other:deferred.direct_filter"),
                          graph, [&](CachedPassRecording& rec) {
        auto cmd = ctx.backend->create_command_buffer();
        if (!cmd) return;
        cmd->begin_recording();
        cmd->push_label("DeferredPath: direct filter");
        DispatchCall dc{};
        dc.pipeline = filter_pipeline.get();
        dc.groups_x = (width + 7u) / 8u;
        dc.groups_y = (height + 7u) / 8u;
        dc.groups_z = 1;
        dc.root_constants_size = sizeof(fpc);
        std::memcpy(dc.root_constants, &fpc, sizeof(fpc));
        cmd->record_dispatch(dc);
        cmd->pop_label();
        cmd->end_recording();
        rec.cmd = std::move(cmd);
        rec.reads.push_back(interface_pointer_cast<IGpuResource>(vs.gbuffer));
        rec.held.push_back(filter_pipeline);
        // The blocks' words the rays just wrote.
        rec.declare(GpuWork::Compute, {{GpuWork::Compute | GpuWork::Graphics | GpuWork::Transfer, GpuWork::Compute}});
    });
}

void DeferredPath::emit_lighting_pass(IViewEntry& /*entry*/, ViewState& vs,
                                      const RenderView& render_view,
                                      IRenderTarget::Ptr color_target,
                                      FrameContext& ctx,
                                      int w, int h,
                                      IRenderGraph& graph)
{
    // Persistent allocation: keep the same Ptrs across frames so
    // downstream PushC bindless ids and `add_write` resource refs stay
    // stable. Recreate only on size change (or first-time). Recreation
    // invalidates the cached lighting pass (PushC ids change).
    uvec2 want{static_cast<uint32_t>(w), static_cast<uint32_t>(h)};
    if (!vs.deferred_output || !vs.light_header.valid()) return;

    if (vs.output_size != want) {
        vs.lighting_dirty = true;
    }
    vs.output_size = want;

    IGpuTexture* src_tex = graph.resources().find_texture(vs.deferred_output.get());
    if (!src_tex) src_tex = vs.deferred_output_tex;
    IGpuTexture* dst_tex = nullptr;
    if (color_target) {
        dst_tex = interface_cast<IGpuTexture>(color_target.get());
        if (!dst_tex) dst_tex = graph.resources().find_texture(color_target.get());
        if (!dst_tex && ctx.resources) dst_tex = ctx.resources->find_texture(color_target.get());
    }
    if (dst_tex != vs.last_output_dst) {
        vs.last_output_dst = dst_tex;
        vs.lighting_dirty = true;
    }

    // Which shader variant this view needs. Changing it changes the pipeline,
    // so the cached pass has to be re-recorded.
    bool has_area_light = false;
    for (const auto& l : render_view.lights) {
        if (l.flags[0] == static_cast<uint32_t>(LightType::Area)) {
            has_area_light = true;
            break;
        }
    }
    if (has_area_light != vs.had_area_light) {
        vs.had_area_light = has_area_light;
        vs.lighting_dirty = true;
    }

    const bool maps = vs.light_map_count != 0;
    auto lighting_pipeline = ensure_pipeline(ctx, has_area_light, vs.light_pool.reads, maps);
    if (!lighting_pipeline) return;
    if (maps != vs.lighting_maps) {
        vs.lighting_maps = maps;
        vs.lighting_dirty = true;
    }

    auto albedo_id   = vs.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::Albedo));
    auto normal_id   = vs.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::Normal));
    auto worldpos_id = vs.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::WorldPos));
    auto material_id = vs.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::MaterialParams));
    auto emissive_id = vs.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::Emissive));

    // Lights and env come pre-resolved from RenderView; shadows come from the points of light.
    DeferredComputePushC pc{};
    pc.globals_base = render_view.view_globals_base;
    pc.cam_pos[0] = render_view.cam_pos.x;
    pc.cam_pos[1] = render_view.cam_pos.y;
    pc.cam_pos[2] = render_view.cam_pos.z;
    pc.cam_pos[3] = 0.f;
    pc.output_image_id = static_cast<uint32_t>(vs.deferred_output->get_gpu_handle(GpuResourceKey::Default));
    pc.albedo_tex_id   = albedo_id;
    pc.normal_tex_id   = normal_id;
    pc.worldpos_tex_id = worldpos_id;
    pc.material_tex_id = material_id;
    pc.emissive_tex_id = emissive_id;
    // A dielectric's reflectance (GBufferAttachment::Specular).
    pc.spare6 = vs.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::Specular));
    pc.width  = static_cast<uint32_t>(w);
    pc.height = static_cast<uint32_t>(h);
    pc.light_count = static_cast<uint32_t>(render_view.lights.size());
    pc.env_texture_id = render_view.env.texture_id;
    pc.cells_header = static_cast<uint32_t>(vs.light_header.offset() / sizeof(uint32_t));
    // Zero means "no table", which the shader reads as diffuse-only area
    // lights rather than as a black highlight.
    const bool ltc_ready = ensure_ltc_tables(ctx, graph);
    pc.ltc_matrix_id = ltc_ready ? get_texture_id(ltc_matrix_) : 0u;
    pc.ltc_magnitude_id = ltc_ready ? get_texture_id(ltc_magnitude_) : 0u;
    pc.lights_base = render_view.lights_base;
    pc.env_params[0] = render_view.env.intensity;
    pc.env_params[1] = render_view.env.rotation_rad;
    // Direct light from the points of light: the pool, the pixel ids and kLightPixels.
    pc.spare3 = vs.pixel_words.valid() ? light_pool_word(vs) : kLightNone;
    pc.spare4 = vs.pixel_words.valid() ? pixel_ids_word(vs) : 0u;
    pc.spare2 = vs.visibility_size.x;
    std::memcpy(&pc.spare5, &kLightPixels, sizeof(float));
    // Bounce light from this frame's screen probes, whose store swaps each frame: recorded again.
    pc.spare1 = vs.light_probe_count != 0 ? static_cast<uint32_t>(vs.light_probes[vs.light_probe_parity].offset() / sizeof(uint32_t))
                                          : kLightNone;
    if (vs.light_probe_count != 0) vs.lighting_dirty = true;
    // Traced reflections, whose result swaps each frame too.
    IRenderTarget::Ptr reflections = vs.traced_reflections ? vs.reflect_result[vs.reflect_parity] : IRenderTarget::Ptr{};
    pc.spare0 = reflections && !vs.reflect_fresh ? static_cast<uint32_t>(reflections->get_gpu_handle(GpuResourceKey::Default)) : kLightNone;
    if (reflections) vs.lighting_dirty = true;
    // The soft shadows (emit_shadow_soft_passes), their first word plus one in cam_pos.w's bits,
    // 0 for none this frame.
    const uint32_t shadow_word = vs.shadow_soft_word != kLightNone ? vs.shadow_soft_word + 1u : 0u;
    std::memcpy(&pc.cam_pos[3], &shadow_word, sizeof(shadow_word));
    if (shadow_word != vs.lighting_shadow_word) vs.lighting_dirty = true;
    vs.lighting_shadow_word = shadow_word;
    // VELK_DIRECT_RAYS=1 (debug): the history the filter wrote this frame, its first word plus
    // one, 0 for none; it swaps each frame, so recorded again.
    // The points are not read: the probes' cells stand in for the indirect light where the probes
    // are not sure (spare4), and one pixel in 16 counts how often (spare2, the direct rays' counts).
    if (direct_rays_enabled()) {
        pc.mode = vs.direct_history_word != kLightNone ? vs.direct_history_word + 1u : 0u;
        pc.spare3 = kLightNone;
        pc.spare4 = vs.probe_cells.valid() ? static_cast<uint32_t>(vs.probe_cells.offset() / sizeof(uint32_t)) : kLightNone;
        pc.spare2 = vs.direct_ray_counts.valid() ? static_cast<uint32_t>(vs.direct_ray_counts.offset() / sizeof(uint32_t)) : kLightNone;
        vs.lighting_dirty = true;
    }

    // Writes the finished image and blits it to the target.
    emit_cached_view_pass(
        vs.cached_lighting_pass, vs.lighting_dirty,
        view_pass_name(vs.instance_cull.chosen_by_other, "deferred.lighting", "other:deferred.lighting"),
        graph,
        [&](CachedPassRecording& rec) {
            DispatchCall dc{};
            dc.pipeline = lighting_pipeline.get();
            dc.groups_x = (w + 7) / 8;
            dc.groups_y = (h + 7) / 8;
            dc.groups_z = 1;
            dc.root_constants_size = sizeof(pc);
            std::memcpy(dc.root_constants, &pc, sizeof(pc));

            if (auto cmd = ctx.backend->create_command_buffer()) {
                cmd->begin_recording();
                cmd->push_label("DeferredPath: lighting");
                cmd->record_dispatch(dc);
                if (src_tex && dst_tex) {
                    cmd->record_barrier(GpuWork::Compute, GpuWork::Transfer);
                    cmd->record_blit_to_texture(*src_tex, *dst_tex, render_view.viewport);
                }
                cmd->pop_label();
                cmd->end_recording();
                rec.cmd = std::move(cmd);
            }
            // It reads everything the frame wrote for the view: the G-buffer, the light, the
            // probes, the reflections, the soft shadows.
            rec.declare(GpuWork::Compute | GpuWork::Transfer,
                        {{GpuWork::Compute | GpuWork::Graphics | GpuWork::Transfer, GpuWork::Compute | GpuWork::Transfer}});
            rec.reads.push_back(interface_pointer_cast<IGpuResource>(vs.gbuffer));
            if (reflections) rec.reads.push_back(interface_pointer_cast<IGpuResource>(reflections));
            rec.writes.push_back(interface_pointer_cast<IGpuResource>(vs.deferred_output));
            if (color_target) {
                rec.writes.push_back(interface_pointer_cast<IGpuResource>(color_target));
            }
            // Hold the lighting compute pipeline strong (cache is weak).
            rec.held.push_back(std::move(lighting_pipeline));
        });
}

void DeferredPath::emit_transparent_pass(IViewEntry& /*entry*/, ViewState& vs,
                                         const RenderView& render_view,
                                         IRenderTarget::Ptr color_target,
                                         FrameContext& ctx,
                                         IRenderGraph& graph)
{
    if (!render_view.batches || render_view.batches->empty()) return;
    if (!color_target || !vs.visibility || !ctx.backend || !ctx.frame_buffer) return;

    // Resolve the composite target as an IGpuTexture (surface composite casts
    // directly; a RenderTexture proxy needs find_texture).
    IGpuTexture* target_texture = interface_cast<IGpuTexture>(color_target.get());
    if (!target_texture) {
        target_texture = graph.resources().find_texture(color_target.get());
        if (!target_texture && ctx.resources) {
            target_texture = ctx.resources->find_texture(color_target.get());
        }
    }
    if (!target_texture) return;

    IGpuTexture* depth_texture = vs.visibility->depth_attachment();

    // Retarget / resize detection: the cached cmd buffer bakes the composite
    // VkImage handle.
    if (target_texture != vs.last_transparent_target) {
        vs.transparent_dirty = true;
        vs.last_transparent_target = target_texture;
    }

    // Lit as the deferred lighting lights a pixel (transparent_lit_head_src), once the light
    // header is there; with the area lights' code only when the view has an area light, as the
    // lighting is. What it pushes after the draw's word, recorded with it.
    const bool lit = vs.light_header.valid();
    bool has_area_light = false;
    for (const auto& l : render_view.lights) {
        if (l.flags[0] == static_cast<uint32_t>(LightType::Area)) has_area_light = true;
    }
    TransparentLitPushC lit_pc{};
    lit_pc.pool_word = light_pool_word(vs);
    lit_pc.light_pixels = kLightPixels;
    lit_pc.cells_header = lit ? static_cast<uint32_t>(vs.light_header.offset() / sizeof(uint32_t)) : 0u;
    lit_pc.light_count = static_cast<uint32_t>(render_view.lights.size());
    lit_pc.lights_base = render_view.lights_base;
    lit_pc.env_texture_id = render_view.env.texture_id;
    lit_pc.env_params[0] = render_view.env.intensity;
    lit_pc.env_params[1] = render_view.env.rotation_rad;
    // VELK_DIRECT_RAYS=1: each fragment's lights shadowed by a ray to each through the walk, its
    // stack the fragment's own (VELK_TRANSPARENT_DIRECT_RAYS, VELK_WALK_PRIVATE_STACK).
    const bool traced = lit && direct_rays_enabled() && ctx.snippets;
    uint64_t traced_tag = 0;
    if (traced) {
        traced_tag = 0x5452'4143'4544'0001ULL;
        for (auto id : ctx.snippets->frame_intersects()) traced_tag = (traced_tag ^ static_cast<uint64_t>(id)) * 0x100000001b3ULL;
    }
    lit_pc.ray_counts = traced && vs.direct_ray_counts.valid()
                            ? static_cast<uint32_t>(vs.direct_ray_counts.offset() / sizeof(uint32_t))
                            : 0xFFFFFFFFu;
    lit_pc.probe_cells = traced && vs.probe_cells.valid() ? static_cast<uint32_t>(vs.probe_cells.offset() / sizeof(uint32_t))
                                                          : 0xFFFFFFFFu;
    if (traced_tag != vs.transparent_traced_tag) {
        vs.transparent_traced_tag = traced_tag;
        vs.transparent_dirty = true;
    }
    const bool ltc_ready = has_area_light && ensure_ltc_tables(ctx, graph);
    lit_pc.ltc_matrix_id = ltc_ready ? get_texture_id(ltc_matrix_) : 0u;
    lit_pc.ltc_magnitude_id = ltc_ready ? get_texture_id(ltc_magnitude_) : 0u;
    lit_pc.area = has_area_light ? 1u : 0u;
    lit_pc.lit = lit ? 1u : 0u;
    if (std::memcmp(&lit_pc, &vs.transparent_lit_recorded, sizeof(lit_pc)) != 0) {
        vs.transparent_lit_recorded = lit_pc;
        vs.transparent_dirty = true;
    }

    emit_cached_view_pass(
        vs.cached_transparent_pass, vs.transparent_dirty,
        view_pass_name(vs.instance_cull.chosen_by_other, "deferred.transparent", "other:deferred.transparent"),
        graph,
        [&](CachedPassRecording& rec) {
            const DefaultStreams default_stream_buffers = default_streams(*ctx.render_ctx);
            const PixelFormat target_format = ctx.target_format;
            const DepthFormat depth_format = color_target->get_depth_format();

            // Only BLEND batches; everything else drew opaque in the gbuffer.
            // resolve returns null to skip non-blended batches, and holds the
            // pipeline strong (the cache is weak).
            string lit_driver;
            if (lit) {
                // The culling's trace notes fragments where fragment shaders can write buffers.
                if (ctx.backend->supports_fragment_stores()) {
                    lit_driver.append(string_view("#define VELK_FRAGMENT_STORES 1\n"));
                }
                lit_driver.append(transparent_lit_head_src);
                lit_driver.append(has_area_light ? deferred_area_light_src : deferred_area_light_stub_src);
                if (traced) {
                    // What the walk reads that the raster prelude does not declare
                    // (VELK_RAY_GEOMETRY_GLSL, as the compute preludes take it), the walk with its
                    // stack its own, the ray to a light, the probes' cells for its indirect light;
                    // after main, the frame's intersects (compose_rt_trace).
                    lit_driver.append(string_view("#define VELK_TRANSPARENT_DIRECT_RAYS\n"));
                    lit_driver.append(string_view(VELK_RAY_GEOMETRY_GLSL));
                    lit_driver.append(string_view(
                        "#include \"velk_intersect.glsl\"\n"
                        "#define VELK_WALK_PRIVATE_STACK\n"
                        "#define VELK_TRACE_STACK_SIZE 48\n"
                        "#include \"velk_trace.glsl\"\n"));
                    lit_driver.append(string_view(VELK_LIGHT_RAY_GLSL));
                    lit_driver.append(string_view(VELK_PROBE_GLSL));
                    lit_driver.append(string_view(VELK_PROBE_CELL_GLSL));
                }
                lit_driver.append(transparent_lit_main_src);
                if (traced) {
                    append_rt_intersect_includes(lit_driver, *ctx.snippets);
                    append_rt_intersect_shape(lit_driver, *ctx.snippets);
                }
            }
            auto resolve = [&](const IBatch& b) -> IGpuPipeline* {
                if (b.pipeline_options().blend_mode != BlendMode::Alpha) {
                    return nullptr;
                }
                // Glass driver: Fresnel-boosted opacity at grazing angles; lit when it can be. Lit, it
                // takes its triangle as visibility does (triangle_source), which picks its variant.
                IGpuPipeline::Ptr p;
                if (lit) {
                    auto material = b.material();
                    auto* src = material ? interface_cast<IShaderSource>(material.get()) : nullptr;
                    const string_view vsrc = src ? src->get_source(shader_role::kVertex) : string_view{};
                    const uint8_t source = triangle_source(b, drawn_by_cluster(b, vs.cut_draw_words.own_clusters), vsrc);
                    string driver(triangle_define(source));
                    driver.append(string_view(lit_driver));
                    const uint64_t tag = ((has_area_light ? kTransparentLitAreaContentTag : kTransparentLitContentTag)
                                          ^ (uint64_t(source) << 48))
                                       ^ traced_tag;
                    p = resolve_or_compile_forward(*ctx.render_ctx, b, target_format, depth_format, string_view(driver), tag);
                } else {
                    p = resolve_or_compile_forward(*ctx.render_ctx, b, target_format, depth_format,
                                                   transparent_fragment_driver_template, kTransparentEvalContentTag);
                }
                if (!p) return nullptr;
                IGpuPipeline* raw = p.get();
                rec.held.push_back(std::move(p));
                return raw;
            };

            // With the frame's snippets, so that the draw records of blended batches name their
            // material for rays (a glyph's coverage) as the visibility pass's records do.
            vector<DrawCall> draw_calls;
            const FrameResolveContext resolve_ctx = ctx.make_resolve_context();
            emit_draw_calls(
                draw_calls, *render_view.batches, *ctx.frame_buffer, *ctx.resources,
                default_stream_buffers, render_view.view_globals_base, resolve,
                render_view.has_frustum ? &render_view.frustum : nullptr, ctx.snippets, &resolve_ctx, false,
                &vs.cut_draw_words);

            // No transparent geometry this view: leave an empty (no-op) pass.
            if (draw_calls.empty()) return;
            if (lit) {
                for (DrawCall& call : draw_calls) {
                    std::memcpy(call.root_constants + sizeof(uint32_t), &lit_pc, kTransparentLitPushBytes);
                    call.root_constants_size = sizeof(uint32_t) + kTransparentLitPushBytes;
                }
            }

            if (auto cmd = ctx.backend->create_command_buffer()) {
                // Load the lit composite + the opaque gbuffer depth; blend the
                // transparent draws over them (pipelines carry BlendMode::Alpha
                // and depth_write=false from the materials' options).
                ColorAttachment color{};
                color.texture = target_texture;
                color.clear = false;

                DepthAttachment depth_att{};
                depth_att.texture = depth_texture;
                depth_att.clear = false;

                cmd->begin_recording();
                cmd->push_label("DeferredPath: transparent");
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

            // Reads the gbuffer (its depth); reads + writes the composite.
            rec.reads.push_back(interface_pointer_cast<IGpuResource>(vs.gbuffer));
            rec.writes.push_back(interface_pointer_cast<IGpuResource>(color_target));
        });
}

DeferredPath::~DeferredPath()
{
    // Detach from every view we observed. The renderer's destruction
    // order keeps IViewEntry::Ptrs alive past path destruction, so
    // these calls are safe.
    for (auto& [view, _] : view_states_) {
        view->remove_render_state_observer(this);
    }
}

void DeferredPath::on_render_state_changed(IRenderState* source,
                                           RenderStateChange flags)
{
    auto* view = interface_cast<IViewEntry>(source);
    if (!view) return;
    auto it = view_states_.find(view);
    if (resources_log_switch() && flags != RenderStateChange::Camera) {
        VELK_LOG(I, "render state: deferred view %p flags 0x%x%s", static_cast<const void*>(view),
                 static_cast<uint32_t>(flags), it != view_states_.end() ? "" : " (no view state)");
    }
    if (it != view_states_.end()) {
        // The passes that draw batches record their draws again. The lighting draws none.
        it->second.visibility_dirty = true;
        it->second.transparent_dirty = true;
        if (flags != RenderStateChange::Resources) {
            it->second.lighting_dirty = true;
        }
        // Culling records nothing that follows the camera or a resource: only another set of
        // batches records it again.
        if (has_change(flags, RenderStateChange::Batches)) {
            it->second.instance_cull.dirty = true;
        }
    }
}

void DeferredPath::on_view_removed(IViewEntry& entry, FrameContext& ctx)
{
    if (forward_fallback_) {
        forward_fallback_->on_view_removed(entry, ctx);
    }
    auto it = view_states_.find(&entry);
    if (it == view_states_.end()) return;
    entry.remove_render_state_observer(this);
    // Erase the view state; gbuffer / deferred_output Ptrs drop, resource manager
    // auto-defers the backend handles.
    view_states_.erase(it);
}

void DeferredPath::shutdown(FrameContext& ctx)
{
    if (forward_fallback_) {
        forward_fallback_->shutdown(ctx);
        forward_fallback_ = nullptr;
    }
    for (auto& [view, _] : view_states_) {
        view->remove_render_state_observer(this);
    }
    view_states_.clear();
}

IGpuResource::Ptr DeferredPath::find_named_output(string_view name, IViewEntry* view) const
{
    auto it = view_states_.find(view);
    if (it == view_states_.end()) return {};
    auto& vs = it->second;
    if (name == "gbuffer") {
        return interface_pointer_cast<IGpuResource>(vs.gbuffer);
    }
    auto wrap = [](IGpuTexture* tex) -> IGpuResource::Ptr {
        return tex ? IGpuResource::Ptr(static_cast<IGpuResource*>(tex))
                   : IGpuResource::Ptr{};
    };
    if (name == "gbuffer.worldpos") {
        // Return the underlying IGpuTexture (cast as IGpuResource) so
        // debug code can `interface_cast<IGpuTexture>` and dump it.
        return wrap(vs.gbuffer
                ? vs.gbuffer->attachment_texture(
                      static_cast<uint32_t>(GBufferAttachment::WorldPos))
                : nullptr);
    }
    if (name == "output") {
        return wrap(vs.deferred_output_tex);
    }
    return {};
}

} // namespace velk
