#define CELLS_HEADER pc.env.z
#velk_include VELK_LIGHT_POOL_GLSL
#define VELK_PROBE_RAYS 4u
// The most emission, in luminance, a probe ray counts from what it hits: so many times the mean
// luminance of last frame's probes, and never less than the floor (velk_probe_emission_ceiling).
#define VELK_PROBE_EMISSION_TIMES 64.0
#define VELK_PROBE_EMISSION_FLOOR 0.25
#velk_include VELK_PROBE_GLSL
#velk_include VELK_PROBE_WRITE_GLSL
#velk_include VELK_PROBE_CELL_GLSL
// With VELK_LIGHT_MAPS, built only for a view with a moving light's shadow map this frame.
#ifdef VELK_LIGHT_MAPS
#velk_include VELK_LIGHT_MAP_FACE_GLSL
#velk_include VELK_LIGHT_MAP_READ_GLSL
#endif

// For VELK_LIGHT_READ's probes (VELK_PROBE_READ_RAYS): the light that gave a hit the most direct
// light in velk_probe_direct, how much and whether its map gave it; and where the hit's indirect
// light came from in velk_probe_hit_indirect.
uint g_probe_top_light = 0xFFFFFFFFu;
float g_probe_top = 0.0;
uint g_probe_top_map = 0u;
uint g_probe_source = 0u;

void velk_probe_note(uint index, vec3 light, uint map)
{
#ifndef VELK_PROBE_READS
    return;
#endif
    float l = dot(light, vec3(0.2126, 0.7152, 0.0722));
    if (l <= g_probe_top) return;
    g_probe_top = l;
    g_probe_top_light = index;
    g_probe_top_map = map;
}

// The words of VELK_LIGHT_READ's probe block (VELK_DEBUG_PROBE_READS) for the probe at `square`,
// where a read pixel lies in it; VELK_LIGHT_NONE otherwise, and always without VELK_PROBE_READS.
uint velk_probe_read_block(uvec2 square)
{
#ifndef VELK_PROBE_READS
    return 0xFFFFFFFFu;
#endif
    if (pc.shapes_base == 0xFFFFFFFFu) return 0xFFFFFFFFu;
    uint debug = velk_light.data[pc.shapes_base + VELK_POOL_DEBUG];
    if (debug == 0xFFFFFFFFu) return 0xFFFFFFFFu;
    for (uint k = 0u; k < 4u; ++k) {
        uint pixel = velk_light.data[debug + VELK_DEBUG_READ_PIXELS + k];
        if (pixel == 0xFFFFFFFFu) continue;
        if ((pixel & 0xFFFFu) / VELK_PROBE_PIXELS == square.x && (pixel >> 16u) / VELK_PROBE_PIXELS == square.y) {
            return debug + VELK_DEBUG_PROBE_READS + k * VELK_PROBE_READ_WORDS;
        }
    }
    return 0xFFFFFFFFu;
}

// For each read pixel whose 3 by 3 probes (as the lighting picks them) take in the probe at
// `square`: its light `e` before the filter and how it got it (VELK_PROBE_READ_RAW).
void velk_probe_read_raw(uvec2 square, vec3 e, uint how, uint samples)
{
#ifndef VELK_PROBE_READS
    return;
#endif
    if (pc.shapes_base == 0xFFFFFFFFu) return;
    uint debug = velk_light.data[pc.shapes_base + VELK_POOL_DEBUG];
    if (debug == 0xFFFFFFFFu) return;
    for (uint k = 0u; k < 4u; ++k) {
        uint pixel = velk_light.data[debug + VELK_DEBUG_READ_PIXELS + k];
        if (pixel == 0xFFFFFFFFu) continue;
        vec2 place = (vec2(float(pixel & 0xFFFFu), float(pixel >> 16u)) + 0.5 - (float(VELK_PROBE_PIXELS) * 0.5 + 0.5))
                   / float(VELK_PROBE_PIXELS);
        ivec2 d = ivec2(square) - ivec2(floor(place + 0.5));
        if (abs(d.x) > 1 || abs(d.y) > 1) continue;
        uint q = uint((d.y + 1) * 3 + (d.x + 1));
        uint block = debug + VELK_DEBUG_PROBE_READS + k * VELK_PROBE_READ_WORDS + VELK_PROBE_READ_RAW;
        velk_light.data[block + q] = floatBitsToUint(dot(e, vec3(0.2126, 0.7152, 0.0722)));
        velk_light.data[block + 9u + q] = how | (samples << 8u);
    }
}

// As velk_probe_read_block, for the trace: also the block of a read pixel whose probe only reads
// its cell this frame, for the probe that adds to that cell.
uint velk_probe_trace_block(uvec2 square, uint cell, bool add)
{
    uint own = velk_probe_read_block(square);
    if (own != 0xFFFFFFFFu || !add || cell == 0xFFFFFFFFu) return own;
    uint debug = velk_light.data[pc.shapes_base + VELK_POOL_DEBUG];
    for (uint k = 0u; k < 4u; ++k) {
        uint block = debug + VELK_DEBUG_PROBE_READS + k * VELK_PROBE_READ_WORDS;
        if (velk_light.data[block + VELK_PROBE_READ_DECIDE] == VELK_GLOBALS.present_counter
            && velk_light.data[block + VELK_PROBE_READ_DECIDE + 5u] == cell) {
            return block;
        }
    }
    return 0xFFFFFFFFu;
}

uint velk_light_grid_hash(ivec3 cube)
{
    uint h = (uint(cube.x) * 0x8da6b343u) ^ (uint(cube.y) * 0xd8163841u) ^ (uint(cube.z) * 0xcb1ab31fu);
    h ^= h >> 16; h *= 0x7feb352du;
    h ^= h >> 15; h *= 0x846ca68bu;
    h ^= h >> 16;
    return h;
}
uint velk_light_grid_count(vec3 world_at, out uint first)
{
    first = 0u;
    uint grid = velk_light.data[CELLS_HEADER + 18u];
    if (grid == 0xFFFFFFFFu) return pc.light_count;
    uint buckets = velk_light.data[grid];
    float size = uintBitsToFloat(velk_light.data[grid + 1u]);
    uint everywhere = velk_light.data[grid + 2u];
    uint b = grid + 4u + everywhere + (velk_light_grid_hash(ivec3(floor(world_at / size))) & (buckets - 1u)) * 2u;
    uint count = velk_light.data[b + 1u];
    if (count != 0u) first = grid + velk_light.data[b];
    return everywhere + count;
}
float velk_light_grid_cell_size()
{
    uint grid = velk_light.data[CELLS_HEADER + 18u];
    return grid == 0xFFFFFFFFu ? 0.0 : uintBitsToFloat(velk_light.data[grid + 1u]);
}
uint velk_light_grid_at(uint first, uint k)
{
    uint grid = velk_light.data[CELLS_HEADER + 18u];
    if (grid == 0xFFFFFFFFu) return k;
    uint everywhere = velk_light.data[grid + 2u];
    return k < everywhere ? velk_light.data[grid + 4u + k] : velk_light.data[first + k - everywhere];
}
#velk_include VELK_LIGHT_SLOTS_GLSL
// With VELK_PROBE_DIRECT_RAYS (VELK_DIRECT_RAYS=1), a hit's direct light by one shadow ray
// (velk_probe_direct_sampled) in place of its light points.
#ifdef VELK_PROBE_DIRECT_RAYS
#velk_include VELK_LIGHT_RAY_GLSL
#velk_include VELK_DIRECT_SAMPLE_GLSL
#endif
#velk_include VELK_LIGHT_ADD_GLSL
#velk_include VELK_LIGHT_EVAL_GLSL
#velk_include VELK_LIGHT_AREA_GLSL
// Each draw record's shading summary (kDrawShadeWords, gpu_data.h), at the record's index.
layout(set = 1, binding = 6, std430) readonly buffer VelkDrawShade { uint data[]; } velk_draw_shade;
#define VELK_DRAW_SHADE_WORDS 3u
#define VELK_DRAW_SHADE_UNLIT 0x01000000u
#define VELK_DRAW_SHADE_TINTED 0x02000000u
#define VELK_DRAW_SHADE_METALLIC_SHIFT 26u

vec3 velk_srgb_to_linear(vec3 s)
{
    return mix(s / 12.92, pow((s + 0.055) / 1.055, vec3(2.4)), greaterThan(s, vec3(0.04045)));
}

// What a ray sees of the surface it hit, without its material's code: its draw's shading
// summary, its albedo times, where its material takes them, its instance's colour and its vertex
// colours, and on a quad the quad's colour. A lit surface reflects that albedo less its metallic
// diffusely (`albedo`), and its metal reflects the rest tinted by it (`metal`, for what it
// reflects from the way a ray would mirror off it); an unlit one gives it off, on top of its
// emission. A lit surface of a double-sided draw passes `transmission` of its diffuse light from
// behind it, as the deferred lighting has it; 0 otherwise. White, lit, not metal and passing
// nothing where the hit names no draw.
void velk_probe_surface(RayHit hit, out vec3 albedo, out vec3 metal, out vec3 emission, out bool lit, out float transmission)
{
    albedo = vec3(1.0);
    metal = vec3(0.0);
    emission = vec3(0.0);
    lit = true;
    transmission = 0.0;
    if (hit.draw == 0xFFFFFFFFu || hit.instance == 0xFFFFFFFFu) return;
    uint at = hit.draw * VELK_DRAW_SHADE_WORDS;
    uint look = 0x00FFFFFFu | VELK_DRAW_SHADE_TINTED;
    uint glow = 0u;
    if (at + 2u < uint(velk_draw_shade.data.length())) {
        look = velk_draw_shade.data[at];
        glow = velk_draw_shade.data[at + 1u];
        transmission = clamp(uintBitsToFloat(velk_draw_shade.data[at + 2u]), 0.0, 1.0);
    }
    // The draw record only where something passes: only a double-sided draw lets it through.
    if (transmission > 0.0 && (velk_draw_data.data[hit.draw].flags & VELK_DRAW_DOUBLE_SIDED) == 0u) transmission = 0.0;
    // The draw record only where the tint is taken: quads have no material, so they are tinted.
    vec4 tint = vec4(1.0);
    if ((look & VELK_DRAW_SHADE_TINTED) != 0u) {
        VelkDrawData d = velk_draw_data.data[hit.draw];
        if ((d.flags & VELK_DRAW_QUADS) != 0u) {
            // A quad's hit names the quad's word, whose colour is what the quad shows.
            tint = unpackUnorm4x8(velk_culling.data[hit.instance + VELK_QUAD_NODE_COLOR]);
        } else {
            tint = velk_instances.data[hit.instance].color;
            if ((d.flags & VELK_DRAW_COLOR) != 0u && hit.corners.x != VELK_NO_CORNERS) {
                vec3 b = vec3(1.0 - hit.weights.x - hit.weights.y, hit.weights.x, hit.weights.y);
                tint *= velk_read_color(velk_cluster_color_word(d, hit.cluster, hit.corners.x)) * b.x
                      + velk_read_color(velk_cluster_color_word(d, hit.cluster, hit.corners.y)) * b.y
                      + velk_read_color(velk_cluster_color_word(d, hit.cluster, hit.corners.z)) * b.z;
            }
        }
    }
    vec3 surface = velk_srgb_to_linear(unpackUnorm4x8(look).rgb) * tint.rgb;
    lit = (look & VELK_DRAW_SHADE_UNLIT) == 0u;
    if (!lit) transmission = 0.0;
    float metallic = float(look >> VELK_DRAW_SHADE_METALLIC_SHIFT) / 63.0;
    albedo = lit ? surface * (1.0 - metallic) : vec3(0.0);
    // As F0 is, the dielectric base reflecting 4% of what is not metal.
    metal = lit ? mix(vec3(0.04), surface, metallic) : vec3(0.0);
    emission = velk_rgb9e5(glow) + (lit ? vec3(0.0) : surface);
}


// What each ray found and which way it went, for its probe's first thread.
shared vec3 s_light[VELK_RT_GROUP_THREADS];
shared vec3 s_dir[VELK_RT_GROUP_THREADS];
// The luminance each ray found before the emission ceiling, for the next frame's ceiling.
shared float s_uncapped[VELK_RT_GROUP_THREADS];

// The most frames of rays the last frame's probe counts for in an unsettled cell's light as shown.
#define VELK_PROBE_PRIOR 16.0
// The deepest any thread's walk stack got, for one write to the log's word a group.
shared uint s_deepest;
// What the group's walks did, for the log (VELK_POOL_SUM_WALK_PROBES, VELK_POOL_SUM_WALK_REFLECT):
// rays, top tree nodes, partitions entered, partition tree nodes, mesh tree nodes, triangles.
shared uint s_walk[6];

void velk_walk_counts_clear(uint lane)
{
    if (lane < 6u) s_walk[lane] = 0u;
}

// This thread's walks (velk_ray_*) into the group's counts, as `rays` rays.
void velk_walk_counts_add(uint rays)
{
    if (rays == 0u) return;
    atomicAdd(s_walk[0], rays);
    atomicAdd(s_walk[1], velk_ray_top_nodes);
    atomicAdd(s_walk[2], velk_ray_partitions);
    atomicAdd(s_walk[3], velk_ray_partition_nodes);
    atomicAdd(s_walk[4], velk_ray_mesh_nodes);
    atomicAdd(s_walk[5], velk_ray_tris);
}

// The group's counts into the pool's header at `word`, nodes and triangles in sixteens.
void velk_walk_counts_flush(uint lane, uint word)
{
    if (lane >= 6u || pc.shapes_base == 0xFFFFFFFFu || s_walk[lane] == 0u) return;
    uint count = lane == 0u || lane == 2u ? s_walk[lane] : (s_walk[lane] + 15u) / 16u;
    atomicAdd(velk_light.data[pc.shapes_base + word + lane], count);
}
// A probe's rays alone, its cell read without rays, or its rays added to its cell.
#define VELK_CELL_OWN 0u
#define VELK_CELL_READ_ONLY 1u
#define VELK_CELL_ADD 2u

// Whether a change in the change list at word `changes` (light_changes_main_src's, VELK_CHANGE_LIST)
// could alter the light bouncing to a cell `level` wide (velk_cell_key) at `pos` (relative to the
// camera): one that wakes cells that wide (VELK_CHANGE_WAKES), and is a light that reaches half
// again as far as its range (its light reaches what bounces it here), or any light without a
// range, or a box within its own size (what moved shadows and lights its surroundings by about as
// much).
bool velk_cell_changed(uint changes, vec3 pos, int level)
{
    if (changes == 0xFFFFFFFFu) return false;
    vec3 cam = VELK_GLOBALS.cam_pos.xyz;
    uint bit = 1u << uint(clamp(level + 3, 0, 31));
    uint count = min(velk_light.data[changes + VELK_CHANGE_LIST_COUNT], 128u);
    for (uint k = 0u; k < count; ++k) {
        uint w = changes + VELK_CHANGE_LIST_CHANGES + k * VELK_CHANGE_WORDS;
        if ((velk_light.data[w + VELK_CHANGE_WAKES] & bit) == 0u) continue;
        vec3 lo = vec3(uintBitsToFloat(velk_light.data[w + VELK_CHANGE_MIN]), uintBitsToFloat(velk_light.data[w + VELK_CHANGE_MIN + 1u]),
                       uintBitsToFloat(velk_light.data[w + VELK_CHANGE_MIN + 2u])) - cam;
        vec3 hi = vec3(uintBitsToFloat(velk_light.data[w + VELK_CHANGE_MAX]), uintBitsToFloat(velk_light.data[w + VELK_CHANGE_MAX + 1u]),
                       uintBitsToFloat(velk_light.data[w + VELK_CHANGE_MAX + 2u])) - cam;
        uint word = velk_light.data[w + VELK_CHANGE_LIGHT];
        if (word != 0xFFFFFFFFu) {
            // Its light, without the small move's mark (kLightChangeSmall).
            float range = velk_light_at(pc.lights_base + (word & ~0x40000000u)).params.x;
            if (range <= 0.0 || distance(pos, lo) <= 1.5 * range) return true;
            continue;
        }
        if (distance(pos, clamp(pos, lo, hi)) <= max(length(hi - lo), 1.0)) return true;
    }
    return false;
}

// What light `index` brings a surface at `at` facing `n`, seen along `to_viewer`, unshadowed; a
// stand-in's as velk_diffuse_response has it (`stand_in` its flatness, below 0 for none). An area
// light's in closed form, as the deferred lighting has it, stand-ins included. A thin sheet passing
// `transmission` of its diffuse light takes that share from behind it, as the deferred lighting
// has it: a stand-in's delta lights none.
vec3 velk_probe_light(uint index, vec3 at, vec3 n, float stand_in, vec3 to_viewer, float transmission)
{
    Light light = velk_light_at(pc.lights_base + index);
    if (light.flags.x == 3u) {
        float half_size = max(light.params.w, 1e-4);
        float diffuse = velk_area_diffuse(light.position.xyz, light.direction.xyz, half_size, at, n) * (1.0 - transmission);
        if (transmission > 0.0) {
            diffuse += velk_area_diffuse(light.position.xyz, light.direction.xyz, half_size, at, -n) * transmission;
        }
        return light.color_intensity.rgb * light.color_intensity.a * diffuse;
    }
    vec3 l;
    float atten;
    velk_light_delta(light, at, l, atten);
    float diffuse = stand_in < 0.0 && transmission > 0.0 ? mix(max(dot(n, l), 0.0), max(-dot(n, l), 0.0), transmission)
                                                         : velk_diffuse_response(n, l, to_viewer, stand_in);
    return light.color_intensity.rgb * light.color_intensity.a * atten * diffuse;
}

// Where a hit at `at` keeps its light: the word of its light, of its radiance and of the way the
// pixels that gave that face (a record's only; a quad faces one way), in the light arena, and the place its one
// value's lights are chosen at. Its record's, at the hit; for a quad, the node as wide as
// kLightPixels over it, at the node's centre, as the lighting pass finds it. All VELK_LIGHT_NONE
// for none. `ask` is whether a hit may ask for its one value to be traced (velk_probe_ask): a
// record for rays only (kCutForRays), never drawn, has no light but the one value hits ask for.
void velk_probe_hit_words(RayHit hit, vec3 at, out uint light, out uint radiance, out uint radiance_dir, out vec3 center,
                          out float radius, out bool ask)
{
    light = VELK_LIGHT_NONE;
    radiance = VELK_LIGHT_NONE;
    radiance_dir = VELK_LIGHT_NONE;
    center = at;
    radius = 0.0;
    ask = false;
    GlobalData g = VELK_GLOBALS;
    // Without the light's tables (light_pool_layout.h) there is no light kept.
    if (hit.record == VELK_NO_RECORD || !velk_light_tables(g)) return;
    uint entry = velk_culling.data[hit.record + VELK_RECORD_ENTRY];
    if (entry == VELK_CUT_QUAD) {
        mat4 vp = g.view_projection;
        float pixels_per_unit = length(vec3(vp[0][1], vp[1][1], vp[2][1])) * g.viewport.y * 0.5;
        uint tree = velk_culling.data[hit.record + VELK_RECORD_QUAD_TREE];
        uint node = velk_light_quad_node(tree, velk_culling.data[hit.record + VELK_RECORD_QUAD_NODE], g.cam_pos.xyz,
                                         pixels_per_unit, VELK_LIGHT_PIXELS);
        uint node_light = velk_node_light(g, tree, node);
        light = node_light + VELK_NODE_LIGHT_VALUE;
        radiance = node_light + VELK_NODE_LIGHT_RADIANCE;
        center = vec3(uintBitsToFloat(velk_culling.data[node + VELK_QUAD_NODE_CENTER]),
                      uintBitsToFloat(velk_culling.data[node + VELK_QUAD_NODE_CENTER + 1u]),
                      uintBitsToFloat(velk_culling.data[node + VELK_QUAD_NODE_CENTER + 2u])) - g.cam_pos.xyz;
        radius = max(uintBitsToFloat(velk_culling.data[node + VELK_QUAD_NODE_RADIUS]), 0.0);
        ask = true;
        return;
    }
    if (entry == VELK_CUT_RAY_QUAD || entry == VELK_CUT_STALE) return;
    uint record_light = velk_record_light(g, hit.record);
    light = record_light + VELK_RECORD_LIGHT_VALUE;
    // A one value's lights are chosen for its record's sphere, as its trace chose them.
    if (hit.instance != 0xFFFFFFFFu) velk_light_one_sphere(hit.record, velk_instances.data[hit.instance], center, radius);
    // Kept indirect light only on a cluster, which bounds it (velk_light_direct).
    if (entry != 0xFFFFFFFFu) {
        radiance = record_light + VELK_RECORD_LIGHT_RADIANCE;
        radiance_dir = record_light + VELK_RECORD_LIGHT_RADIANCE_DIR;
    }
    ask = true;
}

// Asks for the light at `word` to be traced, for a hit: none yet becomes an untraced one value,
// and an untraced one value is marked asked, which the next frame's mark lists for tracing
// (light_mark_src). Light with pages, or being given them, is left as it is.
void velk_probe_ask(uint word)
{
    uint value = velk_light.data[word];
    if (value == VELK_LIGHT_NONE) {
        atomicCompSwap(velk_light.data[word], VELK_LIGHT_NONE, VELK_LIGHT_ONE_VALUE | VELK_LIGHT_ONE_ASKED);
        return;
    }
    if (value < VELK_LIGHT_ONE_VALUE || value >= VELK_LIGHT_PENDING) return;
    if ((value & (VELK_LIGHT_ONE_TRACED | VELK_LIGHT_ONE_ASKED)) == 0u) atomicOr(velk_light.data[word], VELK_LIGHT_ONE_ASKED);
}

// The direct light a surface at `at`, facing `n`, gets as its light points there say, for a hit
// whose light is at `word`: its one value, its lights chosen at `center`, or its record's points:
// down its triangle's pieces where the hit knows its triangle (RayHit::triangle,
// velk_light_add_points), else at its triangle's corners; each light by how much of it gets
// through. `to_viewer` points back along the ray that hit it, for a stand-in (RayHit::stand_in).
// A thin sheet passing `transmission` takes that share from behind it (velk_probe_light).
vec3 velk_probe_direct(RayHit hit, uint word, vec3 center, float radius, vec3 at, vec3 n, vec3 to_viewer, float transmission)
{
    uint pool = pc.shapes_base;
    g_probe_top_light = 0xFFFFFFFFu;
    g_probe_top = 0.0;
    g_probe_top_map = 0u;
    if (word == VELK_LIGHT_NONE || pool == 0xFFFFFFFFu) return vec3(0.0);
    uint value = velk_light.data[word];
    if (value >= VELK_LIGHT_PENDING) return vec3(0.0);
    uint lights[VELK_LIGHT_SLOTS];
    vec2 sums[VELK_LIGHT_SLOTS];
    for (uint k = 0u; k < VELK_LIGHT_SLOTS; ++k) {
        lights[k] = VELK_LIGHT_NONE;
        sums[k] = vec2(0.0);
    }
    if (value >= VELK_LIGHT_ONE_VALUE) {
        if ((value & VELK_LIGHT_ONE_TRACED) == 0u) return vec3(0.0);
        velk_light_add_one(value, center, radius, lights, sums);
    } else {
        if (value >= velk_light.data[pool + VELK_POOL_PAGES] || hit.corners.x == VELK_NO_CORNERS) return vec3(0.0);
        vec3 b = vec3(1.0 - hit.weights.x - hit.weights.y, hit.weights.x, hit.weights.y);
        // Where the hit knows its triangle: down its pieces to the deepest whose points around
        // it are traced and fresh (velk_light_add_points). Else its triangle's corners.
        uint first = velk_light_page(pool, value);
        uint t = hit.triangle != VELK_NO_CORNERS ? hit.triangle : 0xFFFFFFFFu;
        if (!velk_light_add_points(pool, first, t, hit.corners, b, at, 0.0, 0.0, lights, sums)) {
            return vec3(0.0);
        }
    }
    vec3 total = vec3(0.0);
    for (uint k = 0u; k < VELK_LIGHT_SLOTS; ++k) {
        if (lights[k] == VELK_LIGHT_NONE) continue;
        float through = sums[k].y / max(sums[k].x, 1e-6);
        uint by_map = 0u;
#ifdef VELK_LIGHT_MAPS
        // A moving light's shadow map in place of its points, until it gives the map back: the
        // bounce and reflections follow the light as the pixels do.
        uint map = velk_light_map_of(lights[k]);
        if (velk_light_map_used(map, true)) {
            uint code;
            float mapped = velk_light_map_through(lights[k], map, at, n, code);
            if (mapped >= 0.0) {
                through = mapped;
                by_map = 1u;
            }
        }
#endif
        vec3 from_light = velk_probe_light(lights[k], at, n, hit.stand_in, to_viewer, transmission) * through;
        velk_probe_note(lights[k], from_light, by_map);
        total += from_light;
    }
#ifdef VELK_LIGHT_MAPS
    // A moving light the hit's record does not keep: by its map alone.
    for (uint m = 0u; m < velk_light_map_lights(); ++m) {
        uint i = velk_light_map_light(m);
        bool kept = false;
        for (uint k = 0u; k < VELK_LIGHT_SLOTS; ++k) kept = kept || lights[k] == i;
        if (kept || velk_light_strength(velk_light_at(pc.lights_base + i), at) <= 0.0) continue;
        uint map = velk_light_map_of(i);
        if (!velk_light_map_used(map, true)) continue;
        uint code;
        float mapped = velk_light_map_through(i, map, at, n, code);
        if (mapped < 0.0) continue;
        vec3 from_light = velk_probe_light(i, at, n, hit.stand_in, to_viewer, transmission) * mapped;
        velk_probe_note(i, from_light, 2u);
        total += from_light;
    }
#endif
    return total;
}

#ifdef VELK_PROBE_DIRECT_RAYS
// The direct light a hit at `at` facing `n` gets, sampled, in velk_probe_direct's terms (what
// velk_probe_light brings, no albedo): one of its lights (velk_light_slots_at) picked by `h`
// with a chance in proportion to what it brings unshadowed, through a ray to it
// (velk_points_blocked), over that chance. The hit's own walk counts (velk_ray_*) are kept as the
// hit's ray left them.
vec3 velk_probe_direct_sampled(RayHit hit, vec3 at, vec3 n, vec3 to_viewer, float transmission, uint h)
{
    g_probe_top_light = 0xFFFFFFFFu;
    g_probe_top = 0.0;
    g_probe_top_map = 0u;
    uint slots[VELK_LIGHT_SLOTS];
    velk_light_slots_at(at, 0.0, slots);
    float weights[VELK_LIGHT_SLOTS];
    vec3 brings[VELK_LIGHT_SLOTS];
    float total = 0.0;
    for (uint k = 0u; k < VELK_LIGHT_SLOTS; ++k) {
        weights[k] = 0.0;
        brings[k] = vec3(0.0);
        if (slots[k] == VELK_LIGHT_NONE) continue;
        brings[k] = velk_probe_light(slots[k], at, n, hit.stand_in, to_viewer, transmission);
        weights[k] = dot(brings[k], vec3(0.2126, 0.7152, 0.0722));
        total += weights[k];
    }
    if (total <= 0.0) return vec3(0.0);
    float chance;
    uint picked = velk_direct_pick(weights, total, h, chance);
    Light light = velk_light_at(pc.lights_base + slots[picked]);
    uvec4 walked = uvec4(velk_ray_top_nodes, velk_ray_partitions, velk_ray_partition_nodes, velk_ray_mesh_nodes);
    uvec2 walked_more = uvec2(velk_ray_tris, velk_ray_steps);
    // A stand-in for small pieces faces every way (velk_points_blocked).
    vec3 nrm = hit.stand_in >= 0.0 ? vec3(0.0) : n;
    bool blocked = velk_points_blocked(light, at, nrm, velk_point_lift(at), transmission > 0.0) > 0.0;
    velk_ray_top_nodes = walked.x;
    velk_ray_partitions = walked.y;
    velk_ray_partition_nodes = walked.z;
    velk_ray_mesh_nodes = walked.w;
    velk_ray_tris = walked_more.x;
    velk_ray_steps = walked_more.y;
    if (blocked) return vec3(0.0);
    vec3 from_light = brings[picked] / chance;
    velk_probe_note(slots[picked], from_light, 0u);
    return from_light;
}
#endif

// The environment along `rd`, `blur` of the way (0 to 1) from its sharpest mip level to its
// blurriest. Black without one.
vec3 velk_probe_env(vec3 rd, float blur)
{
    if (pc.env.y == 0u) return vec3(0.0);
    float c = cos(pc.env_params.y);
    float s = sin(pc.env_params.y);
    vec3 dir = vec3(c * rd.x + s * rd.z, rd.y, -s * rd.x + c * rd.z);
    vec2 uv = velk_equirect_uv(dir);
    float last = float(textureQueryLevels(velk_textures[nonuniformEXT(pc.env.y)])) - 1.0;
    return textureLod(velk_textures[nonuniformEXT(pc.env.y)], uv, clamp(blur, 0.0, 1.0) * last).rgb * pc.env_params.x;
}

// The environment along `rd`, as a probe's miss sees it: its blurriest level.
vec3 velk_probe_sky(vec3 rd)
{
    return velk_probe_env(rd, 1.0);
}

// The last frame's probe (its words in the store at pc.env.w) where `at`, relative to the camera
// and facing `n`, was on screen, when that probe was on the same surface: about the same normal,
// `at` about on its plane. VELK_LIGHT_NONE where there is none; its normal in `then_n`.
uint velk_probe_reproject(vec3 at, vec3 n, uint width, uint height, uint across, out vec3 then_n)
{
    GlobalData g = VELK_GLOBALS;
    then_n = n;
    uint was_store = pc.env.w;
    vec4 clip = g.prev_view_projection * vec4(at + g.cam_moved, 1.0);
    if (was_store == 0xFFFFFFFFu || clip.w <= 1e-5) return 0xFFFFFFFFu;
    vec2 p = (clip.xy / clip.w * 0.5 + 0.5) * vec2(float(width), float(height));
    if (!(all(greaterThanEqual(p, vec2(0.0))) && p.x < float(width) && p.y < float(height))) return 0xFFFFFFFFu;
    uint before = was_store + ((uint(p.y) / VELK_PROBE_PIXELS) * across + uint(p.x) / VELK_PROBE_PIXELS) * VELK_PROBE_WORDS;
    if (uintBitsToFloat(velk_light.data[before + VELK_PROBE_FRAMES]) <= 0.0) return 0xFFFFFFFFu;
    vec3 then_pos = velk_probe_position(before) - g.cam_moved;
    then_n = velk_probe_normal(before);
    if (dot(then_n, n) <= 0.9 || abs(dot(then_n, at - then_pos)) >= 0.05 * length(at) + 1e-3) return 0xFFFFFFFFu;
    return before;
}

// The indirect light a hit at `at` facing `n` gets, as the lighting pass would light it: its
// probes' cell in the table at word `cells` (VELK_PROBE_CELL_GLSL), as wide as a probe there takes
// or the next width up, so that light bounces once more each frame and stays where the camera
// left it; else the last frame's probe where the hit was on screen, when that probe was on the
// same surface; else what its record or quad node keeps at `radiance` from the pixels that showed
// it, where those faced about as it does (`radiance_dir`, their way on average, VELK_LIGHT_NONE
// for a quad's); else the environment around its normal, unshadowed. A record seen all round
// averages to a short way, which no hit agrees with.
vec3 velk_probe_hit_indirect(uint cells, vec3 at, vec3 n, uint radiance, uint radiance_dir, uint width, uint height, uint across)
{
    GlobalData g = VELK_GLOBALS;
    if (cells != 0xFFFFFFFFu) {
        uint cell = velk_cell_light_at(cells, at, n);
        g_probe_source = 1u;
        if (cell != 0xFFFFFFFFu) return velk_probe_eval(velk_probe_read(cell + VELK_CELL_LIGHT), velk_cell_normal(cell), n);
    }
    vec3 then_n;
    uint before = velk_probe_reproject(at, n, width, height, across, then_n);
    if (before != 0xFFFFFFFFu) {
        g_probe_source = 2u;
        return velk_probe_eval(velk_probe_read(before), then_n, n);
    }
#ifndef VELK_PROBE_DIRECT_RAYS
    // VELK_DIRECT_RAYS=1: no record's word; past last frame's probes, the sky.
    if (radiance != VELK_LIGHT_NONE) {
        uint kept = velk_light.data[radiance];
        bool facing = radiance_dir == VELK_LIGHT_NONE || dot(n, unpackSnorm4x8(velk_light.data[radiance_dir]).xyz) > 0.5;
        if (kept != VELK_LIGHT_NONE && facing) {
            g_probe_source = 3u;
            return velk_rgb9e5(kept);
        }
    }
#endif
    g_probe_source = 4u;
    return velk_probe_sky(n);
}

// The direction of ray `ray` of probe `probe`, at `square` on the probe grid, in frame `frame`,
// around the normal `n`: over the hemisphere by cosine, in a cell of a 4 by 4 grid of directions
// (the squared sine to the normal one way, the turn about it the other). Each frame a probe's four
// rays take one band each way, each of the four rows and each of the four columns; over four
// frames a probe takes all sixteen cells, and every 2 by 2 block of probes takes all sixteen each
// frame. The place in the cell is the probe's own and moves every four frames.
vec3 velk_probe_ray_dir(uint probe, uvec2 square, uint ray, uint frame, vec3 n)
{
    uint s = (frame & 3u) ^ ((square.x & 1u) | ((square.y & 1u) << 1u));
    vec2 cell = vec2(float(ray), float(((ray & 1u) * 2u + (ray >> 1u)) ^ s));
    vec2 jitter = fract(vec2(float(probe) * 0.7548777, float(probe) * 0.5698403)
                        + float(frame >> 2u) * vec2(0.6180340, 0.3819660));
    vec2 uv = (cell + jitter) * 0.25;
    // By cosine: as many rays as the light they carry, few grazing.
    float z = sqrt(max(1.0 - uv.x, 0.0));
    float r = sqrt(uv.x);
    float phi = 6.2831853 * uv.y;
    vec3 a = normalize(abs(n.y) < 0.9 ? cross(n, vec3(0.0, 1.0, 0.0)) : cross(n, vec3(1.0, 0.0, 0.0)));
    vec3 b = cross(n, a);
    return normalize(a * (r * cos(phi)) + b * (r * sin(phi)) + n * z);
}



// A probe's surface, the middle pixel of its square at `square`: false where there is none.
bool velk_probe_place(uvec2 square, uint width, uint height, out vec3 pos, out vec3 n)
{
    ivec2 pixel = ivec2(int(min(square.x * VELK_PROBE_PIXELS + VELK_PROBE_PIXELS / 2u, width - 1u)),
                        int(min(square.y * VELK_PROBE_PIXELS + VELK_PROBE_PIXELS / 2u, height - 1u)));
    pos = texelFetch(velk_textures[nonuniformEXT(pc.extras.z)], pixel, 0).xyz;
    vec3 n4 = texelFetch(velk_textures[nonuniformEXT(pc.extras.w)], pixel, 0).xyz;
    n = dot(n4, n4) > 1e-6 ? normalize(n4) : vec3(0.0, 1.0, 0.0);
    return dot(n4, n4) > 1e-6;
}

// What each probe does this frame, a thread a probe, before the trace (velk_probes_trace): with
// no surface, nothing; its cell (pc.more.x the table, pc.more.y the frame everything last changed,
// pc.more.z this frame's change list) settled and nothing changed since, read without rays; else
// it adds its rays to it unless another does this frame, which leaves it to be read, or casts its
// rays alone while it has none yet. A change near it (velk_cell_changed), or everything changing,
// starts a settled cell moving again from VELK_CELL_WOKEN samples. The probes that cast rays go to
// the list at pc.more.w, so that the trace's groups are all of probes that do.
void velk_probes_decide(uint probe)
{
    uint width = pc.extras.y & 0xFFFFu;
    uint height = pc.extras.y >> 16u;
    uint across = (width + VELK_PROBE_PIXELS - 1u) / VELK_PROBE_PIXELS;
    uint down = (height + VELK_PROBE_PIXELS - 1u) / VELK_PROBE_PIXELS;
    if (probe >= across * down) return;
    uvec2 square = uvec2(probe % across, probe / across);
    uint raw = pc.extras.x + probe * VELK_PROBE_WORDS;
    vec3 pos;
    vec3 n;
    if (!velk_probe_place(square, width, height, pos, n)) {
        for (uint w = 0u; w < VELK_PROBE_WORDS; ++w) velk_light.data[raw + w] = 0u;
        velk_probe_read_raw(square, vec3(0.0), 3u, 0u);
        return;
    }
    uint mode = VELK_CELL_OWN;
    uint cell = 0xFFFFFFFFu;
    uint had = 0u;
    uint cell_samples = 0u;
    bool cell_woken = false;
    bool cell_changed = false;
    if (pc.more.x != 0xFFFFFFFFu) {
        uint key;
        uint check;
        int level;
        velk_cell_key(pos, n, key, check, level);
        bool claimed;
        cell = velk_cell_find(pc.more.x, key, check, claimed);
        if (cell != 0xFFFFFFFFu) {
            uint now = VELK_GLOBALS.present_counter;
            velk_light.data[cell + VELK_CELL_READ] = now;
            uint samples = claimed ? 0u : velk_light.data[cell + VELK_CELL_SAMPLES];
            uint updated = velk_light.data[cell + VELK_CELL_UPDATED];
            // A change near it this frame, apart from one everywhere since it was last updated: the
            // trace takes the last frame's probe at its place only without one (VELK_PROBE_LIST_CHANGED).
            cell_changed = velk_cell_changed(pc.more.z, pos, level);
            bool woken = updated < pc.more.y || cell_changed;
            had = woken ? min(samples, VELK_CELL_WOKEN) : samples;
            cell_samples = samples;
            cell_woken = woken;
            if (samples >= VELK_CELL_SETTLED && !woken) {
                mode = VELK_CELL_READ_ONLY;
            } else if (updated != now && atomicCompSwap(velk_light.data[cell + VELK_CELL_UPDATED], updated, now) == updated) {
                mode = VELK_CELL_ADD;
            } else if (samples > 0u) {
                mode = VELK_CELL_READ_ONLY;
            }
            if (woken && samples >= VELK_CELL_SETTLED && pc.shapes_base != 0xFFFFFFFFu) {
                atomicAdd(velk_light.data[pc.shapes_base + VELK_POOL_SUM_PROBES_READ + 3u], 1u);
            }
        }
    }
    if (pc.shapes_base != 0xFFFFFFFFu) {
        atomicAdd(velk_light.data[pc.shapes_base + VELK_POOL_SUM_PROBES_READ + (mode == VELK_CELL_READ_ONLY ? 0u : mode == VELK_CELL_ADD ? 1u : 2u)], 1u);
    }
    uint read_block = velk_probe_read_block(square);
    if (read_block != 0xFFFFFFFFu) {
        uint d = read_block + VELK_PROBE_READ_DECIDE;
        velk_light.data[d] = VELK_GLOBALS.present_counter;
        velk_light.data[d + 1u] = mode;
        velk_light.data[d + 2u] = cell_samples;
        velk_light.data[d + 3u] = cell_woken ? 1u : 0u;
        velk_light.data[d + 4u] = had;
        velk_light.data[d + 5u] = cell;
    }
    if (mode == VELK_CELL_READ_ONLY) {
        VelkProbeLight cell_light = velk_probe_read(cell + VELK_CELL_LIGHT);
        uint read_samples = max(velk_light.data[cell + VELK_CELL_SAMPLES], 1u);
        velk_probe_write(raw, cell_light, pos, velk_cell_normal(cell), float(read_samples));
        velk_probe_read_raw(square, cell_light.e, 1u, read_samples);
        return;
    }
    uint list = pc.more.w & 0x7FFFFFFFu;
    uint slot = atomicAdd(velk_light.data[list + VELK_PROBE_LIST_COUNT], 1u);
    if (slot % 4u == 0u) atomicAdd(velk_light.data[list + VELK_PROBE_LIST_ARGS], 1u);
    uint e = list + VELK_PROBE_LIST_ENTRIES + slot * 2u;
    velk_light.data[e] = probe | (cell_woken ? VELK_PROBE_LIST_WOKEN : 0u) | (min(had, VELK_PROBE_LIST_HAD) << 24u)
                        | (cell_changed ? VELK_PROBE_LIST_CHANGED : 0u) | (mode == VELK_CELL_ADD ? VELK_PROBE_LIST_ADD : 0u);
    velk_light.data[e + 1u] = cell;
}

// The trace: four probes of the list a group of 16 threads, a ray a thread, each probe's light
// from its rays into the ray store, and into its cell where it adds to it.
// The most emission a probe ray counts this frame: VELK_PROBE_EMISSION_TIMES the mean luminance
// of what the probes' rays found the last frame any cast rays, before any ceiling, so that the
// ceiling does not hold itself down (VELK_PROBE_LIST_MEAN in the list at `list`); at least
// VELK_PROBE_EMISSION_FLOOR. Scene light, so that it follows the scene and not the exposure.
float velk_probe_emission_ceiling(uint list)
{
    float mean = uintBitsToFloat(velk_light.data[list + VELK_PROBE_LIST_MEAN]);
    return max(VELK_PROBE_EMISSION_TIMES * mean, VELK_PROBE_EMISSION_FLOOR);
}

void velk_probes_trace(uint lane)
{
    uint width = pc.extras.y & 0xFFFFu;
    uint height = pc.extras.y >> 16u;
    uint across = (width + VELK_PROBE_PIXELS - 1u) / VELK_PROBE_PIXELS;
    uint list = pc.more.w & 0x7FFFFFFFu;
    uint local = lane / VELK_PROBE_RAYS;
    uint ray = lane % VELK_PROBE_RAYS;
    uint slot = gl_WorkGroupID.x * 4u + local;
    bool live = slot < velk_light.data[list + VELK_PROBE_LIST_COUNT];
    uint entry = live ? velk_light.data[list + VELK_PROBE_LIST_ENTRIES + slot * 2u] : 0u;
    uint cell = live ? velk_light.data[list + VELK_PROBE_LIST_ENTRIES + slot * 2u + 1u] : 0xFFFFFFFFu;
    uint probe = entry & VELK_PROBE_LIST_INDEX;
    bool woken = (entry & VELK_PROBE_LIST_WOKEN) != 0u;
    uint had = (entry >> 24u) & VELK_PROBE_LIST_HAD;
    bool changed_here = (entry & VELK_PROBE_LIST_CHANGED) != 0u;
    float ceiling = velk_probe_emission_ceiling(list);
    bool add = (entry & VELK_PROBE_LIST_ADD) != 0u;
    uvec2 square = uvec2(probe % across, probe / across);
    uint raw = pc.extras.x + probe * VELK_PROBE_WORDS;
    GlobalData g = VELK_GLOBALS;
    vec3 pos = vec3(0.0);
    vec3 n = vec3(0.0, 1.0, 0.0);
    if (live) live = velk_probe_place(square, width, height, pos, n);

    if (lane == 0u) s_deepest = 0u;
    velk_walk_counts_clear(lane);
    memoryBarrierShared();
    barrier();

    vec3 light = vec3(0.0);
    vec3 dir = n;
    uint read_block = live ? velk_probe_trace_block(square, cell, add) : 0xFFFFFFFFu;
    uint read_flags = 0u;
    float read_t = 0.0;
    vec3 read_emission = vec3(0.0);
    vec3 read_direct = vec3(0.0);
    vec3 read_indirect = vec3(0.0);
    vec3 read_at = vec3(0.0);
    float uncapped = 0.0;
    g_probe_source = 0u;
    g_probe_top_light = 0xFFFFFFFFu;
    g_probe_top = 0.0;
    g_probe_top_map = 0u;
    if (live) {
        dir = velk_probe_ray_dir(probe, square, ray, g.present_counter, n);
        Ray rr;
        rr.origin = pos + n * max(length(pos) * 1e-3, 1e-3);
        rr.dir = dir;
        RayHit hit;
        if (trace_closest_hit(rr, 1e30, hit)) {
            vec3 at = rr.origin + dir * hit.t;
            vec3 hn = normalize(hit.normal);
            if (dot(hn, dir) > 0.0) hn = -hn;
            vec3 albedo;
            vec3 metal;
            vec3 emission;
            bool lit;
            float transmission;
            velk_probe_surface(hit, albedo, metal, emission, lit, transmission);
            uint light_word;
            uint radiance;
            uint radiance_dir;
            vec3 center;
            bool ask;
            float radius;
            velk_probe_hit_words(hit, at, light_word, radiance, radiance_dir, center, radius, ask);
#ifndef VELK_PROBE_DIRECT_RAYS
            if (lit && ask && pc.shapes_base != 0xFFFFFFFFu) velk_probe_ask(light_word);
#endif
            // As the lighting pass lights a pixel: albedo times each light's N.L and strength, and
            // its indirect light.
            vec3 indirect = lit ? velk_probe_hit_indirect(pc.more.x, at, hn, radiance, radiance_dir, width, height, across) : vec3(0.0);
#ifdef VELK_PROBE_DIRECT_RAYS
            uint h = velk_direct_hash((probe * VELK_PROBE_RAYS + ray) ^ velk_direct_hash(g.present_counter ^ 0x50524f42u));
            vec3 direct = velk_probe_direct_sampled(hit, at, hn, -dir, transmission, h);
#else
            vec3 direct = velk_probe_direct(hit, light_word, center, radius, at, hn, -dir, transmission);
#endif
            // Emission at most the ceiling, its colour kept: a small, very bright surface one ray
            // of four happens to hit would otherwise make the probe a blotch.
            float emission_lum = dot(emission, vec3(0.2126, 0.7152, 0.0722));
            vec3 counted = emission_lum > ceiling ? emission * (ceiling / emission_lum) : emission;
            light = albedo * (direct + indirect) + counted;
            uncapped = dot(albedo * (direct + indirect), vec3(0.2126, 0.7152, 0.0722)) + emission_lum;
            read_flags = 1u | (lit ? 2u : 0u) | (ask ? 4u : 0u) | (g_probe_source << 8u);
            read_t = hit.t;
            read_emission = emission;
            read_direct = albedo * direct;
            read_indirect = albedo * indirect;
            read_at = at;
        } else {
            light = velk_probe_sky(dir);
            uncapped = dot(light, vec3(0.2126, 0.7152, 0.0722));
        }
    }
    if (read_block != 0xFFFFFFFFu) {
        uint r = read_block + VELK_PROBE_READ_RAYS + ray * VELK_PROBE_READ_RAY_WORDS;
        velk_light.data[r] = read_flags;
        velk_light.data[r + 1u] = floatBitsToUint(read_t);
        for (uint c = 0u; c < 3u; ++c) {
            velk_light.data[r + 2u + c] = floatBitsToUint(read_emission[c]);
            velk_light.data[r + 5u + c] = floatBitsToUint(read_direct[c]);
            velk_light.data[r + 8u + c] = floatBitsToUint(read_indirect[c]);
        }
        velk_light.data[r + 11u] = g_probe_top_light;
        velk_light.data[r + 12u] = floatBitsToUint(g_probe_top);
        float far_from = g_probe_top_light != 0xFFFFFFFFu ? length(velk_light_at(pc.lights_base + g_probe_top_light).position.xyz - read_at) : 0.0;
        velk_light.data[r + 13u] = floatBitsToUint(far_from);
        velk_light.data[r + 14u] = g_probe_top_map;
    }
    s_light[lane] = light;
    s_dir[lane] = dir;
    s_uncapped[lane] = uncapped;
    velk_walk_counts_add(live ? 1u : 0u);
    // The deepest the walk's stack got, for the log (light pool header 101): the group's deepest,
    // written once.
    if (velk_ray_deepest > 0) atomicMax(s_deepest, uint(velk_ray_deepest));
    if (velk_ray_dropped != 0u && pc.shapes_base != 0xFFFFFFFFu) {
        atomicAdd(velk_light.data[pc.shapes_base + VELK_POOL_WALK_DROPPED], velk_ray_dropped);
    }
    memoryBarrierShared();
    barrier();
    velk_walk_counts_flush(lane, VELK_POOL_SUM_WALK_PROBES);
    if (lane == 0u && pc.shapes_base != 0xFFFFFFFFu && s_deepest > 0u) {
        atomicMax(velk_light.data[pc.shapes_base + VELK_POOL_DEEPEST_PROBES], s_deepest);
    }
    if (!live || ray != 0u) return;

    // By cosine: the mean radiance weighted by cosine, as the lighting pass takes it, is the mean
    // of what the rays found. Each colour's direction: along the normal one and a half times
    // that, across it four times the mean of what a ray found times its direction's part across
    // the normal, which for light changing evenly over the hemisphere is its L1 direction.
    VelkProbeLight p;
    p.e = vec3(0.0);
    p.r = vec3(0.0);
    p.g = vec3(0.0);
    p.b = vec3(0.0);
    for (uint k = 0u; k < VELK_PROBE_RAYS; ++k) {
        vec3 l = s_light[lane + k];
        vec3 w = s_dir[lane + k];
        vec3 across_n = w - dot(w, n) * n;
        p.e += l;
        p.r += l.r * across_n;
        p.g += l.g * across_n;
        p.b += l.b * across_n;
    }
    p.e /= float(VELK_PROBE_RAYS);
    // What its rays found before the ceiling into this frame's sum, which the filter turns into
    // the next frame's mean (velk_probe_emission_ceiling).
    float found = 0.0;
    for (uint k = 0u; k < VELK_PROBE_RAYS; ++k) found += s_uncapped[lane + k];
    found = min(found / float(VELK_PROBE_RAYS), VELK_PROBE_SUM_MOST);
    atomicAdd(velk_light.data[list + VELK_PROBE_LIST_SUM], uint(found * VELK_PROBE_SUM_SCALE + 0.5));
    atomicAdd(velk_light.data[list + VELK_PROBE_LIST_SUMMED], 1u);
    p.r = 1.5 * p.e.r * n + p.r * (4.0 / float(VELK_PROBE_RAYS));
    p.g = 1.5 * p.e.g * n + p.g * (4.0 / float(VELK_PROBE_RAYS));
    p.b = 1.5 * p.e.b * n + p.b * (4.0 / float(VELK_PROBE_RAYS));
    if (read_block != 0xFFFFFFFFu) {
        uint t = read_block + VELK_PROBE_READ_TRACE;
        velk_light.data[t] = g.present_counter;
        velk_light.data[t + 1u] = add ? 1u : 0u;
        velk_light.data[t + 2u] = had;
        velk_light.data[t + 3u] = cell;
        vec3 held = add && had > 0u ? velk_probe_read(cell + VELK_CELL_LIGHT).e : vec3(0.0);
        for (uint c = 0u; c < 3u; ++c) velk_light.data[t + 4u + c] = floatBitsToUint(held[c]);
        velk_light.data[t + 10u] = probe;
        velk_light.data[t + 11u] = floatBitsToUint(ceiling);
    }
    if (add) {
        // Into its cell, at the cell's normal: the mean of all the rays it holds, up to
        // VELK_CELL_SETTLED frames of them; its count written last, so that a probe reading it
        // finds the light it counts.
        vec3 cn = had == 0u ? n : velk_cell_normal(cell);
        p.e = velk_probe_eval_raw(p, n, cn);
        if (had > 0u) {
            VelkProbeLight c = velk_probe_read(cell + VELK_CELL_LIGHT);
            float w = 1.0 / float(had + 1u);
            // In a cell woken by a change, a large difference from what it holds is followed
            // faster, up to half the new light a frame, so that light that has left or arrived
            // does not linger for frames; small ones, such as the rays' own noise, keep the mean.
            if (woken) {
                const vec3 kLum = vec3(0.2126, 0.7152, 0.0722);
                float was = dot(c.e, kLum);
                float now = dot(p.e, kLum);
                w = max(w, min(0.5, abs(now - was) / max(max(now, was), 1e-6)));
            }
            p.e = mix(c.e, p.e, w);
            p.r = mix(c.r, p.r, w);
            p.g = mix(c.g, p.g, w);
            p.b = mix(c.b, p.b, w);
        } else {
            velk_light.data[cell + VELK_CELL_NORMAL] = velk_probe_oct_encode(cn);
        }
        velk_probe_write_light(cell + VELK_CELL_LIGHT, p);
        memoryBarrierBuffer();
        uint samples = min(had + 1u, VELK_CELL_SETTLED);
        velk_light.data[cell + VELK_CELL_SAMPLES] = samples;
        // Shown, not stored: until the cell settles, the last frame's probe at this place, seen
        // from the cell's normal and counted as up to VELK_PROBE_PRIOR frames of rays, less as the
        // cell fills, so that a cell the camera has just come to does not show one frame's few
        // rays. The probe holds the frames its light stands for, the cell its own rays alone. Not
        // where a change came since that probe, whose light may have gone: everywhere, or near it
        // (VELK_PROBE_LIST_CHANGED).
        bool fresh = had == 0u;
        bool prior_stale = pc.more.y >= g.present_counter || changed_here;
        uint before = 0xFFFFFFFFu;
        vec3 then_n = cn;
        bool look = samples < VELK_CELL_SETTLED;
#ifndef VELK_PROBE_PRIOR_COUNTS
        look = look && !prior_stale;
#endif
        if (look) before = velk_probe_reproject(pos, n, width, height, across, then_n);
        float seed = 0.0;
        if (before != 0xFFFFFFFFu && !prior_stale) {
            float left = 1.0 - float(samples) / float(VELK_CELL_SETTLED);
            seed = min(uintBitsToFloat(velk_light.data[before + VELK_PROBE_FRAMES]), VELK_PROBE_PRIOR) * left;
        }
#ifdef VELK_PROBE_PRIOR_COUNTS
        if (pc.shapes_base != 0xFFFFFFFFu) {
            uint sum = pc.shapes_base + VELK_POOL_SUM_PROBE_PRIOR;
            if (fresh) {
                uint key;
                uint check;
                int level;
                velk_cell_key(pos, n, key, check, level);
                uint up_key;
                uint up_check;
                velk_cell_key_at(pos, n, level + 1, up_key, up_check);
                uint up = velk_cell_lookup(pc.more.x, up_key, up_check);
                atomicAdd(velk_light.data[sum], 1u);
                if (before != 0xFFFFFFFFu) atomicAdd(velk_light.data[sum + 1u], 1u);
                if (before != 0xFFFFFFFFu && !prior_stale) atomicAdd(velk_light.data[sum + 2u], 1u);
                if (up != 0xFFFFFFFFu) {
                    atomicAdd(velk_light.data[sum + 3u], 1u);
                    atomicAdd(velk_light.data[sum + 4u], velk_light.data[up + VELK_CELL_SAMPLES]);
                }
            }
            if (seed > 0.0) {
                atomicAdd(velk_light.data[sum + 5u], 1u);
                atomicAdd(velk_light.data[sum + 6u], uint(seed + 0.5));
                if (seed >= 8.0) atomicAdd(velk_light.data[sum + 7u], 1u);
            }
        }
#endif
        float shown_frames = float(samples);
#ifndef VELK_NO_PROBE_PRIOR
        if (seed > 0.0) {
            VelkProbeLight prior = velk_probe_read(before);
            prior.e = velk_probe_eval_raw(prior, then_n, cn);
            float w = float(samples) / (float(samples) + seed);
            p.e = mix(prior.e, p.e, w);
            p.r = mix(prior.r, p.r, w);
            p.g = mix(prior.g, p.g, w);
            p.b = mix(prior.b, p.b, w);
            shown_frames = max(min(float(samples) + seed, VELK_PROBE_PRIOR), float(samples));
        }
#endif
        velk_probe_write(raw, p, pos, cn, shown_frames);
        velk_probe_read_raw(square, p.e, 2u, samples);
        if (read_block != 0xFFFFFFFFu) {
            for (uint c = 0u; c < 3u; ++c) velk_light.data[read_block + VELK_PROBE_READ_TRACE + 7u + c] = floatBitsToUint(p.e[c]);
        }
        return;
    }
    velk_probe_write(raw, p, pos, n, 1.0);
    velk_probe_read_raw(square, p.e, 0u, 1u);
    if (read_block != 0xFFFFFFFFu) {
        for (uint c = 0u; c < 3u; ++c) velk_light.data[read_block + VELK_PROBE_READ_TRACE + 7u + c] = floatBitsToUint(p.e[c]);
    }
}


#ifdef VELK_REFLECT
// Roughness from which a surface reflects nothing traced (the lighting's own lobe instead), and
// below which its reflection is a mirror's.
#define VELK_REFLECT_CUTOFF 0.3
#define VELK_REFLECT_SHARP 0.05

// The depth pyramid, in its arena (velk_pyramid). Its header (instance_cull_layout.h): its level
// count, its first level's width and height, each level's first word, and how far past them the
// frame's nearest depth is and last frame's (0xFFFFFFFF for none).
#velk_include VELK_ARENA_DEPTH_PYRAMID_GLSL
#define VELK_PYRAMID_WIDTH 1u
#define VELK_PYRAMID_HEIGHT 2u
#define VELK_PYRAMID_LEVEL 3u
#define VELK_PYRAMID_NEAREST_NOW 23u
#define VELK_PYRAMID_NEAREST_LAST 24u
// The most cells a reflection's walk across the screen visits before it leaves it to the BVH.
#define VELK_SCREEN_STEPS 64u
// The coarsest level it walks, and the one it starts at.
#define VELK_SCREEN_TOP 6
#define VELK_SCREEN_START 2

// The nearest depth of the depth pyramid at `base` in texel `cell` of level `level`, of the chain
// `shift` past its levels.
float velk_screen_nearest(uint base, uint shift, int level, ivec2 cell)
{
    uint w = max(velk_pyramid.data[base + VELK_PYRAMID_WIDTH] >> uint(level), 1u);
    uint h = max(velk_pyramid.data[base + VELK_PYRAMID_HEIGHT] >> uint(level), 1u);
    cell = clamp(cell, ivec2(0), ivec2(int(w) - 1, int(h) - 1));
    uint first = velk_pyramid.data[base + VELK_PYRAMID_LEVEL + uint(level)];
    return uintBitsToFloat(velk_pyramid.data[first + shift + uint(cell.y) * w + uint(cell.x)]);
}

// Where a line across the screen leaves the square of `size` pixels it is in at `p`: the share
// of its length `f` there (p0 + dp * f), past the one it is at.
float velk_screen_leave(vec2 p0, vec2 dp, vec2 p, float size)
{
    vec2 edge = (floor(p / size) + step(0.0, dp)) * size;
    float fx = dp.x != 0.0 ? (edge.x - p0.x) / dp.x : 1e30;
    float fy = dp.y != 0.0 ? (edge.y - p0.y) / dp.y : 1e30;
    return min(fx, fy);
}

// A reflection's ray from `o` (relative to the camera) along `dir`, followed across the screen
// over the nearest depth of the depth pyramid at `base`: whether it finds there what it hits, and
// last frame's lit image (`lit`) shows it there, then `light` that and `t` how far. Not where the
// ray leaves the screen or turns towards the camera, passes behind something, walks too far,
// hits a back face, or where last frame showed something else there, nearer or further: those
// the BVH takes.
bool velk_reflect_screen(uint base, uint lit, vec3 o, vec3 dir, uint width, uint height, out vec3 light, out float t)
{
    light = vec3(0.0);
    t = -1.0;
    GlobalData g = VELK_GLOBALS;
    uint last = velk_pyramid.data[base + VELK_PYRAMID_NEAREST_LAST];
    uint now = velk_pyramid.data[base + VELK_PYRAMID_NEAREST_NOW];
    if (last == 0xFFFFFFFFu) return false;
    int top = min(int(velk_pyramid.data[base]) - 1, VELK_SCREEN_TOP);
    if (top < 0) return false;
    // The ray on the screen, short of the camera's plane.
    vec4 c0 = g.view_projection * vec4(o, 1.0);
    vec4 cd = g.view_projection * vec4(dir, 0.0);
    if (c0.w <= 0.0) return false;
    float reach = max(length(o), 1.0) * 1000.0;
    if (cd.w < 0.0) reach = min(reach, 0.95 * c0.w / -cd.w);
    vec4 c1 = c0 + cd * reach;
    vec2 size = vec2(float(width), float(height));
    vec2 p0 = (c0.xy / c0.w * 0.5 + 0.5) * size;
    vec2 p1 = (c1.xy / c1.w * 0.5 + 0.5) * size;
    float d0 = c0.z / c0.w;
    float d1 = c1.z / c1.w;
    float iw0 = 1.0 / c0.w;
    float iw1 = 1.0 / c1.w;
    vec2 dp = p1 - p0;
    // As far as the screen goes.
    float f_end = 1.0;
    for (int a = 0; a < 2; ++a) {
        if (dp[a] > 0.0) f_end = min(f_end, (size[a] - p0[a]) / dp[a]);
        if (dp[a] < 0.0) f_end = min(f_end, -p0[a] / dp[a]);
    }
    float n = max(abs(dp.x), abs(dp.y));
    if (n * f_end < 2.0) return false;
    float f = 1.5 / n;
    int level = min(VELK_SCREEN_START, top);
    ivec2 limit = ivec2(int(width) - 1, int(height) - 1);
    for (uint it = 0u; it < VELK_SCREEN_STEPS; ++it) {
        if (f >= f_end) return false;
        float cell_size = float(2 << level);
        vec2 p = p0 + dp * f;
        float f_out = min(max(velk_screen_leave(p0, dp, p, cell_size), f + 0.25 / n), f_end);
        // The whole of the ray in the cell before what is nearest in it: on to the next, coarser.
        float nearest = velk_screen_nearest(base, now, level, ivec2(floor(p / cell_size)));
        if (min(mix(d0, d1, f), mix(d0, d1, f_out)) > nearest) {
            f = f_out + 0.01 / n;
            level = min(level + 1, top);
            continue;
        }
        if (level > 0) {
            --level;
            continue;
        }
        // At the first level, each pixel it crosses: there the ray's own length in the pixel is
        // how thick a surface may be taken to be.
        float g_f = f;
        for (int k = 0; k < 4 && g_f < f_out; ++k) {
            vec2 q = p0 + dp * g_f;
            float g_out = min(max(velk_screen_leave(p0, dp, q, 1.0), g_f + 0.05 / n), f_out);
            ivec2 px = clamp(ivec2(floor(q)), ivec2(0), limit);
            vec3 s = texelFetch(velk_textures[nonuniformEXT(pc.extras.z)], px, 0).xyz;
            vec3 sn = texelFetch(velk_textures[nonuniformEXT(pc.extras.w)], px, 0).xyz;
            if (dot(sn, sn) >= 1e-6) {
                float t_in = reach * g_f * iw1 / ((1.0 - g_f) * iw0 + g_f * iw1);
                float t_out = reach * g_out * iw1 / ((1.0 - g_out) * iw0 + g_out * iw1);
                float a = length(o + dir * t_in);
                float b = length(o + dir * t_out);
                float ds = length(s);
                float lo = min(a, b);
                float hi = max(a, b);
                float thick = max(hi - lo, ds * 0.002);
                if (lo > ds + thick) return false;
                if (hi >= ds) {
                    if (dot(sn, dir) >= 0.0) return false;
                    // Where last frame saw it: that it showed it, neither nearer nor further.
                    vec3 was = s + g.cam_moved;
                    vec4 cw = g.prev_view_projection * vec4(was, 1.0);
                    if (cw.w <= 0.0) return false;
                    vec2 puv = cw.xy / cw.w * 0.5 + 0.5;
                    if (any(lessThan(puv, vec2(0.0))) || any(greaterThanEqual(puv, vec2(1.0)))) return false;
                    ivec2 pp = min(ivec2(puv * size), limit);
                    float band = max(thick, length(was) * 0.01);
                    vec3 toward = normalize(was) * band;
                    vec4 cn = g.prev_view_projection * vec4(was - toward, 1.0);
                    vec4 cf = g.prev_view_projection * vec4(was + toward, 1.0);
                    float seen = velk_screen_nearest(base, last, 0, pp >> 1);
                    if (cn.w <= 0.0 || seen > cn.z / cn.w || seen < cf.z / cf.w) return false;
                    light = imageLoad(gStorageImagesF16[nonuniformEXT(lit)], pp).rgb;
                    t = clamp(distance(o, s), 1e-4, 65000.0);
                    return true;
                }
            }
            g_f = g_out + 0.01 / n;
        }
        f = f_out + 0.01 / n;
        level = min(level + 1, top);
    }
    return false;
}

// Reflections, as emit_reflection_pass runs this shader with VELK_REFLECT: a thread a 2 by 2
// block of pixels, a group 8 by 4 blocks, and each frame one pixel of each block, the next of
// the four the next frame. A lit pixel smoother than VELK_REFLECT_CUTOFF sends a ray along its
// reflection, the mirror one below VELK_REFLECT_SHARP, else one of its GGX lobe. What the ray
// hits is lit as a probe's ray finds it (velk_probe_surface, velk_probe_direct,
// velk_probe_hit_indirect), and its metal reflects the environment; a miss is the environment,
// as sharp as the reflection is. The screen answers first where it can (velk_reflect_screen),
// with last frame's lit image. Into the samples image (pc.extras.x), a texel a block, every one
// written each frame: the light, and how far the ray went, -1 for a miss, 0 for no reflection.
// pc.extras.y is the G-buffer's size (x low, y high), z its positions, w its normals, pc.more.x
// its material parameters, y the depth pyramid's word in its arena and z last frame's lit image (y
// 0xFFFFFFFF for no screen). Returns what it did, for the log (VELK_POOL_SUM_REFLECT and
// VELK_POOL_SUM_REFLECT_SCREEN): bit 0 a block, 1 a ray, 2 a mirror's, 3 one of roughness 0.05
// to 0.15, 4 from a surface 5 to 20 away, 5 from one further, 6 one the screen answered.
uint velk_reflect_trace(uint lane)
{
    uint width = pc.extras.y & 0xFFFFu;
    uint height = pc.extras.y >> 16u;
    uint across = (width + VELK_PROBE_PIXELS - 1u) / VELK_PROBE_PIXELS;
    uvec2 blocks = uvec2((width + 1u) / 2u, (height + 1u) / 2u);
    uint groups_across = (blocks.x + 7u) / 8u;
    uvec2 block = uvec2((gl_WorkGroupID.x % groups_across) * 8u + lane % 8u, (gl_WorkGroupID.x / groups_across) * 4u + lane / 8u);
    if (block.x >= blocks.x || block.y >= blocks.y) return 0u;
    GlobalData g = VELK_GLOBALS;
    uint k = g.present_counter & 3u;
    ivec2 pixel = min(ivec2(block * 2u + uvec2(k & 1u, k >> 1u)), ivec2(int(width) - 1, int(height) - 1));
    vec4 mat = texelFetch(velk_textures[nonuniformEXT(pc.more.x)], pixel, 0);
    float roughness = clamp(mat.g, 0.04, 1.0);
    uint mode = uint(mat.b * 255.0 + 0.5);
    vec3 n4 = texelFetch(velk_textures[nonuniformEXT(pc.extras.w)], pixel, 0).xyz;
    if (mode == 0u || dot(n4, n4) < 1e-6 || roughness >= VELK_REFLECT_CUTOFF) {
        imageStore(gStorageImagesF16[nonuniformEXT(pc.extras.x)], ivec2(block), vec4(0.0));
        return 1u;
    }
    vec3 pos = texelFetch(velk_textures[nonuniformEXT(pc.extras.z)], pixel, 0).xyz;
    float away = length(pos);
    uint did = 3u | (roughness < VELK_REFLECT_SHARP ? 4u : roughness < 0.15 ? 8u : 0u)
             | (away > 20.0 ? 32u : away > 5.0 ? 16u : 0u);
    vec3 n = normalize(n4);
    vec3 v = -normalize(pos);
    vec3 dir = reflect(-v, n);
    if (roughness >= VELK_REFLECT_SHARP) {
        rng_init(uvec2(pixel), g.present_counter);
        vec3 sampled = ggx_sample_reflect(v, n, roughness, rng_next_vec2());
        if (dot(sampled, n) > 0.0) dir = sampled;
    }
    Ray rr;
    rr.origin = pos + n * max(length(pos) * 1e-3, 1e-3);
    rr.dir = dir;
    RayHit hit;
    vec3 light = vec3(0.0);
    float t = -1.0;
    // The screen first, where it shows what the ray hits; else the BVH.
    if (pc.more.y != 0xFFFFFFFFu && velk_reflect_screen(pc.more.y, pc.more.z, rr.origin, dir, width, height, light, t)) {
        did |= 64u;
    } else if (trace_closest_hit(rr, 1e30, hit)) {
        vec3 at = rr.origin + dir * hit.t;
        vec3 hn = normalize(hit.normal);
        if (dot(hn, dir) > 0.0) hn = -hn;
        vec3 albedo;
        vec3 metal;
        vec3 emission;
        bool lit;
        float transmission;
        velk_probe_surface(hit, albedo, metal, emission, lit, transmission);
        uint light_word;
        uint radiance;
        uint radiance_dir;
        vec3 center;
        bool ask;
        float radius;
        velk_probe_hit_words(hit, at, light_word, radiance, radiance_dir, center, radius, ask);
        vec3 indirect = lit ? velk_probe_hit_indirect(pc.more.w, at, hn, radiance, radiance_dir, width, height, across) : vec3(0.0);
#ifdef VELK_PROBE_DIRECT_RAYS
        uint h = velk_direct_hash((uint(pixel.y) * width + uint(pixel.x)) ^ velk_direct_hash(g.present_counter ^ 0x5245464cu));
        vec3 direct = velk_probe_direct_sampled(hit, at, hn, -dir, transmission, h);
#else
        if (lit && ask && pc.shapes_base != 0xFFFFFFFFu) velk_probe_ask(light_word);
        vec3 direct = velk_probe_direct(hit, light_word, center, radius, at, hn, -dir, transmission);
#endif
        // Its metal: what it mirrors of the environment, half blurred, its own roughness not known.
        light = albedo * (direct + indirect)
              + emission
              + metal * velk_probe_env(reflect(dir, hn), 0.5);
        // Within what half floats hold.
        t = clamp(hit.t, 1e-4, 65000.0);
    } else {
        // As the lighting blurs the environment for a lobe; a sampled ray is one of the lobe already.
        light = velk_probe_env(dir, roughness < VELK_REFLECT_SHARP ? roughness : 0.0);
    }
    imageStore(gStorageImagesF16[nonuniformEXT(pc.extras.x)], ivec2(block), vec4(min(light, vec3(65000.0)), t));
    return did;
}

// What the group's threads did (velk_reflect_trace), summed into the log once a group.
shared uint s_reflect[7];
#endif

void main()
{
#ifdef VELK_REFLECT
    uint lane = gl_LocalInvocationIndex;
    if (lane < 7u) s_reflect[lane] = 0u;
    velk_walk_counts_clear(lane);
    memoryBarrierShared();
    barrier();
    uint did = velk_reflect_trace(lane);
    // A ray the screen answered walked no BVH.
    velk_walk_counts_add((did & 2u) != 0u && (did & 64u) == 0u ? 1u : 0u);
    for (uint b = 0u; b < 7u; ++b) {
        if ((did & (1u << b)) != 0u) atomicAdd(s_reflect[b], 1u);
    }
    memoryBarrierShared();
    barrier();
    if (lane < 7u && pc.shapes_base != 0xFFFFFFFFu && s_reflect[lane] != 0u) {
        uint word = lane < 6u ? VELK_POOL_SUM_REFLECT + lane : VELK_POOL_SUM_REFLECT_SCREEN;
        atomicAdd(velk_light.data[pc.shapes_base + word], s_reflect[lane]);
    }
    velk_walk_counts_flush(lane, VELK_POOL_SUM_WALK_REFLECT);
    if (velk_ray_dropped != 0u && pc.shapes_base != 0xFFFFFFFFu) {
        atomicAdd(velk_light.data[pc.shapes_base + VELK_POOL_WALK_DROPPED], velk_ray_dropped);
    }
#else
    if ((pc.more.w & 0x80000000u) != 0u) {
        velk_probes_trace(gl_LocalInvocationIndex);
    } else {
        velk_probes_decide(gl_WorkGroupID.x * gl_WorkGroupSize.x + gl_LocalInvocationIndex);
    }
#endif
}
