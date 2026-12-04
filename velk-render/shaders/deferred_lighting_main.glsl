// With VELK_LIGHT_MAPS, built only for a view with a moving light's shadow map this frame: which of
// a pixel's lights its points have not traced yet (g_light_pending_slots), for those maps; and the
// maps for a pixel whose points are not traced at all.
#ifdef VELK_LIGHT_MAPS
#define VELK_LIGHT_BLOCKERS
#endif
#velk_include VELK_LIGHT_POOL_GLSL
#velk_include VELK_LIGHT_SLOTS_GLSL
#velk_include VELK_LIGHT_READ_GLSL
#velk_include VELK_PROBE_GLSL
#ifdef VELK_LIGHTING_DIRECT_RAYS
// VELK_DIRECT_RAYS=1: the probes' cells, the stand-in where the screen probes are not sure, and the
// counts of how often a cell stood in.
#velk_include VELK_PROBE_CELL_GLSL
#velk_include VELK_ARENA_DEBUG_GLSL
#endif
#ifdef VELK_LIGHT_MAPS
#velk_include VELK_LIGHT_MAP_FACE_GLSL
#velk_include VELK_LIGHT_MAP_READ_GLSL
#endif
#velk_include VELK_SURFACE_LIGHTS_GLSL

#ifdef VELK_LIGHT_MAPS
// What of light `i` gets to a surface at `p` facing `n` whose points are not traced yet: by its
// shadow map where it has one that stands in for its points and covers `p`, else all of it.
float velk_light_map_unread(uint i, vec3 p, vec3 n)
{
    uint map = velk_light_map_of(i);
    if (!velk_light_map_used(map, true)) return 1.0;
    velk_light_map_count_pending(map);
    uint code;
    float through = velk_light_map_through(i, map, p, n, code);
    return through >= 0.0 ? through : 1.0;
}
#endif
#velk_include VELK_SHADOW_SOFT_GLSL
#velk_include VELK_SHADOW_APPLY_GLSL
#velk_include VELK_DIRECT_LIGHT_GLSL
// The bounce light at a pixel from the screen probes around it (light_probes_main_src, this
// frame's store at pc.spare1): the three by three nearest, each seen from `n` (velk_probe_eval),
// by how near they are on screen (a tent one and a half probes wide, so that a probe joins and
// leaves the pixels it lights gradually), how much their normal agrees with `n` and how near
// `pos` is to their surface's plane. `along` is the same probes' light seen from `r`, for a rough
// reflection along it, and `match` how well they matched, 0 to 1. `sure` is how far `light` is to
// be trusted over what stands in for it, 0 to 1: one probe that matched far off, which the tent
// gives little weight, still makes all of `light`, and as it falls out of the tent `light` has to
// give way to the stand-in smoothly. False where none of them has a surface like it.
bool velk_probe_indirect(ivec2 coord, vec3 pos, vec3 n, vec3 r, out vec3 light, out vec3 along, out float match,
                         out float sure)
{
    light = vec3(0.0);
    along = vec3(0.0);
    match = 0.0;
    sure = 0.0;
    if (pc.spare1 == 0xFFFFFFFFu) return false;
    const float kProbe = 16.0;
    uint across = (pc.width + 15u) / 16u;
    uint down = (pc.height + 15u) / 16u;
    // A probe sits at the middle pixel of its square, whose centre is 8.5 pixels in.
    vec2 at = (vec2(coord) + 0.5 - (kProbe * 0.5 + 0.5)) / kProbe;
    ivec2 centre = ivec2(floor(at + 0.5));
    float total = 0.0;
    float spread = 0.0;
    for (int k = 0; k < 9; ++k) {
        ivec2 p = centre + ivec2(k % 3 - 1, k / 3 - 1);
        // Off the grid there is no probe, and none is counted twice for it.
        if (p.x < 0 || p.y < 0 || p.x >= int(across) || p.y >= int(down)) continue;
        vec2 d = abs(at - vec2(p));
        float tent = max(0.0, 1.0 - d.x / 1.5) * max(0.0, 1.0 - d.y / 1.5);
        // Every probe the tent reaches counts toward how much could have matched, with a surface
        // or without one.
        spread += tent;
        uint w = pc.spare1 + (uint(p.y) * across + uint(p.x)) * VELK_PROBE_WORDS;
        if (uintBitsToFloat(velk_light.data[w + VELK_PROBE_FRAMES]) <= 0.0) continue;
        vec3 pn = velk_probe_normal(w);
        vec3 ppos = velk_probe_position(w);
        float facing = pow(max(dot(pn, n), 0.0), 4.0);
        float plane = exp(-abs(dot(pn, pos - ppos)) / (0.02 * length(pos) + 1e-3));
        float weight = tent * facing * plane + 1e-6 * tent;
        VelkProbeLight probe = velk_probe_read(w);
        light += weight * velk_probe_eval(probe, pn, n);
        along += weight * velk_probe_eval(probe, pn, r);
        total += weight;
    }
    if (total <= 1e-5) return false;
    light /= total;
    along /= total;
    // How much of what the tent reached matched.
    match = clamp(total / max(spread, 1e-6), 0.0, 1.0);
    sure = smoothstep(0.0, 1e-2, total);
    return true;
}

#ifdef VELK_LIGHT_CODES
// For a VELK_LIGHT_READ pixel, at word `at` of its probe block (VELK_PROBE_READ_WORDS): the
// probes velk_probe_indirect reads, each one's weight and the luminance of its light from `n`.
// Built only while VELK_LIGHT_READ names pixels (VELK_LIGHT_CODES).
void velk_probe_indirect_read(ivec2 coord, vec3 pos, vec3 n, uint at)
{
    velk_light.data[at] = VELK_GLOBALS.present_counter;
    const float kProbe = 16.0;
    uint across = (pc.width + 15u) / 16u;
    uint down = (pc.height + 15u) / 16u;
    vec2 place = (vec2(coord) + 0.5 - (kProbe * 0.5 + 0.5)) / kProbe;
    ivec2 centre = ivec2(floor(place + 0.5));
    for (int k = 0; k < 9; ++k) {
        ivec2 p = centre + ivec2(k % 3 - 1, k / 3 - 1);
        uint index = VELK_LIGHT_NONE;
        float weight = 0.0;
        float lum = 0.0;
        if (pc.spare1 != 0xFFFFFFFFu && p.x >= 0 && p.y >= 0 && p.x < int(across) && p.y < int(down)) {
            index = uint(p.y) * across + uint(p.x);
            uint w = pc.spare1 + index * VELK_PROBE_WORDS;
            if (uintBitsToFloat(velk_light.data[w + VELK_PROBE_FRAMES]) > 0.0) {
                vec2 d = abs(place - vec2(p));
                float tent = max(0.0, 1.0 - d.x / 1.5) * max(0.0, 1.0 - d.y / 1.5);
                vec3 pn = velk_probe_normal(w);
                vec3 ppos = velk_probe_position(w);
                float facing = pow(max(dot(pn, n), 0.0), 4.0);
                float plane = exp(-abs(dot(pn, pos - ppos)) / (0.02 * length(pos) + 1e-3));
                weight = tent * facing * plane + 1e-6 * tent;
                lum = dot(velk_probe_eval(velk_probe_read(w), pn, n), vec3(0.2126, 0.7152, 0.0722));
            }
        }
        velk_light.data[at + 1u + uint(k)] = index;
        velk_light.data[at + 10u + uint(k)] = floatBitsToUint(weight);
        velk_light.data[at + 19u + uint(k)] = floatBitsToUint(lum);
    }
}
#endif

// Lights each pixel: each light's diffuse light and highlight, shadowed by the points of light
// on the cut (pc.spare3 the pool, pc.spare4 and pc.spare2 the pixel ids' word and width,
// pc.spare5 kLightPixels' bits; VELK_LIGHTING_DIRECT_RAYS: spare3 VELK_LIGHT_NONE, spare4 the probes'
// cells, spare2 the direct rays' counts), unshadowed until they are traced; indirect light from the
// screen probes (velk_probe_indirect), or the environment; reflections from the environment;
// area lights in closed form; emission. Writes the finished image.
void main()
{
    ivec2 coord = ivec2(gl_GlobalInvocationID.xy);
    if (coord.x >= int(pc.width) || coord.y >= int(pc.height)) return;
    // While VELK_LIGHT_READ names pixels, the pool's debug block (VELK_POOL_DEBUG), else none: the
    // frame the lighting ran in (VELK_DEBUG_READ_STAMP), which the next frame's sweep copies with
    // this frame's counts.
    uint light_debug = pc.spare3 != VELK_LIGHT_NONE ? velk_light.data[pc.spare3 + VELK_POOL_DEBUG] : VELK_LIGHT_NONE;
    if (coord.x == 0 && coord.y == 0 && light_debug != VELK_LIGHT_NONE) {
        velk_light.data[light_debug + VELK_DEBUG_READ_STAMP] = VELK_GLOBALS.present_counter;
    }

    vec2 uv = (vec2(coord) + 0.5) / vec2(float(pc.width), float(pc.height));
    vec4 albedo = velk_texture(pc.albedo_tex_id, uv);
    vec4 normal_and_error = velk_texture(pc.normal_tex_id, uv);
    vec3 world_n = normal_and_error.xyz;
    vec4 position = velk_texture(pc.worldpos_tex_id, uv);
    vec3 world_pos = position.xyz;
    vec4 mat = velk_texture(pc.material_tex_id, uv);

    // No surface: the environment along the view ray.
    if (dot(world_n, world_n) < 1e-6) {
        vec2 ndc = uv * 2.0 - 1.0;
        mat4 inv_vp = VELK_GLOBALS.inverse_view_projection;
        vec4 near_h = inv_vp * vec4(ndc, 1.0, 1.0);
        vec4 far_h = inv_vp * vec4(ndc, 0.0, 1.0);
        vec3 rd = normalize(far_h.xyz / far_h.w - near_h.xyz / near_h.w);
        imageStore(gStorageImagesF16[nonuniformEXT(pc.output_image_id)], coord, vec4(env_miss_color(rd), 1.0));
        return;
    }

    // Added to the lit colour, before tonemapping, so that bloom can pick up bright emitters.
    vec4 emissive_and_transmission = velk_texture(pc.emissive_tex_id, uv);
    vec3 emissive = emissive_and_transmission.rgb;
    // Of its diffuse light, the share a thin sheet passes to its other side (MaterialEval::transmission).
    float transmission = emissive_and_transmission.a;

    // LightingMode encoded in mat.b (0 = Unlit, 1 = Standard, ...).
    uint lighting_mode = uint(mat.b * 255.0 + 0.5);
    float metallic = clamp(mat.r, 0.0, 1.0);
    float roughness = clamp(mat.g, 0.04, 1.0);
    // A stand-in for what is too small to draw (velk_stand_in_flatness) reflects as roughly as
    // what it stands for faces every way: not as a smooth face seen edge on.
    float stand_in = velk_stand_in_unpack(mat.a);
    if (stand_in >= 0.0) roughness = mix(1.0, roughness, stand_in);

    vec3 color = albedo.rgb;
    if (lighting_mode != 0u) {
        vec3 N = normalize(world_n);
        vec3 V = normalize(-world_pos);
        float NdotV = max(dot(N, V), 0.0);
        // A dielectric's reflectance (velk_specular_f0), its square root at normal incidence and
        // its grazing one (the resolve's RESOLVE_SPECULAR, here pc.spare6); a metal's its colour.
        vec4 specular = velk_texture(pc.spare6, uv);
        vec3 F0 = mix(specular.rgb * specular.rgb, albedo.rgb, metallic);
        float F90 = mix(specular.a, 1.0, metallic);

        // The lights its points of light keep and what of each gets through; before its points
        // are traced, every light, unshadowed.
        uint point_lights[VELK_LIGHT_SLOTS];
        float point_through[VELK_LIGHT_SLOTS];
        bool points = false;
        uint radiance = VELK_LIGHT_NONE;
        uint radiance_dir = VELK_LIGHT_NONE;
#if defined(VELK_LIGHT_CODES) || defined(VELK_LIGHT_MAPS)
        g_light_codes_first = VELK_LIGHT_NONE;
        g_light_pending_slots = 0u;
#endif
#if defined(VELK_LIGHTING_SKIP_DIRECT) || defined(VELK_LIGHTING_SKIP_POINTS)
        for (uint k = 0u; k < VELK_LIGHT_SLOTS; ++k) {
            point_lights[k] = VELK_LIGHT_NONE;
            point_through[k] = 0.0;
        }
#ifdef VELK_LIGHTING_SKIP_POINTS
        // In place of the points' slots: the scene's first lights, all of each getting through, so
        // that the lights are evaluated as the points' slots have them, without reading the points.
        for (uint k = 0u; k < VELK_LIGHT_SLOTS && k < pc.light_count; ++k) {
            point_lights[k] = k;
            point_through[k] = 1.0;
        }
        points = true;
#endif
        if (false) {
#else
        if (pc.spare3 != VELK_LIGHT_NONE) {
#endif
            points = velk_light_direct(pc.spare3, velk_pixel_ids(pc.spare4, pc.spare2, coord),
                                       velk_pixel_weights(pc.spare4, pc.spare2, coord), world_pos, position.w,
                                       uintBitsToFloat(pc.spare5), point_lights, point_through, radiance, radiance_dir);
        }
#ifdef VELK_LIGHTING_DIRECT_RAYS
        // VELK_DIRECT_RAYS=1 (debug): the pixel's diffuse light and highlight as the filter found
        // them (direct_filter.glsl, its history's first word plus one in pc.mode, 0 for none), in
        // place of its lights, what the points keep, the soft shadows and the maps; with no
        // estimate, its lights unshadowed. The points are not read (pc.spare3 is VELK_LIGHT_NONE).
        bool direct_estimate = false;
        vec3 direct_diffuse = vec3(0.0);
        vec3 direct_highlight = vec3(0.0);
        if (pc.mode != 0u) {
            uint at = pc.mode - 1u + (uint(coord.y) * pc.width + uint(coord.x)) * VELK_DIRECT_PIXEL_WORDS;
            direct_estimate = velk_direct_estimated(velk_light.data[at + 3u]);
            direct_diffuse = velk_rgb9e5(velk_light.data[at]);
            direct_highlight = velk_rgb9e5(velk_light.data[at + 1u]);
            if (!direct_estimate) points = false;
        }
#else
        // The soft shadows (their first word plus one in pc.cam_pos.w's bits, 0 for none): what of
        // each light their softening spread over its penumbra, in place of what the points keep,
        // and the slots they set, which a moving light's map below need not be read for.
        uint shadow_base = floatBitsToUint(pc.cam_pos.w);
        uint softened = points && shadow_base != 0u ? velk_shadow_apply(shadow_base - 1u, coord, point_lights, point_through) : 0u;
#endif
#if defined(VELK_LIGHT_MAPS) && !defined(VELK_LIGHTING_SKIP_MAPS) && !defined(VELK_LIGHTING_DIRECT_RAYS)
        // A moving light's shadow map in place of its points: while it moves, then where its
        // points have not traced it yet; not where the soft shadows already spread what the maps
        // found over its penumbra.
        for (uint k = 0u; k < VELK_LIGHT_SLOTS && points; ++k) {
            uint i = point_lights[k];
            if (i == VELK_LIGHT_NONE || i >= pc.light_count) continue;
            uint map = velk_light_map_of(i);
            if (map == VELK_LIGHT_NONE) continue;
            // A slot the soft shadows set needs nothing more, unless its map is being given back,
            // which counts the pixels still pending below.
            bool releasing = (map & VELK_LIGHT_MAP_STATE_MASK) == VELK_LIGHT_MAP_RELEASING;
            if ((softened & (1u << k)) != 0u && !releasing) continue;
            // Out of its reach (range, cone), what gets through counts for nothing: no map read.
            if (velk_light_strength(velk_light_at(pc.lights_base + i), world_pos) <= 0.0) continue;
            uint s = velk_light_codes_slot(i);
            bool pending = s < VELK_LIGHT_SLOTS && (g_light_pending_slots & (1u << s)) != 0u;
            if (!velk_light_map_used(map, pending)) continue;
            if (pending) velk_light_map_count_pending(map);
            if ((softened & (1u << k)) != 0u) continue;
            uint code;
            float mapped = velk_light_map_through(i, map, world_pos, N, code);
            if (mapped >= 0.0) point_through[k] = mapped;
        }
#endif
        // Counted, for the log: a lit pixel whose light is not traced yet.
        if (!points && pc.spare3 != VELK_LIGHT_NONE) atomicAdd(velk_light.data[pc.spare3 + VELK_POOL_UNTRACED_PIXELS], 1u);
#ifdef VELK_LIGHT_RECEIVERS
        // VELK_LIGHT_RECEIVERS (debug): the pixel by what it read and its receiver's size on screen.
        if (pc.spare3 != VELK_LIGHT_NONE && light_debug != VELK_LIGHT_NONE) {
            uint bucket = g_receiver_px < 0.0 ? 3u : g_receiver_px < 8.0 ? 0u : g_receiver_px < 32.0 ? 1u : 2u;
            uint source = points ? min(g_receiver_source, 3u) : 0u;
            atomicAdd(velk_light.data[light_debug + VELK_DEBUG_RECEIVERS + source * VELK_RECEIVERS_BUCKETS + bucket], 1u);
        }
#endif
#ifdef VELK_LIGHT_CODES
        // For the log, while VELK_LIGHT_READ is set: this pixel's lights that bring it light and
        // whose points have not traced them yet, or a change made stale; before its points are
        // traced, every light that brings it light. Added to the debug block's PENDING.
        if (light_debug != VELK_LIGHT_NONE) {
            uint pending = 0u;
            if (points) {
                for (uint k = 0u; k < VELK_LIGHT_SLOTS; ++k) {
                    uint i = point_lights[k];
                    if (i == VELK_LIGHT_NONE || i >= pc.light_count) continue;
                    if (velk_light_strength(velk_light_at(pc.lights_base + i), world_pos) <= 0.0) continue;
                    uint s = velk_light_codes_slot(i);
                    if (s < VELK_LIGHT_SLOTS && (g_light_pending_slots & (1u << s)) != 0u) ++pending;
                }
            } else {
                uint count = min(pc.light_count, 2048u);
                for (uint i = 0u; i < count; ++i) {
                    if (velk_light_strength(velk_light_at(pc.lights_base + i), world_pos) > 0.0) ++pending;
                }
            }
            if (pending != 0u) atomicAdd(velk_light.data[light_debug + VELK_DEBUG_PENDING], pending);
        }
#endif

        vec3 direct;
        vec3 highlights;
        vec3 area_irr;
        vec3 area_spec;
#ifdef VELK_LIGHTING_SKIP_DIRECT
        direct = vec3(0.0);
        highlights = vec3(0.0);
        area_irr = vec3(0.0);
        area_spec = vec3(0.0);
#else
#ifdef VELK_LIGHTING_DIRECT_RAYS
        if (direct_estimate) {
            direct = direct_diffuse;
            highlights = direct_highlight;
            area_irr = vec3(0.0);
            area_spec = vec3(0.0);
        } else
#endif
        velk_surface_lights(points, point_lights, point_through, world_pos, N, V, F0, F90, roughness, stand_in, transmission, direct,
                            highlights, area_irr, area_spec);
#endif
#if defined(VELK_LIGHT_MAPS) && !defined(VELK_LIGHTING_SKIP_MAPS) && !defined(VELK_LIGHTING_DIRECT_RAYS)
        // A moving light the pixel's record does not keep (it came into reach as it moved, or its
        // slots are full): by its map alone.
        uint map_lights = points ? velk_light_map_lights() : 0u;
        for (uint m = 0u; m < map_lights; ++m) {
            uint i = velk_light_map_light(m);
            if (i >= pc.light_count) continue;
            bool kept = false;
            for (uint k = 0u; k < VELK_LIGHT_SLOTS; ++k) kept = kept || point_lights[k] == i;
            if (kept) continue;
            // Out of its reach (range, cone), it brings nothing: no map read.
            if (velk_light_strength(velk_light_at(pc.lights_base + i), world_pos) <= 0.0) continue;
            uint map = velk_light_map_of(i);
            if (!velk_light_map_used(map, true)) continue;
            uint code;
            float through = velk_light_map_through(i, map, world_pos, N, code);
            if (through < 0.0) continue;
            velk_surface_light(i, through, world_pos, N, V, F0, F90, roughness, stand_in, transmission, direct, highlights, area_irr,
                               area_spec);
        }
#endif

        // Env lighting: single-sample approximation. Diffuse reads along N with a deep LOD
        // so it reads roughly the irradiance average; specular reads the mirror reflection
        // with LOD scaled by roughness as a cheap GGX-prefilter stand-in.
#ifdef VELK_LIGHTING_SKIP_ENV
        float env_max_lod = 0.0;
        vec3 env_diffuse = vec3(0.0);
        vec3 env_specular = vec3(0.0);
#else
        float env_max_lod = float(textureQueryLevels(velk_textures[nonuniformEXT(pc.env_texture_id)])) - 1.0;
        vec3 env_diffuse = env_miss_color_lod(N, env_max_lod);
        vec3 env_specular = env_miss_color_lod(reflect(-V, N), roughness * env_max_lod);
#endif

        // Light from other surfaces and the sky: the screen probes around it, as far as they are
        // sure, and for the rest what its record keeps of its pixels' indirect light, or the
        // environment where it keeps none. The same probes seen along the reflection stand in for a
        // rough reflection, shadowed as the environment is not, as far as they matched the surface.
        vec3 indirect;
        vec3 probe_specular;
        float match;
        float sure;
#ifdef VELK_LIGHTING_SKIP_PROBES
        indirect = vec3(0.0);
        probe_specular = vec3(0.0);
        match = 0.0;
        sure = 0.0;
        bool probed = false;
#else
        bool probed = velk_probe_indirect(coord, world_pos, N, reflect(-V, N), indirect, probe_specular, match, sure);
#endif
        // A pixel in 16 each frame, a 4 by 4 pattern that moves every frame, that the probes are
        // sure of keeps its record's indirect light (below).
        bool keeps = probed && sure >= 1.0 && radiance != VELK_LIGHT_NONE
                  && ((uint(coord.x) & 3u) | ((uint(coord.y) & 3u) << 2u)) == (VELK_GLOBALS.present_counter * 7u & 15u);
        // Pixels of this dispatch write the kept value as others read it: each access is one
        // atomic word, so that a reader takes a whole old or new value. Only the pixels that use
        // it read it, as one record can cover the screen and its word is then read by them all.
        uint kept = VELK_LIGHT_NONE;
        if (radiance != VELK_LIGHT_NONE && (keeps || !probed || sure < 1.0)) {
            kept = atomicOr(velk_light.data[radiance], 0u);
        }
#ifdef VELK_NO_INDIRECT_STAND_IN
        if (!probed) indirect = env_diffuse;
#elif defined(VELK_LIGHTING_DIRECT_RAYS)
        // VELK_DIRECT_RAYS=1: where the probes are not sure, the probes' cell at the place and the
        // way it faces (velk_cell_light_at, the table at pc.spare4, VELK_LIGHT_NONE for none), a
        // dark one as dark; else the environment. Nothing is kept back for others. One pixel in 16
        // counts itself and whether a cell stood in, into this frame's slot of the direct rays'
        // counts (pc.spare2, words 14 and 15), which the log scales up.
        if (!probed || sure < 1.0) {
            uint cell = pc.spare4 != VELK_LIGHT_NONE ? velk_cell_light_at(pc.spare4, world_pos, N) : 0xFFFFFFFFu;
            vec3 stand_in_light = cell != 0xFFFFFFFFu
                                ? velk_probe_eval(velk_probe_read(cell + VELK_CELL_LIGHT), velk_cell_normal(cell), N)
                                : env_diffuse;
            indirect = probed ? mix(stand_in_light, indirect, sure) : stand_in_light;
            if (pc.spare2 != VELK_LIGHT_NONE && (uint(coord.x) & 3u) == 0u && (uint(coord.y) & 3u) == 0u) {
                uint slot = pc.spare2 + (VELK_GLOBALS.present_counter % 8u) * 16u;
                atomicAdd(velk_debug.data[slot + 14u], 1u);
                if (cell != 0xFFFFFFFFu) atomicAdd(velk_debug.data[slot + 15u], 1u);
            }
        }
#else
        if (!probed || sure < 1.0) {
            vec3 stand_in = kept != VELK_LIGHT_NONE ? velk_rgb9e5(kept) : env_diffuse;
            indirect = probed ? mix(stand_in, indirect, sure) : stand_in;
        }
#endif
        if (probed) env_specular = mix(env_specular, probe_specular, clamp(match * 4.0, 0.0, 1.0));
        // Traced reflections (reflect_resolve_src, pc.spare0) where the surface is smooth enough
        // for them, fading into the rough reflection toward the roughness they stop at.
        if (pc.spare0 != VELK_LIGHT_NONE) {
            vec4 traced = texelFetch(velk_textures[nonuniformEXT(pc.spare0)], coord, 0);
            if (traced.a > 0.0) env_specular = mix(env_specular, traced.rgb, 1.0 - smoothstep(0.21, 0.3, roughness));
        }
        // A shading normal turned from the camera (a sheet's normal bent off its plane, or a normal
        // map at a silhouette) shows no reflection: past grazing, the environment's fades out as
        // it turns further away, rather than staying at its grazing strength. A normal facing the
        // camera at all keeps all of it.
        vec3 F_env = fresnel_schlick_roughness(NdotV, F0, F90, roughness) * smoothstep(-0.2, 0.0, dot(N, V));

        if (keeps) {
            // Its record's indirect light, for rays that hit it off screen (velk_probe_hit_indirect)
            // and for its pixels the probes are not sure of: the first as it is, then a little of
            // each; and the way it faces, likewise, not made of unit length again, so that a
            // record seen facing many ways keeps a short one. Only pixels the probes are sure of
            // keep it, so that it is not made of itself. Pixels of one record race; any of them
            // will do.
            bool first = kept == VELK_LIGHT_NONE;
            atomicExchange(velk_light.data[radiance],
                           velk_pack_rgb9e5(first ? indirect : mix(velk_rgb9e5(kept), indirect, 0.125)));
            if (radiance_dir != VELK_LIGHT_NONE) {
                vec3 way = first ? N : mix(unpackSnorm4x8(velk_light.data[radiance_dir]).xyz, N, 0.125);
                velk_light.data[radiance_dir] = packSnorm4x8(vec4(way, 0.0));
            }
        }

        // A thin sheet passing light through: that share of its diffuse light from its other side.
#ifdef VELK_LIGHTING_SKIP_TRANSMISSION
        if (false) {
#else
        if (transmission > 0.0) {
#endif
            vec3 back;
            vec3 back_specular;
            float back_match;
            float back_sure;
            // The record keeps its seen side's light, so the other side's stand-in is the
            // environment.
            vec3 back_env = env_miss_color_lod(-N, env_max_lod);
            bool back_probed = velk_probe_indirect(coord, world_pos, -N, reflect(-V, -N), back, back_specular, back_match, back_sure);
            back = back_probed ? mix(back_env, back, back_sure) : back_env;
            indirect = mix(indirect, back, transmission);
        }

        color = albedo.rgb * (1.0 - metallic) * (direct + indirect + area_irr) + highlights + F_env * env_specular
              + area_spec;
        // VELK_LIGHTING_TERM: one term alone, to tell what shows something from the rest.
#if defined(VELK_LIGHTING_TERM_DIRECT)
        color = albedo.rgb * (1.0 - metallic) * direct;
#elif defined(VELK_LIGHTING_TERM_INDIRECT)
        color = albedo.rgb * (1.0 - metallic) * indirect;
#elif defined(VELK_LIGHTING_TERM_REFLECT)
        color = highlights + F_env * env_specular + area_spec;
#endif

        // At VELK_LIGHT_READ's pixels, its terms for the log (VELK_DEBUG_READ_TERMS).
        if (light_debug != VELK_LIGHT_NONE) {
            uint here = uint(coord.x) | (uint(coord.y) << 16u);
            for (uint k = 0u; k < 4u; ++k) {
                if (velk_light.data[light_debug + VELK_DEBUG_READ_PIXELS + k] != here) continue;
                uint at = light_debug + VELK_DEBUG_READ_TERMS + k * VELK_LIGHT_READ_WORDS;
                vec3 terms[7] = vec3[7](albedo.rgb, direct, indirect, env_diffuse, highlights + F_env * env_specular + area_spec,
                                        area_irr, color);
                for (uint t = 0u; t < 7u; ++t) {
                    for (uint c = 0u; c < 3u; ++c) velk_light.data[at + t * 3u + c] = floatBitsToUint(terms[t][c]);
                }
                velk_light.data[at + VELK_LIGHT_READ_METALLIC] = floatBitsToUint(metallic);
                velk_light.data[at + VELK_LIGHT_READ_FLAGS] = (points ? 1u : 0u) | (probed ? 2u : 0u)
                    | (VELK_GLOBALS.present_counter << 8u);
                velk_light.data[at + VELK_LIGHT_READ_MATCH] = floatBitsToUint(match);
#ifdef VELK_LIGHT_CODES
                velk_probe_indirect_read(coord, world_pos, N, light_debug + VELK_DEBUG_PROBE_READS + k * VELK_PROBE_READ_WORDS);
#endif
                uint explain[VELK_LIGHT_EXPLAIN_WORDS];
                velk_light_explain(pc.spare3, velk_pixel_ids(pc.spare4, pc.spare2, coord), velk_pixel_weights(pc.spare4, pc.spare2, coord),
                                   world_pos, position.w, explain);
                for (uint e = 0u; e < VELK_LIGHT_EXPLAIN_WORDS; ++e) {
                    velk_light.data[at + VELK_LIGHT_READ_EXPLAIN + e] = explain[e];
                }
                uint first_light = points ? point_lights[0] : VELK_LIGHT_NONE;
                float n_dot_l = 0.0;
                if (first_light != VELK_LIGHT_NONE) {
                    // Toward the light: along its direction for a sun, toward its position for any other.
                    Light first = velk_light_at(pc.lights_base + first_light);
                    vec3 to_light = first.flags.x == 0u ? -first.direction.xyz : first.position.xyz - world_pos;
                    n_dot_l = dot(N, normalize(to_light));
                }
                velk_light.data[at + VELK_LIGHT_READ_FIRST_LIGHT] = first_light;
                velk_light.data[at + VELK_LIGHT_READ_FIRST_LIGHT + 1u] = floatBitsToUint(points ? point_through[0] : -1.0);
                velk_light.data[at + VELK_LIGHT_READ_FIRST_LIGHT + 2u] = floatBitsToUint(n_dot_l);
                velk_light.data[at + VELK_LIGHT_READ_FIRST_LIGHT + 3u] = velk_pixel_ids(pc.spare4, pc.spare2, coord).x;
                for (uint c = 0u; c < 3u; ++c) velk_light.data[at + VELK_LIGHT_READ_HIGHLIGHTS + c] = floatBitsToUint(highlights[c]);
                for (uint c = 0u; c < 3u; ++c) velk_light.data[at + VELK_LIGHT_READ_NORMAL + c] = floatBitsToUint(N[c]);
                uvec2 read_ids = velk_pixel_ids(pc.spare4, pc.spare2, coord);
                VelkDrawData read_draw = velk_draw_data.data[velk_ids_draw(read_ids)];
                uint read_record = velk_ids_record(read_draw, read_ids);
                uint read_entry = read_record == VELK_NO_RECORD ? VELK_LIGHT_NONE : velk_culling.data[read_record + VELK_RECORD_ENTRY];
                float read_across = -1.0;
                if (read_entry != VELK_LIGHT_NONE && read_entry != VELK_CUT_QUAD) {
                    // As the light claim measures it (velk_light_claim).
                    uint cluster = velk_culling.data[read_entry + VELK_CLUSTER_ENTRY_TABLE]
                                 + velk_culling.data[read_record + VELK_RECORD_CLUSTER] * VELK_LOD_CLUSTER_WORDS;
                    ElementInstance read_inst = velk_instances.data[read_draw.instances_base + velk_ids_slot(read_draw, read_ids)];
                    mat4 world = velk_sized_world(read_inst.world_matrix, read_inst.offset.xyz, read_inst.size.xyz);
                    float scale = max(max(length(world[0].xyz), length(world[1].xyz)), length(world[2].xyz));
                    vec3 own = vec3(uintBitsToFloat(velk_culling.data[cluster + VELK_LOD_CLUSTER_OWN_SPHERE]),
                                    uintBitsToFloat(velk_culling.data[cluster + VELK_LOD_CLUSTER_OWN_SPHERE + 1u]),
                                    uintBitsToFloat(velk_culling.data[cluster + VELK_LOD_CLUSTER_OWN_SPHERE + 2u]));
                    float radius = uintBitsToFloat(velk_culling.data[cluster + VELK_LOD_CLUSTER_OWN_SPHERE + 3u]) * scale;
                    mat4 rvp = VELK_GLOBALS.view_projection;
                    float pixels_per_unit = length(vec3(rvp[0][1], rvp[1][1], rvp[2][1])) * VELK_GLOBALS.viewport.y * 0.5;
                    float away = length(mat3(world) * own + (world[3].xyz - VELK_GLOBALS.cam_pos.xyz));
                    read_across = 2.0 * radius * pixels_per_unit / max(away, 1e-3);
                }
                velk_light.data[at + VELK_LIGHT_READ_RECORD] = read_record;
                velk_light.data[at + VELK_LIGHT_READ_RECORD + 1u] = read_entry;
                velk_light.data[at + VELK_LIGHT_READ_RECORD + 2u] = floatBitsToUint(read_across);
                velk_light.data[at + VELK_LIGHT_READ_RECORD + 3u] = velk_light.data[pc.spare3 + VELK_POOL_SEARCHED];
            }
        }
    }

    imageStore(gStorageImagesF16[nonuniformEXT(pc.output_image_id)], coord, vec4(color + emissive, albedo.a));
}
