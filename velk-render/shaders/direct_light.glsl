// VELK_DIRECT_RAYS=1 (debug): direct light from one shadow ray per 4x4 pixel block, filtered
// (direct_rays.glsl, direct_filter.glsl) and read by the lighting, for shaders built on the
// deferred prelude after VELK_LIGHT_POOL_GLSL. Its words in the light arena
// (DeferredPath::ensure_arena_words): for each block, row by row, VELK_DIRECT_BLOCK_WORDS words,
// the summed weight of the lights its receiver chose among (a float, 0 for none) and whether the
// light it picked gets there (1 or 0); then two histories, this frame's and the last frame's,
// swapped each frame, of VELK_DIRECT_PIXEL_WORDS words a pixel, row by row: what of its lights
// gets through, its age and its contact bit (velk_direct_pack); its surface's distance from the
// camera (a float, 0 for no surface); and its normal (velk_direct_oct).

#define VELK_DIRECT_BLOCK_WORDS 2u
#define VELK_DIRECT_PIXEL_WORDS 3u
// The most frames a history counts; a sample is blended in at 1 / (age + 1), then 1 / this.
#define VELK_DIRECT_AGE_MAX 8u
// The pixel's strongest light is kept from it by what is on screen right in front of it.
#define VELK_DIRECT_CONTACT 0x01000000u

uint velk_direct_hash(uint x)
{
    x ^= x >> 16u;
    x *= 0x7feb352du;
    x ^= x >> 15u;
    x *= 0x846ca68bu;
    x ^= x >> 16u;
    return x;
}

// This frame's hash of `block`, of `blocks_x` a row: its low 4 bits the pixel its ray is cast
// from, the rest which light it picks.
uint velk_direct_block_hash(uvec2 block, uint blocks_x)
{
    return velk_direct_hash((block.y * blocks_x + block.x) ^ velk_direct_hash(VELK_GLOBALS.present_counter));
}

// The pixel of `block` whose surface its ray is cast from, for hash `h`.
ivec2 velk_direct_receiver(uvec2 block, uint h, uint width, uint height)
{
    return ivec2(min(block * 4u + uvec2(h & 3u, (h >> 2u) & 3u), uvec2(width - 1u, height - 1u)));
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

// What `light` brings a surface at `p` facing `n` unshadowed, as a weight: its strength there
// (velk_light_strength) times how much the surface faces it; `n` of no length faces every way,
// and a `two_sided` surface faces it from either side.
float velk_direct_weight(Light light, vec3 p, vec3 n, bool two_sided)
{
    float strength = velk_light_strength(light, p);
    if (strength <= 0.0 || dot(n, n) <= 0.0) return strength;
    float dist;
    float facing = dot(n, velk_direct_way(light, p, dist));
    return strength * (two_sided ? abs(facing) : max(facing, 0.0));
}

uint velk_direct_pack(float share, uint age, bool contact)
{
    return uint(clamp(share, 0.0, 1.0) * 65535.0 + 0.5) | (min(age, 255u) << 16u) | (contact ? VELK_DIRECT_CONTACT : 0u);
}

float velk_direct_share(uint word)
{
    return float(word & 0xFFFFu) / 65535.0;
}

uint velk_direct_age(uint word)
{
    return (word >> 16u) & 0xFFu;
}

bool velk_direct_contact(uint word)
{
    return (word & VELK_DIRECT_CONTACT) != 0u;
}

uint velk_direct_oct(vec3 n)
{
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    vec2 e = n.z >= 0.0 ? n.xy : (1.0 - abs(n.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    return packSnorm2x16(e);
}

vec3 velk_direct_unoct(uint word)
{
    vec2 e = unpackSnorm2x16(word);
    vec3 n = vec3(e, 1.0 - abs(e.x) - abs(e.y));
    if (n.z < 0.0) n.xy = (1.0 - abs(n.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    return normalize(n);
}
