// A ray toward a light from a surface, for shaders that have the walk.

uint g_rays = 0u;        // the rays this thread cast

// The way from `p` to the centre of `light` (along its direction for a directional light) and how
// far it is, 1e30 for a directional light.
vec3 velk_light_centre_way(Light light, vec3 p, out float dist)
{
    if (light.flags.x == 0u) {
        dist = 1e30;
        return normalize(-light.direction.xyz);
    }
    vec3 to = light.position.xyz - p;
    dist = length(to);
    return to / max(dist, 1e-6);
}

// Two unit vectors across `w` (unit), for a disc facing along it.
void velk_light_basis(vec3 w, out vec3 t, out vec3 b)
{
    t = normalize(abs(w.y) < 0.9 ? cross(vec3(0.0, 1.0, 0.0), w) : cross(vec3(1.0, 0.0, 0.0), w));
    b = cross(w, t);
}

// `xi` in [0, 1) squared onto the unit disc, evenly by area, keeping strata apart (the concentric
// map).
vec2 velk_light_disc(vec2 xi)
{
    vec2 a = xi * 2.0 - 1.0;
    if (a.x == 0.0 && a.y == 0.0) return vec2(0.0);
    float r;
    float phi;
    if (abs(a.x) > abs(a.y)) {
        r = a.x;
        phi = 0.78539816 * (a.y / a.x);
    } else {
        r = a.y;
        phi = 1.57079633 - 0.78539816 * (a.x / a.y);
    }
    return r * vec2(cos(phi), sin(phi));
}

// The way from `p` to a place on `light` picked by `xi` in [0, 1) squared, and how far it is (1e30
// for a directional light), for a shadow ray whose samples over many `xi` make the light's
// penumbra. Its size (params.w): a directional light's directions within its angular radius; a
// point or spot light's disc of that radius facing `p`; an area light's square of that half
// extent, in velk_light_sample's basis. A light of no size, or `p` within its radius, its centre
// (velk_light_centre_way).
vec3 velk_light_sample_way(Light light, vec3 p, vec2 xi, out float dist)
{
    float size = light.params.w;
    vec3 centre = velk_light_centre_way(light, p, dist);
    if (size <= 0.0) return centre;
    if (light.flags.x == 0u) {
        vec3 t;
        vec3 b;
        velk_light_basis(centre, t, b);
        vec2 d = velk_light_disc(xi) * tan(min(size, 0.5));
        return normalize(centre + t * d.x + b * d.y);
    }
    vec3 target;
    if (light.flags.x == 3u) {
        vec3 ln = normalize(light.direction.xyz);
        vec3 lt = (abs(ln.y) < 0.9) ? normalize(cross(vec3(0.0, 1.0, 0.0), ln)) : normalize(cross(vec3(1.0, 0.0, 0.0), ln));
        vec3 lb = cross(ln, lt);
        vec2 u = xi * 2.0 - 1.0;
        target = light.position.xyz + (lt * u.x + lb * u.y) * size;
    } else {
        if (dist <= size) return centre;
        vec3 t;
        vec3 b;
        velk_light_basis(centre, t, b);
        vec2 d = velk_light_disc(xi) * size;
        target = light.position.xyz + t * d.x + b * d.y;
    }
    vec3 to = target - p;
    float far = length(to);
    if (far <= 1e-6) return centre;
    dist = far;
    return to / far;
}

// The `n`th of a light's sample places (velk_light_sample_way) for the receiver whose place is
// `place`: the R2 sequence, shifted by a hash of the place and the light's index `light`, so that a
// receiver's samples over its frames and those of receivers beside it cover the light evenly.
vec2 velk_light_xi(uint place, uint light, uint n)
{
    uint h = place * 0x9e3779b1u ^ (light + 1u) * 0x85ebca77u ^ 0x50454e55u;
    h ^= h >> 16u; h *= 0x7feb352du;
    h ^= h >> 15u; h *= 0x846ca68bu;
    h ^= h >> 16u;
    uint h2 = h * 0x9e3779b1u + 0x7f4a7c15u;
    h2 ^= h2 >> 16u; h2 *= 0x7feb352du;
    h2 ^= h2 >> 15u;
    // In 32 bit fixed point, which wraps as fract does: 0.7548776662 and 0.5698402910 of 2^32.
    uvec2 at = uvec2(h, h2) + n * uvec2(3242174889u, 2447445413u);
    return vec2(at >> 8u) * (1.0 / 16777216.0);
}

// Whether a light is kept from `p` (facing `n`, `lift` off its surface) along the way `dir` to it,
// `dist` away (velk_light_centre_way, velk_light_sample_way): 1 where something is in the way,
// patches of small members on the way (VELK_CUT_RAY_QUAD) counting when they block more than
// half, or the way is below the surface; 0 where nothing is.
float velk_points_blocked(vec3 p, vec3 n, float lift, bool two_sided, vec3 dir, float dist)
{
    float t_max = dist < 1e29 ? dist * 0.999 : 1e30;
    // The walk sets the blocker's distance only on a hit: 0 for none, this ray's alone.
    velk_ray_blocker_t = 0.0;
    // Facing away, the surface is in its own way. A stand-in for small pieces (`n` of no length)
    // faces every way: its ray starts off it toward the light. One seen from both sides
    // (`two_sided`) is lit on the side the light is on, from that side.
    bool faces = dot(n, n) > 0.0;
    if (two_sided && dot(n, dir) < 0.0) n = -n;
    if (faces && dot(n, dir) <= 0.0) return 1.0;
    Ray ray;
    ray.origin = p + (faces ? n : dir) * lift;
    ray.dir = dir;
    ++g_rays;
#ifdef VELK_DIRECT_CLOSEST
    // VELK_DIRECT_CLOSEST=1 (debug, design-notes/direct_occlusion_reuse_trial.md), in the direct
    // rays only: the nearest blocker, as occlusion-point reuse needs, instead of the first the
    // walk meets. It passes patches that are mostly clear, which the visibility walk counts.
    RayHit nearest;
    if (trace_closest_hit(ray, max(t_max - lift, 0.0), nearest)) {
        velk_ray_blocker_t = nearest.t;
        return 1.0;
    }
    return 0.0;
#else
    return trace_visibility(ray, max(t_max - lift, 0.0)) > 0.5 ? 0.0 : 1.0;
#endif
}

// How far off a surface at `p`, relative to the camera, its rays start: a share of the light
// spacing there, so that it does not shadow itself and still sees what stands on it.
float velk_point_lift(vec3 p)
{
    GlobalData g = VELK_GLOBALS;
    mat4 vp = g.view_projection;
    float spacing = VELK_LIGHT_PIXELS / max(length(vec3(vp[0][1], vp[1][1], vp[2][1])) * g.viewport.y * 0.5, 1e-6);
    return max(0.05 * spacing * length(p), length(p) * 1e-4);
}
