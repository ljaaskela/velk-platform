// 3x3 bilateral filter for short-range GTAO + bent normals.
//
// Push constants (RtPushC via rt_compute_prelude.glsl):
//   pc.extras.x = gtao_raw input texture id
//   pc.extras.y = width | (height << 16)
//   pc.extras.z = GBuffer WorldPos texture id
//   pc.extras.w = GBuffer Normal texture id
//   pc.more.x   = gtao_out storage image id (RGBA8)

void main()
{
    uint width = pc.extras.y & 0xFFFFu;
    uint height = pc.extras.y >> 16u;
    ivec2 coord = ivec2(gl_GlobalInvocationID.xy);
    if (coord.x >= int(width) || coord.y >= int(height)) return;

    vec3 n_raw = texelFetch(velk_textures[nonuniformEXT(pc.extras.w)], coord, 0).xyz;
    if (dot(n_raw, n_raw) < 1e-6) {
        imageStore(gStorageImages[nonuniformEXT(pc.more.x)], coord, vec4(0.5, 0.5, 1.0, 1.0));
        return;
    }

    vec3 N = normalize(n_raw);
    vec3 P = texelFetch(velk_textures[nonuniformEXT(pc.extras.z)], coord, 0).xyz;
    float plane_scale = 1.0 / (0.02 * length(P) + 1e-3);
    ivec2 max_coord = ivec2(int(width) - 1, int(height) - 1);

    float ao_sum = 0.0;
    vec3 bent_sum = vec3(0.0);
    float weight_sum = 0.0;

    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            ivec2 q = clamp(coord + ivec2(dx, dy), ivec2(0), max_coord);
            vec3 qn_raw = texelFetch(velk_textures[nonuniformEXT(pc.extras.w)], q, 0).xyz;
            if (dot(qn_raw, qn_raw) < 1e-6) continue;
            vec3 qn = normalize(qn_raw);
            vec3 qp = texelFetch(velk_textures[nonuniformEXT(pc.extras.z)], q, 0).xyz;

            float spatial = (dx == 0 && dy == 0) ? 1.0 : (dx == 0 || dy == 0) ? 0.5 : 0.25;
            float facing = pow(max(dot(qn, N), 0.0), 8.0);
            float plane = exp(-abs(dot(N, qp - P)) * plane_scale);
            float w = spatial * facing * plane;
            if (w <= 1e-4) continue;

            vec4 s = texelFetch(velk_textures[nonuniformEXT(pc.extras.x)], q, 0);
            ao_sum += w * s.a;
            bent_sum += w * (s.rgb * 2.0 - 1.0);
            weight_sum += w;
        }
    }

    if (weight_sum <= 1e-4) {
        vec4 s = texelFetch(velk_textures[nonuniformEXT(pc.extras.x)], coord, 0);
        imageStore(gStorageImages[nonuniformEXT(pc.more.x)], coord, s);
        return;
    }

    float ao = clamp(ao_sum / weight_sum, 0.0, 1.0);
    vec3 bent_n = dot(bent_sum, bent_sum) > 1e-6 ? normalize(bent_sum) : N;
    imageStore(gStorageImages[nonuniformEXT(pc.more.x)], coord, vec4(bent_n * 0.5 + 0.5, ao));
}
