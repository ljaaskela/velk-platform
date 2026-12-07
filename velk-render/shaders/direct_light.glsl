// The direct light from shadow rays per block of VELK_DIRECT_BLOCK_PIXELS square, half the blocks
// a frame (velk_direct_block_active), filtered
// (direct_rays.glsl, direct_filter.glsl) and read by the lighting, for shaders built on the
// deferred prelude after VELK_LIGHT_POOL_GLSL. Its words in the light arena
// (DeferredPath::ensure_arena_words): for each block, row by row, VELK_DIRECT_BLOCK_WORDS words,
// the diffuse light and the highlight its sampled light brings its receiver over the chance it
// was picked with (RGB9E5), then whether it sampled one (VELK_DIRECT_SAMPLED) with its receiver's
// roughness and F0's luminance (velk_direct_block_flags) and whether it is moving
// (VELK_DIRECT_MOVING), then the half width of the penumbra its
// blocked lights cast at its receiver, in pixels (a float, -1 for none blocked; velk_direct_penumbra);
// then two histories, this frame's and the
// last frame's, swapped each frame, of VELK_DIRECT_PIXEL_WORDS words a pixel, row by row: its
// diffuse light and highlight (RGB9E5), its surface's distance from the camera (a float, 0 for no
// surface), and its normal, its age and whether it has an estimate (velk_direct_surface).

#velk_include VELK_DIRECT_SAMPLE_GLSL

// The widest a penumbra's half width counts on screen, in pixels: as far as the filter reaches.
#define VELK_DIRECT_PENUMBRA_PIXELS 16.0
#define VELK_DIRECT_SAMPLED 1u
// What kept a sample's light from its receiver, for the trace: the ray through the scene, or the
// march on screen.
#define VELK_DIRECT_BY_RAY 2u
#define VELK_DIRECT_BY_CONTACT 4u
// What a light it traced brings can have changed since the block last traced: a light or something
// that moved in the change list near its shadow, or its rays met instances a motion function
// moves (direct_rays.glsl's velk_direct_moved).
#define VELK_DIRECT_MOVING 0x1000000u
// The most frames a history counts; a sample is blended in at 1 / (age + 1), then 1 / this. A
// diffuse light where nothing moved counts up to VELK_DIRECT_STATIC_AGE.
#define VELK_DIRECT_AGE_MAX 8u
#define VELK_DIRECT_STATIC_AGE 32u
#define VELK_DIRECT_ESTIMATE 0x40000000u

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

// The column of `b` if it traces this frame, else the next one along its row
// (velk_direct_block_active); `b` may be off the grid.
int velk_direct_first_active(ivec2 b)
{
    return b.x + int((uint(b.x + b.y) + VELK_GLOBALS.present_counter) & 1u);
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
#ifdef VELK_DIRECT_RECEIVER_CYCLE
    // Alternate checkerboard halves trace a frame apart. Each block gets four turns
    // per eight frames. An odd step modulo four visits each pixel exactly once.
    if (s == 2u) {
        uint turn = VELK_GLOBALS.present_counter >> 1u;
        uint index = block.y * ((width + 1u) / 2u) + block.x;
        uint order = velk_direct_hash(index ^ velk_direct_hash(turn >> 2u));
        uint step = 1u + 2u * ((order >> 2u) & 1u);
        h = (order + step * turn) & 3u;
    }
#endif
    return ivec2(min(block * s + uvec2(h % s, (h / s) % s), uvec2(width - 1u, height - 1u)));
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
        vec3 nq = velk_gbuffer_normal(pc.normal_tex_id, q);
        if (dot(nq, nq) < 1e-6) continue;
        float ds = length(s);
        float dq = length(velk_gbuffer_pos(pc.worldpos_tex_id, q, pc.width, pc.height));
        float thickness = max(max(step_length, ds / max(pixels_per_unit, 1e-6)), lift);
        if (dq < ds && ds - dq < thickness) return true;
    }
    return false;
}

// The half width in pixels at `p` of the penumbra a blocker `blocker` along the way to a light of
// `size` (Light.params.w), `to_light` away, casts: 0 for a light of no size or a blocker of no
// distance. A blocker next to a local light gives a wide one, not an endless one. The filter
// reaches at most VELK_DIRECT_PENUMBRA_PIXELS of it.
float velk_direct_penumbra(float size, bool directional, vec3 p, float blocker, float to_light)
{
    if (size <= 0.0 || blocker <= 0.0) return 0.0;
    float world = directional ? blocker * tan(min(size, 0.5))
                              : size * blocker / max(to_light - blocker, 0.01 * to_light);
    // Pixels a unit spans at `p`: by its clip w, its depth in a perspective view and 1 in an
    // orthographic one.
    GlobalData g = VELK_GLOBALS;
    mat4 vp = g.view_projection;
    float pixels_per_unit = length(vec3(vp[0][1], vp[1][1], vp[2][1])) * g.viewport.y * 0.5;
    float w = (vp * vec4(p, 1.0)).w;
    return world * pixels_per_unit / max(w, 1e-6);
}

// VELK_DIRECT_GRADIENT=1 (debug, design-notes/direct_gradient_trial.md): after the two histories,
// a record a block of its last traced sample of its strongest light, VELK_DIRECT_RECORD_WORDS
// words: the receiver's world place (3 floats); its normal (24 bit octahedral) with the ray's
// result (blocked), stand-in, two-sided and valid bits; the light's pool index, with what the
// replay of the record before it found (VELK_DIRECT_REPLAY_*) and whether its block was its
// tile's pick; the frame it was written; and the ray's lift (a float). With the normal also:
// whether the ray met instances a motion function moves (velk_ray_met_motion), and the result of
// the same ray traced again right away as the replay rebuilds it from the record.
#define VELK_DIRECT_RECORD_BLOCKED 0x1000000u
#define VELK_DIRECT_RECORD_STAND_IN 0x2000000u
#define VELK_DIRECT_RECORD_TWO_SIDED 0x4000000u
#define VELK_DIRECT_RECORD_VALID 0x8000000u
#define VELK_DIRECT_RECORD_MOTION 0x10000000u
#define VELK_DIRECT_RECORD_REBUILT 0x20000000u
#define VELK_DIRECT_REPLAY_MISSING 0u
#define VELK_DIRECT_REPLAY_RECEIVER 1u
#define VELK_DIRECT_REPLAY_STABLE 2u
#define VELK_DIRECT_REPLAY_CHANGED 3u
#define VELK_DIRECT_RECORD_PICKED 0x40000u
// A tile of this many blocks square, for the sparse pick.
#define VELK_DIRECT_TILE_BLOCKS 4u

// The first word of the records, from the blocks' word `blocks_word` for `blocks` blocks.
uint velk_direct_records(uint blocks_word, uvec2 blocks, uint width, uint height)
{
    return blocks_word + blocks.x * blocks.y * VELK_DIRECT_BLOCK_WORDS + 2u * width * height * VELK_DIRECT_PIXEL_WORDS;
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
    return q.x | (q.y << 12u) | (min(age, 63u) << 24u) | (estimate ? VELK_DIRECT_ESTIMATE : 0u);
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
    return (word >> 24u) & 0x3Fu;
}

bool velk_direct_estimated(uint word)
{
    return (word & VELK_DIRECT_ESTIMATE) != 0u;
}
