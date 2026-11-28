// Reading a moving light's shadow map (light_map_layout.h), for a shader whose VELK_LIGHT_WORDS is
// the culling arena and CELLS_HEADER the light header, with the lights (velk_light_at), the
// textures and the blocker codes, after VELK_LIGHT_MAP_FACE_GLSL.

// light_map_layout.h, as the shaders read it.
#define VELK_LIGHT_HEADER_MAP_TABLE 19u
#define VELK_LIGHT_MAP_TABLE_ATLAS 1u
#define VELK_LIGHT_MAP_TABLE_LIGHTS 2u
#define VELK_LIGHT_MAP_TABLE_PENDING 3u
#define VELK_LIGHT_MAP_TABLE_HEADER_WORDS 4u
#define VELK_LIGHT_MAP_ENTRY_CASTERS 10u
#define VELK_LIGHT_MAP_ENTRY_WORDS 12u
#define VELK_LIGHT_MAP_TABLE_INDEX (VELK_LIGHT_MAP_TABLE_HEADER_WORDS + 32u * VELK_LIGHT_MAP_ENTRY_WORDS)
#define VELK_LIGHT_MAP_MOVING (1u << 8u)
#define VELK_LIGHT_MAP_HANDING_BACK (2u << 8u)
#define VELK_LIGHT_MAP_RELEASING (3u << 8u)
#define VELK_LIGHT_MAP_STATE_MASK (3u << 8u)
#define VELK_LIGHT_MAP_TILE 256u
#define VELK_LIGHT_MAP_COLUMNS 16u
#define VELK_LIGHT_MAP_CAPACITY 16384u
#define VELK_LIGHT_MAP_CASTERS_COUNT 0u
#define VELK_LIGHT_MAP_CASTERS_OVERFLOW 1u
#define VELK_LIGHT_MAP_CASTERS_MESHES 6u
#define VELK_LIGHT_MAP_CASTERS_SHAPES 7u
// The cosine below which a spot light's cone is drawn as a cube (kLightMapSpotLeast).
#define VELK_LIGHT_MAP_SPOT_LEAST 0.2

// The map light `i` has this frame and how it moves (kLightMapMoving and the rest, its place in
// the table in the low 8 bits), or VELK_LIGHT_NONE: none, or one that cannot stand in for the
// light points, as its caster list overflowed or holds what no map draws.
uint velk_light_map_of(uint i)
{
    uint table = VELK_LIGHT_WORDS.data[CELLS_HEADER + VELK_LIGHT_HEADER_MAP_TABLE];
    if (table == VELK_LIGHT_NONE || i >= VELK_LIGHT_WORDS.data[table + VELK_LIGHT_MAP_TABLE_LIGHTS]) return VELK_LIGHT_NONE;
    uint word = VELK_LIGHT_WORDS.data[table + VELK_LIGHT_MAP_TABLE_INDEX + i];
    if (word == VELK_LIGHT_NONE) return VELK_LIGHT_NONE;
    uint casters = VELK_LIGHT_WORDS.data[table + VELK_LIGHT_MAP_TABLE_HEADER_WORDS + (word & 255u) * VELK_LIGHT_MAP_ENTRY_WORDS
                                         + VELK_LIGHT_MAP_ENTRY_CASTERS];
    if (VELK_LIGHT_WORDS.data[casters + VELK_LIGHT_MAP_CASTERS_OVERFLOW] != 0u
        || VELK_LIGHT_WORDS.data[casters + VELK_LIGHT_MAP_CASTERS_COUNT] > VELK_LIGHT_MAP_CAPACITY
        || VELK_LIGHT_WORDS.data[casters + VELK_LIGHT_MAP_CASTERS_MESHES] != 0u
        || VELK_LIGHT_WORDS.data[casters + VELK_LIGHT_MAP_CASTERS_SHAPES] != 0u) {
        return VELK_LIGHT_NONE;
    }
    return word;
}

// How many lights have a map this frame, and which light the `k`th is: for a surface whose light
// slots do not hold a light that moves, which is lit by its map alone.
uint velk_light_map_lights()
{
    uint table = VELK_LIGHT_WORDS.data[CELLS_HEADER + VELK_LIGHT_HEADER_MAP_TABLE];
    if (table == VELK_LIGHT_NONE || VELK_LIGHT_WORDS.data[table + VELK_LIGHT_MAP_TABLE_LIGHTS] == 0u) return 0u;
    return min(VELK_LIGHT_WORDS.data[table], 32u);
}
uint velk_light_map_light(uint k)
{
    uint table = VELK_LIGHT_WORDS.data[CELLS_HEADER + VELK_LIGHT_HEADER_MAP_TABLE];
    return VELK_LIGHT_WORDS.data[table + VELK_LIGHT_MAP_TABLE_HEADER_WORDS + k * VELK_LIGHT_MAP_ENTRY_WORDS];
}

// Whether a light whose map word is `map` (velk_light_map_of) takes its shadows from the map where
// its points are `pending`, due or not traced yet: always while it moves, then only there.
bool velk_light_map_used(uint map, bool pending)
{
    if (map == VELK_LIGHT_NONE) return false;
    return (map & VELK_LIGHT_MAP_STATE_MASK) == VELK_LIGHT_MAP_MOVING || pending;
}

// Counts a pixel whose points were still pending as a light gave its map back, for the log.
void velk_light_map_count_pending(uint map)
{
    if ((map & VELK_LIGHT_MAP_STATE_MASK) != VELK_LIGHT_MAP_RELEASING) return;
    uint table = VELK_LIGHT_WORDS.data[CELLS_HEADER + VELK_LIGHT_HEADER_MAP_TABLE];
    atomicAdd(VELK_LIGHT_WORDS.data[table + VELK_LIGHT_MAP_TABLE_PENDING], 1u);
}

// What of light `i`, whose map word is `map`, gets to a surface at `p` (relative to the camera)
// facing `n`, by its map: 0 to 1, over a 2 by 2 texel footprint kept within the face's tile.
// `code` is the blocker code of what blocks it, as a shadow ray's (velk_light_blocker_code), or
// VELK_LIGHT_BLOCKER_CLEAR.
float velk_light_map_through(uint i, uint map, vec3 p, vec3 n, out uint code)
{
    code = VELK_LIGHT_BLOCKER_CLEAR;
    uint table = VELK_LIGHT_WORDS.data[CELLS_HEADER + VELK_LIGHT_HEADER_MAP_TABLE];
    uint atlas = VELK_LIGHT_WORDS.data[table + VELK_LIGHT_MAP_TABLE_ATLAS];
    if (atlas == VELK_LIGHT_NONE) return 1.0;
    Light l = velk_light_at(pc.lights_base + i);
    bool spot = l.flags.x == 2u && l.params.z > VELK_LIGHT_MAP_SPOT_LEAST;
    float scale = spot ? l.params.z / sqrt(max(1.0 - l.params.z * l.params.z, 1e-6)) : 1.0;
    vec3 rel = p - l.position.xyz;
    float dist = length(rel);
    if (dist <= 1e-4) return 1.0;
    // Off the surface toward the light, by a texel and a half of the face at its distance: the
    // side lit, as a two sided surface turns to it.
    vec3 toward = dot(n, rel) > 0.0 ? -n : n;
    float texel = 2.0 * dist / (scale * float(VELK_LIGHT_MAP_TILE));
    rel += toward * (1.5 * texel);
    dist = length(rel);
    uint face = spot ? VELK_LIGHT_MAP_SPOT : velk_light_map_face(rel);
    vec4 clip = velk_light_map_clip(rel, face, l.direction.xyz, scale);
    if (clip.w <= VELK_LIGHT_MAP_NEAR) return 1.0;
    vec2 ndc = clip.xy / clip.w;
    // Outside a spot's tile, outside its cone: no light to shadow.
    if (spot && (abs(ndc.x) > 1.0 || abs(ndc.y) > 1.0)) return 1.0;
    uint tile = (map & 255u) * 6u + (spot ? 0u : face);
    vec2 origin = vec2(float((tile % VELK_LIGHT_MAP_COLUMNS) * VELK_LIGHT_MAP_TILE), float((tile / VELK_LIGHT_MAP_COLUMNS) * VELK_LIGHT_MAP_TILE));
    vec2 at = (ndc * 0.5 + 0.5) * float(VELK_LIGHT_MAP_TILE) - 0.5;
    vec2 base = floor(at);
    vec2 f = at - base;
    float lit = 0.0;
    float nearest = 1e30;
    for (uint k = 0u; k < 4u; ++k) {
        vec2 tap = clamp(base + vec2(float(k & 1u), float(k >> 1u)), vec2(0.0), vec2(float(VELK_LIGHT_MAP_TILE - 1u)));
        float w = ((k & 1u) != 0u ? f.x : 1.0 - f.x) * ((k >> 1u) != 0u ? f.y : 1.0 - f.y);
        float caster = texelFetch(velk_textures[nonuniformEXT(atlas)], ivec2(origin + tap), 0).r;
        if (caster >= dist * 0.998) {
            lit += w;
        } else {
            nearest = min(nearest, caster);
        }
    }
    if (lit < 1.0) code = velk_light_blocker_code(max(dist - nearest, 0.0), dist);
    return lit;
}
