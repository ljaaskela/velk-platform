// Mirrors C++ GpuLight (80 bytes) in ray_tracer.cpp / deferred_lighter.cpp.
struct Light {
    uvec4 flags;           // x = type (0 dir, 1 point, 2 spot), y = shadow_tech_id, zw = _
    vec4  position;        // xyz world position (point / spot)
    vec4  direction;       // xyz world forward (dir / spot)
    vec4  color_intensity; // rgb colour, a intensity
    vec4  params;          // x range, y cos(inner), z cos(outer), w light size (dir: angular radius rad; point/spot: world radius)
};

// The place on a square area light that velk_light_sample chose last, which the shadow ray toward
// that light aims at, so that its light and what blocks it are of the same place.
vec3 velk_light_target = vec3(0.0);

// Scene lights bound by index (set = 1 slot 5); this view's run starts at
// pc.lights_base. Same buffer the RT compute reads.
layout(set = 1, binding = 5, std430) readonly buffer VelkLights { Light data[]; } velk_lights;

// A scene light, with its position relative to the camera.
Light velk_light_at(uint index)
{
    Light light = velk_lights.data[index];
    light.position.xyz -= VELK_GLOBALS.cam_pos.xyz;
    return light;
}

// Equirect env sample with explicit mip LOD. The env texture ships
// with a bilinear-downsampled mip chain as a rough roughness
// prefilter; higher `lod` values read blurrier mips. Returns vec3(0)
// when the view has no environment.
vec3 env_miss_color_lod(vec3 rd, float lod)
{
    if (pc.env_texture_id == 0u) return vec3(0.0);
    vec2 params = pc.env_params;
    float c = cos(params.y);
    float s = sin(params.y);
    vec3 dir = vec3(c * rd.x + s * rd.z, rd.y, -s * rd.x + c * rd.z);
    return textureLod(velk_textures[nonuniformEXT(pc.env_texture_id)],
                      velk_equirect_uv(dir), lod).rgb * params.x;
}

vec3 env_miss_color(vec3 rd) { return env_miss_color_lod(rd, 0.0); }
#velk_include VELK_LIGHT_EVAL_GLSL
// Roughness-aware Schlick for environment / IBL specular: scales the grazing
// reflectance (F90) by (1 - roughness), so rough surfaces don't reflect the
// full environment at glancing angles. Without this, rough geometry edges
// (e.g. painted facades) get an over-bright Fresnel rim of the env. A weaker
// specular strength (F90 below 1) weakens the whole lobe in proportion.
vec3 fresnel_schlick_roughness(float cos_theta, vec3 F0, float F90, float roughness)
{
    vec3 grazing = max(vec3((1.0 - roughness) * F90), F0);
    return F0 + (grazing - F0) * pow(clamp(1.0 - cos_theta, 0.0, 1.0), 5.0);
}

// Analytical GGX split-sum DFG (Lazarov 2013 / Karis 2014) with Fdez-Aguera
// multi-scattering energy compensation. Replaces bare fresnel_schlick_roughness
// for IBL specular so rough surfaces don't pick up a milky grazing sheen and
// rough metals retain their energy.
vec3 velk_env_brdf(vec3 F0, float F90, float roughness, float NdotV)
{
    const vec4 c0 = vec4(-1.0, -0.0275, -0.572, 0.022);
    const vec4 c1 = vec4(1.0, 0.0425, 1.04, -0.04);
    vec4 r = roughness * c0 + c1;
    float a004 = min(r.x * r.x, exp2(-9.28 * NdotV)) * r.x + r.y;
    vec2 dfg = max(vec2(-1.04, 1.04) * a004 + r.zw, vec2(0.0));
    vec3 fss_ess = F0 * dfg.x + vec3(F90) * dfg.y;
    float ems = clamp(1.0 - (dfg.x + dfg.y), 0.0, 1.0);
    vec3 f_avg = F0 + (vec3(F90) - F0) / 21.0;
    vec3 fms_ems = fss_ess * f_avg * ems / max(vec3(1.0) - f_avg * ems, vec3(1e-4));
    return fss_ess + fms_ems;
}

// Jimenez (2016) multi-bounce ambient occlusion fit: keeps tight crevices
// tinted by surface albedo instead of collapsing to muddy black.
vec3 velk_gtao_multi_bounce(float ao, vec3 albedo)
{
    vec3 a = 2.0404 * albedo - 0.3324;
    vec3 b = -4.7951 * albedo + 0.6417;
    vec3 c = 2.7552 * albedo + 0.6903;
    return max(vec3(ao), ((ao * a + b) * ao + c) * ao);
}

// Lagarde (2014) specular occlusion from ambient occlusion, view angle, and roughness.
float velk_specular_occlusion(float NdotV, float ao, float roughness)
{
    return clamp(pow(NdotV + ao, exp2(-16.0 * roughness - 1.0)) - 1.0 + ao, 0.0, 1.0);
}
