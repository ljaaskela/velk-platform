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
#define VELK_LIGHT_MAP_ENTRY_CASCADES 12u
#define VELK_LIGHT_MAP_CASCADE_WORDS 5u
#define VELK_LIGHT_MAP_CASCADES 6u
#define VELK_LIGHT_MAP_ENTRY_WORDS 42u
#define VELK_LIGHT_MAP_TABLE_INDEX (VELK_LIGHT_MAP_TABLE_HEADER_WORDS + 32u * VELK_LIGHT_MAP_ENTRY_WORDS)
#define VELK_LIGHT_MAP_MOVING (1u << 8u)
#define VELK_LIGHT_MAP_HANDING_BACK (2u << 8u)
#define VELK_LIGHT_MAP_RELEASING (3u << 8u)
#define VELK_LIGHT_MAP_STATE_MASK (3u << 8u)
#define VELK_LIGHT_MAP_TILE 256u
#define VELK_LIGHT_MAP_SLOT_COLUMNS 3u
#define VELK_LIGHT_MAP_SLOT_ROWS 2u
#define VELK_LIGHT_MAP_SLOTS_ACROSS 4u
#define VELK_LIGHT_MAP_ENTRY_POSITION 2u
#define VELK_LIGHT_MAP_ENTRY_RANGE 5u
#define VELK_LIGHT_MAP_ENTRY_DIRECTION 6u
#define VELK_LIGHT_MAP_ENTRY_COS_OUTER 9u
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

// Where the tile of face `face` of the map in slot `slot` starts in the atlas, in pixels
// (light_map_tile_x, light_map_tile_y).
vec2 velk_light_map_tile(uint slot, uint face)
{
    uint x = (slot % VELK_LIGHT_MAP_SLOTS_ACROSS) * VELK_LIGHT_MAP_SLOT_COLUMNS + face % VELK_LIGHT_MAP_SLOT_COLUMNS;
    uint y = (slot / VELK_LIGHT_MAP_SLOTS_ACROSS) * VELK_LIGHT_MAP_SLOT_ROWS + face / VELK_LIGHT_MAP_SLOT_COLUMNS;
    return vec2(float(x * VELK_LIGHT_MAP_TILE), float(y * VELK_LIGHT_MAP_TILE));
}

// A ready map's fraction of 1 for the light at the 2 by 2 texels around `at` (in pixels, within the
// region of `size` pixels from `origin`): those whose caster is no nearer than `dist` less `slack`.
// `nearest` the nearest caster of the others.
float velk_light_map_taps(uint atlas, vec2 origin, vec2 size, vec2 at, float dist, float slack, out float nearest)
{
    vec2 base = floor(at);
    vec2 f = at - base;
    float lit = 0.0;
    nearest = 1e30;
    for (uint k = 0u; k < 4u; ++k) {
        vec2 tap = clamp(base + vec2(float(k & 1u), float(k >> 1u)), vec2(0.0), size - 1.0);
        float w = ((k & 1u) != 0u ? f.x : 1.0 - f.x) * ((k >> 1u) != 0u ? f.y : 1.0 - f.y);
        float caster = texelFetch(velk_textures[nonuniformEXT(atlas)], ivec2(origin + tap), 0).r;
        if (caster >= dist - slack) {
            lit += w;
        } else {
            nearest = min(nearest, caster);
        }
    }
    return lit;
}

// A directional light's cascade `k` of table entry `entry`: its box's middle relative to the
// camera, half its width across the light and half its depth along it.
void velk_light_map_cascade(uint entry, uint k, out vec3 middle, out float half_width, out float half_depth)
{
    uint at = entry + VELK_LIGHT_MAP_ENTRY_CASCADES + k * VELK_LIGHT_MAP_CASCADE_WORDS;
    middle = vec3(uintBitsToFloat(VELK_LIGHT_WORDS.data[at]), uintBitsToFloat(VELK_LIGHT_WORDS.data[at + 1u]),
                  uintBitsToFloat(VELK_LIGHT_WORDS.data[at + 2u]))
           - VELK_GLOBALS.cam_pos.xyz;
    half_width = uintBitsToFloat(VELK_LIGHT_WORDS.data[at + 3u]);
    half_depth = uintBitsToFloat(VELK_LIGHT_WORDS.data[at + 4u]);
}

// Whether `rel`, from the middle of a cascade box `half_width` wide and `half_depth` deep across
// and along a light shining along `f` (its frame `r`, `u`), with `margin` all round, is within it.
bool velk_light_map_in_cascade(vec3 rel, vec3 r, vec3 u, vec3 f, float half_width, float half_depth, float margin)
{
    return abs(dot(rel, r)) + margin <= half_width && abs(dot(rel, u)) + margin <= half_width
        && abs(dot(rel, f)) + margin <= half_depth;
}

// Whether light `i`'s map (its word `map`, velk_light_map_of) covers all of a sphere at `center`
// (relative to the camera) of `radius`: a point or spot light's always, a directional light's
// where some cascade's box holds the sphere. Where it does not, the light's points there keep
// following it.
bool velk_light_map_holds(uint i, uint map, vec3 center, float radius)
{
    Light l = velk_light_at(pc.lights_base + i);
    if (l.flags.x != 0u) return true;
    uint table = VELK_LIGHT_WORDS.data[CELLS_HEADER + VELK_LIGHT_HEADER_MAP_TABLE];
    uint entry = table + VELK_LIGHT_MAP_TABLE_HEADER_WORDS + (map & 255u) * VELK_LIGHT_MAP_ENTRY_WORDS;
    vec3 f = l.direction.xyz;
    vec3 r;
    vec3 u;
    velk_light_map_frame(f, r, u);
    for (uint k = 0u; k < VELK_LIGHT_MAP_CASCADES; ++k) {
        vec3 middle;
        float half_width;
        float half_depth;
        velk_light_map_cascade(entry, k, middle, half_width, half_depth);
        if (velk_light_map_in_cascade(center - middle, r, u, f, half_width, half_depth, radius)) return true;
    }
    return false;
}

// What of directional light `l`, whose map is in slot `slot`, gets to a surface at `p` (relative
// to the camera) facing `n`: as velk_light_map_through, from the nearest cascade that holds it;
// -1 where none does.
float velk_light_map_sun_through(uint table, uint atlas, uint slot, Light l, vec3 p, vec3 n, out uint code)
{
    uint entry = table + VELK_LIGHT_MAP_TABLE_HEADER_WORDS + slot * VELK_LIGHT_MAP_ENTRY_WORDS;
    vec3 f = l.direction.xyz;
    vec3 r;
    vec3 u;
    velk_light_map_frame(f, r, u);
    vec3 toward = dot(n, f) > 0.0 ? -n : n;
    for (uint k = 0u; k < VELK_LIGHT_MAP_CASCADES; ++k) {
        vec3 middle;
        float half_width;
        float half_depth;
        velk_light_map_cascade(entry, k, middle, half_width, half_depth);
        // Off the surface toward the light by a texel and a half of this cascade, the same
        // everywhere in it: the side lit, as a two sided surface turns to it. Held with room for
        // the 2 by 2 taps.
        float texel = 2.0 * half_width / float(VELK_LIGHT_MAP_TILE);
        vec3 rel = p - middle + toward * (1.5 * texel);
        if (!velk_light_map_in_cascade(rel, r, u, f, half_width, half_depth, texel)) continue;
        vec4 clip = velk_light_map_sun_clip(rel, f, half_width, half_depth);
        float dist = dot(rel, f) + half_depth;
        vec2 at = (clip.xy * 0.5 + 0.5) * float(VELK_LIGHT_MAP_TILE) - 0.5;
        float nearest;
        float lit = velk_light_map_taps(atlas, velk_light_map_tile(slot, k), vec2(float(VELK_LIGHT_MAP_TILE)), at, dist, texel,
                                        nearest);
        if (lit < 1.0) code = velk_light_blocker_code(max(dist - nearest, 0.0), 0.0);
        return lit;
    }
    return -1.0;
}

// What of light `i`, whose map word is `map`, gets to a surface at `p` (relative to the camera)
// facing `n`, by its map: 0 to 1, over a 2 by 2 texel footprint kept within the face's tile; -1
// where its map does not cover `p` (a directional light's outside its box), for the light points'
// to stand. `code` is the blocker code of what blocks it, as a shadow ray's
// (velk_light_blocker_code), or VELK_LIGHT_BLOCKER_CLEAR.
float velk_light_map_through(uint i, uint map, vec3 p, vec3 n, out uint code)
{
    code = VELK_LIGHT_BLOCKER_CLEAR;
    uint table = VELK_LIGHT_WORDS.data[CELLS_HEADER + VELK_LIGHT_HEADER_MAP_TABLE];
    uint atlas = VELK_LIGHT_WORDS.data[table + VELK_LIGHT_MAP_TABLE_ATLAS];
    if (atlas == VELK_LIGHT_NONE) return 1.0;
    Light l = velk_light_at(pc.lights_base + i);
    if (l.flags.x == 0u) return velk_light_map_sun_through(table, atlas, map & 255u, l, p, n, code);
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
    vec2 origin = velk_light_map_tile(map & 255u, spot ? 0u : face);
    vec2 at = (ndc * 0.5 + 0.5) * float(VELK_LIGHT_MAP_TILE) - 0.5;
    float nearest;
    float lit = velk_light_map_taps(atlas, origin, vec2(float(VELK_LIGHT_MAP_TILE)), at, dist, dist * 0.002, nearest);
    if (lit < 1.0) code = velk_light_blocker_code(max(dist - nearest, 0.0), dist);
    return lit;
}
