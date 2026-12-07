#velk_include VELK_LIGHT_POOL_GLSL
#velk_include VELK_DIRECT_LIGHT_GLSL
// The direct light of each pixel, from the blocks' samples
// (direct_rays.glsl), a thread a pixel. The diffuse light: the mean of the samples around whose
// receiver is on a surface like the pixel's, with a history each weighted by how near its
// receiver is to the pixel on screen (kNearPixels); the highlight: of those, the ones whose
// receiver also faces within about 10° of it and has its roughness and reflectance; each blended into what
// the pixel's surface had last frame, where it was on screen on the same surface, held near what
// those samples say (kClampSigma). The blocks'
// words from pc.blocks_word, this frame's history from pc.history_out, the last frame's from
// pc.history_last, VELK_LIGHT_NONE for none (VELK_DIRECT_LIGHT_GLSL), all in the light arena.
// pc.specular_tex_id is the specular attachment, as the lighting reads it.

// With a history, a sample's weight falls off with its receiver's distance from the pixel on
// screen as a Gaussian of this many pixels, so that a shadow narrower than the blocks around
// stays where its nearest samples put it; the history smooths what one frame's few samples leave.
const float kNearPixels = 3.0;
// A diffuse history that has stayed where nothing moved past VELK_DIRECT_AGE_MAX frames weighs its
// samples narrower, down to this many pixels at VELK_DIRECT_STATIC_AGE: what it converges to is
// then what the samples nearest the pixel say, not the spread of the blocks around. The receivers
// move within their blocks from frame to frame, so the nearest stay within a pixel or two.
const float kStaticNearPixels = 2.0;
// A history whose point last frame was more than this many times as far from the camera as now
// (a camera cut toward it) was made over a larger area than the pixel covers. The distance stands
// for the change of scale under a perspective camera.
const float kCutRatio = 1.25;
// A history is held within the weighted mean of the samples it is blended with, kClampSigma of
// their weighted spread either side, each channel, when there are at least kClampSamples of them:
// a change that the samples near the pixel agree on reaches it at once, and fewer samples are not
// enough to say what is there. The weights are the mean's, so a far sample barely moves the range.
// A diffuse history held this way counts its age from 1 again. Only a pixel with a sample from a
// moving block (VELK_DIRECT_MOVING) holds its diffuse history; its highlight is always held.
const float kClampSamples = 3.0;
const float kClampSigma = 2.0;

// A sample's weight at `q` for the pixel at `coord`, a Gaussian of `sigma` pixels: 1 without a
// history.
float velk_direct_near(ivec2 q, ivec2 coord, bool history, float sigma)
{
    if (!history) return 1.0;
    vec2 d = vec2(q - coord);
    return exp(-dot(d, d) / (2.0 * sigma * sigma));
}

// Whether a receiver at `pq` facing `nq` is on a surface like the pixel's at `p` facing `N`,
// `dist` from the camera: facing within about 45°, on its plane.
bool velk_direct_alike(vec3 nq, vec3 pq, vec3 N, vec3 p, float dist)
{
    return !(dot(nq, N) < 0.7 || abs(dot(N, pq - p)) >= 0.05 * length(pq - p) + 0.002 * dist);
}

#ifdef VELK_DIRECT_SIZED
// With a sized light in view (DeferredPath sets it): where a penumbra is wider than a block, the
// gather reaches across it. Its half width comes from the blocks' penumbra words
// (velk_direct_penumbra): the widest of those near the pixel, and of a ring of taps at 4 and 8
// blocks, that reaches the pixel from a receiver on a surface like its own. Then kWideTaps more
// blocks spread over that reach, weighed with a Gaussian of half of it.
const uint kWideTaps = 16u;
const ivec2 kPenumbraRing[12] = ivec2[12](ivec2(4, 0), ivec2(2, 3), ivec2(-2, 3), ivec2(-4, 0), ivec2(-2, -3), ivec2(2, -3),
                                          ivec2(7, 4), ivec2(0, 8), ivec2(-7, 4), ivec2(-7, -4), ivec2(0, -8), ivec2(7, -4));

// The block `b`, or the one beside it toward `own` when `b` does not trace this frame.
ivec2 velk_direct_tracing_block(ivec2 b, ivec2 own)
{
    if (!velk_direct_block_active(uvec2(b))) b.x += b.x > own.x ? -1 : 1;
    return b;
}

// The penumbra half width block `b` says for the pixel at `coord`: its word, where the block traced
// this frame, sampled and had a light blocked (0 for a sharp shadow), its receiver is within that
// half width and a block of the pixel and on a surface like the pixel's; else -1, no evidence.
float velk_direct_penumbra_at(ivec2 b, uvec2 blocks, ivec2 coord, vec3 p, vec3 N, float dist)
{
    if (b.x < 0 || b.y < 0 || b.x >= int(blocks.x) || b.y >= int(blocks.y) || !velk_direct_block_active(uvec2(b))) return -1.0;
    uint word = pc.blocks_word + (uint(b.y) * blocks.x + uint(b.x)) * VELK_DIRECT_BLOCK_WORDS;
    if ((velk_light.data[word + 2u] & VELK_DIRECT_SAMPLED) == 0u) return -1.0;
    float r = uintBitsToFloat(velk_light.data[word + 3u]);
    if (!(r >= 0.0)) return -1.0;
    ivec2 q = velk_direct_receiver(uvec2(b), velk_direct_block_hash(uvec2(b), blocks.x), pc.width, pc.height);
    if (length(vec2(q - coord)) > r + float(VELK_DIRECT_BLOCK_PIXELS)) return -1.0;
    vec3 nq = velk_gbuffer_normal(pc.normal_tex_id, q);
    vec3 pq = velk_gbuffer_pos(pc.worldpos_tex_id, q, pc.width, pc.height);
    return velk_direct_alike(nq, pq, N, p, dist) ? r : -1.0;
}

#ifdef VELK_DIRECT_TRACE
// For the trace: the diffuse gather's wide taps by what became of them, 6 bits each: in the near
// blocks (from bit 0), off the image (6), not sampled (12), on another surface (18), taken (24);
// and the distinct blocks taken.
uint g_wide_why = 0u;
uint g_wide_ids[16];
uint g_wide_distinct = 0u;
#define VELK_WIDE_WHY(shift) if (!fallback) g_wide_why += 1u << (shift)
#else
#define VELK_WIDE_WHY(shift)
#endif

// Adds the wide taps over `wide` pixels around `coord` to the sums, those outside the `reach`
// blocks around `own` the near gather took: the diffuse light and the highlights alike, or with
// `fallback` only the highlights of the blocks alike for diffuse light. Returns the taps taken.
uint velk_direct_wide(ivec2 coord, ivec2 own, int reach, uvec2 blocks, vec3 p, vec3 N, float dist, float roughness, float f0,
                      bool before, float sigma, float wide, bool fallback, inout vec3 diffuse_sum, inout float diffuse_weight,
                      inout float diffuse_count, inout vec3 diffuse_squares, inout vec3 specular_sum, inout float specular_weight,
                      inout float specular_count, inout vec3 specular_squares, inout bool moving)
{
    uint taken = 0u;
    // Turned for each pixel and frame, spread evenly over the disc.
    uint h = velk_direct_hash((uint(coord.y) * pc.width + uint(coord.x)) ^ velk_direct_hash(VELK_GLOBALS.present_counter));
    float turn = float(h & 0xFFFFu) * (6.2831853 / 65536.0);
    for (uint i = 0u; i < kWideTaps; ++i) {
        float a = turn + float(i) * 2.3999632;
        vec2 at = vec2(coord) + vec2(cos(a), sin(a)) * (wide * sqrt((float(i) + 0.5) / float(kWideTaps)));
        ivec2 b = velk_direct_tracing_block(ivec2(floor(at / float(VELK_DIRECT_BLOCK_PIXELS))), own);
        if (all(lessThanEqual(abs(b - own), ivec2(reach)))) {
            VELK_WIDE_WHY(0u);
            continue;
        }
        if (b.x < 0 || b.y < 0 || b.x >= int(blocks.x) || b.y >= int(blocks.y)) {
            VELK_WIDE_WHY(6u);
            continue;
        }
        uint word = pc.blocks_word + (uint(b.y) * blocks.x + uint(b.x)) * VELK_DIRECT_BLOCK_WORDS;
        uint flags = velk_light.data[word + 2u];
        if ((flags & VELK_DIRECT_SAMPLED) == 0u) {
            VELK_WIDE_WHY(12u);
            continue;
        }
        ivec2 q = velk_direct_receiver(uvec2(b), velk_direct_block_hash(uvec2(b), blocks.x), pc.width, pc.height);
        vec3 nq = velk_gbuffer_normal(pc.normal_tex_id, q);
        vec3 pq = velk_gbuffer_pos(pc.worldpos_tex_id, q, pc.width, pc.height);
        if (!velk_direct_alike(nq, pq, N, p, dist)) {
            VELK_WIDE_WHY(18u);
            continue;
        }
        VELK_WIDE_WHY(24u);
#ifdef VELK_DIRECT_TRACE
        if (!fallback) {
            uint id = uint(b.y) * blocks.x + uint(b.x);
            bool seen = false;
            for (uint k = 0u; k < g_wide_distinct; ++k) seen = seen || g_wide_ids[k] == id;
            if (!seen) g_wide_ids[g_wide_distinct++] = id;
        }
#endif
        float w = velk_direct_near(q, coord, before, sigma);
        if (!fallback) {
            vec3 d = velk_rgb9e5(velk_light.data[word]);
            diffuse_sum += w * d;
            diffuse_weight += w;
            diffuse_count += 1.0;
            diffuse_squares += w * d * d;
            moving = moving || (w > 0.0 && (flags & VELK_DIRECT_MOVING) != 0u);
        }
        // Demodulated specular visibility is smooth across normal-map bumps (velk_direct_alike).
        vec3 s = velk_rgb9e5(velk_light.data[word + 1u]);
        specular_sum += w * s;
        specular_weight += w;
        specular_count += 1.0;
        specular_squares += w * s * s;
        ++taken;
    }
    return taken;
}
#endif

#ifdef VELK_DIRECT_TRACE
#velk_include VELK_ARENA_DEBUG_GLSL
// VELK_DIRECT_TRACE=x,y[;x,y] (debug): everything the filter read and found at up to two pixels,
// pc.trace_pixels (x and y << 16, 0xFFFFFFFF for none), a record of VELK_DIRECT_TRACE_WORDS each from
// pc.trace_word in the debug arena (DirectLight::emit logs them): its
// surface, its history, the blocks around and what each gave, the means and what it wrote.
#define VELK_TRACE_BLOCKS 42u  // then 5 words a block: offsets and flags, receiver, D, S, its normal against the pixel's
#define VELK_TRACE_CLAMP 167u  // after 25 blocks: the history held (1) and moved (2) by the diffuse range, (4, 8) the highlight's, (16) moving, (32) the footprint test
#define VELK_TRACE_TAPS 176u   // the history's 4 taps, 4 words each: texel, weight, D, passed (1) read (2) and age << 8
#define VELK_TRACE_TAKEN 192u  // the passing taps' weight, then footprint (1) and a young tap set the age (2)
#define VELK_TRACE_LIGHT 194u  // with VELK_DIRECT_GRADIENT: the own block's traced light, this frame (bit 16), known (bit 17)
uint g_trace = VELK_LIGHT_NONE;
void velk_trace_put(uint word, uint value)
{
    if (g_trace != VELK_LIGHT_NONE) velk_debug.data[g_trace + word] = value;
}
void velk_trace_float(uint word, float value)
{
    velk_trace_put(word, floatBitsToUint(value));
}
void velk_trace_vec3(uint word, vec3 value)
{
    velk_trace_float(word, value.x);
    velk_trace_float(word + 1u, value.y);
    velk_trace_float(word + 2u, value.z);
}
#endif

#ifdef VELK_DIRECT_RAY_COUNTS
#ifndef VELK_DIRECT_TRACE
#velk_include VELK_ARENA_DEBUG_GLSL
#endif
// VELK_DIRECT_RAY_COUNTS=1 (debug): what became of each lit pixel's history, summed into the
// frame's counts from pc.counts_word in the debug arena (DirectLight::emit logs them).
#define VELK_FILTER_LIT 0u           // lit pixels
#define VELK_FILTER_NO_LAST 1u       // no last frame to read
#define VELK_FILTER_OFF_SCREEN 2u    // the place was off screen last frame
#define VELK_FILTER_NOT_ESTIMATE 3u  // the pixel there had no estimate
#define VELK_FILTER_DEPTH 4u         // there, but at another distance
#define VELK_FILTER_NORMAL 5u        // at the distance, but facing another way
#define VELK_FILTER_KEPT 6u          // its history kept
#define VELK_FILTER_KEPT_NONE 7u     // kept, with no sample alike this frame
#define VELK_FILTER_NOTHING 8u       // no history and no sample alike
#define VELK_FILTER_AGE 9u           // kept, by the age it had: 1, 2, 3 to 4, 5 to 7, 8 and more: five words
#define VELK_FILTER_SAMPLES 14u      // the samples alike the kept pixels took, summed
#define VELK_FILTER_CLAMPED 15u      // kept histories the samples' range moved

shared uint s_filter_counts[VELK_DIRECT_FILTER_COUNTS];

void velk_filter_add(uint word, uint value)
{
    if (value != 0u) atomicAdd(s_filter_counts[word], value);
}
#endif

void velk_direct_filter_pixel(ivec2 coord);

void main()
{
#ifdef VELK_DIRECT_RAY_COUNTS
    uint lane = gl_LocalInvocationIndex;
    if (lane < VELK_DIRECT_FILTER_COUNTS) s_filter_counts[lane] = 0u;
    barrier();
#endif
    velk_direct_filter_pixel(ivec2(gl_GlobalInvocationID.xy));
#ifdef VELK_DIRECT_RAY_COUNTS
    barrier();
    if (lane < VELK_DIRECT_FILTER_COUNTS && s_filter_counts[lane] != 0u && pc.counts_word != VELK_LIGHT_NONE) {
        atomicAdd(velk_debug.data[pc.counts_word + lane], s_filter_counts[lane]);
    }
#endif
}

void velk_direct_filter_pixel(ivec2 coord)
{
    uint width = pc.width;
    uint height = pc.height;
    if (coord.x >= int(width) || coord.y >= int(height)) return;
    uint out_word = pc.history_out +(uint(coord.y) * width + uint(coord.x)) * VELK_DIRECT_PIXEL_WORDS;

    vec3 n3 = velk_gbuffer_normal(pc.normal_tex_id, coord);
    vec4 mat = texelFetch(velk_textures[nonuniformEXT(pc.material_tex_id)], coord, 0);
    uint lighting_mode = uint(mat.b * 255.0 + 0.5);
    // Sky, or a surface that takes no light: no history.
    if (dot(n3, n3) < 1e-6 || lighting_mode == 0u) {
        velk_light.data[out_word] = 0u;
        velk_light.data[out_word + 1u] = 0u;
        velk_light.data[out_word + 2u] = 0u;
        velk_light.data[out_word + 3u] = 0u;
        return;
    }
    vec3 p = velk_gbuffer_pos(pc.worldpos_tex_id, coord, width, height);
    vec3 N = normalize(n3);
    float dist = length(p);
    float metallic = clamp(mat.r, 0.0, 1.0);
    float roughness = clamp(mat.g, 0.04, 1.0);
    float stand_in = velk_stand_in_unpack(mat.a);
    if (stand_in >= 0.0) roughness = mix(1.0, roughness, stand_in);
    vec4 albedo = texelFetch(velk_textures[nonuniformEXT(pc.albedo_tex_id)], coord, 0);
    vec4 specular = texelFetch(velk_textures[nonuniformEXT(pc.specular_tex_id)], coord, 0);
    float f0 = dot(mix(specular.rgb * specular.rgb, albedo.rgb, metallic), vec3(0.2126, 0.7152, 0.0722));
    GlobalData g = VELK_GLOBALS;
#ifdef VELK_DIRECT_TRACE
    uint packed = uint(coord.x) | (uint(coord.y) << 16u);
    if (packed == pc.trace_pixels[0]) g_trace = pc.trace_word;
    if (packed == pc.trace_pixels[1]) g_trace = pc.trace_word + VELK_DIRECT_TRACE_WORDS;
    velk_trace_put(0u, 1u);
    velk_trace_vec3(1u, p);
    velk_trace_vec3(4u, N);
    velk_trace_float(7u, dist);
    velk_trace_float(8u, roughness);
    velk_trace_float(9u, f0);
    velk_trace_put(10u, 0u);
#endif

    // What the pixel's surface had last frame, read bilinearly from the 2 by 2 pixels around
    // where it was on screen then: each tap whose history kept the same surface (as far from the
    // camera within 5%, facing the same way within about 25°) weighs in, renormalised over those
    // that do. Its age is the least of theirs. A still camera reads one tap.
    vec3 before_diffuse = vec3(0.0);
    vec3 before_specular = vec3(0.0);
    bool before = false;
    uint age = 0u;
    // Last frame saw this point from much farther (a cut): its history was made over a larger
    // area than the pixel covers, so this frame it is held as a moving one.
    bool footprint = false;
#ifdef VELK_DIRECT_RAY_COUNTS
    velk_filter_add(VELK_FILTER_LIT, 1u);
    uint fate = pc.history_last != VELK_LIGHT_NONE ? VELK_FILTER_OFF_SCREEN : VELK_FILTER_NO_LAST;
#endif
    if (pc.history_last != VELK_LIGHT_NONE) {
        vec3 then_p = p + g.cam_moved;
        vec4 clip = g.prev_view_projection * vec4(then_p, 1.0);
        vec2 at = clip.w > 1e-5 ? (clip.xy / clip.w * 0.5 + 0.5) * vec2(float(width), float(height)) : vec2(-2.0);
        // On screen last frame, or within the half pixel its taps reach past an edge.
        if (all(greaterThanEqual(at, vec2(-0.5))) && at.x < float(width) + 0.5 && at.y < float(height) + 0.5) {
            float then_length = length(then_p);
            footprint = then_length > kCutRatio * dist;
#ifdef VELK_DIRECT_TRACE
            velk_trace_put(10u, 2u);
            velk_trace_float(11u, at.x);
            velk_trace_float(12u, at.y);
            velk_trace_float(41u, then_length);
#endif
            vec2 c = at - 0.5;
            ivec2 base = ivec2(floor(c));
            vec2 f = c - vec2(base);
            float taken = 0.0;
            uint least = 0xFFFFFFFFu;
            uint most_age = 0u;
#ifdef VELK_DIRECT_RAY_COUNTS
            float fate_weight = 0.0;
#endif
            for (int k = 0; k < 4; ++k) {
                ivec2 t = base + ivec2(k & 1, k >> 1);
                float w = ((k & 1) != 0 ? f.x : 1.0 - f.x) * ((k >> 1) != 0 ? f.y : 1.0 - f.y);
                if (w < 1e-4) continue;
                if (t.x < 0 || t.y < 0 || t.x >= int(width) || t.y >= int(height)) continue;
                uint was = pc.history_last +(uint(t.y) * width + uint(t.x)) * VELK_DIRECT_PIXEL_WORDS;
                uint surface = velk_light.data[was + 3u];
                float then_dist = uintBitsToFloat(velk_light.data[was + 2u]);
                bool kept = velk_direct_estimated(surface) && then_dist > 0.0 && abs(then_dist - then_length) < 0.05 * then_dist
                         && dot(velk_direct_normal(surface), N) > 0.9;
#ifdef VELK_DIRECT_RAY_COUNTS
                if (w > fate_weight) {
                    fate_weight = w;
                    fate = !velk_direct_estimated(surface) ? VELK_FILTER_NOT_ESTIMATE
                         : !(then_dist > 0.0 && abs(then_dist - then_length) < 0.05 * then_dist) ? VELK_FILTER_DEPTH
                         : !(dot(velk_direct_normal(surface), N) > 0.9) ? VELK_FILTER_NORMAL
                         : VELK_FILTER_KEPT;
                }
#endif
#ifdef VELK_DIRECT_TRACE
                // A tap: its texel, bilinear weight, diffuse light, and whether it passed with its age.
                uint at_tap = VELK_TRACE_TAPS + uint(k) * 4u;
                velk_trace_put(at_tap, uint(t.x) | (uint(t.y) << 16u));
                velk_trace_float(at_tap + 1u, w);
                velk_trace_put(at_tap + 2u, velk_light.data[was]);
                velk_trace_put(at_tap + 3u, (kept ? 1u : 0u) | (velk_direct_age(surface) << 8u) | 2u);
                if (taken == 0.0) {
                    velk_trace_float(13u, then_dist);
                    velk_trace_float(14u, dot(velk_direct_normal(surface), N));
                    velk_trace_put(16u, velk_direct_estimated(surface) ? 1u : 0u);
                }
#endif
                if (!kept) continue;
                before_diffuse += w * velk_rgb9e5(velk_light.data[was]);
                before_specular += w * velk_rgb9e5(velk_light.data[was + 1u]);
                taken += w;
                least = min(least, velk_direct_age(surface));
                most_age = max(most_age, velk_direct_age(surface));
            }
            if (taken > 0.0) {
                before_diffuse /= taken;
                before_specular /= taken;
                before = true;
                age = least;
            }
#ifdef VELK_DIRECT_TRACE
            if (before) velk_trace_put(10u, 3u);
            velk_trace_put(15u, age);
            velk_trace_vec3(17u, before_diffuse);
            velk_trace_vec3(20u, before_specular);
            velk_trace_float(VELK_TRACE_TAKEN, taken);
            // 1 the footprint test, 2 a young tap set the age where another was long.
            velk_trace_put(VELK_TRACE_TAKEN + 1u, (footprint ? 1u : 0u)
                                                  | (before && least <= VELK_DIRECT_AGE_MAX && most_age > VELK_DIRECT_AGE_MAX ? 2u : 0u));
#endif
        }
    }
    // A cut's history is held as a moving one, gathered at the moving width.
    if (footprint) age = min(age, VELK_DIRECT_AGE_MAX);

    // The blocks around: 5 by 5 (12-13 active checkerboard blocks) so 1-ray RIS averages
    // overlapping lights smoothly while demodulation preserves sharp per-pixel detail.
    uvec2 blocks = (uvec2(width, height) + VELK_DIRECT_BLOCK_PIXELS - 1u) / VELK_DIRECT_BLOCK_PIXELS;
    ivec2 own = coord / int(VELK_DIRECT_BLOCK_PIXELS);
    int reach = 2;
    vec3 diffuse_sum = vec3(0.0);
    vec3 specular_sum = vec3(0.0);
    float diffuse_count = 0.0;
    float specular_count = 0.0;
    float diffuse_weight = 0.0;
    float specular_weight = 0.0;
    vec3 diffuse_squares = vec3(0.0);
    vec3 specular_squares = vec3(0.0);
    float sigma = kNearPixels;
    // The diffuse samples' width, from the age the history had: narrower the longer nothing moved.
    float diffuse_sigma = kNearPixels;
    if (before && age > VELK_DIRECT_AGE_MAX) {
        float matured = float(age - VELK_DIRECT_AGE_MAX) / float(VELK_DIRECT_STATIC_AGE - VELK_DIRECT_AGE_MAX);
        diffuse_sigma = mix(kNearPixels, kStaticNearPixels, clamp(matured, 0.0, 1.0));
    }
#ifdef VELK_DIRECT_SIZED
    // The penumbra's half width at the pixel: the widest that reaches it, from the blocks near and
    // the ring.
    float near_wide = -1.0;
    for (int dy = -reach; dy <= reach; ++dy) {
        for (int dx = -reach; dx <= reach; ++dx) {
            near_wide = max(near_wide, velk_direct_penumbra_at(own + ivec2(dx, dy), blocks, coord, p, N, dist));
        }
    }
    float ring_wide = -1.0;
    for (uint k = 0u; k < 12u; ++k) {
        ring_wide = max(ring_wide, velk_direct_penumbra_at(velk_direct_tracing_block(own + kPenumbraRing[k], own), blocks, coord, p, N, dist));
    }
    float wide = max(near_wide, ring_wide);
#ifdef VELK_DIRECT_TRACE
    // Where the half width came from: 0 nowhere, 1 the blocks near, 2 the ring; this frame's parity
    // from bit 4.
    velk_trace_float(170u, wide);
    velk_trace_float(171u, velk_direct_penumbra_at(own, blocks, coord, p, N, dist));
    velk_trace_put(172u, (wide < 0.0 ? 0u : near_wide >= ring_wide ? 1u : 2u) | ((g.present_counter & 1u) << 4u));
#endif
    wide = max(wide, 0.0);
    wide = min(wide, VELK_DIRECT_PENUMBRA_PIXELS);
    bool widens = wide > float(VELK_DIRECT_BLOCK_PIXELS);
    // Across a penumbra both widths are its own: wider than either near width.
    if (widens) {
        sigma = max(kNearPixels, 0.5 * wide);
        diffuse_sigma = sigma;
    }
    uint wide_taken = 0u;
#endif
#ifdef VELK_DIRECT_TRACE
    uint traced = 0u;
#endif
    // Whether a sample the diffuse light takes is from a moving block (VELK_DIRECT_MOVING).
    bool moving = false;
    // Depth-weighted fallback over immediate 3x3 blocks for thin silhouette/foliage pixels
    // that match no normal/plane-alike block, preventing unshadowed-sun firefly speckles.
    vec3 fb_diffuse = vec3(0.0);
    vec3 fb_specular = vec3(0.0);
    float fb_weight = 0.0;
    for (int dy = -reach; dy <= reach; ++dy) {
        // Only this frame's blocks, every other one along the row: the others hold an older
        // frame's words.
        for (int dx = velk_direct_first_active(own + ivec2(-reach, dy)) - own.x; dx <= reach; dx += 2) {
            ivec2 b = own + ivec2(dx, dy);
            if (b.x < 0 || b.y < 0 || b.x >= int(blocks.x) || b.y >= int(blocks.y)) continue;
            uint word = pc.blocks_word + (uint(b.y) * blocks.x + uint(b.x)) * VELK_DIRECT_BLOCK_WORDS;
            uint flags = velk_light.data[word + 2u];
#ifdef VELK_DIRECT_TRACE
            uint at_block = VELK_TRACE_BLOCKS + traced * 5u;
            ++traced;
            velk_trace_put(at_block, uint(dx + 2) | (uint(dy + 2) << 4u) | ((flags & VELK_DIRECT_SAMPLED) << 8u));
            velk_trace_put(at_block + 2u, velk_light.data[word]);
            velk_trace_put(at_block + 3u, velk_light.data[word + 1u]);
#endif
            if ((flags & VELK_DIRECT_SAMPLED) == 0u) continue;
            ivec2 q = velk_direct_receiver(uvec2(b), velk_direct_block_hash(uvec2(b), blocks.x), width, height);
            // On a surface like the pixel's.
            vec3 nq = velk_gbuffer_normal(pc.normal_tex_id, q);
            vec3 pq = velk_gbuffer_pos(pc.worldpos_tex_id, q, width, height);
            if (abs(dx) <= 1 && abs(dy) <= 1) {
                float dz = abs(length(pq) - dist);
                float fw = 1.0 / (dz + 0.05 * dist + 0.1);
                fb_diffuse += fw * velk_rgb9e5(velk_light.data[word]);
                fb_specular += fw * velk_rgb9e5(velk_light.data[word + 1u]);
                fb_weight += fw;
            }
#ifdef VELK_DIRECT_TRACE
            bool alike = !(dot(nq, N) < 0.7 || abs(dot(N, pq - p)) >= 0.05 * length(pq - p) + 0.002 * dist);
            bool alike_specular = alike && dot(nq, N) > 0.985 && abs(velk_direct_block_roughness(flags) - roughness) < 0.1
                               && abs(velk_direct_block_f0(flags) - f0) < 0.05;
            bool stand_in_q = velk_stand_in_unpack(texelFetch(velk_textures[nonuniformEXT(pc.material_tex_id)], q, 0).a) >= 0.0;
            velk_trace_put(at_block, uint(dx + 2) | (uint(dy + 2) << 4u) | (1u << 8u) | (alike ? 1u << 9u : 0u)
                                    | (alike_specular ? 1u << 10u : 0u) | (stand_in_q ? 1u << 11u : 0u)
                                    | ((flags & (VELK_DIRECT_BY_RAY | VELK_DIRECT_BY_CONTACT)) << 11u));
            velk_trace_put(at_block + 1u, uint(q.x) | (uint(q.y) << 16u));
            velk_trace_float(at_block + 4u, dot(nq, N));
#endif
            if (!velk_direct_alike(nq, pq, N, p, dist)) continue;
            float w = velk_direct_near(q, coord, before, sigma);
            float wd = velk_direct_near(q, coord, before, diffuse_sigma);
            vec3 d = velk_rgb9e5(velk_light.data[word]);
            diffuse_sum += wd * d;
            diffuse_weight += wd;
            diffuse_count += 1.0;
            diffuse_squares += wd * d * d;
            moving = moving || (w > 0.0 && (flags & VELK_DIRECT_MOVING) != 0u);
            vec3 s = velk_rgb9e5(velk_light.data[word + 1u]);
            specular_sum += w * s;
            specular_weight += w;
            specular_count += 1.0;
            specular_squares += w * s * s;
        }
    }
#ifdef VELK_DIRECT_SIZED
    if (widens) {
        wide_taken = velk_direct_wide(coord, own, reach, blocks, p, N, dist, roughness, f0, before, sigma, wide, false, diffuse_sum,
                                      diffuse_weight, diffuse_count, diffuse_squares, specular_sum, specular_weight,
                                      specular_count, specular_squares, moving);
    }
#endif
#ifdef VELK_DIRECT_TRACE
#ifdef VELK_DIRECT_SIZED
    velk_trace_float(168u, wide);
    velk_trace_put(169u, wide_taken);
    velk_trace_put(173u, g_wide_why);
    velk_trace_put(174u, g_wide_distinct);
#endif
#if defined(VELK_DIRECT_TRACE) && defined(VELK_DIRECT_GRADIENT)
    {
        // The gradient trial: what the replay of the pixel's own block found and whether it was
        // its tile's pick (bits 0 to 2, bit 3 when it traced this frame); whether any block of
        // the tile changed (bit 4); what the pick's replay found (bits 5 and 6, bit 7 when found).
        uint records = velk_direct_records(pc.blocks_word, blocks, width, height);
        uint frame = g.present_counter;
        uint record = records + (uint(own.y) * blocks.x + uint(own.x)) * VELK_DIRECT_RECORD_WORDS;
        uint w4 = velk_light.data[record + 4u];
        uint word = velk_light.data[record + 5u] == frame ? ((w4 >> 16u) & 7u) | 8u : 0u;
        ivec2 tile = own / int(VELK_DIRECT_TILE_BLOCKS) * int(VELK_DIRECT_TILE_BLOCKS);
        for (int ty = 0; ty < int(VELK_DIRECT_TILE_BLOCKS); ++ty) {
            for (int tx = 0; tx < int(VELK_DIRECT_TILE_BLOCKS); ++tx) {
                ivec2 b = tile + ivec2(tx, ty);
                if (b.x >= int(blocks.x) || b.y >= int(blocks.y)) continue;
                uint at = records + (uint(b.y) * blocks.x + uint(b.x)) * VELK_DIRECT_RECORD_WORDS;
                if (velk_light.data[at + 5u] != frame) continue;
                uint found = velk_light.data[at + 4u];
                if (((found >> 16u) & 3u) == VELK_DIRECT_REPLAY_CHANGED) word |= 16u;
                if ((found & VELK_DIRECT_RECORD_PICKED) != 0u) word |= (((found >> 16u) & 3u) << 5u) | 128u;
            }
        }
        velk_trace_put(175u, word);
        // The light the pixel's own block last traced (its record), and bit 16 when it was this frame.
        velk_trace_put(VELK_TRACE_LIGHT, (w4 & 0xFFFFu) | (velk_light.data[record + 5u] == frame ? 0x10000u : 0u) | 0x20000u);
    }
#endif
    velk_trace_put(23u, uint(reach));
    velk_trace_float(24u, diffuse_count);
    velk_trace_float(25u, specular_count);
    velk_trace_put(26u, specular_count == 0.0 && diffuse_count > 0.0 ? 1u : 0u);
    velk_trace_vec3(27u, diffuse_count > 0.0 ? diffuse_sum / diffuse_weight : vec3(-1.0));
    velk_trace_vec3(30u, specular_count > 0.0 ? specular_sum / specular_weight : vec3(-1.0));
    velk_trace_put(40u, traced);
#endif

    // Blended in at 1 / (age + 1), up to a most (below). A highlight with no sample
    // alike enough takes the diffuse samples' surfaces' highlights.
    if (specular_count == 0.0 && diffuse_count > 0.0) {
        specular_sum = vec3(0.0);
        specular_weight = 0.0;
        specular_squares = vec3(0.0);
        for (int dy = -reach; dy <= reach; ++dy) {
            for (int dx = velk_direct_first_active(own + ivec2(-reach, dy)) - own.x; dx <= reach; dx += 2) {
                ivec2 b = own + ivec2(dx, dy);
                if (b.x < 0 || b.y < 0 || b.x >= int(blocks.x) || b.y >= int(blocks.y)) continue;
                uint word = pc.blocks_word + (uint(b.y) * blocks.x + uint(b.x)) * VELK_DIRECT_BLOCK_WORDS;
                if ((velk_light.data[word + 2u] & VELK_DIRECT_SAMPLED) == 0u) continue;
                ivec2 q = velk_direct_receiver(uvec2(b), velk_direct_block_hash(uvec2(b), blocks.x), width, height);
                vec3 nq = velk_gbuffer_normal(pc.normal_tex_id, q);
                vec3 pq = velk_gbuffer_pos(pc.worldpos_tex_id, q, width, height);
                if (!velk_direct_alike(nq, pq, N, p, dist)) continue;
                float w = velk_direct_near(q, coord, before, sigma);
                vec3 s = velk_rgb9e5(velk_light.data[word + 1u]);
                specular_sum += w * s;
                specular_weight += w;
                specular_count += 1.0;
                specular_squares += w * s * s;
            }
        }
#ifdef VELK_DIRECT_SIZED
        if (widens) {
            velk_direct_wide(coord, own, reach, blocks, p, N, dist, roughness, f0, before, sigma, wide, true, diffuse_sum,
                             diffuse_weight, diffuse_count, diffuse_squares, specular_sum, specular_weight, specular_count,
                             specular_squares, moving);
        }
#endif
    }

#ifdef VELK_DIRECT_ALL_MOVING
    // VELK_DIRECT_ALL_MOVING=1 (debug): every pixel as moving, the history as before the split.
    moving = true;
#endif
    // A cut's history is held and aged as a moving one. Kept apart from `moving` in the trace, which
    // is the light and geometry signal.
    bool held_moving = moving || footprint;
    // The history within the samples' weighted mean and spread, where there are enough of them. A
    // diffuse light where nothing moved is not held: its samples change only by chance.
    bool diffuse_clamps = before && diffuse_count >= kClampSamples && held_moving;
    bool specular_clamps = before && specular_count >= kClampSamples;
    vec3 held_diffuse = before_diffuse;
    vec3 held_specular = before_specular;
    if (diffuse_clamps) {
        vec3 m = diffuse_sum / diffuse_weight;
        vec3 spread = kClampSigma * sqrt(max(diffuse_squares / diffuse_weight - m * m, vec3(0.0)));
        held_diffuse = clamp(before_diffuse, max(m - spread, vec3(0.0)), m + spread);
    }
    if (specular_clamps) {
        vec3 m = specular_sum / specular_weight;
        vec3 spread = kClampSigma * sqrt(max(specular_squares / specular_weight - m * m, vec3(0.0)));
        held_specular = clamp(before_specular, max(m - spread, vec3(0.0)), m + spread);
    }
    bool clamped = any(notEqual(held_diffuse, before_diffuse)) || any(notEqual(held_specular, before_specular));
#ifdef VELK_DIRECT_TRACE
    velk_trace_put(VELK_TRACE_CLAMP, (diffuse_clamps ? 1u : 0u) | (any(notEqual(held_diffuse, before_diffuse)) ? 2u : 0u)
                         | (specular_clamps ? 4u : 0u) | (any(notEqual(held_specular, before_specular)) ? 8u : 0u)
                         | (moving ? 16u : 0u) | (footprint ? 32u : 0u));
#endif
    // A diffuse history the clamp moved decays its age rather than hard-resetting to 1, so moving
    // shadows still respond within a few frames without 1-ray RIS variance causing constant flicker.
    if (any(notEqual(held_diffuse, before_diffuse))) age = max(age >> 1u, 2u);
    before_diffuse = held_diffuse;
    before_specular = held_specular;
#ifdef VELK_DIRECT_RAY_COUNTS
    velk_filter_add(fate, 1u);
    if (diffuse_count > 0.0) {
        velk_filter_add(VELK_DIRECT_FILTER_SAMPLED, 1u);
        velk_filter_add(VELK_DIRECT_FILTER_MOVING, moving ? 1u : 0u);
    }
    if (before) {
        velk_filter_add(VELK_FILTER_AGE + (age <= 2u ? max(age, 1u) - 1u : age <= 4u ? 2u : age <= 7u ? 3u : 4u), 1u);
        velk_filter_add(VELK_FILTER_SAMPLES, uint(diffuse_count));
        if (diffuse_count == 0.0) velk_filter_add(VELK_FILTER_KEPT_NONE, 1u);
        if (clamped) velk_filter_add(VELK_FILTER_CLAMPED, 1u);
    } else if (diffuse_count == 0.0) {
        velk_filter_add(VELK_FILTER_NOTHING, 1u);
    }
#endif
    vec3 diffuse = before_diffuse;
    vec3 highlight = before_specular;
    bool estimate = before;
    if (diffuse_count > 0.0) {
        // Where nothing moved, the diffuse light counts up to VELK_DIRECT_STATIC_AGE frames; the
        // highlight, which changes with the view, up to VELK_DIRECT_AGE_MAX either way.
        uint most = held_moving ? VELK_DIRECT_AGE_MAX : VELK_DIRECT_STATIC_AGE;
        float blend = before ? 1.0 / float(min(age + 1u, most)) : 1.0;
        float highlight_blend = before ? 1.0 / float(min(age + 1u, VELK_DIRECT_AGE_MAX)) : 1.0;
        diffuse = mix(before_diffuse, diffuse_sum / diffuse_weight, blend);
        highlight = mix(before_specular, specular_sum / specular_weight, highlight_blend);
        age = min(age + 1u, most);
        estimate = true;
    } else if (!before && fb_weight > 0.0) {
        diffuse = fb_diffuse / fb_weight;
        highlight = fb_specular / fb_weight;
        age = 1u;
        estimate = true;
    }

#ifdef VELK_DIRECT_TRACE
    velk_trace_vec3(33u, diffuse);
    velk_trace_vec3(36u, highlight);
    velk_trace_put(39u, age | (estimate ? 0x100u : 0u));
#endif
    velk_light.data[out_word] = velk_pack_rgb9e5(diffuse);
    velk_light.data[out_word + 1u] = velk_pack_rgb9e5(highlight);
    velk_light.data[out_word + 2u] = floatBitsToUint(dist);
    velk_light.data[out_word + 3u] = velk_direct_surface(N, age, estimate);
}
