#ifndef VELK_RENDER_DEFERRED_GBUFFER_H
#define VELK_RENDER_DEFERRED_GBUFFER_H

#include <cstdint>

#include <velk-render/interface/intf_render_backend.h>

namespace velk {

/**
 * @brief Deferred path's G-buffer attachment layout.
 *
 * Internal to the deferred path. The lighting compute shader, the
 * visibility resolve, and DeferredPath all share this layout
 * positionally; changing it requires coordinated edits across those
 * three sites. Not a public extension point.
 */
enum class GBufferAttachment : uint32_t
{
    Albedo         = 0, ///< RGBA8      rgb = surface albedo, a = material occlusion (glTF occlusionTexture, 1 = unoccluded).
    Normal         = 1, ///< RGBA8      16-bit octahedral world-space normal (rg = X in [1..65535], ba = Y in [0..65535]; 0 = sky).
    WorldPos       = 2, ///< R32F       ray distance t along the pixel's view ray from near-plane origin (0 = sky);
                        ///  reconstructed as origin + dir * t using inverse_view_projection (bit-identical to visibility_resolve).
    MaterialParams = 3, ///< RGBA8      r = metallic, g = roughness, b = lighting mode, a = stand-in flatness.
    Emissive       = 4, ///< RGBA16F    rgb = HDR emissive radiance, a = the share of diffuse light a thin
                        ///  sheet passes through. Half float so KHR_materials_emissive_strength
                        ///  values above 1 survive for bloom; the lighting pass adds this to the
                        ///  lit output before tonemap.
    Specular       = 5, ///< RGBA8      rgb = square root of a dielectric's reflectance at normal incidence,
                        ///  a = its reflectance at grazing (KHR_materials_specular).
    Count          = 6
};

/** @brief G-buffer attachment formats in declaration order (28 B/px total). */
inline constexpr PixelFormat kGBufferFormats[static_cast<uint32_t>(GBufferAttachment::Count)] = {
    PixelFormat::RGBA8,    // Albedo
    PixelFormat::RGBA8,    // Normal (16-bit octahedral)
    PixelFormat::R32F,     // WorldPos (ray distance t)
    PixelFormat::RGBA8,    // MaterialParams
    PixelFormat::RGBA16F,  // Emissive (HDR; see comment above)
    PixelFormat::RGBA8,    // Specular
};

/** @brief Words a pixel's record in the pixels arena has: its ids, then two of its triangle
 *  weights. Mirrors VELK_PIXEL_RECORD_WORDS (velk_pixel_ids). */
inline constexpr uint32_t kPixelRecordWords = 4;

/** @brief The visibility buffer's attachments: IDs, then depth. See VELK_VISIBILITY_OUT. */
inline constexpr uint32_t kVisibilityAttachments = 2;
inline constexpr PixelFormat kVisibilityFormats[kVisibilityAttachments] = {PixelFormat::RG32UI, PixelFormat::R32F};

/**
 * @brief Tells the compute lighting pass how to interpret a G-buffer pixel.
 *
 * Encoded in MaterialParams.b (scaled by 255 on write, compared by range
 * on read). Add new modes by appending before Count.
 */
enum class LightingMode : uint8_t
{
    Unlit    = 0, ///< Pass albedo through. Used by UI visuals that draw their own color (text, gradient, rect).
    Standard = 1, ///< PBR direct lighting + shadows + env. Used by StandardMaterial.
    Count
};

} // namespace velk

#endif // VELK_RENDER_DEFERRED_GBUFFER_H
