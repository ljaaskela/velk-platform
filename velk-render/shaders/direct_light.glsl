// The direct light from shadow rays per block of VELK_DIRECT_BLOCK_PIXELS square, half the blocks
// a frame (velk_direct_block_active), filtered
// (direct_rays.glsl, direct_filter.glsl) and read by the lighting, for shaders built on the
// deferred prelude after VELK_LIGHT_POOL_GLSL. Its words in the light arena
// (DeferredPath::ensure_arena_words): for each block, row by row, VELK_DIRECT_BLOCK_WORDS words,
// the diffuse light and the highlight its sampled light brings its receiver over the chance it
// was picked with (RGB9E5), then whether it sampled one (VELK_DIRECT_SAMPLED) with its receiver's
// roughness and F0's luminance (velk_direct_block_flags), then the diffuse light and the highlight
// all its lights would bring it unshadowed (RGB9E5); then two histories, this frame's and the
// last frame's, swapped each frame, of VELK_DIRECT_PIXEL_WORDS words a pixel, row by row: its
// diffuse light and highlight (RGB9E5), its surface's distance from the camera (a float, 0 for no
// surface), and its normal, its age and whether it has an estimate (velk_direct_surface).

#velk_include VELK_DIRECT_SAMPLE_GLSL

// A block's side in pixels: one receiver each, ceil(width / it) by ceil(height / it) blocks
// (DeferredPath's kDirectBlockPixels, the same).
#define VELK_DIRECT_BLOCK_PIXELS 2u
// (DeferredPath's kDirectBlockWords, the same).
#define VELK_DIRECT_BLOCK_WORDS 5u
#define VELK_DIRECT_PIXEL_WORDS 4u
#define VELK_DIRECT_SAMPLED 1u
// What kept a sample's light from its receiver, for the trace: the ray through the scene, or the
// march on screen.
#define VELK_DIRECT_BY_RAY 2u
#define VELK_DIRECT_BY_CONTACT 4u
// The most frames a history counts; a sample is blended in at 1 / (age + 1), then 1 / this.
#define VELK_DIRECT_AGE_MAX 8u
#define VELK_DIRECT_ESTIMATE 0x10000000u

// This frame's hash of `block`, of `blocks_x` a row: its low bits the pixel its ray is cast from,
// from bit 8 which light it picks.
uint velk_direct_block_hash(uvec2 block, uint blocks_x)
{
    return velk_direct_hash((block.y * blocks_x + block.x) ^ velk_direct_hash(VELK_GLOBALS.present_counter));
}

// Whether `block` traces this frame: half the blocks a frame, those whose column, row and frame
// add up to an even number, so a block traces every other frame. The others' words are not
// written this frame and are never read.
bool velk_direct_block_active(uvec2 block)
{
    return ((block.x + block.y + VELK_GLOBALS.present_counter) & 1u) == 0u;
}

// The column of the `t`th block of row `y` that traces this frame (velk_direct_block_active).
uint velk_direct_active_column(uint t, uint y)
{
    return 2u * t + ((y + VELK_GLOBALS.present_counter) & 1u);
}

// The pixel of `block` whose surface its ray is cast from, for hash `h`.
ivec2 velk_direct_receiver(uvec2 block, uint h, uint width, uint height)
{
    const uint s = VELK_DIRECT_BLOCK_PIXELS;
    return ivec2(min(block * s + uvec2(h % s, (h / s) % s), uvec2(width - 1u, height - 1u)));
}

// The way from `p` to `light` and how far it is, 1e30 for a directional light.
vec3 velk_direct_way(Light light, vec3 p, out float dist)
{
    if (light.flags.x == 0u) {
        dist = 1e30;
        return normalize(-light.direction.xyz);
    }
    vec3 to = light.position.xyz - p;
    dist = length(to);
    return to / max(dist, 1e-6);
}

// Whether a surface on screen is between `p`, lifted by `lift` off its surface facing `n` (none
// for no length: lifted toward the light), and the light the way `way`, within `pixels` of it on
// screen or `reach` if that is nearer: 16 steps, a step hitting where the surface on screen is
// nearer the camera than the step by no more than the most a surface the step passed through can
// be: a step's length, or what one pixel spans at the step's distance, or `lift`.
bool velk_direct_contact(vec3 p, vec3 n, vec3 way, float reach, float lift, float pixels)
{
    GlobalData g = VELK_GLOBALS;
    mat4 vp = g.view_projection;
    float pixels_per_unit = length(vec3(vp[0][1], vp[1][1], vp[2][1])) * g.viewport.y * 0.5;
    float length_along = min(pixels * length(p) / max(pixels_per_unit, 1e-6), reach);
    vec3 origin = p + (dot(n, n) > 0.0 ? n : way) * lift;
    vec2 size = vec2(float(pc.width), float(pc.height));
    float step_length = length_along / 16.0;
    for (uint i = 1u; i <= 16u; ++i) {
        vec3 s = origin + way * (length_along * float(i) / 16.0);
        vec4 clip = vp * vec4(s, 1.0);
        if (clip.w <= 1e-5) return false;
        vec2 at = (clip.xy / clip.w * 0.5 + 0.5) * size;
        if (any(lessThan(at, vec2(0.0))) || at.x >= size.x || at.y >= size.y) return false;
        ivec2 q = ivec2(at);
        vec3 nq = texelFetch(velk_textures[nonuniformEXT(pc.normal_tex_id)], q, 0).xyz;
        if (dot(nq, nq) < 1e-6) continue;
        float ds = length(s);
        float dq = length(texelFetch(velk_textures[nonuniformEXT(pc.worldpos_tex_id)], q, 0).xyz);
        float thickness = max(max(step_length, ds / max(pixels_per_unit, 1e-6)), lift);
        if (dq < ds && ds - dq < thickness) return true;
    }
    return false;
}

// A block's flags word: sampled, with its receiver's roughness and F0's luminance, 8 bits each.
uint velk_direct_block_flags(bool sampled, float roughness, float f0)
{
    if (!sampled) return 0u;
    return VELK_DIRECT_SAMPLED | (uint(clamp(roughness, 0.0, 1.0) * 255.0 + 0.5) << 8u)
         | (uint(clamp(f0, 0.0, 1.0) * 255.0 + 0.5) << 16u);
}

float velk_direct_block_roughness(uint flags)
{
    return float((flags >> 8u) & 0xFFu) / 255.0;
}

float velk_direct_block_f0(uint flags)
{
    return float((flags >> 16u) & 0xFFu) / 255.0;
}

// A history pixel's last word: its normal as two 12 bit octahedral halves, its age, and whether
// it has an estimate.
uint velk_direct_surface(vec3 n, uint age, bool estimate)
{
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    vec2 e = n.z >= 0.0 ? n.xy : (1.0 - abs(n.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    uvec2 q = uvec2(clamp(e * 0.5 + 0.5, 0.0, 1.0) * 4095.0 + 0.5);
    return q.x | (q.y << 12u) | (min(age, 15u) << 24u) | (estimate ? VELK_DIRECT_ESTIMATE : 0u);
}

vec3 velk_direct_normal(uint word)
{
    vec2 e = vec2(float(word & 0xFFFu), float((word >> 12u) & 0xFFFu)) / 4095.0 * 2.0 - 1.0;
    vec3 n = vec3(e, 1.0 - abs(e.x) - abs(e.y));
    if (n.z < 0.0) n.xy = (1.0 - abs(n.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    return normalize(n);
}

uint velk_direct_age(uint word)
{
    return (word >> 24u) & 0xFu;
}

bool velk_direct_estimated(uint word)
{
    return (word & VELK_DIRECT_ESTIMATE) != 0u;
}
