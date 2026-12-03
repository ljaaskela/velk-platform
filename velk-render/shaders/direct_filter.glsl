#velk_include VELK_LIGHT_POOL_GLSL
#velk_include VELK_DIRECT_LIGHT_GLSL
// VELK_DIRECT_RAYS=1 (debug): the direct light of each pixel, from the blocks' samples
// (direct_rays.glsl), a thread a pixel. The diffuse light: the mean of the samples around whose
// receiver is on a surface like the pixel's; the highlight: of those, the ones whose receiver
// also faces within about 10° of it and has its roughness and reflectance; each blended into what
// the pixel's surface had last frame, where it was on screen on the same surface. The blocks'
// words from pc.spare0, this frame's history from pc.spare1, the last frame's from pc.mode,
// VELK_LIGHT_NONE for none (VELK_DIRECT_LIGHT_GLSL). pc.spare6 is the specular attachment, as
// the lighting reads it.

void main()
{
    uint width = pc.width;
    uint height = pc.height;
    ivec2 coord = ivec2(gl_GlobalInvocationID.xy);
    if (coord.x >= int(width) || coord.y >= int(height)) return;
    uint out_word = pc.spare1 + (uint(coord.y) * width + uint(coord.x)) * VELK_DIRECT_PIXEL_WORDS;

    vec3 n3 = texelFetch(velk_textures[nonuniformEXT(pc.normal_tex_id)], coord, 0).xyz;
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
    vec3 p = texelFetch(velk_textures[nonuniformEXT(pc.worldpos_tex_id)], coord, 0).xyz;
    vec3 N = normalize(n3);
    float dist = length(p);
    float metallic = clamp(mat.r, 0.0, 1.0);
    float roughness = clamp(mat.g, 0.04, 1.0);
    float stand_in = velk_stand_in_unpack(mat.a);
    if (stand_in >= 0.0) roughness = mix(1.0, roughness, stand_in);
    vec4 albedo = texelFetch(velk_textures[nonuniformEXT(pc.albedo_tex_id)], coord, 0);
    vec4 specular = texelFetch(velk_textures[nonuniformEXT(pc.spare6)], coord, 0);
    float f0 = dot(mix(specular.rgb * specular.rgb, albedo.rgb, metallic), vec3(0.2126, 0.7152, 0.0722));
    GlobalData g = VELK_GLOBALS;

    // What the pixel's surface had last frame, where it was on screen then and its history kept
    // the same surface: as far from the camera within 5%, facing the same way within about 25°.
    vec3 before_diffuse = vec3(0.0);
    vec3 before_specular = vec3(0.0);
    bool before = false;
    uint age = 0u;
    if (pc.mode != VELK_LIGHT_NONE) {
        vec3 then_p = p + g.cam_moved;
        vec4 clip = g.prev_view_projection * vec4(then_p, 1.0);
        if (clip.w > 1e-5) {
            vec2 at = (clip.xy / clip.w * 0.5 + 0.5) * vec2(float(width), float(height));
            if (all(greaterThanEqual(at, vec2(0.0))) && at.x < float(width) && at.y < float(height)) {
                uint was = pc.mode + (uint(at.y) * width + uint(at.x)) * VELK_DIRECT_PIXEL_WORDS;
                uint surface = velk_light.data[was + 3u];
                float then_dist = uintBitsToFloat(velk_light.data[was + 2u]);
                if (velk_direct_estimated(surface) && then_dist > 0.0 && abs(then_dist - length(then_p)) < 0.05 * then_dist
                    && dot(velk_direct_normal(surface), N) > 0.9) {
                    before_diffuse = velk_rgb9e5(velk_light.data[was]);
                    before_specular = velk_rgb9e5(velk_light.data[was + 1u]);
                    before = true;
                    age = velk_direct_age(surface);
                }
            }
        }
    }

    // The blocks around: 3 by 3 with a history, 5 by 5 without.
    uvec2 blocks = (uvec2(width, height) + 3u) / 4u;
    ivec2 own = coord / 4;
    int reach = before ? 1 : 2;
    vec3 diffuse_sum = vec3(0.0);
    vec3 specular_sum = vec3(0.0);
    float diffuse_count = 0.0;
    float specular_count = 0.0;
    for (int dy = -reach; dy <= reach; ++dy) {
        for (int dx = -reach; dx <= reach; ++dx) {
            ivec2 b = own + ivec2(dx, dy);
            if (b.x < 0 || b.y < 0 || b.x >= int(blocks.x) || b.y >= int(blocks.y)) continue;
            uint word = pc.spare0 + (uint(b.y) * blocks.x + uint(b.x)) * VELK_DIRECT_BLOCK_WORDS;
            uint flags = velk_light.data[word + 2u];
            if ((flags & VELK_DIRECT_SAMPLED) == 0u) continue;
            ivec2 q = velk_direct_receiver(uvec2(b), velk_direct_block_hash(uvec2(b), blocks.x), width, height);
            // On a surface like the pixel's, as the soft shadows take a pixel (velk_sun_alike).
            vec3 nq = normalize(texelFetch(velk_textures[nonuniformEXT(pc.normal_tex_id)], q, 0).xyz);
            vec3 pq = texelFetch(velk_textures[nonuniformEXT(pc.worldpos_tex_id)], q, 0).xyz;
            if (dot(nq, N) < 0.7 || abs(dot(N, pq - p)) >= 0.05 * length(pq - p) + 0.002 * dist) continue;
            diffuse_sum += velk_rgb9e5(velk_light.data[word]);
            diffuse_count += 1.0;
            if (dot(nq, N) > 0.985 && abs(velk_direct_block_roughness(flags) - roughness) < 0.1
                && abs(velk_direct_block_f0(flags) - f0) < 0.05) {
                specular_sum += velk_rgb9e5(velk_light.data[word + 1u]);
                specular_count += 1.0;
            }
        }
    }

    // Blended in at 1 / (age + 1), then 1 / VELK_DIRECT_AGE_MAX. A highlight with no sample
    // alike enough takes the diffuse samples' surfaces' highlights.
    if (specular_count == 0.0 && diffuse_count > 0.0) {
        specular_sum = vec3(0.0);
        for (int dy = -reach; dy <= reach; ++dy) {
            for (int dx = -reach; dx <= reach; ++dx) {
                ivec2 b = own + ivec2(dx, dy);
                if (b.x < 0 || b.y < 0 || b.x >= int(blocks.x) || b.y >= int(blocks.y)) continue;
                uint word = pc.spare0 + (uint(b.y) * blocks.x + uint(b.x)) * VELK_DIRECT_BLOCK_WORDS;
                if ((velk_light.data[word + 2u] & VELK_DIRECT_SAMPLED) == 0u) continue;
                ivec2 q = velk_direct_receiver(uvec2(b), velk_direct_block_hash(uvec2(b), blocks.x), width, height);
                vec3 nq = normalize(texelFetch(velk_textures[nonuniformEXT(pc.normal_tex_id)], q, 0).xyz);
                vec3 pq = texelFetch(velk_textures[nonuniformEXT(pc.worldpos_tex_id)], q, 0).xyz;
                if (dot(nq, N) < 0.7 || abs(dot(N, pq - p)) >= 0.05 * length(pq - p) + 0.002 * dist) continue;
                specular_sum += velk_rgb9e5(velk_light.data[word + 1u]);
                specular_count += 1.0;
            }
        }
    }
    vec3 diffuse = before_diffuse;
    vec3 highlight = before_specular;
    bool estimate = before;
    if (diffuse_count > 0.0) {
        float blend = before ? 1.0 / float(min(age + 1u, VELK_DIRECT_AGE_MAX)) : 1.0;
        diffuse = mix(before_diffuse, diffuse_sum / diffuse_count, blend);
        highlight = mix(before_specular, specular_sum / specular_count, blend);
        age = min(age + 1u, VELK_DIRECT_AGE_MAX);
        estimate = true;
    }

    velk_light.data[out_word] = velk_pack_rgb9e5(diffuse);
    velk_light.data[out_word + 1u] = velk_pack_rgb9e5(highlight);
    velk_light.data[out_word + 2u] = floatBitsToUint(dist);
    velk_light.data[out_word + 3u] = velk_direct_surface(N, age, estimate);
}
