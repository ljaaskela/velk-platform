#ifndef VELK_RENDER_PATH_DEFERRED_SHARED_H
#define VELK_RENDER_PATH_DEFERRED_SHARED_H

#include <velk/string_view.h>

#include <velk-render/gpu_data.h>
#include <velk-render/interface/intf_gpu_arena.h>
#include <velk-render/interface/intf_gpu_pipeline.h>
#include <velk-render/render_path/frame_context.h>

#include <cstdint>

namespace velk {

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
    uint32_t cells_header;     // word of the light header in the light arena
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
                                                    string_view main_tail = {},
                                                    string_view push_constants = {});

// A pass's name for the GPU timer: `other` in a view chosen as another camera, so that the
// two views' times are told apart. Both static.
inline const char* view_pass_name(bool chosen_by_other, const char* own, const char* other)
{
    return chosen_by_other ? other : own;
}

// The light arena (IRenderBackend::kGlobalLight), which the light owns.
inline IGpuArena::Ptr light_arena(FrameContext& ctx)
{
    return ctx.resources ? ctx.resources->shared_arena(IRenderBackend::kGlobalLight, "light", sizeof(uint32_t)) : nullptr;
}

// Mirror the tile grid and layout in test_diagnostics_compute_src. A slot is one frame's words.
inline constexpr uint32_t kTestTilesX = 16;
inline constexpr uint32_t kTestTilesY = 9;
inline constexpr uint32_t kTestWords = 10 + kTestTilesX * kTestTilesY * 2;
inline constexpr uint32_t kTestSlots = 16;
// How many frames back a slot is read, so that no frame still in flight is writing it.
inline constexpr uint64_t kTestReadBehind = 8;

} // namespace velk

#endif // VELK_RENDER_PATH_DEFERRED_SHARED_H
