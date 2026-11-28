// Half of each side of a square area light facing `facing`, `half_size` across from its
// middle: the same axes velk_area_irradiance uses.
void velk_area_axes(vec3 facing, float half_size, out vec3 a, out vec3 b)
{
    vec3 ln = normalize(facing);
    vec3 lt = abs(ln.y) < 0.9 ? normalize(cross(vec3(0.0, 1.0, 0.0), ln)) : normalize(cross(vec3(1.0, 0.0, 0.0), ln));
    a = lt * half_size;
    b = cross(ln, lt) * half_size;
}

// An edge from corner `u` to corner `v` (relative to the surface) of a polygon's share of the
// integral velk_area_diffuse sums.
vec3 velk_area_edge(vec3 u, vec3 v)
{
    u = normalize(u);
    v = normalize(v);
    vec3 e = cross(u, v);
    float el = length(e);
    return el > 1e-8 ? e * (acos(clamp(dot(u, v), -1.0, 1.0)) / el) : vec3(0.0);
}

// Of the square's edge from `u` to `v`, what is above the horizon of a surface facing `N`, added to
// `f`; `above` set when `u` is above it, and where the square goes below it (`exit_at`) and comes
// back (`entry_at`), which the horizon's edge joins.
void velk_area_clip_edge(vec3 N, vec3 u, vec3 v, inout vec3 f, inout bool above, inout vec3 exit_at, inout vec3 entry_at)
{
    float du = dot(N, u);
    float dv = dot(N, v);
    if (du >= 0.0) above = true;
    if (du >= 0.0 && dv >= 0.0) {
        f += velk_area_edge(u, v);
    } else if (du >= 0.0) {
        exit_at = mix(u, v, du / (du - dv));
        f += velk_area_edge(u, exit_at);
    } else if (dv >= 0.0) {
        entry_at = mix(u, v, du / (du - dv));
        f += velk_area_edge(entry_at, v);
    }
}

// The diffuse light reaching a surface at `pos` facing `N` from a square area light with
// nothing in the way, as a factor on the light's colour times intensity: on the same scale as
// a point light's N.L, as velk_area_irradiance's diffuse is used. Only what is above the surface's
// horizon counts: the square clipped there, each edge's share added as it is found, so that no
// corner is kept in an array (which would be scratch memory).
float velk_area_diffuse(vec3 middle, vec3 facing, float half_size, vec3 pos, vec3 N)
{
    vec3 a;
    vec3 b;
    velk_area_axes(facing, half_size, a, b);
    vec3 c = middle - pos;
    vec3 p0 = c - a - b;
    vec3 p1 = c + a - b;
    vec3 p2 = c + a + b;
    vec3 p3 = c - a + b;
    vec3 f = vec3(0.0);
    bool above = false;
    vec3 exit_at = vec3(0.0);
    vec3 entry_at = vec3(0.0);
    velk_area_clip_edge(N, p0, p1, f, above, exit_at, entry_at);
    velk_area_clip_edge(N, p1, p2, f, above, exit_at, entry_at);
    velk_area_clip_edge(N, p2, p3, f, above, exit_at, entry_at);
    velk_area_clip_edge(N, p3, p0, f, above, exit_at, entry_at);
    if (!above) return 0.0;
    // Along the horizon, from where it went below to where it came back; nothing when all of it is above.
    if (dot(N, p0) < 0.0 || dot(N, p1) < 0.0 || dot(N, p2) < 0.0 || dot(N, p3) < 0.0) f += velk_area_edge(exit_at, entry_at);
    return abs(dot(f, N)) * 0.5;
}
