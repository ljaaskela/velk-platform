#velk_include VELK_LIGHT_POOL_GLSL
#velk_include VELK_LIGHT_SLOTS_GLSL
#velk_include VELK_PROBE_GLSL
// The probes' cells, the indirect light where the screen probes are not sure.
#velk_include VELK_PROBE_CELL_GLSL
#ifdef VELK_DIRECT_RAY_COUNTS
#velk_include VELK_ARENA_DEBUG_GLSL
#endif
#velk_include VELK_SURFACE_LIGHTS_GLSL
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
bool velk_probe_indirect(ivec2 coord, vec3 pos, vec3 n, vec3 eval_n, vec3 r, out vec3 light, out vec3 along, out float match,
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
        light += weight * velk_probe_eval(probe, pn, eval_n);
        along += weight * velk_probe_eval(probe, pn, r);
        total += weight;
    }
    if (total <= 1e-5) return false;
    light /= total;
    along /= total;
    // How much of what the tent reached matched.
    match = clamp(total / max(spread, 1e-6), 0.0, 1.0);
    sure = smoothstep(0.0, 0.12, total);
    return true;
}

#ifdef VELK_PROBE_READS
// For a VELK_LIGHT_READ pixel, at word `at` of its probe block (VELK_PROBE_READ_WORDS): the
// probes velk_probe_indirect reads, each one's weight and the luminance of its light from `n`.
// Built only while VELK_LIGHT_READ names pixels.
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

// Lights each pixel: its diffuse light and highlight as the direct light's filter found them
// (direct_filter.glsl, its history's first word plus one in pc.mode, 0 for none), else its lights
// unshadowed; indirect light from the screen probes (velk_probe_indirect), where they are not
// sure the probes' cell at the place (the table at pc.spare4), else the environment; reflections
// from the environment and the traced reflections (pc.spare0); area lights in closed form;
// emission. Writes the finished image. With VELK_PROBE_READS, pc.spare3 is the probes' counts
// (VELK_PROBE_COUNTS); with VELK_DIRECT_RAY_COUNTS, pc.spare2 the direct rays' counts.
void main()
{
    ivec2 coord = ivec2(gl_GlobalInvocationID.xy);
    if (coord.x >= int(pc.width) || coord.y >= int(pc.height)) return;

    vec2 uv = (vec2(coord) + 0.5) / vec2(float(pc.width), float(pc.height));
    vec4 albedo = velk_texture(pc.albedo_tex_id, uv);
    vec3 world_n = velk_gbuffer_normal(pc.normal_tex_id, coord);
    vec3 world_pos = velk_gbuffer_pos(pc.worldpos_tex_id, coord, pc.width, pc.height);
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
        // Evaluate exact per-pixel unshadowed direct lighting so normal-map NdotL and GGX
        // highlights stay full-resolution, then modulate by the filtered shadow visibility ratios.
        uint no_lights[VELK_LIGHT_SLOTS];
        float no_through[VELK_LIGHT_SLOTS];
        for (uint k = 0u; k < VELK_LIGHT_SLOTS; ++k) {
            no_lights[k] = VELK_LIGHT_NONE;
            no_through[k] = 0.0;
        }
        velk_surface_lights(false, no_lights, no_through, world_pos, N, V, F0, F90, roughness, stand_in, transmission, direct,
                            highlights, area_irr, area_spec);
        if (pc.mode != 0u) {
            uint at = pc.mode - 1u + (uint(coord.y) * pc.width + uint(coord.x)) * VELK_DIRECT_PIXEL_WORDS;
            if (velk_direct_estimated(velk_light.data[at + 3u])) {
                vec3 diff_vis = velk_rgb9e5(velk_light.data[at]);
                vec3 spec_vis = velk_rgb9e5(velk_light.data[at + 1u]);
                direct = (direct + area_irr) * diff_vis;
                highlights *= spec_vis;
                area_spec *= spec_vis;
                area_irr = vec3(0.0);
            }
        }
#endif

        // Short-range GTAO + bent normal (deferred.gtao, pc.spare5; VELK_LIGHT_NONE when off),
        // combined with per-material baked occlusion (Albedo.a).
        float gtao_ao = 1.0;
        vec3 bent_n = N;
        if (pc.spare5 != VELK_LIGHT_NONE) {
            vec4 gtao = texelFetch(velk_textures[nonuniformEXT(pc.spare5)], coord, 0);
            gtao_ao = gtao.a;
            vec3 bn = gtao.rgb * 2.0 - 1.0;
            if (dot(bn, bn) > 1e-4) bent_n = normalize(bn);
        }
        float ao = gtao_ao * albedo.a;

        // Env lighting: single-sample approximation. Diffuse reads along bent_n with a deep LOD
        // so it reads roughly the irradiance average; specular reads the mirror reflection
        // with LOD scaled by roughness as a cheap GGX-prefilter stand-in.
#ifdef VELK_LIGHTING_SKIP_ENV
        float env_max_lod = 0.0;
        vec3 env_diffuse = vec3(0.0);
        vec3 env_specular = vec3(0.0);
#else
        float env_max_lod = float(textureQueryLevels(velk_textures[nonuniformEXT(pc.env_texture_id)])) - 1.0;
        vec3 env_diffuse = env_miss_color_lod(bent_n, env_max_lod);
        vec3 env_specular = env_miss_color_lod(reflect(-V, N), roughness * env_max_lod);
#endif

        // Light from other surfaces and the sky: the screen probes around it, as far as they are
        // sure, and for the rest the probes' cell at its place and the way it faces, or the
        // environment where there is none. The same probes seen along the reflection stand in for
        // a rough reflection, shadowed as the environment is not, as far as they matched the
        // surface.
#ifdef VELK_LIGHTING_SKIP_INDIRECT
        vec3 indirect = vec3(0.0);
#else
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
        bool probed = velk_probe_indirect(coord, world_pos, N, bent_n, reflect(-V, N), indirect, probe_specular, match, sure);
#endif
#ifdef VELK_NO_INDIRECT_STAND_IN
        if (!probed) indirect = env_diffuse;
#else
        // Where the probes are not sure, the probes' cell at the place and the way it faces
        // (velk_cell_light_at, the table at pc.spare4, VELK_LIGHT_NONE for none), a dark one as
        // dark; else the environment.
        if (!probed || sure < 1.0) {
            uint cell = pc.spare4 != VELK_LIGHT_NONE ? velk_cell_light_at(pc.spare4, world_pos, N) : 0xFFFFFFFFu;
            vec3 stand_in_light = cell != 0xFFFFFFFFu
                                ? velk_probe_eval(velk_probe_read(cell + VELK_CELL_LIGHT), velk_cell_normal(cell), bent_n)
                                : env_diffuse;
            indirect = probed ? mix(stand_in_light, indirect, sure) : stand_in_light;
#ifdef VELK_DIRECT_RAY_COUNTS
            // One pixel in 16 counts itself and whether a cell stood in, into this frame's slot of
            // the direct rays' counts (pc.spare2 is the slot's first word). The log scales them up.
            if (pc.spare2 != VELK_LIGHT_NONE && (uint(coord.x) & 3u) == 0u && (uint(coord.y) & 3u) == 0u) {
                atomicAdd(velk_debug.data[pc.spare2 + VELK_DIRECT_STAND_INS], 1u);
                if (cell != 0xFFFFFFFFu) atomicAdd(velk_debug.data[pc.spare2 + VELK_DIRECT_STAND_IN_CELLS], 1u);
            }
#endif
        }
#endif
        indirect *= velk_gtao_multi_bounce(ao, albedo.rgb);
#ifndef VELK_LIGHTING_SKIP_PROBE_REFLECTIONS
        if (probed) env_specular = mix(env_specular, probe_specular, clamp(match * 4.0, 0.0, 1.0));
#endif
#endif
        // Traced reflections (reflect_resolve_src, pc.spare0) where the surface is smooth enough
        // for them, fading into the rough reflection toward the roughness they stop at.
        if (pc.spare0 != VELK_LIGHT_NONE) {
            vec4 traced = texelFetch(velk_textures[nonuniformEXT(pc.spare0)], coord, 0);
            if (traced.a > 0.0) env_specular = mix(env_specular, traced.rgb, 1.0 - smoothstep(0.45, 0.6, roughness));
        }
        // Analytical GGX split-sum DFG + multi-scattering + specular occlusion; a shading normal
        // turned past grazing fades its reflection out.
        float spec_occ = velk_specular_occlusion(NdotV, ao, roughness);
        vec3 F_env = velk_env_brdf(F0, F90, roughness, NdotV) * spec_occ * smoothstep(-0.2, 0.0, dot(N, V));

        // A thin sheet passing light through: that share of its diffuse light from its other side.
#if defined(VELK_LIGHTING_SKIP_TRANSMISSION) || defined(VELK_LIGHTING_SKIP_INDIRECT)
        if (false) {
#else
        if (transmission > 0.0) {
#endif
            vec3 back;
            vec3 back_specular;
            float back_match;
            float back_sure;
            // The other side's stand-in uses the world-space probe cell (matching the front side),
            // falling back to the environment only where no cell exists.
            uint back_cell = pc.spare4 != VELK_LIGHT_NONE ? velk_cell_light_at(pc.spare4, world_pos, -N) : 0xFFFFFFFFu;
            vec3 back_stand_in = back_cell != 0xFFFFFFFFu
                               ? velk_probe_eval(velk_probe_read(back_cell + VELK_CELL_LIGHT), velk_cell_normal(back_cell), -N)
                               : env_miss_color_lod(-N, env_max_lod);
            bool back_probed = velk_probe_indirect(coord, world_pos, -N, -N, reflect(-V, -N), back, back_specular, back_match, back_sure);
            back = back_probed ? mix(back_stand_in, back, back_sure) : back_stand_in;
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
#elif defined(VELK_LIGHTING_TERM_AO)
        color = vec3(ao);
#endif

#ifdef VELK_PROBE_READS
        // At VELK_LIGHT_READ's pixels, the probes it reads (VELK_DEBUG_PROBE_READS).
        uint light_debug = pc.spare3 != VELK_LIGHT_NONE ? velk_light.data[pc.spare3 + VELK_PROBE_COUNT_DEBUG] : VELK_LIGHT_NONE;
        if (light_debug != VELK_LIGHT_NONE) {
            uint here = uint(coord.x) | (uint(coord.y) << 16u);
            for (uint k = 0u; k < 4u; ++k) {
                if (velk_light.data[light_debug + VELK_DEBUG_READ_PIXELS + k] != here) continue;
                velk_probe_indirect_read(coord, world_pos, N, light_debug + VELK_DEBUG_PROBE_READS + k * VELK_PROBE_READ_WORDS);
            }
        }
#endif
    }

    vec3 lit_out = color + emissive;
    // Optional analytic exponential height fog + aerial perspective (driven by IEnvironment).
    uint fog_bits = floatBitsToUint(pc.cam_pos.w);
    if (fog_bits != 0u) {
        vec2 fog_p = unpackHalf2x16(fog_bits) * 0.001;
        float fog_density = fog_p.x;
        float fog_falloff = fog_p.y;
        float dist = length(world_pos);
        // Up is -y in Velk world space.
        float h0 = -pc.cam_pos.y;
        float h1 = -(pc.cam_pos.y + world_pos.y);
        float dh = h1 - h0;
        float optical_depth;
        if (fog_falloff > 1e-6 && abs(fog_falloff * dh) > 1e-4) {
            optical_depth = fog_density * dist * (exp(-fog_falloff * h0) - exp(-fog_falloff * h1)) / (fog_falloff * dh);
        } else {
            optical_depth = fog_density * dist * exp(-fog_falloff * 0.5 * (h0 + h1));
        }
        float transmittance = exp(-max(optical_depth, 0.0));
        vec3 rd = world_pos / max(dist, 1e-5);
        float max_lod = pc.env_texture_id != 0u
            ? float(textureQueryLevels(velk_textures[nonuniformEXT(pc.env_texture_id)])) - 1.0
            : 0.0;
        // Sample blurred horizon/sky along the view ray so distant ridges blend seamlessly into the sky.
        vec3 fog_col = env_miss_color_lod(vec3(rd.x, min(rd.y, -0.02), rd.z), max_lod * 0.45);
        lit_out = mix(fog_col, lit_out, transmittance);
    }

    imageStore(gStorageImagesF16[nonuniformEXT(pc.output_image_id)], coord, vec4(lit_out, 1.0));
}
