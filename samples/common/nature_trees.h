#ifndef VELK_SAMPLES_NATURE_TREES_H
#define VELK_SAMPLES_NATURE_TREES_H

// Generated trees as velk_ui_scale's nature has them, for the samples that show them.

#include <velk/api/velk.h>
#include <velk/vector.h>
#include <velk-render/api/render_context.h>
#include <velk-render/ext/element_vertex.h>
#include <velk-render/ext/material.h>
#include <velk-render/gpu_data.h>

#include <cstdint>

namespace velk_samples {

/// The samples' vertex: position, normal, first uv and tangent.
struct Vertex
{
    float position[3];
    float normal[3];
    float uv[2];
    float tangent[4];
};

class ITreeMaterial : public velk::Interface<ITreeMaterial>
{
public:
    VELK_INTERFACE(
        (PROP, velk::color, albedo, velk::color{}),
        (PROP, float, roughness, 0.8f),
        (PROP, bool, wind, true),
        (PROP, float, transmission, 0.f)
    )
};

inline constexpr velk::Uid kTreeMaterialClass{"baac361e-72bd-42a6-9639-5f5b8ba5a643"};

VELK_GPU_STRUCT TreeParams
{
    velk::color albedo;
    float roughness;
    float transmission;
};

inline constexpr velk::string_view kTreeEvalSrc = R"(
struct TreeData {
    vec4 albedo;
    vec4 roughness_transmission;
};
VELK_MATERIAL(TreeData)

float tree_hash(vec2 p)
{
    vec3 q = fract(vec3(p.xyx) * 0.1031);
    q += dot(q, q.yzx + 33.33);
    return fract((q.x + q.y) * q.z);
}

float tree_noise(vec2 p)
{
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(mix(tree_hash(i), tree_hash(i + vec2(1.0, 0.0)), u.x),
               mix(tree_hash(i + vec2(0.0, 1.0)), tree_hash(i + vec2(1.0, 1.0)), u.x), u.y);
}

MaterialEval velk_eval_tree(EvalContext ctx)
{
    TreeData d = VELK_LOAD_MATERIAL(TreeData, ctx);
    MaterialEval e = velk_default_material_eval();
    vec3 n = normalize(ctx.normal);
    vec3 wp = ctx.hit_pos;
    float trans = d.roughness_transmission.y;
    if (trans > 0.0) {
        // Foliage & grass: root-to-tip AO + sunlit tip tint + macro per-tree/meadow hue variation.
        float tip = clamp(ctx.uv.x, 0.0, 1.0);
        float macro = tree_noise(wp.xz / 240.0) * 0.6 + tree_noise(wp.xz / 45.0) * 0.4;
        float micro = tree_noise(wp.xz / 4.5 + wp.y * 0.25);
        vec3 base = d.albedo.rgb;
        // Shift between cool deep green and warm olive/sunlit yellow-green across the landscape.
        vec3 cool = base * vec3(0.78, 0.96, 1.08);
        vec3 warm = base * vec3(1.24, 1.08, 0.68);
        vec3 varied = mix(cool, warm, smoothstep(0.2, 0.8, macro));
        varied *= 0.82 + 0.36 * micro;
        vec3 col = mix(varied * 0.62, varied * vec3(1.16, 1.10, 0.78), tip);
        e.color = vec4(col, d.albedo.a);
        e.normal = n;
        // Keep foliage roughness soft enough to avoid sub-pixel specular shimmer on grass.
        e.roughness = mix(d.roughness_transmission.x, max(d.roughness_transmission.x - 0.12, 0.62), tip);
        e.occlusion = mix(0.45, 1.0, tip);
        e.transmission = trans * mix(0.6, 1.15, tip);
    } else {
        // Bark: vertical fissures, crevice darkening, subtle moss tint, and raking-light normal bump.
        float angle = atan(n.z, n.x);
        vec2 buv = vec2(angle * 4.5 + wp.x * 0.08 + wp.z * 0.08, wp.y * 0.22);
        float b0 = tree_noise(buv * vec2(2.2, 0.6)) * 0.6 + tree_noise(buv * vec2(7.0, 1.8)) * 0.4;
        float bx = tree_noise((buv + vec2(0.08, 0.0)) * vec2(2.2, 0.6)) * 0.6
                 + tree_noise((buv + vec2(0.08, 0.0)) * vec2(7.0, 1.8)) * 0.4;
        float by = tree_noise((buv + vec2(0.0, 0.08)) * vec2(2.2, 0.6)) * 0.6
                 + tree_noise((buv + vec2(0.0, 0.08)) * vec2(7.0, 1.8)) * 0.4;
        float ridge = smoothstep(0.25, 0.78, b0);
        vec3 bark = d.albedo.rgb * (0.58 + 0.62 * ridge);
        // Subtle moss on upward-facing bark surfaces (up is -y).
        float moss = smoothstep(0.35, 0.75, -n.y) * smoothstep(0.4, 0.75, tree_noise(wp.xz / 18.0));
        bark = mix(bark, vec3(0.11, 0.17, 0.06), moss * 0.45);
        vec3 t_dir = normalize(abs(n.y) < 0.9 ? cross(vec3(0.0, -1.0, 0.0), n) : vec3(1.0, 0.0, 0.0));
        vec3 b_dir = cross(n, t_dir);
        e.color = vec4(bark, d.albedo.a);
        e.normal = normalize(n + (t_dir * (b0 - bx) + b_dir * (b0 - by)) * 1.4);
        e.roughness = mix(0.94, 0.78, ridge);
        e.occlusion = 0.68 + 0.32 * ridge;
        e.transmission = 0.0;
    }
    e.lighting_mode = VELK_LIGHTING_STANDARD;
    return e;
}
)";

// Gentle wind sway kept within ray shadow-bias tolerance so rasterized leaves do not cross
// behind their rest-pose BVH triangles and self-shadow unpredictably.
inline constexpr velk::string_view kTreeVertexFn = R"(
VelkVaryings velk_vertex_tree(VelkVertex3D v, ElementInstance inst, GlobalData globals)
{
    float t = float(globals.present_counter) / 60.0;
    vec3 at = inst.world_matrix[3].xyz;
    float phase = at.x * 0.013 + at.z * 0.017;
    vec3 p = v.position;
    float out_from_trunk = length(p.xz);
    p.y += sin(t * 1.4 + phase + out_from_trunk * 0.12) * min(out_from_trunk * 0.006, 0.08);
    p.x += sin(t * 1.1 + phase + p.y * 0.05) * min(out_from_trunk * 0.005, 0.06);
    p += vec3(sin(t * 2.8 + p.x * 0.4 + p.y), sin(t * 3.1 + p.z * 0.5), sin(t * 2.6 + p.y * 0.4)) * 0.04 * v.uv.x;

    v.position = p;
    return velk_default_varyings(v, inst, globals);
}
)";

/// A generated tree's wood or leaves. Register it (register_type<TreeMaterial>) once before
/// making any.
class TreeMaterial : public velk::ext::Material<TreeMaterial, ITreeMaterial>
{
public:
    VELK_CLASS_UID(kTreeMaterialClass, "ScaleTreeMaterial");

    size_t get_draw_data_size() const override { return sizeof(TreeParams); }
    bool is_lit() const override { return true; }

    velk::ReturnValue write_draw_data(void* out, size_t size, velk::ITextureResolver*) const override
    {
        auto state = velk::read_state<ITreeMaterial>(this);
        if (!state) {
            return velk::ReturnValue::Fail;
        }
        return set_material<TreeParams>(out, size, [&](auto& p) {
            p.albedo = state->albedo;
            p.roughness = state->roughness;
            p.transmission = state->transmission;
        });
    }

    velk::color get_average_albedo() const override
    {
        auto state = velk::read_state<ITreeMaterial>(this);
        return state ? state->albedo : velk::color::white();
    }

    float get_average_roughness() const override
    {
        auto state = velk::read_state<ITreeMaterial>(this);
        return state ? state->roughness : 1.f;
    }

    float get_average_transmission() const override
    {
        auto state = velk::read_state<ITreeMaterial>(this);
        return state ? state->transmission : 0.f;
    }

    velk::string_view get_source(velk::string_view role) const override
    {
        if (role == velk::shader_role::kEval) return kTreeEvalSrc;
        auto state = velk::read_state<ITreeMaterial>(this);
        if (state && state->wind) {
            if (role == velk::shader_role::kVertexFunction) return kTreeVertexFn;
            if (role == velk::shader_role::kVertex) {
                if (vertex_src_.empty()) {
                    vertex_src_ = velk::ext::velk_vertex_shader_with(kTreeVertexFn, "velk_vertex_tree");
                }
                return vertex_src_;
            }
        }
        return velk::ext::Material<TreeMaterial, ITreeMaterial>::get_source(role);
    }

    velk::string_view get_fn_name(velk::string_view role) const override
    {
        if (role == velk::shader_role::kVertexFunction) return "velk_vertex_tree";
        return role == velk::shader_role::kEval ? velk::string_view("velk_eval_tree") : velk::string_view{};
    }

private:
    mutable velk::string vertex_src_;
};

/// What of their diffuse light leaves pass through to their other side.
inline constexpr float kLeafTransmission = 0.3f;

/// A tree material of colour @p c, its wind on or off, drawn from both sides or not, passing
/// @p transmission of its diffuse light to its other side (0 for wood, about a third for leaves).
velk::IMaterial::Ptr tree_material(const velk::color& c, float roughness, bool double_sided, bool wind, float transmission);

/// How a generated tree grows. Lengths are in world units.
struct TreeShape
{
    uint32_t seed;
    float trunk_length;
    float trunk_radius;
    int levels;             ///< Levels of branches on the trunk.
    int children;           ///< Branches on each branch.
    float first_child;      ///< How far along its parent the first branch starts, from 0 to 1.
    float spread;           ///< Angle of a branch off its parent, in radians.
    float length_ratio;     ///< A branch's length over its parent's.
    float radius_ratio;     ///< A branch's radius over its parent's at that point.
    float rise;             ///< How much branches turn upwards as they grow. Below 0 they droop.
    bool taper_with_height; ///< Branches shorten towards the top of the parent, as on a conifer.
    int leaves;             ///< Leaves on each branch of the last level.
    float leaf_length;
    float leaf_width;
};

/// Grows a tree on y = 0 towards -y, as tubes for its wood and separate leaves.
class TreeGrower
{
public:
    explicit TreeGrower(const TreeShape& shape) : shape_(shape), state_(shape.seed) {}

    velk::IMesh::Ptr build(velk::IRenderContext& ctx, const velk::IMaterial::Ptr& bark, const velk::IMaterial::Ptr& foliage);

    /// A primitive of @p vertices and @p indices (a triangle list) with @p material, and its tree for rays.
    static velk::IMeshPrimitive::Ptr make_primitive(velk::IRenderContext& ctx, const velk::vector<Vertex>& vertices,
                                                    const velk::vector<uint32_t>& indices, const velk::IMaterial::Ptr& material);

private:
    float random();
    velk::vec3 random_direction();
    void grow(int level, const velk::vec3& base, const velk::vec3& direction, float length, float radius);
    void grow_conifer();
    void add_tube(const velk::vector<velk::vec3>& points, const velk::vector<velk::vec3>& directions,
                  float radius, uint32_t sides, bool root_flare);
    void add_leaf(const velk::vec3& at, const velk::vec3& direction);
    void add_needle_frond(const velk::vec3& at, const velk::vec3& bough_dir, const velk::vec3& side, float length, float width);
    void shade_leaves();

    TreeShape shape_;
    uint32_t state_;
    velk::vector<Vertex> wood_;
    velk::vector<uint32_t> wood_indices_;
    velk::vector<Vertex> leaves_;
    velk::vector<uint32_t> leaf_indices_;
};

/// Nature's species: oak, birch, wild alpine spruce, and tall gnarled Scots pine.
struct NatureTrees
{
    velk::IMesh::Ptr oak;
    velk::IMesh::Ptr birch;
    velk::IMesh::Ptr pine;
    velk::IMesh::Ptr scots_pine;
};
NatureTrees build_nature_trees(velk::IRenderContext& ctx, bool wind, float leaf_density = 1.f);

/// Builds a faceted alpine granite boulder sitting on y = 0 (extending toward -y).
velk::IMesh::Ptr build_alpine_boulder(velk::IRenderContext& ctx, float radius, const velk::IMaterial::Ptr& material);

/// Builds a woodland fern / understory shrub clump of radiating arched fronds on y = 0.
velk::IMesh::Ptr build_fern_clump(velk::IRenderContext& ctx, float radius, const velk::IMaterial::Ptr& material);

} // namespace velk_samples

#endif // VELK_SAMPLES_NATURE_TREES_H
