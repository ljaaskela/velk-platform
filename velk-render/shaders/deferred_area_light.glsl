// Analytic area-light shading. The clamped-cosine integral over the emitter's
// spherical polygon, evaluated in closed form: no samples, no noise, nothing
// for the denoiser to resolve. Validated against Monte Carlo in
// design-notes/spike_analytic/analytic.cpp before being written here.

// One edge's contribution to the vector form factor.
vec3 velk_ff_edge(vec3 a, vec3 b)
{
    float c = clamp(dot(a, b), -1.0, 1.0);
    vec3  e = cross(a, b);
    float el = length(e);
    return (el > 1e-8) ? e * (acos(c) / el) : vec3(0.0);
}

// Adds vertex `v` to the polygon being clipped (velk_quad_form_factor): the edge from the vertex
// before it to its share of the form factor's z, as a direction.
void velk_ff_emit(vec3 v, inout vec3 first, inout vec3 prev, inout int count, inout float fz)
{
    vec3 d = normalize(v);
    if (count == 0) first = d;
    else fz += velk_ff_edge(prev, d).z;
    prev = d;
    ++count;
}

// Of the edge from `a` to `b`, what is at or above z == 0: `a` when it is, and where the edge
// crosses z == 0 when it does, added as velk_ff_emit adds them.
void velk_ff_clip_edge(vec3 a, vec3 b, inout vec3 first, inout vec3 prev, inout int count, inout float fz)
{
    bool a_in = a.z >= 0.0;
    if (a_in) velk_ff_emit(a, first, prev, count, fz);
    if (a_in != (b.z >= 0.0)) velk_ff_emit(mix(a, b, a.z / (a.z - b.z)), first, prev, count, fz);
}

// The z of the vector form factor of the quad with corners `c0` to `c3`, clipped to z >= 0, and in
// `count` how many vertices the clipped polygon has. The plane goes through the origin, so
// clipping a chord and clipping its great-circle arc give the same directions. Each vertex is
// added as clipping finds it, so that no polygon is kept in an array (which would be scratch).
float velk_quad_form_factor(vec3 c0, vec3 c1, vec3 c2, vec3 c3, out int count)
{
    vec3 first = vec3(0.0);
    vec3 prev = vec3(0.0);
    float fz = 0.0;
    count = 0;
    velk_ff_clip_edge(c0, c1, first, prev, count, fz);
    velk_ff_clip_edge(c1, c2, first, prev, count, fz);
    velk_ff_clip_edge(c2, c3, first, prev, count, fz);
    velk_ff_clip_edge(c3, c0, first, prev, count, fz);
    // The closing edge, from the last vertex back to the first.
    if (count >= 2) fz += velk_ff_edge(prev, first).z;
    return fz;
}


// Inverse of the LTC transform for (roughness, N.V), from the fitted table.
// The table stores M as (m00, m02, m11, m20) with m22 == 1, and M has no
// coupling between y and the xz plane, so the inverse is closed-form rather
// than a general 3x3 solve. Returned unnormalised: the polygon integral
// normalises its vertices as directions, so any uniform scale on M cancels.
mat3 velk_ltc_minv(float roughness, float ndotv)
{
    // Table axes match the generator: x = roughness, y = sqrt(1 - N.V), which
    // spends resolution near grazing where the lobe changes fastest.
    vec2 uv = vec2(clamp(roughness, 0.0, 1.0), sqrt(clamp(1.0 - ndotv, 0.0, 1.0)));
    vec4 t = velk_texture(pc.ltc_matrix_id, uv);
    float a = t.x, b = t.y, c = t.z, d = t.w;
    float k = a - b * d;
    if (abs(k) < 1e-6) k = (k < 0.0) ? -1e-6 : 1e-6;
    // Columns, GLSL-style: mat3(col0, col1, col2).
    return mat3(vec3(1.0, 0.0, -d),
                vec3(0.0, k / max(c, 1e-6), 0.0),
                vec3(-b, 0.0, a));
}

// Diffuse irradiance (.x) and the LTC specular integral (.y) from a square area light at
// `world_pos`, with nothing in the way. What blocks it comes from the points of light, as for
// any light.
vec2 velk_area_irradiance(Light light, vec3 world_pos, vec3 N, vec3 V, float roughness)
{
    // Shading frame with N as +Z and the view in the +XZ half-plane. The
    // diffuse integral only reads .z so it does not care about the rotation
    // about N, while LTC requires exactly this frame - so one frame serves
    // both and every polygon is built once.
    vec3 nt = V - N * dot(V, N);
    nt = (dot(nt, nt) > 1e-12) ? normalize(nt)
                              : ((abs(N.y) < 0.9) ? normalize(cross(vec3(0.0, 1.0, 0.0), N))
                                                  : normalize(cross(vec3(1.0, 0.0, 0.0), N)));
    vec3 nb = cross(N, nt);

    vec3 ln = normalize(light.direction.xyz);
    vec3 lt = (abs(ln.y) < 0.9) ? normalize(cross(vec3(0.0, 1.0, 0.0), ln))
                                : normalize(cross(vec3(1.0, 0.0, 0.0), ln));
    vec3 lb = cross(ln, lt);
    float hs = max(light.params.w, 1e-4);

    vec3 ctr = light.position.xyz - world_pos;
    vec3 ea = lt * hs;
    vec3 eb = lb * hs;

    // The corners in the shading frame, unclipped: the specular polygon is transformed from these
    // and clipped in its own space, since the horizon that matters there is the transformed one.
    mat3 to_frame = transpose(mat3(nt, nb, N));
    vec3 c0 = to_frame * (ctr - ea - eb);
    vec3 c1 = to_frame * (ctr + ea - eb);
    vec3 c2 = to_frame * (ctr + ea + eb);
    vec3 c3 = to_frame * (ctr - ea + eb);

    int ln_count;
    float f_max = abs(velk_quad_form_factor(c0, c1, c2, c3, ln_count));
    if (ln_count < 3) return vec2(0.0);

    // Specular: the same emitter through the LTC transform. A zero table id
    // means the fit is unavailable, and the light stays diffuse-only rather
    // than losing its highlight to a black or garbage lookup.
    float s_max = 0.0;
    if (pc.ltc_matrix_id != 0u) {
        mat3 minv = velk_ltc_minv(roughness, clamp(dot(N, V), 0.0, 1.0));
        int ls_count;
        float s = velk_quad_form_factor(minv * c0, minv * c1, minv * c2, minv * c3, ls_count);
        if (ls_count >= 3) s_max = abs(s);
    }

    return vec2(f_max, s_max) / (2.0 * 3.14159265);
}
