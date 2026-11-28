// A moving light's shadow map faces (light_map_layout.h): a point light's six, a cube's, and a spot
// light's one, each a square tile of the atlas holding the distance from the light to the nearest
// caster. Drawing them and reading them place a point alike through these.

// The near plane of a face, in world units: a caster nearer the light is not drawn.
#define VELK_LIGHT_MAP_NEAR 0.05
// A spot light's face, in place of a cube face's number.
#define VELK_LIGHT_MAP_SPOT 6u
// A directional light's cascade, in place of a cube face's number: a square box across the light.
#define VELK_LIGHT_MAP_SUN 7u

// Two ways across a light shining along `f`, `r` and `u`, as its map lays them out.
void velk_light_map_frame(vec3 f, out vec3 r, out vec3 u)
{
    vec3 up = abs(f.y) < 0.99 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    r = normalize(cross(up, f));
    u = cross(f, r);
}

// Where `rel`, from the middle of a directional light's cascade box, is on its map: the box
// `half_width` wide each way across the light shining along `f` and `half_depth` deep along it.
// As a clip position: x and y -1 to 1 across the box, z 1 at the side nearest the light falling
// to 0 at the far side, w 1.
vec4 velk_light_map_sun_clip(vec3 rel, vec3 f, float half_width, float half_depth)
{
    vec3 r;
    vec3 u;
    velk_light_map_frame(f, r, u);
    return vec4(dot(rel, r) / half_width, dot(rel, u) / half_width, 0.5 - 0.5 * dot(rel, f) / half_depth, 1.0);
}

// The face of a point light's cube that `rel`, from the light, falls on: 0 +x, 1 -x, 2 +y, 3 -y,
// 4 +z, 5 -z.
uint velk_light_map_face(vec3 rel)
{
    vec3 a = abs(rel);
    if (a.x >= a.y && a.x >= a.z) return rel.x >= 0.0 ? 0u : 1u;
    if (a.y >= a.z) return rel.y >= 0.0 ? 2u : 3u;
    return rel.z >= 0.0 ? 4u : 5u;
}

// Where `rel`, from the light, is on face `face` (VELK_LIGHT_MAP_SPOT for a spot shining along
// `axis`, its tile `scale` times wider than its cone's tangent), as a clip position: x and y over w
// are -1 to 1 across the face, w is the distance along it, z over w falls from 1 at the near plane.
vec4 velk_light_map_clip(vec3 rel, uint face, vec3 axis, float scale)
{
    vec3 f;
    vec3 r;
    vec3 u;
    if (face == VELK_LIGHT_MAP_SPOT) {
        f = axis;
        velk_light_map_frame(f, r, u);
    } else {
        float s = (face & 1u) == 0u ? 1.0 : -1.0;
        uint k = face >> 1u;
        f = k == 0u ? vec3(s, 0.0, 0.0) : k == 1u ? vec3(0.0, s, 0.0) : vec3(0.0, 0.0, s);
        u = k == 1u ? vec3(0.0, 0.0, 1.0) : vec3(0.0, 1.0, 0.0);
        r = normalize(cross(u, f));
        u = cross(f, r);
        scale = 1.0;
    }
    return vec4(dot(rel, r) * scale, dot(rel, u) * scale, VELK_LIGHT_MAP_NEAR, dot(rel, f));
}
