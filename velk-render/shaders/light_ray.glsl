// A ray toward a light from a point of light or a pixel, for shaders built on the deferred prelude,
// which has the walk.

uint g_rays = 0u;        // the rays this thread cast
// The blocker code (velk_light_blocker_code) of the last ray velk_points_blocked found blocked.
uint g_points_code = VELK_LIGHT_BLOCKER_CLEAR;

// Whether the light of `light` is kept from `p` (facing `n`, `lift` off its surface): 1 where
// something is in the way of a ray to its centre (along its direction for a directional light),
// patches of small members on the way (VELK_CUT_RAY_QUAD) counting when they block more than
// half; 0 where nothing is. Where 1, g_points_code says how far away what was in the way is.
float velk_points_blocked(Light light, vec3 p, vec3 n, float lift, bool two_sided)
{
    velk_ray_blocker_t = 0.0;
    g_points_code = VELK_LIGHT_BLOCKER_NEAREST;
    vec3 dir;
    float t_max = 1e30;
    float dist = 0.0;
    if (light.flags.x == 0u) {
        dir = normalize(-light.direction.xyz);
    } else {
        vec3 to = light.position.xyz - p;
        dist = length(to);
        dir = to / max(dist, 1e-6);
        t_max = dist * 0.999;
    }
    // Facing away, the surface is in its own way. A stand-in for small pieces (`n` of no length,
    // velk_point_place) faces every way: its ray starts off it toward the light. One seen from both
    // sides (`two_sided`) is lit on the side the light is on, from that side.
    bool faces = dot(n, n) > 0.0;
    if (two_sided && dot(n, dir) < 0.0) n = -n;
    if (faces && dot(n, dir) <= 0.0) return 1.0;
    Ray ray;
    ray.origin = p + (faces ? n : dir) * lift;
    ray.dir = dir;
    ++g_rays;
    if (trace_visibility(ray, max(t_max - lift, 0.0)) > 0.5) {
        g_points_code = VELK_LIGHT_BLOCKER_CLEAR;
        return 0.0;
    }
    g_points_code = velk_light_blocker_code(velk_ray_blocker_t + lift, dist);
    return 1.0;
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
