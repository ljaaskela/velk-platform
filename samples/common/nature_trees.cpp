#include "nature_trees.h"

#include <velk-render/api/material/material.h>
#include <velk-render/blas.h>
#include <velk-scene/api/mesh.h>

#include <algorithm>
#include <cmath>

namespace velk_samples {

velk::IMaterial::Ptr tree_material(const velk::color& c, float roughness, bool double_sided, bool wind, float transmission)
{
    auto material = velk::instance().create<ITreeMaterial>(TreeMaterial::static_class_id());
    material->albedo().set_value(c);
    material->roughness().set_value(roughness);
    material->wind().set_value(wind);
    material->transmission().set_value(transmission);
    velk::Material options(interface_pointer_cast<velk::IObject>(material));
    options.options().set_double_sided(double_sided);
    return interface_pointer_cast<velk::IMaterial>(material);
}

velk::IMesh::Ptr TreeGrower::build(velk::IRenderContext& ctx, const velk::IMaterial::Ptr& bark, const velk::IMaterial::Ptr& foliage)
{
    if (shape_.taper_with_height) {
        grow_conifer();
    } else {
        grow(0, {0.f, 0.f, 0.f}, {0.f, -1.f, 0.f}, shape_.trunk_length, shape_.trunk_radius);
    }
    shade_leaves();
    velk::IMeshPrimitive::Ptr leaves = make_primitive(ctx, leaves_, leaf_indices_, foliage);
    velk::IMeshPrimitive::Ptr primitives[] = {make_primitive(ctx, wood_, wood_indices_, bark), leaves};
    return ctx.get_mesh_builder().build({primitives, 2});
}

float TreeGrower::random()
{
    state_ ^= state_ << 13;
    state_ ^= state_ >> 17;
    state_ ^= state_ << 5;
    return static_cast<float>(state_ % 100000u) / 100000.f;
}

velk::vec3 TreeGrower::random_direction()
{
    const float z = random() * 2.f - 1.f;
    const float theta = random() * 6.2831853f;
    const float r = std::sqrt(std::max(1.f - z * z, 0.f));
    return {r * std::cos(theta), z, r * std::sin(theta)};
}

namespace {

velk::vec3 perpendicular(const velk::vec3& d)
{
    const velk::vec3 axis = std::abs(d.y) < 0.9f ? velk::vec3{0.f, 1.f, 0.f} : velk::vec3{1.f, 0.f, 0.f};
    return velk::vec3::normalize(velk::vec3::cross(d, axis));
}

} // namespace

void TreeGrower::add_tube(const velk::vector<velk::vec3>& points, const velk::vector<velk::vec3>& directions,
                          float radius, uint32_t sides, bool root_flare)
{
    const auto segments = static_cast<int>(points.size()) - 1;
    const auto first_vertex = static_cast<uint32_t>(wood_.size());
    velk::vec3 u = perpendicular(directions[0]);
    for (int s = 0; s <= segments; ++s) {
        const velk::vec3& dir = directions[static_cast<size_t>(s)];
        u = velk::vec3::normalize(u - dir * velk::vec3::dot(u, dir));
        const velk::vec3 v = velk::vec3::cross(dir, u);
        const float along = static_cast<float>(s) / static_cast<float>(segments);
        float ring_radius = radius * (1.f - 0.78f * along);
        float flare = 1.f;
        if (root_flare && along < 0.2f) {
            const float f = 1.f - along / 0.2f;
            flare = 1.f + 0.65f * f * f;
        }
        for (uint32_t side = 0; side < sides; ++side) {
            const float theta = static_cast<float>(side) / static_cast<float>(sides) * 6.2831853f;
            const float lobe = (root_flare && along < 0.2f) ? (1.f + 0.14f * (1.f - along / 0.2f) * std::cos(theta * 3.f)) : 1.f;
            const velk::vec3 n = u * std::cos(theta) + v * std::sin(theta);
            const velk::vec3 at = points[static_cast<size_t>(s)] + n * (ring_radius * flare * lobe);
            wood_.push_back({{at.x, at.y, at.z}, {n.x, n.y, n.z}, {0.f, along}, {dir.x, dir.y, dir.z, 1.f}});
        }
    }
    for (int s = 0; s < segments; ++s) {
        for (uint32_t side = 0; side < sides; ++side) {
            const uint32_t next = (side + 1) % sides;
            const uint32_t a = first_vertex + static_cast<uint32_t>(s) * sides + side;
            const uint32_t b = first_vertex + static_cast<uint32_t>(s) * sides + next;
            for (uint32_t i : {a, b + sides, a + sides, a, b, b + sides}) {
                wood_indices_.push_back(i);
            }
        }
    }
}

/// One branch and those growing from it.
void TreeGrower::grow(int level, const velk::vec3& base, const velk::vec3& direction, float length, float radius)
{
    const int segments = level == 0 ? 7 : 3;
    const uint32_t sides = level == 0 ? 8u : level == 1 ? 5u : 3u;
    const velk::vec3 up{0.f, -1.f, 0.f};
    velk::vector<velk::vec3> points;
    velk::vector<velk::vec3> directions;
    velk::vec3 p = base;
    velk::vec3 d = direction;
    const float wander = level == 0 ? 0.08f : 0.14f;
    for (int s = 0; s <= segments; ++s) {
        points.push_back(p);
        directions.push_back(d);
        d = velk::vec3::normalize(d + up * (shape_.rise / static_cast<float>(segments)) + random_direction() * wander);
        p = p + d * (length / static_cast<float>(segments));
    }

    add_tube(points, directions, radius, sides, level == 0);

    if (level == shape_.levels) {
        for (int leaf = 0; leaf < shape_.leaves; ++leaf) {
            const float t = 0.2f + 0.8f * random();
            const auto at = static_cast<size_t>(t * static_cast<float>(segments));
            add_leaf(points[at] + random_direction() * (length * 0.35f), directions[at]);
        }
        return;
    }

    for (int child = 0; child < shape_.children; ++child) {
        const float t = shape_.first_child + (1.f - shape_.first_child) * (static_cast<float>(child) + random() * 0.6f)
            / static_cast<float>(shape_.children);
        const float position = t * static_cast<float>(segments);
        const auto at = std::min(static_cast<size_t>(position), static_cast<size_t>(segments - 1));
        const float blend = position - static_cast<float>(at);
        const velk::vec3 from = points[at] + (points[at + 1] - points[at]) * blend;
        const velk::vec3 dir = directions[at];
        // Around the parent by the golden angle, so branches do not line up.
        const float around = static_cast<float>(child) * 2.39996f + random() * 0.5f;
        const velk::vec3 side_u = perpendicular(dir);
        const velk::vec3 side_v = velk::vec3::cross(dir, side_u);
        const velk::vec3 out = side_u * std::cos(around) + side_v * std::sin(around);
        const float angle = shape_.spread * (0.8f + 0.4f * random());
        const velk::vec3 child_direction = velk::vec3::normalize(dir * std::cos(angle) + out * std::sin(angle));
        const float scale = 0.8f + 0.4f * random();
        grow(level + 1, from, child_direction, length * shape_.length_ratio * scale,
             radius * (1.f - 0.72f * t) * shape_.radius_ratio);
    }
}

/// Wild asymmetrical conifer (spruce or tall Scots pine): gently curving root-flared trunk,
/// a few dead lower stubs, and irregularly placed, organically bent boughs with forked twigs
/// and fine shaggy needle sprays (no uniform horizontal shelf tiers).
void TreeGrower::grow_conifer()
{
    const int trunk_segs = 14;
    const velk::vec3 up{0.f, -1.f, 0.f};
    velk::vector<velk::vec3> trunk_pts;
    velk::vector<velk::vec3> trunk_dirs;
    velk::vec3 p{0.f, 0.f, 0.f};
    velk::vec3 d = velk::vec3::normalize(up + velk::vec3{(random() - 0.5f) * 0.06f, 0.f, (random() - 0.5f) * 0.06f});
    for (int s = 0; s <= trunk_segs; ++s) {
        trunk_pts.push_back(p);
        trunk_dirs.push_back(d);
        d = velk::vec3::normalize(d + up * 0.20f + random_direction() * 0.055f);
        p = p + d * (shape_.trunk_length / static_cast<float>(trunk_segs));
    }
    add_tube(trunk_pts, trunk_dirs, shape_.trunk_radius, 8u, true);

    const auto sample_trunk = [&](float t, velk::vec3& out_pos, velk::vec3& out_dir) {
        const float pos = std::clamp(t, 0.f, 0.999f) * static_cast<float>(trunk_segs);
        const auto idx = std::min(static_cast<size_t>(pos), static_cast<size_t>(trunk_segs - 1));
        const float blend = pos - static_cast<float>(idx);
        out_pos = trunk_pts[idx] + (trunk_pts[idx + 1] - trunk_pts[idx]) * blend;
        out_dir = trunk_dirs[idx];
    };

    // A few short bare dead lower stubs below the live crown.
    const int dead_stubs = shape_.first_child > 0.3f ? 7 : 4;
    for (int k = 0; k < dead_stubs; ++k) {
        const float t = 0.08f + (shape_.first_child - 0.06f) * random();
        velk::vec3 orig, tdir;
        sample_trunk(t, orig, tdir);
        const float a = random() * 6.2831853f;
        const velk::vec3 out = velk::vec3::normalize(velk::vec3{std::cos(a), 0.25f + 0.35f * random(), std::sin(a)});
        const float slen = shape_.trunk_length * (0.04f + 0.05f * random());
        velk::vector<velk::vec3> spts = {orig, orig + out * (slen * 0.55f), orig + out * slen + velk::vec3{0.f, slen * 0.15f, 0.f}};
        velk::vector<velk::vec3> sdirs = {out, out, out};
        add_tube(spts, sdirs, shape_.trunk_radius * 0.18f, 3u, false);
    }

    // Irregularly distributed live boughs (no evenly-spaced horizontal rings).
    const bool high_crown = shape_.first_child > 0.3f; // tall Scots pine vs full shaggy spruce
    const int branch_count = high_crown ? 52 : 78;
    float az = random() * 6.2831853f;
    for (int bi = 0; bi < branch_count; ++bi) {
        const float u_base = static_cast<float>(bi) / static_cast<float>(branch_count - 1);
        // Biased slightly denser in middle crown, with strong vertical jitter.
        const float frac = std::clamp(u_base + (random() - 0.5f) * 0.065f, 0.f, 1.f);
        // Occasional natural gap on one side breaks symmetry.
        if (frac > 0.15f && frac < 0.85f && random() < 0.14f) {
            az += 2.39996f;
            continue;
        }
        const float t = shape_.first_child + (0.97f - shape_.first_child) * frac;
        velk::vec3 origin, tdir;
        sample_trunk(t, origin, tdir);
        const velk::vec3 su = perpendicular(tdir);
        const velk::vec3 sv = velk::vec3::cross(tdir, su);

        az += 2.39996f + (random() - 0.5f) * 0.72f;
        const velk::vec3 out = su * std::cos(az) + sv * std::sin(az);
        const velk::vec3 side = velk::vec3::normalize(velk::vec3::cross(up, out));

        // Loose organic envelope with wide per-branch length randomness.
        const float env = high_crown
            ? (0.55f + 0.55f * std::sin(frac * 2.65f + 0.25f)) * (1.f - 0.35f * frac * frac)
            : std::pow(1.f - frac * 0.88f, 0.78f);
        const float bough_len = shape_.trunk_length * shape_.length_ratio * env * (0.56f + 0.82f * random());
        const float bough_rad = shape_.trunk_radius * (1.f - 0.70f * t) * shape_.radius_ratio * (0.75f + 0.5f * random());

        // Organic bend, droop, and horizontal twist along the bough.
        const float droop_start = high_crown
            ? (-0.18f - 0.25f * frac + (random() - 0.5f) * 0.35f)
            : (0.32f * (1.f - frac) - 0.28f * frac + (random() - 0.5f) * 0.32f);
        const float horiz_curve = (random() - 0.5f) * 0.45f;
        const int bsegs = 4;
        velk::vector<velk::vec3> bpts;
        velk::vector<velk::vec3> bdirs;
        velk::vec3 bp = origin;
        for (int s = 0; s <= bsegs; ++s) {
            const float u = static_cast<float>(s) / static_cast<float>(bsegs);
            const float y_slope = droop_start + (0.28f * std::sin(u * 3.14159f) - 0.34f * u * u);
            const velk::vec3 curved = out + side * (horiz_curve * u) + velk::vec3{0.f, y_slope, 0.f};
            const velk::vec3 bd = velk::vec3::normalize(curved);
            bpts.push_back(bp);
            bdirs.push_back(bd);
            bp = bp + bd * (bough_len / static_cast<float>(bsegs));
        }
        add_tube(bpts, bdirs, std::max(bough_rad, 0.14f), 4u, false);

        // Emit irregular shaggy needle-twig clusters along the bough + forked side shoots.
        const int clusters = std::max(3, static_cast<int>(static_cast<float>(shape_.leaves) * (0.35f + 0.65f * env)));
        for (int c = 0; c < clusters; ++c) {
            const float cu = (high_crown ? 0.42f : 0.20f) + (high_crown ? 0.58f : 0.80f) * random();
            const float cpos = cu * static_cast<float>(bsegs);
            const auto ci = std::min(static_cast<size_t>(cpos), static_cast<size_t>(bsegs - 1));
            const float cb = cpos - static_cast<float>(ci);
            const velk::vec3 cp = bpts[ci] + (bpts[ci + 1] - bpts[ci]) * cb;
            const velk::vec3 cd = bdirs[ci];
            const velk::vec3 cside = velk::vec3::normalize(velk::vec3::cross(up, cd));

            // Random lateral offset & 3D orientation so sprays look ragged and tufted, not geometric.
            const float side_sign = (random() < 0.5f ? -1.f : 1.f);
            const float spread = 0.25f + 0.85f * random();
            const float droop_j = high_crown ? (-0.25f + 0.45f * random()) : (0.05f + 0.55f * random());
            const velk::vec3 twig_dir = velk::vec3::normalize(cd * (0.55f + 0.45f * random()) + cside * (side_sign * spread)
                                                             + velk::vec3{0.f, droop_j, 0.f} + random_direction() * 0.22f);
            const velk::vec3 twig_pos = cp + cside * (side_sign * bough_len * 0.08f * random()) + random_direction() * 0.6f;
            const float fscale = (0.65f + 0.75f * random()) * (0.75f + 0.45f * env);
            const float flen = shape_.leaf_length * 1.05f * fscale;
            const float fwid = shape_.leaf_width * 1.25f * fscale;
            const velk::vec3 tside = velk::vec3::normalize(velk::vec3::cross(twig_dir, up + random_direction() * 0.35f));
            add_needle_frond(twig_pos, twig_dir, tside, flen, fwid);
        }
    }

    // Irregular ragged leader crown at the top.
    const velk::vec3 apex = trunk_pts[trunk_segs];
    for (int s = 0; s < 10; ++s) {
        const float a = static_cast<float>(s) * 2.39996f + random() * 0.5f;
        const float r = 0.25f + 0.55f * random();
        const velk::vec3 sd = velk::vec3::normalize(velk::vec3{std::cos(a) * r, -0.85f - 0.35f * random(), std::sin(a) * r});
        const velk::vec3 ss = velk::vec3::normalize(velk::vec3::cross(sd, random_direction()));
        const velk::vec3 sp = apex + velk::vec3{(random() - 0.5f) * 1.4f, 1.5f + 3.0f * random(), (random() - 0.5f) * 1.4f};
        add_needle_frond(sp, sd, ss, shape_.leaf_length * (0.65f + 0.45f * random()), shape_.leaf_width * (0.85f + 0.35f * random()));
    }
}

/// A shaggy 3-twig crossed needle cluster so conifer foliage breaks up organically up close
/// instead of reading as large smooth geometric darts.
void TreeGrower::add_needle_frond(const velk::vec3& at, const velk::vec3& bough_dir, const velk::vec3& side, float length, float width)
{
    const velk::vec3 up_n = velk::vec3::normalize(velk::vec3::cross(side, bough_dir));
    // Emit 3 crossing/splayed small irregular needle twigs per call.
    for (int k = 0; k < 3; ++k) {
        const float k_ang = (static_cast<float>(k) - 1.f) * 0.42f + (random() - 0.5f) * 0.35f;
        const float k_droop = (k == 1 ? 0.04f : 0.22f) + (random() - 0.5f) * 0.24f;
        const velk::vec3 dir = velk::vec3::normalize(bough_dir + side * k_ang + up_n * k_droop);
        const velk::vec3 svec = velk::vec3::normalize(velk::vec3::cross(dir, (k == 0 ? up_n : side) + random_direction() * 0.25f));
        const velk::vec3 n = velk::vec3::normalize(velk::vec3::cross(svec, dir));
        const float l = length * (0.72f + 0.52f * random());
        const float w = width * (0.72f + 0.48f * random());

        const velk::vec3 v0 = at + dir * (l * 0.12f * static_cast<float>(k));
        const velk::vec3 mid = v0 + dir * (l * (0.38f + 0.18f * random()));
        const velk::vec3 tip = v0 + dir * l + velk::vec3{0.f, l * 0.14f, 0.f};
        const velk::vec3 wing = svec * (w * 0.5f);
        const velk::vec3 cup = n * (w * 0.22f);

        const auto first = static_cast<uint32_t>(leaves_.size());
        const velk::vec3 pts[4] = {v0, mid + wing + cup, tip, mid - wing + cup};
        for (int i = 0; i < 4; ++i) {
            leaves_.push_back({{pts[i].x, pts[i].y, pts[i].z},
                               {n.x, n.y, n.z},
                               {0.5f, 0.f},
                               {dir.x, dir.y, dir.z, 1.f}});
        }
        for (uint32_t idx : {0u, 1u, 2u, 0u, 2u, 3u}) {
            leaf_indices_.push_back(first + idx);
        }
    }
}

void TreeGrower::add_leaf(const velk::vec3& at, const velk::vec3& direction)
{
    const velk::vec3 axis = velk::vec3::normalize(direction + random_direction());
    const velk::vec3 across_dir = velk::vec3::normalize(velk::vec3::cross(axis, random_direction()));
    const velk::vec3 normal = velk::vec3::normalize(velk::vec3::cross(across_dir, axis));
    const float scale = 0.8f + 0.45f * random();
    const velk::vec3 across = across_dir * (shape_.leaf_width * 0.5f * scale);
    const float len = shape_.leaf_length * scale;
    const velk::vec3 mid = at + axis * (len * 0.48f);
    const velk::vec3 tip = at + axis * len;
    // Slight V-fold cup so leaves catch sunlight naturally instead of looking flat.
    const velk::vec3 cup = normal * (shape_.leaf_width * 0.16f * scale);
    const velk::vec3 corners[] = {at, mid + across + cup, tip, mid - across + cup};
    const auto first = static_cast<uint32_t>(leaves_.size());
    for (int k = 0; k < 4; ++k) {
        const float tip_u = (k == 0) ? 0.35f : (k == 2) ? 1.0f : 0.7f;
        leaves_.push_back({{corners[k].x, corners[k].y, corners[k].z},
                           {normal.x, normal.y, normal.z},
                           {tip_u, 0.f},
                           {axis.x, axis.y, axis.z, 1.f}});
    }
    for (uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) {
        leaf_indices_.push_back(first + i);
    }
}

/// Normals lean away from the crown's middle, and uv.x encodes volumetric crown openness
/// (dark shaded interior -> sunlit outer/upper shell).
void TreeGrower::shade_leaves()
{
    velk::vec3 center{0.f, 0.f, 0.f};
    for (const auto& leaf : leaves_) {
        center = center + velk::vec3{leaf.position[0], leaf.position[1], leaf.position[2]};
    }
    center = center * (1.f / static_cast<float>(std::max<size_t>(leaves_.size(), 1)));
    float max_dist = 1.f;
    for (const auto& leaf : leaves_) {
        const velk::vec3 d = velk::vec3{leaf.position[0], leaf.position[1], leaf.position[2]} - center;
        max_dist = std::max(max_dist, velk::vec3::length(d));
    }
    for (auto& leaf : leaves_) {
        const velk::vec3 rel = velk::vec3{leaf.position[0], leaf.position[1], leaf.position[2]} - center;
        const float dist = velk::vec3::length(rel);
        const velk::vec3 out = dist > 1e-4f ? rel * (1.f / dist) : velk::vec3{0.f, -1.f, 0.f};
        const velk::vec3 own{leaf.normal[0], leaf.normal[1], leaf.normal[2]};
        const velk::vec3 n = velk::vec3::normalize(own * 0.35f + out * 0.65f);
        leaf.normal[0] = n.x;
        leaf.normal[1] = n.y;
        leaf.normal[2] = n.z;
        // Volumetric crown AO: outer & upper (-y) leaves are bright, deep/lower interior is shaded.
        const float radial = std::clamp(dist / max_dist, 0.f, 1.f);
        const float up_bias = std::clamp(-out.y * 0.5f + 0.5f, 0.f, 1.f);
        leaf.uv[0] = std::clamp(0.15f + 0.55f * radial + 0.35f * up_bias, 0.1f, 1.0f);
    }
}

velk::IMeshPrimitive::Ptr TreeGrower::make_primitive(velk::IRenderContext& ctx, const velk::vector<Vertex>& vertices,
                                                     const velk::vector<uint32_t>& indices, const velk::IMaterial::Ptr& material)
{
    static constexpr velk::VertexAttribute kAttributes[] = {
        {velk::VertexAttributeSemantic::Position, velk::VertexAttributeFormat::Float3, 0},
        {velk::VertexAttributeSemantic::Normal, velk::VertexAttributeFormat::Float3, 12},
        {velk::VertexAttributeSemantic::TexCoord0, velk::VertexAttributeFormat::Float2, 24},
        {velk::VertexAttributeSemantic::Tangent, velk::VertexAttributeFormat::Float4, 32},
    };
    velk::vec3 lo{vertices[0].position[0], vertices[0].position[1], vertices[0].position[2]};
    velk::vec3 hi = lo;
    for (const auto& vertex : vertices) {
        lo.x = std::min(lo.x, vertex.position[0]);
        lo.y = std::min(lo.y, vertex.position[1]);
        lo.z = std::min(lo.z, vertex.position[2]);
        hi.x = std::max(hi.x, vertex.position[0]);
        hi.y = std::max(hi.y, vertex.position[1]);
        hi.z = std::max(hi.z, vertex.position[2]);
    }
    velk::aabb bounds{};
    bounds.position = lo;
    bounds.extent = {hi.x - lo.x, hi.y - lo.y, hi.z - lo.z};
    const auto vertex_count = static_cast<uint32_t>(vertices.size());
    const auto index_count = static_cast<uint32_t>(indices.size());
    auto primitive = ctx.get_mesh_builder().build_primitive({kAttributes, 4}, sizeof(Vertex), vertices.data(), vertex_count,
                                                            indices.data(), index_count, velk::MeshTopology::TriangleList, bounds);
    primitive->set_rt_blas(velk::build_mesh_blas(reinterpret_cast<const float*>(vertices.data()), sizeof(Vertex), vertex_count,
                                                 indices.data(), index_count / 3));
    velk::MeshPrimitive(primitive).set_material(material);
    return primitive;
}

NatureTrees build_nature_trees(velk::IRenderContext& ctx, bool wind, float leaf_density)
{
    const auto foliage = [&](const velk::color& c) { return tree_material(c, 0.75f, true, wind, kLeafTransmission); };
    const auto bark = [&](const velk::color& c) { return tree_material(c, 0.9f, false, wind, 0.f); };
    //                   seed trunk radius lvl kids first spread ratio radius rise  taper  leaves leaf sizes
    TreeShape oak_shape{ 11u, 22.f, 2.4f,  3,  5,   0.5f, 0.85f, 0.62f, 0.62f, 0.35f, false, 26,  3.0f, 2.2f};
    TreeShape birch_shape{23u, 34.f, 1.3f, 3,  4,   0.4f, 0.55f, 0.58f, 0.60f, -0.15f, false, 22, 2.2f, 1.6f};
    TreeShape pine_shape{37u, 78.f, 1.8f,  2,  9,   0.13f, 1.25f, 0.27f, 0.48f, 0.05f, true,  14,  3.8f, 1.3f};
    TreeShape scots_shape{73u, 84.f, 1.9f, 2,  9,   0.46f, 1.25f, 0.31f, 0.52f, 0.05f, true,  14,  4.0f, 1.4f};
    // Fewer, larger leaves keep a crown's area.
    for (TreeShape* shape : {&oak_shape, &birch_shape, &pine_shape, &scots_shape}) {
        shape->leaves = std::max(1, static_cast<int>(static_cast<float>(shape->leaves) * leaf_density + 0.5f));
        shape->leaf_length /= std::sqrt(leaf_density);
        shape->leaf_width /= std::sqrt(leaf_density);
    }
    NatureTrees trees;
    trees.oak = TreeGrower(oak_shape).build(ctx, bark(velk::color{0.24f, 0.17f, 0.11f, 1.f}), foliage(velk::color{0.11f, 0.26f, 0.05f, 1.f}));
    trees.birch = TreeGrower(birch_shape).build(ctx, bark(velk::color{0.58f, 0.55f, 0.50f, 1.f}), foliage(velk::color{0.26f, 0.38f, 0.08f, 1.f}));
    trees.pine = TreeGrower(pine_shape).build(ctx, bark(velk::color{0.20f, 0.14f, 0.10f, 1.f}), foliage(velk::color{0.04f, 0.16f, 0.07f, 1.f}));
    trees.scots_pine = TreeGrower(scots_shape).build(ctx, bark(velk::color{0.34f, 0.19f, 0.12f, 1.f}), foliage(velk::color{0.07f, 0.18f, 0.06f, 1.f}));
    return trees;
}

velk::IMesh::Ptr build_alpine_boulder(velk::IRenderContext& ctx, float radius, const velk::IMaterial::Ptr& material)
{
    constexpr float kPi = 3.14159265358979323846f;
    constexpr uint32_t kSegs = 20;
    constexpr uint32_t kRings = 14;

    // Angular fractured granite displacement: plane cuts + ridged harmonics + flat bottom.
    const auto surface = [&](float theta, float phi) -> velk::vec3 {
        const velk::vec3 d{std::sin(phi) * std::cos(theta), std::cos(phi), std::sin(phi) * std::sin(theta)};
        // Fractured facets via sharp abs() planes.
        const float f1 = 1.f - std::abs(std::sin(d.x * 2.3f + d.z * 1.9f + 0.4f));
        const float f2 = 1.f - std::abs(std::cos(d.y * 2.9f - d.x * 2.1f + 1.1f));
        const float f3 = 0.5f + 0.5f * std::sin(d.z * 5.7f + d.y * 4.3f + d.x * 3.1f);
        const float r = radius * (0.70f + 0.24f * f1 + 0.16f * f2 + 0.08f * f3);
        // Slightly squashed vertically and embedded slightly below y = 0 (up is -y).
        const float y = (d.y > 0.25f) ? (d.y * 0.45f) : (d.y * 0.72f);
        return {d.x * r, -radius * 0.35f + y * r, d.z * r * 1.18f};
    };

    velk::vector<Vertex> vertices;
    velk::vector<uint32_t> indices;
    vertices.reserve((kRings + 1) * (kSegs + 1));
    for (uint32_t r = 0; r <= kRings; ++r) {
        const float phi = static_cast<float>(r) / static_cast<float>(kRings) * kPi;
        for (uint32_t s = 0; s <= kSegs; ++s) {
            const float theta = static_cast<float>(s) / static_cast<float>(kSegs) * kPi * 2.f;
            const velk::vec3 p = surface(theta, phi);
            constexpr float kStep = 0.03f;
            const velk::vec3 a = surface(theta + kStep, phi);
            const velk::vec3 b = surface(theta - kStep, phi);
            const velk::vec3 c = surface(theta, std::min(phi + kStep, kPi - 0.005f));
            const velk::vec3 d = surface(theta, std::max(phi - kStep, 0.005f));
            const velk::vec3 u{a.x - b.x, a.y - b.y, a.z - b.z};
            const velk::vec3 v{c.x - d.x, c.y - d.y, c.z - d.z};
            velk::vec3 n = velk::vec3::cross(u, v);
            const velk::vec3 from_center{p.x, p.y + radius * 0.35f, p.z};
            if (velk::vec3::dot(n, from_center) < 0.f) n = n * -1.f;
            const float len = velk::vec3::length(n);
            n = len > 1e-6f ? n * (1.f / len) : velk::vec3{0.f, -1.f, 0.f};
            vertices.push_back({{p.x, p.y, p.z}, {n.x, n.y, n.z},
                                {static_cast<float>(s) / static_cast<float>(kSegs), static_cast<float>(r) / static_cast<float>(kRings)},
                                {-std::sin(theta), 0.f, std::cos(theta), 1.f}});
        }
    }
    const uint32_t stride = kSegs + 1;
    for (uint32_t r = 0; r < kRings; ++r) {
        for (uint32_t s = 0; s < kSegs; ++s) {
            const uint32_t i00 = r * stride + s;
            const auto add_tri = [&](uint32_t i0, uint32_t i1, uint32_t i2) {
                const auto& pa = vertices[i0].position;
                const auto& pb = vertices[i1].position;
                const auto& pc = vertices[i2].position;
                const velk::vec3 e1{pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2]};
                const velk::vec3 e2{pc[0] - pa[0], pc[1] - pa[1], pc[2] - pa[2]};
                const velk::vec3 fn = velk::vec3::cross(e1, e2);
                if (velk::vec3::length(fn) < 1e-7f) return;
                const velk::vec3 fc{pa[0], pa[1] + radius * 0.35f, pa[2]};
                const bool outward = velk::vec3::dot(fn, fc) > 0.f;
                indices.push_back(i0);
                indices.push_back(outward ? i1 : i2);
                indices.push_back(outward ? i2 : i1);
            };
            add_tri(i00, i00 + stride, i00 + stride + 1);
            add_tri(i00, i00 + stride + 1, i00 + 1);
        }
    }
    velk::IMeshPrimitive::Ptr prim = TreeGrower::make_primitive(ctx, vertices, indices, material);
    return ctx.get_mesh_builder().build({&prim, 1});
}

velk::IMesh::Ptr build_fern_clump(velk::IRenderContext& ctx, float radius, const velk::IMaterial::Ptr& material)
{
    constexpr int kFronds = 11;
    constexpr int kSegs = 4;
    velk::vector<Vertex> vertices;
    velk::vector<uint32_t> indices;
    uint32_t state = 9187u;
    const auto rng = [&]() -> float {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return static_cast<float>(state % 100000u) / 100000.f;
    };

    for (int f = 0; f < kFronds; ++f) {
        const float angle = static_cast<float>(f) * 2.39996f + (rng() - 0.5f) * 0.35f;
        const float len = radius * (0.72f + 0.48f * rng());
        const float max_w = len * (0.24f + 0.08f * rng());
        const float arch = 0.55f + 0.35f * rng();
        const velk::vec3 out{std::cos(angle), 0.f, std::sin(angle)};
        const velk::vec3 side{-out.z, 0.f, out.x};

        const auto base = static_cast<uint32_t>(vertices.size());
        for (int s = 0; s <= kSegs; ++s) {
            const float u = static_cast<float>(s) / static_cast<float>(kSegs);
            // Graceful parabolic arch: rises steeply (-y), then droops outward toward tip.
            const float horiz = len * (0.12f + 0.88f * u);
            const float height = -len * arch * (u * (1.25f - 0.65f * u));
            const float width = max_w * std::sin(std::clamp(u * 3.14159f, 0.08f, 3.06f)) * (1.f - 0.25f * u);
            const float vfold = width * 0.25f;
            const velk::vec3 spine = out * horiz + velk::vec3{0.f, height, 0.f};
            const velk::vec3 l = spine - side * width + velk::vec3{0.f, vfold, 0.f};
            const velk::vec3 r = spine + side * width + velk::vec3{0.f, vfold, 0.f};
            const velk::vec3 n = velk::vec3::normalize(velk::vec3{out.x * 0.35f, -1.f, out.z * 0.35f});
            vertices.push_back({{l.x, l.y, l.z}, {n.x, n.y, n.z}, {u, 0.f}, {out.x, out.y, out.z, 1.f}});
            vertices.push_back({{spine.x, spine.y, spine.z}, {n.x, n.y, n.z}, {u, 0.5f}, {out.x, out.y, out.z, 1.f}});
            vertices.push_back({{r.x, r.y, r.z}, {n.x, n.y, n.z}, {u, 1.f}, {out.x, out.y, out.z, 1.f}});
        }
        for (int s = 0; s < kSegs; ++s) {
            const uint32_t row0 = base + static_cast<uint32_t>(s) * 3u;
            const uint32_t row1 = row0 + 3u;
            // Left and right strips of the V-folded frond.
            for (uint32_t i : {row0, row0 + 1, row1 + 1, row0, row1 + 1, row1,
                               row0 + 1, row0 + 2, row1 + 2, row0 + 1, row1 + 2, row1 + 1}) {
                indices.push_back(i);
            }
        }
    }
    velk::IMeshPrimitive::Ptr prim = TreeGrower::make_primitive(ctx, vertices, indices, material);
    return ctx.get_mesh_builder().build({&prim, 1});
}

} // namespace velk_samples
