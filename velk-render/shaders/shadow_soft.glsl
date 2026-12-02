// What the softening of shadows from the points of light (shadow_soften_main_src) uses, for shaders
// built on the deferred prelude.

// Taps a disk each, its blocker search's reach and the widest a penumbra may be, in pixels.
const uint kSunTaps = 16u;
const float kSunSearchPixels = 32.0;
const float kSunPenumbraPixels = 64.0;

// Whether the pixel at `q` is on a surface like the one at `p` facing `n`.
bool velk_sun_alike(ivec2 q, vec3 p, vec3 n, out vec3 pq)
{
    vec3 nq = texelFetch(velk_textures[nonuniformEXT(pc.normal_tex_id)], q, 0).xyz;
    pq = texelFetch(velk_textures[nonuniformEXT(pc.worldpos_tex_id)], q, 0).xyz;
    if (dot(nq, nq) < 1e-6) return false;
    if (dot(normalize(nq), n) < 0.7) return false;
    return abs(dot(n, pq - p)) < 0.05 * length(pq - p) + 0.002 * length(p);
}

// Tap `k` of kSunTaps of a disk `radius` pixels wide around `c`, turned by `turn`.
ivec2 velk_sun_tap(ivec2 c, uint k, float radius, float turn)
{
    float r = sqrt((float(k) + 0.5) / float(kSunTaps)) * radius;
    float a = float(k) * 2.39996323 + turn;
    return c + ivec2(round(vec2(cos(a), sin(a)) * r));
}

// The soft shadows' words in the light arena (DeferredPath::emit_shadow_soft_passes), from their
// first word: a header; then for each pixel, row by row, VELK_SHADOW_PIXEL_WORDS words: the
// VELK_SHADOW_LIGHTS lights the softening takes of it (velk_shadow_pack), VELK_LIGHT_NONE for
// none, and with VELK_SHADOW_KEY its surface key (velk_shadow_key); then a word a pixel, what
// of each of them the softening found gets through, 8 bits each from the lowest, 0 to 254 its
// 254ths, VELK_SHADOW_KEEP for as the points of light say; then a word for each tile of
// VELK_SHADOW_TILE by VELK_SHADOW_TILE pixels, row by row, whether a light it took is kept from
// some of it (VELK_SHADOW_TILE_SHADOW) and reaches some (VELK_SHADOW_TILE_LIT), and whether a
// pixel of it has a light to ray (VELK_SHADOW_TILE_RAY); then the list of tiles to soften; then
// the list of tiles whose pixels have lights to ray (shadow_rays_main_src).
#define VELK_SHADOW_WIDTH 0u       // the pixels a row
#define VELK_SHADOW_HEIGHT 1u      // the rows
#define VELK_SHADOW_ARGS 2u        // the softening's dispatch: its groups, at most 65535, 1 and 1
#define VELK_SHADOW_LISTED 5u      // the tiles listed
#define VELK_SHADOW_RAY_LISTED 6u  // the tiles listed to ray, emptied by the tiles after the rays
#define VELK_SHADOW_RAY_LOGGED 7u  // what VELK_SHADOW_RAY_LISTED was when the tiles emptied it
#define VELK_SHADOW_RAY_ARGS 8u    // the rays' dispatch, as VELK_SHADOW_ARGS, its first word emptied too
#define VELK_SHADOW_HEADER_WORDS 12u
#define VELK_SHADOW_LIGHTS 4u
#ifdef VELK_SHADOW_KEY
#define VELK_SHADOW_PIXEL_WORDS 5u // the lights and the surface key
#else
#define VELK_SHADOW_PIXEL_WORDS 4u // the lights
#endif
#define VELK_SHADOW_TILE 8u
#define VELK_SHADOW_KEEP 255u
#define VELK_SHADOW_TILE_SHADOW 1u
#define VELK_SHADOW_TILE_LIT 2u
#define VELK_SHADOW_TILE_RAY 4u
// The tiles around a tile a penumbra or the blocker search reaches into: kSunPenumbraPixels.
#define VELK_SHADOW_HALO 8

uint velk_shadow_pack_word(uint base, uint pixel)
{
    return base + VELK_SHADOW_HEADER_WORDS + pixel * VELK_SHADOW_PIXEL_WORDS;
}

uint velk_shadow_soft_word(uint base, uint pixels, uint pixel)
{
    return base + VELK_SHADOW_HEADER_WORDS + pixels * VELK_SHADOW_PIXEL_WORDS + pixel;
}

uint velk_shadow_tile_word(uint base, uint pixels, uint tile)
{
    return base + VELK_SHADOW_HEADER_WORDS + pixels * (VELK_SHADOW_PIXEL_WORDS + 1u) + tile;
}

uint velk_shadow_list_word(uint base, uint pixels, uint tiles)
{
    return velk_shadow_tile_word(base, pixels, tiles);
}

uint velk_shadow_ray_list_word(uint base, uint pixels, uint tiles)
{
    return velk_shadow_tile_word(base, pixels, tiles) + tiles;
}

// A light the softening takes of a pixel: light `light`, `through` of it getting through as the
// points of light say, and its blocker code (velk_light_blocker_code), 0 where none is known. The
// light in the low 16 bits, what gets through in 255ths in the next 8, the code above; with
// VELK_SHADOW_RAY, the points cannot place its edge at the pixel (g_light_unresolved_slots), so a
// ray from the pixel says what gets through and the code (shadow_rays_main_src).
#define VELK_SHADOW_RAY 0x10000000u
uint velk_shadow_pack(uint light, float through, uint code)
{
    return (light & 0xFFFFu) | (uint(clamp(through, 0.0, 1.0) * 255.0 + 0.5) << 16u) | ((code & 15u) << 24u);
}

uint velk_shadow_light(uint packed) { return packed & 0xFFFFu; }
float velk_shadow_through(uint packed) { return float((packed >> 16u) & 255u) / 255.0; }
uint velk_shadow_code(uint packed) { return (packed >> 24u) & 15u; }
bool velk_shadow_rayed(uint packed) { return packed != 0xFFFFFFFFu && (packed & VELK_SHADOW_RAY) != 0u; }

#ifdef VELK_SHADOW_KEY
// VELK_SHADOW_KEY=1 (debug, opt in): the softening tells whether a tap is on a surface like the
// pixel's from a word a pixel the packing writes, with the same answers as velk_sun_alike. It
// saves the softening's fetches but costs a word a pixel and the key's work a tap, and is slower
// where pixels take several lights, so it is not the default.
//
// A pixel's surface key, for telling what velk_sun_alike tells of it without its two texture
// fetches: its reversed-Z depth in the upper 22 bits (the float's bits past the sign, cut to 14 of
// mantissa) and its normal octahedral in the lower 10, 5 bits a side. VELK_SHADOW_KEY_NONE for no
// surface; VELK_SHADOW_KEY_FETCH where the key would not stand for the pixel's own position and
// normal within what velk_shadow_key_alike allows, so the fetches decide. A key's depth bits are
// never 0, so neither is a key.
#define VELK_SHADOW_KEY_NONE 0u
#define VELK_SHADOW_KEY_FETCH 1u
// The most a key's normal is off the pixel's, as the distance between the two unit vectors.
const float kShadowKeyChord = 0.1;

uint velk_shadow_key_word(uint base, uint pixel)
{
    return velk_shadow_pack_word(base, pixel) + VELK_SHADOW_LIGHTS;
}

vec3 velk_shadow_key_normal(uint key)
{
    vec2 o = vec2(float((key >> 5u) & 31u), float(key & 31u)) / 31.0 * 2.0 - 1.0;
    vec3 n = vec3(o, 1.0 - abs(o.x) - abs(o.y));
    if (n.z < 0.0) n.xy = (1.0 - abs(n.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    return normalize(n);
}

// Where the key `key` of the pixel `q`, of a G-buffer `size` pixels, puts it: `r` the middle of
// what its depth bits span along the pixel's ray, and `reach` how far the pixel's own position may
// be from it (velk_shadow_key checks that it is). False where it cannot be placed.
bool velk_shadow_key_point(uint key, ivec2 q, uvec2 size, out vec3 r, out float reach)
{
    uint d = key >> 10u;
    vec2 ndc = (vec2(q) + 0.5) / vec2(size) * 2.0 - 1.0;
    mat4 inv_vp = VELK_GLOBALS.inverse_view_projection;
    float z = uintBitsToFloat(d << 9u);
    vec4 a = inv_vp * vec4(ndc, z, 1.0);
    vec4 b = a + inv_vp[2] * (uintBitsToFloat((d + 1u) << 9u) - z);
    r = vec3(0.0);
    reach = 0.0;
    if (!(abs(a.w) > 1e-30) || !(abs(b.w) > 1e-30)) return false;
    vec3 pa = a.xyz / a.w;
    vec3 pb = b.xyz / b.w;
    r = (pa + pb) * 0.5;
    reach = 0.5 * length(pb - pa) + 1e-4 * (length(r) + 1.0);
    return !any(isnan(r)) && !any(isinf(r)) && !isnan(reach) && !isinf(reach);
}

// The surface key of the pixel at `coord` of a G-buffer `size` pixels (velk_shadow_key_word).
uint velk_shadow_key(ivec2 coord, uvec2 size)
{
    vec3 nq = texelFetch(velk_textures[nonuniformEXT(pc.normal_tex_id)], coord, 0).xyz;
    vec3 pq = texelFetch(velk_textures[nonuniformEXT(pc.worldpos_tex_id)], coord, 0).xyz;
    if (dot(nq, nq) < 1e-6) return VELK_SHADOW_KEY_NONE;
    vec3 n = normalize(nq);
    vec4 clip = VELK_GLOBALS.view_projection * vec4(pq, 1.0);
    float z = clip.z / clip.w;
    if (!(clip.w > 1e-6) || !(z > 0.0) || isinf(z)) return VELK_SHADOW_KEY_FETCH;
    uint d = floatBitsToUint(z) >> 9u;
    if (d == 0u || d >= (1u << 22u)) return VELK_SHADOW_KEY_FETCH;
    vec3 o = n / (abs(n.x) + abs(n.y) + abs(n.z));
    vec2 oct = o.z >= 0.0 ? o.xy : (1.0 - abs(o.yx)) * vec2(o.x >= 0.0 ? 1.0 : -1.0, o.y >= 0.0 ? 1.0 : -1.0);
    uvec2 cell = uvec2(clamp(round((oct * 0.5 + 0.5) * 31.0), vec2(0.0), vec2(31.0)));
    uint key = (d << 10u) | (cell.x << 5u) | cell.y;
    if (!(length(velk_shadow_key_normal(key) - n) <= kShadowKeyChord)) return VELK_SHADOW_KEY_FETCH;
    vec3 r;
    float reach;
    if (!velk_shadow_key_point(key, coord, size, r, reach) || !(length(pq - r) <= reach)) return VELK_SHADOW_KEY_FETCH;
    return key;
}

// VELK_SHADOW_KEY=counts (debug), which defines VELK_SHADOW_KEY_COUNTS too: how
// velk_shadow_key_alike decided, counted by the invocation in
// g_key_counts and added up by the softening at its end: by the key; for a FETCH key; for a
// normal in the band; for a position in the band or not placed.
#ifdef VELK_SHADOW_KEY_COUNTS
uint g_key_counts[4] = uint[4](0u, 0u, 0u, 0u);
#define VELK_SHADOW_KEY_COUNT(i) g_key_counts[i] += 1u
#else
#define VELK_SHADOW_KEY_COUNT(i)
#endif

// What the surface key `key` of the pixel `q` of a G-buffer `size` pixels says velk_sun_alike
// would answer: 0 not alike, 1 alike, 2 not sure, so the fetches answer.
uint velk_shadow_key_decide(uint key, ivec2 q, uvec2 size, vec3 p, vec3 n)
{
    if (key == VELK_SHADOW_KEY_NONE) {
        VELK_SHADOW_KEY_COUNT(0);
        return 0u;
    }
    if (key == VELK_SHADOW_KEY_FETCH) {
        VELK_SHADOW_KEY_COUNT(1);
        return 2u;
    }
    // Off by at most kShadowKeyChord, the key's normal moves its dot with n by at most that.
    float facing = dot(velk_shadow_key_normal(key), n);
    if (facing < 0.7 - kShadowKeyChord - 1e-3) {
        VELK_SHADOW_KEY_COUNT(0);
        return 0u;
    }
    if (facing <= 0.7 + kShadowKeyChord + 1e-3) {
        VELK_SHADOW_KEY_COUNT(2);
        return 2u;
    }
    vec3 r;
    float reach;
    if (!velk_shadow_key_point(key, q, size, r, reach)) {
        VELK_SHADOW_KEY_COUNT(3);
        return 2u;
    }
    // The plane test's margin over its tolerance moves by at most 1.05 times how far the
    // position moves, here at most `reach`, with a little more for rounding.
    float margin = abs(dot(n, r - p)) - (0.05 * length(r - p) + 0.002 * length(p));
    float band = 1.05 * (reach * 1.01) + 1e-5 * (length(p) + 1.0);
    if (margin < -band || margin > band) {
        VELK_SHADOW_KEY_COUNT(0);
        return margin < -band ? 1u : 0u;
    }
    VELK_SHADOW_KEY_COUNT(3);
    return 2u;
}

// velk_sun_alike for the pixel `q` of a G-buffer `size` pixels with the surface key `key`: the
// same answer, from the key alone where its errors cannot change it, else from the fetches.
bool velk_shadow_key_alike(uint key, ivec2 q, uvec2 size, vec3 p, vec3 n)
{
    uint decided = velk_shadow_key_decide(key, q, size, p, n);
    vec3 pq;
    return decided == 2u ? velk_sun_alike(q, p, n, pq) : decided == 1u;
}
#endif
