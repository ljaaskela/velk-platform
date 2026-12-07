VELK_VARYINGS_IN

VELK_FRAG_OUT(frag_color)
#velk_include VELK_TRACE_FRAGMENT_GLSL
#if defined(VELK_TRANSPARENT_DIRECT_RAYS) && defined(VELK_DIRECT_RAY_COUNTS) && defined(VELK_FRAGMENT_STORES)
#velk_include VELK_ARENA_DEBUG_GLSL
#endif

void main()
{
    VelkDrawData d = velk_draw_data.data[pc.draw_base];
    GlobalData globals = velk_globals.data[d.globals_base];
    EvalContext ctx;
    ctx.material_base = d.material_base;
    ctx.texture_id  = d.texture_id;
    ctx.shape_param = v_shape_param;
    ctx.uv          = v_local_uv;
    ctx.uv1         = v_uv1;
    ctx.base        = v_color;
    ctx.ray_dir     = normalize(v_rel_pos);
    ctx.normal      = v_world_normal;
    ctx.hit_pos     = v_rel_pos + globals.cam_pos.xyz;
    ctx.rel_pos     = v_rel_pos;
    ctx.tangent     = v_world_tangent;

    MaterialEval e = <%EVAL_FN%>(ctx);
    if (e.color.a < <%DISCARD%>) discard;

    // An unlit material's alpha is its opacity as it stands, its colour as it is.
    float opacity = e.color.a;
    vec3 color = e.color.rgb;
    if (e.lighting_mode == VELK_LIGHTING_STANDARD) {
        vec3 N = normalize(length(e.normal) > 0.0 ? e.normal : v_world_normal);
        // Seen from both sides: the side it shows is the one toward the camera, of its plane as
        // drawn, as the deferred resolve has it.
        bool two_sided = (d.flags & VELK_DRAW_DOUBLE_SIDED) != 0u;
        if (two_sided) {
            vec3 plane = cross(dFdx(v_rel_pos), dFdy(v_rel_pos));
            if (dot(v_world_normal, plane) * dot(-v_rel_pos, plane) < 0.0) N = -N;
        }
        // Only a thin sheet seen from both sides passes light through.
        float transmission = two_sided ? clamp(e.transmission, 0.0, 1.0) : 0.0;
        vec3 V = normalize(-v_rel_pos);
        float NdotV = max(dot(N, V), 0.0);
        float fresnel = 0.04 + 0.96 * pow(1.0 - NdotV, 5.0);
        opacity = e.color.a + fresnel * (1.0 - e.color.a);
        float metallic = clamp(e.metallic, 0.0, 1.0);
        float roughness = clamp(e.roughness, 0.04, 1.0);
        float F90;
        vec3 F0 = velk_specular_f0(e.color.rgb, metallic, e.specular_color_factor, e.specular_factor, F90);

        // With VELK_TRANSPARENT_DIRECT_RAYS, evaluate all lights in the cell and trace at most 1
        // shadow ray for the single strongest light (noise-free, since transparent fragments have
        // no temporal denoiser); a helper invocation casts no rays. Without, every light unshadowed.
        vec3 direct = vec3(0.0);
        vec3 highlights = vec3(0.0);
        vec3 area_irr = vec3(0.0);
        vec3 area_spec = vec3(0.0);
#ifdef VELK_TRANSPARENT_DIRECT_RAYS
        uint point_lights[VELK_LIGHT_SLOTS];
        velk_light_slots_at(v_rel_pos, point_lights);
        uint best_light = VELK_LIGHT_NONE;
        float best_lum = 0.0;
        vec3 best_d = vec3(0.0), best_s = vec3(0.0), best_ad = vec3(0.0), best_as = vec3(0.0);
        for (uint k = 0u; k < VELK_LIGHT_SLOTS; ++k) {
            uint li = point_lights[k];
            if (li == VELK_LIGHT_NONE) continue;
            vec3 ld = vec3(0.0), ls = vec3(0.0), lad = vec3(0.0), las = vec3(0.0);
            velk_surface_light(li, 1.0, v_rel_pos, N, V, F0, F90, roughness, -1.0, transmission, ld, ls, lad, las);
            float lum = dot(ld + ls + lad + las, vec3(0.2126, 0.7152, 0.0722));
            direct += ld;
            highlights += ls;
            area_irr += lad;
            area_spec += las;
            if (lum > best_lum) {
                best_lum = lum;
                best_light = li;
                best_d = ld; best_s = ls; best_ad = lad; best_as = las;
            }
        }
        if (best_light != VELK_LIGHT_NONE && !gl_HelperInvocation) {
            Light light = velk_light_at(pc.lights_base + best_light);
            float dist;
            vec3 way = velk_light_centre_way(light, v_rel_pos, dist);
            float lift = velk_point_lift(v_rel_pos);
            float blocked = velk_points_blocked(v_rel_pos, N, lift, transmission > 0.0, way, dist);
            if (blocked > 0.0) {
                direct -= best_d * blocked;
                highlights -= best_s * blocked;
                area_irr -= best_ad * blocked;
                area_spec -= best_as * blocked;
            }
        }
#if defined(VELK_DIRECT_RAY_COUNTS) && defined(VELK_FRAGMENT_STORES)
        // One pixel in 16 counts its rays and itself into this frame's slot of the direct rays'
        // counts (pc.ray_counts is the slot's first word). The log scales them up.
        if (pc.ray_counts != VELK_LIGHT_NONE && !gl_HelperInvocation && (uint(gl_FragCoord.x) & 3u) == 0u
            && (uint(gl_FragCoord.y) & 3u) == 0u) {
            atomicAdd(velk_debug.data[pc.ray_counts + VELK_DIRECT_TRANSPARENT_RAYS], g_rays);
            atomicAdd(velk_debug.data[pc.ray_counts + VELK_DIRECT_TRANSPARENT_FRAGMENTS], 1u);
        }
#endif
#else
        uint point_lights[VELK_LIGHT_SLOTS];
        float point_through[VELK_LIGHT_SLOTS];
        velk_surface_lights(false, point_lights, point_through, v_rel_pos, N, V, F0, F90, roughness, -1.0, transmission, direct,
                            highlights, area_irr, area_spec);
#endif

        float env_max_lod = float(textureQueryLevels(velk_textures[nonuniformEXT(pc.env_texture_id)])) - 1.0;
        vec3 env_specular = env_miss_color_lod(reflect(-V, N), roughness * env_max_lod);
        // The light other surfaces give it: the probes' cell at the place and the way it faces, a
        // dark one as dark; else the environment around its normal.
        vec3 indirect = env_miss_color_lod(N, env_max_lod);
#ifdef VELK_TRANSPARENT_DIRECT_RAYS
        if (pc.probe_cells != VELK_LIGHT_NONE) {
            uint cell = velk_cell_light_at(pc.probe_cells, v_rel_pos, N);
            if (cell != 0xFFFFFFFFu) indirect = velk_probe_eval(velk_probe_read(cell + VELK_CELL_LIGHT), velk_cell_normal(cell), N);
        }
#endif
        indirect *= velk_gtao_multi_bounce(clamp(e.occlusion, 0.0, 1.0), e.color.rgb);
        // A thin sheet passing light through: that share of its diffuse light from its other side.
        if (transmission > 0.0) indirect = mix(indirect, env_miss_color_lod(-N, env_max_lod), transmission);
        // As the deferred lighting's: analytical GGX split-sum DFG + multi-scattering.
        float spec_occ = velk_specular_occlusion(NdotV, clamp(e.occlusion, 0.0, 1.0), roughness);
        vec3 F_env = velk_env_brdf(F0, F90, roughness, NdotV) * spec_occ * smoothstep(-0.2, 0.0, dot(N, V));
        color = e.color.rgb * (1.0 - metallic) * (direct + indirect + area_irr) + highlights + F_env * env_specular
              + area_spec;
    }
    frag_color = vec4(color + e.emissive, opacity);
    // The culling's trace, at its pixel: drawn over what is there, with this opacity.
    velk_trace_fragment_note(6u, pc.draw_base, 0u, floatBitsToUint(opacity));
}
