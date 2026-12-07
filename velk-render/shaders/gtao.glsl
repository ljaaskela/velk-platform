// Short-range horizon-based GTAO + bent normal (Jimenez et al. 2016).
// Complements the 16x16 screen probes by capturing sub-probe crevices, contact
// occlusion, and normal-map self-shadowing without double-darkening macro corners.
//
// Push constants (RtPushC via rt_compute_prelude.glsl):
//   pc.extras.x = gtao_raw output storage image (RGBA8: xyz = bent normal [0,1], w = ao)
//   pc.extras.y = width | (height << 16)
//   pc.extras.z = GBuffer WorldPos texture id (camera-relative world position)
//   pc.extras.w = GBuffer Normal texture id (world-space normal)

const float kGtaoPi = 3.14159265359;
const float kGtaoHalfPi = 1.57079632679;
const int kGtaoSlices = 2;
const int kGtaoSteps = 4;
const float kGtaoWorldRadius = 0.45;
const float kGtaoMinPx = 2.5;
const float kGtaoMaxPx = 20.0;

float velk_gtao_ign(vec2 p)
{
    return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

float velk_gtao_slice_integral(float h1, float h2, float n)
{
    float s = sin(n);
    float c = cos(n);
    float a = -cos(2.0 * h1 - n) + c + 2.0 * h1 * s;
    float b = -cos(2.0 * h2 - n) + c + 2.0 * h2 * s;
    return 0.25 * (a + b);
}

void main()
{
    uint width = pc.extras.y & 0xFFFFu;
    uint height = pc.extras.y >> 16u;
    ivec2 coord = ivec2(gl_GlobalInvocationID.xy);
    if (coord.x >= int(width) || coord.y >= int(height)) return;

    vec3 n_raw = texelFetch(velk_textures[nonuniformEXT(pc.extras.w)], coord, 0).xyz;
    if (dot(n_raw, n_raw) < 1e-6) {
        imageStore(gStorageImages[nonuniformEXT(pc.extras.x)], coord, vec4(0.5, 0.5, 1.0, 1.0));
        return;
    }

    vec3 N = normalize(n_raw);
    vec3 P = texelFetch(velk_textures[nonuniformEXT(pc.extras.z)], coord, 0).xyz;
    float dist = length(P);
    if (dist < 1e-4) {
        imageStore(gStorageImages[nonuniformEXT(pc.extras.x)], coord, vec4(N * 0.5 + 0.5, 1.0));
        return;
    }
    vec3 V = -P / dist;

    GlobalData g = VELK_GLOBALS;
    mat4 vp = g.view_projection;
    float pixels_per_unit = length(vec3(vp[0][1], vp[1][1], vp[2][1])) * float(height) * 0.5;
    float px_radius = clamp(kGtaoWorldRadius * pixels_per_unit / max(dist, 0.1), kGtaoMinPx, kGtaoMaxPx);
    float eff_world_radius = px_radius * dist / max(pixels_per_unit, 1e-6);
    float falloff_start = eff_world_radius * 0.45;
    float falloff_inv = 1.0 / max(eff_world_radius * 1.15, 1e-4);

    // Local screen-space x/y axes in world space at this pixel.
    vec2 dims = vec2(float(width), float(height));
    vec2 ndc = (vec2(coord) + 0.5) / dims * 2.0 - 1.0;
    mat4 inv_vp = g.inverse_view_projection;
    vec4 p_c = inv_vp * vec4(ndc, 0.5, 1.0);
    vec4 p_x = inv_vp * vec4(ndc + vec2(2.0 / dims.x, 0.0), 0.5, 1.0);
    vec4 p_y = inv_vp * vec4(ndc + vec2(0.0, 2.0 / dims.y), 0.5, 1.0);
    vec3 c0 = p_c.xyz / p_c.w;
    vec3 cam_r = normalize(p_x.xyz / p_x.w - c0);
    vec3 cam_u = normalize(p_y.xyz / p_y.w - c0);

    float noise_dir = velk_gtao_ign(vec2(coord));
    float noise_step = fract(dot(vec2(coord), vec2(0.7548776662, 0.5698402910)));

    float ao_num = 0.0;
    float ao_den = 0.0;
    vec3 bent_sum = vec3(0.0);
    ivec2 max_coord = ivec2(int(width) - 1, int(height) - 1);

    for (int s = 0; s < kGtaoSlices; ++s) {
        float phi = (float(s) + noise_dir) * (kGtaoPi / float(kGtaoSlices));
        vec2 omega = vec2(cos(phi), sin(phi));

        vec3 dir_w = omega.x * cam_r + omega.y * cam_u;
        vec3 ortho_dir = dir_w - dot(dir_w, V) * V;
        float ortho_len = length(ortho_dir);
        if (ortho_len < 1e-5) continue;
        ortho_dir /= ortho_len;

        vec3 axis = cross(V, ortho_dir);
        vec3 proj_n = N - axis * dot(N, axis);
        float proj_n_len = length(proj_n);
        if (proj_n_len < 1e-4) continue;

        float cos_n = clamp(dot(proj_n, V) / proj_n_len, -1.0, 1.0);
        float sign_n = dot(proj_n, ortho_dir) >= 0.0 ? 1.0 : -1.0;
        float n_angle = clamp(sign_n * acos(cos_n), -kGtaoHalfPi + 1e-3, kGtaoHalfPi - 1e-3);

        // Initialize horizons to the tangent plane of N (no occlusion).
        float max_cos_neg = -1.0;
        float max_cos_pos = -1.0;

        for (int side = -1; side <= 1; side += 2) {
            vec2 step_dir = omega * float(side);
            float max_c = -1.0;
            for (int k = 0; k < kGtaoSteps; ++k) {
                float u = (float(k) + noise_step) / float(kGtaoSteps);
                float r_px = max(1.0, u * u * px_radius);
                ivec2 sc = clamp(ivec2(round(vec2(coord) + step_dir * r_px)), ivec2(0), max_coord);
                if (sc == coord) continue;

                vec3 qn = texelFetch(velk_textures[nonuniformEXT(pc.extras.w)], sc, 0).xyz;
                if (dot(qn, qn) < 1e-6) continue;

                vec3 Q = texelFetch(velk_textures[nonuniformEXT(pc.extras.z)], sc, 0).xyz;
                vec3 diff = Q - P;
                float len = length(diff);
                if (len < 1e-4) continue;

                float h_cos = dot(diff, V) / len;
                // Distance falloff so far background geometry does not create halos.
                float t = clamp((len - falloff_start) * falloff_inv, 0.0, 1.0);
                h_cos = mix(h_cos, -1.0, t * t);
                max_c = max(max_c, h_cos);
            }
            if (side < 0) max_cos_neg = max_c;
            else max_cos_pos = max_c;
        }

        float h1 = n_angle + max(-acos(clamp(max_cos_neg, -1.0, 1.0)) - n_angle, -kGtaoHalfPi);
        float h2 = n_angle + min( acos(clamp(max_cos_pos, -1.0, 1.0)) - n_angle,  kGtaoHalfPi);

        float slice_vis = max(velk_gtao_slice_integral(h1, h2, n_angle), 0.0);
        float unoccluded = max(velk_gtao_slice_integral(n_angle - kGtaoHalfPi, n_angle + kGtaoHalfPi, n_angle), 1e-4);

        ao_num += proj_n_len * slice_vis;
        ao_den += proj_n_len * unoccluded;

        float bent_angle = 0.5 * (h1 + h2);
        vec3 slice_bent = cos(bent_angle) * V + sin(bent_angle) * ortho_dir;
        bent_sum += (proj_n_len * slice_vis) * slice_bent + (axis * dot(N, axis)) * slice_vis;
    }

    float ao = ao_den > 1e-4 ? clamp(ao_num / ao_den, 0.0, 1.0) : 1.0;
    vec3 bent_n = dot(bent_sum, bent_sum) > 1e-6 ? normalize(bent_sum) : N;
    // Keep bent normal in the hemisphere of N.
    if (dot(bent_n, N) < 0.0) bent_n = N;

    imageStore(gStorageImages[nonuniformEXT(pc.extras.x)], coord, vec4(bent_n * 0.5 + 0.5, ao));
}
