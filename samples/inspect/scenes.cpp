#include "scenes.h"

#include <velk/api/velk.h>
#include <velk/interface/resource/intf_resource_protocol.h>
#include <velk/interface/resource/intf_resource_store.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <velk-render/api/material/material.h>
#include <velk-render/api/material/standard_material.h>
#include <velk-render/api/material/standard_material.h>
#include <velk-render/api/shadow_technique.h>
#include <velk-render/blas.h>
#include <velk-render/interface/intf_surface.h>
#include <velk-scene/api/mesh.h>
#include <velk-scene/api/trait/light.h>
#include <velk-scene/api/visual/cube.h>
#include <velk-scene/api/visual/instanced_mesh.h>
#include <velk-scene/api/visual/mesh.h>
#include <velk-scene/api/visual/sphere.h>
#include <velk-ui/api/trait/fixed_size.h>
#include <velk-ui/plugins/image/api/environment.h>
#include <velk-ui/plugins/text/api/text_visual.h>

#include "../common/nature_trees.h"

namespace inspect {

namespace {

constexpr float kPi = 3.14159265358979323846f;

struct Vertex
{
    float position[3];
    float normal[3];
    float uv[2];
    float tangent[4];
};

constexpr velk::VertexAttribute kAttributes[] = {
    {velk::VertexAttributeSemantic::Position, velk::VertexAttributeFormat::Float3, 0},
    {velk::VertexAttributeSemantic::Normal, velk::VertexAttributeFormat::Float3, 12},
    {velk::VertexAttributeSemantic::TexCoord0, velk::VertexAttributeFormat::Float2, 24},
    {velk::VertexAttributeSemantic::Tangent, velk::VertexAttributeFormat::Float4, 32},
};

velk::aabb bounds_of(const velk::vector<Vertex>& vertices)
{
    velk::vec3 lo{1e30f, 1e30f, 1e30f};
    velk::vec3 hi{-1e30f, -1e30f, -1e30f};
    for (const Vertex& v : vertices) {
        lo = {std::min(lo.x, v.position[0]), std::min(lo.y, v.position[1]), std::min(lo.z, v.position[2])};
        hi = {std::max(hi.x, v.position[0]), std::max(hi.y, v.position[1]), std::max(hi.z, v.position[2])};
    }
    velk::aabb bounds{};
    bounds.position = lo;
    bounds.extent = {hi.x - lo.x, hi.y - lo.y, hi.z - lo.z};
    return bounds;
}

velk::IMesh::Ptr build(velk::IRenderContext& ctx, const velk::vector<Vertex>& vertices, const velk::vector<uint32_t>& indices,
                       const velk::IMaterial::Ptr& material)
{
    const velk::aabb bounds = bounds_of(vertices);
    const auto vertex_count = static_cast<uint32_t>(vertices.size());
    const auto index_count = static_cast<uint32_t>(indices.size());
    auto& builder = ctx.get_mesh_builder();
    auto primitive = builder.build_primitive({kAttributes, 4}, sizeof(Vertex), vertices.data(), vertex_count, indices.data(),
                                             index_count, velk::MeshTopology::TriangleList, bounds);
    primitive->set_rt_blas(velk::build_mesh_blas(reinterpret_cast<const float*>(vertices.data()), sizeof(Vertex), vertex_count,
                                                 indices.data(), index_count / 3));
    velk::MeshPrimitive(primitive).set_material(material);
    velk::IMeshPrimitive::Ptr primitives[] = {primitive};
    return builder.build({primitives, 1});
}

/// Adds a flat grid of cells by cells quads, from @p origin along @p u and @p v, facing @p n.
void add_grid(velk::vector<Vertex>& vertices, velk::vector<uint32_t>& indices, const velk::vec3& origin,
              const velk::vec3& u, const velk::vec3& v, const velk::vec3& n, uint32_t cells)
{
    const auto first = static_cast<uint32_t>(vertices.size());
    for (uint32_t j = 0; j <= cells; ++j) {
        for (uint32_t i = 0; i <= cells; ++i) {
            const float a = static_cast<float>(i) / static_cast<float>(cells);
            const float b = static_cast<float>(j) / static_cast<float>(cells);
            const velk::vec3 p = origin + u * a + v * b;
            vertices.push_back({{p.x, p.y, p.z}, {n.x, n.y, n.z}, {a, b}, {u.x, u.y, u.z, 1.f}});
        }
    }
    // Wound so that the face is seen from where n points.
    const velk::vec3 c{u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x};
    const bool along = c.x * n.x + c.y * n.y + c.z * n.z > 0.f;
    const uint32_t stride = cells + 1;
    for (uint32_t j = 0; j < cells; ++j) {
        for (uint32_t i = 0; i < cells; ++i) {
            const uint32_t i00 = first + j * stride + i;
            const uint32_t i10 = i00 + 1;
            const uint32_t i01 = i00 + stride;
            const uint32_t i11 = i01 + 1;
            for (uint32_t k : along ? std::initializer_list<uint32_t>{i00, i10, i11, i00, i11, i01}
                                    : std::initializer_list<uint32_t>{i00, i11, i10, i00, i01, i11}) {
                indices.push_back(k);
            }
        }
    }
}

/// A value from -0.5 to 0.5 that depends only on @p i and @p salt.
float jitter(long i, float salt)
{
    const float x = std::sin(static_cast<float>(i) * 12.9898f + salt * 78.233f) * 43758.5453f;
    return x - std::floor(x) - 0.5f;
}

/// A flat square on y = 0, @p size across, centered on the origin, facing up (-y).
velk::IMesh::Ptr build_ground(velk::IRenderContext& ctx, float size, uint32_t cells, const velk::IMaterial::Ptr& material)
{
    velk::vector<Vertex> vertices;
    velk::vector<uint32_t> indices;
    add_grid(vertices, indices, {-size * 0.5f, 0.f, -size * 0.5f}, {size, 0.f, 0.f}, {0.f, 0.f, size}, {0.f, -1.f, 0.f}, cells);
    return build(ctx, vertices, indices, material);
}

/// A flat disc on y = 0 around @p center, @p radius across its middle, facing up (-y): @p slices
/// triangles from the center out, each long and thin, as a fan of paving round a corner.
velk::IMesh::Ptr build_fan(velk::IRenderContext& ctx, const velk::vec3& center, float radius, uint32_t slices,
                           const velk::IMaterial::Ptr& material)
{
    velk::vector<Vertex> vertices;
    velk::vector<uint32_t> indices;
    vertices.push_back({{center.x, 0.f, center.z}, {0.f, -1.f, 0.f}, {0.5f, 0.5f}, {1.f, 0.f, 0.f, 1.f}});
    for (uint32_t i = 0; i < slices; ++i) {
        const float a = 2.f * kPi * static_cast<float>(i) / static_cast<float>(slices);
        const float x = std::cos(a);
        const float z = std::sin(a);
        vertices.push_back({{center.x + x * radius, 0.f, center.z + z * radius}, {0.f, -1.f, 0.f}, {0.5f + 0.5f * x, 0.5f + 0.5f * z},
                            {1.f, 0.f, 0.f, 1.f}});
    }
    for (uint32_t i = 0; i < slices; ++i) {
        // Wound so that it is seen from above, as add_grid's ground is.
        indices.push_back(0u);
        indices.push_back(1u + i);
        indices.push_back(1u + (i + 1u) % slices);
    }
    return build(ctx, vertices, indices, material);
}

/// A box standing on y = 0, centered on x and z, each face a grid of cells by cells, into
/// @p vertices and @p indices.
void box_geometry(const velk::vec3& size, uint32_t cells, velk::vector<Vertex>& vertices, velk::vector<uint32_t>& indices)
{
    const float x0 = -size.x * 0.5f;
    const float z0 = -size.z * 0.5f;
    const float y0 = -size.y;
    const velk::vec3 ex{size.x, 0.f, 0.f};
    const velk::vec3 ey{0.f, size.y, 0.f};
    const velk::vec3 ez{0.f, 0.f, size.z};
    add_grid(vertices, indices, {x0, y0, z0}, ex, ez, {0.f, -1.f, 0.f}, cells);
    add_grid(vertices, indices, {x0, 0.f, z0}, ex, ez, {0.f, 1.f, 0.f}, cells);
    add_grid(vertices, indices, {x0, y0, z0}, ex, ey, {0.f, 0.f, -1.f}, cells);
    add_grid(vertices, indices, {x0, y0, -z0}, ex, ey, {0.f, 0.f, 1.f}, cells);
    add_grid(vertices, indices, {x0, y0, z0}, ez, ey, {-1.f, 0.f, 0.f}, cells);
    add_grid(vertices, indices, {-x0, y0, z0}, ez, ey, {1.f, 0.f, 0.f}, cells);
}

/// A box standing on y = 0, centered on x and z, each face a grid of cells by cells.
velk::IMesh::Ptr build_box(velk::IRenderContext& ctx, const velk::vec3& size, uint32_t cells, const velk::IMaterial::Ptr& material)
{
    velk::vector<Vertex> vertices;
    velk::vector<uint32_t> indices;
    box_geometry(size, cells, vertices, indices);
    return build(ctx, vertices, indices, material);
}

/// A lumpy rock @p size across standing on y = 0, from @p segments around and @p rings down.
velk::IMesh::Ptr build_rock(velk::IRenderContext& ctx, float size, uint32_t segments, uint32_t rings,
                            const velk::IMaterial::Ptr& material)
{
    const float radius = size * 0.5f;
    const auto surface = [&](float theta, float phi) {
        const velk::vec3 d{std::sin(phi) * std::cos(theta), std::cos(phi), std::sin(phi) * std::sin(theta)};
        const float lumps = 0.22f * std::sin(d.x * 3.1f + 0.7f) * std::cos(d.z * 2.7f) + 0.11f * std::sin(d.y * 7.3f + d.x * 5.1f)
                            + 0.05f * std::sin(d.z * 17.f + 1.3f) * std::sin(d.x * 19.f + d.y * 13.f);
        const float r = radius * (0.8f + lumps);
        return velk::vec3{d.x * r, -radius + d.y * r, d.z * r};
    };
    velk::vector<Vertex> vertices;
    velk::vector<uint32_t> indices;
    for (uint32_t r = 0; r <= rings; ++r) {
        const float phi = static_cast<float>(r) / static_cast<float>(rings) * kPi;
        for (uint32_t s = 0; s <= segments; ++s) {
            const float theta = static_cast<float>(s) / static_cast<float>(segments) * kPi * 2.f;
            const velk::vec3 p = surface(theta, phi);
            constexpr float kStep = 0.002f;
            const velk::vec3 a = surface(theta + kStep, phi);
            const velk::vec3 b = surface(theta - kStep, phi);
            const velk::vec3 c = surface(theta, std::min(phi + kStep, kPi - kStep));
            const velk::vec3 d = surface(theta, std::max(phi - kStep, kStep));
            const velk::vec3 du = a - b;
            const velk::vec3 dv = c - d;
            velk::vec3 n{du.y * dv.z - du.z * dv.y, du.z * dv.x - du.x * dv.z, du.x * dv.y - du.y * dv.x};
            const velk::vec3 out{p.x, p.y + radius, p.z};
            const float length = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
            const float flip = (n.x * out.x + n.y * out.y + n.z * out.z < 0.f ? -1.f : 1.f) / std::max(length, 1e-9f);
            n = n * flip;
            vertices.push_back({{p.x, p.y, p.z}, {n.x, n.y, n.z}, {0.f, 0.f}, {-std::sin(theta), 0.f, std::cos(theta), 1.f}});
        }
    }
    const uint32_t stride = segments + 1;
    const auto add_triangle = [&](uint32_t i0, uint32_t i1, uint32_t i2) {
        const velk::vec3 a{vertices[i0].position[0], vertices[i0].position[1], vertices[i0].position[2]};
        const velk::vec3 b{vertices[i1].position[0], vertices[i1].position[1], vertices[i1].position[2]};
        const velk::vec3 c{vertices[i2].position[0], vertices[i2].position[1], vertices[i2].position[2]};
        const velk::vec3 e1 = b - a;
        const velk::vec3 e2 = c - a;
        const velk::vec3 n{e1.y * e2.z - e1.z * e2.y, e1.z * e2.x - e1.x * e2.z, e1.x * e2.y - e1.y * e2.x};
        if (n.x == 0.f && n.y == 0.f && n.z == 0.f) {
            return;
        }
        const bool outward = n.x * a.x + n.y * (a.y + radius) + n.z * a.z > 0.f;
        indices.push_back(i0);
        indices.push_back(outward ? i1 : i2);
        indices.push_back(outward ? i2 : i1);
    };
    for (uint32_t r = 0; r < rings; ++r) {
        for (uint32_t s = 0; s < segments; ++s) {
            const uint32_t i00 = r * stride + s;
            add_triangle(i00, i00 + stride, i00 + stride + 1);
            add_triangle(i00, i00 + stride + 1, i00 + 1);
        }
    }
    return build(ctx, vertices, indices, material);
}

/// A tuft @p size across standing on y = 0: @p blades separate thin triangles, about 0.5
/// wide at the base and 3 to 5 tall, leaning a little each its own way.
velk::IMesh::Ptr build_tuft(velk::IRenderContext& ctx, float size, uint32_t blades, const velk::IMaterial::Ptr& material)
{
    velk::vector<Vertex> vertices;
    velk::vector<uint32_t> indices;
    for (uint32_t b = 0; b < blades; ++b) {
        const velk::vec3 base{jitter(b, 0.31f) * size, 0.f, jitter(b, 0.57f) * size};
        const float height = 4.f + jitter(b, 0.83f) * 2.f;
        const float turn = (jitter(b, 1.19f) + 0.5f) * 2.f * kPi;
        const velk::vec3 side{std::cos(turn) * 0.25f, 0.f, std::sin(turn) * 0.25f};
        const velk::vec3 lean{-std::sin(turn) * height * 0.25f, -height, std::cos(turn) * height * 0.25f};
        // Its front's normal, from the order of its corners, so that shading agrees with which side
        // is drawn.
        const velk::vec3 n = velk::vec3::normalize(velk::vec3::cross(side, lean));
        const auto first = static_cast<uint32_t>(vertices.size());
        for (const velk::vec3& p : {base - side, base + side, base + lean}) {
            vertices.push_back({{p.x, p.y, p.z}, {n.x, n.y, n.z}, {0.f, 0.f}, {side.x, side.y, side.z, 1.f}});
        }
        for (uint32_t i : {first, first + 1u, first + 2u}) {
            indices.push_back(i);
        }
    }
    return build(ctx, vertices, indices, material);
}

/// Adds @p element to the scene under its root, as one of the scene's.
void place(SceneBuilder& b, velk::Element& element)
{
    b.scene.add(b.root, element);
    b.out.elements.push_back(element);
}

/// The inside of a room, seen from inside: a face for each of floor, ceiling and back wall in
/// @p white, the left wall in @p left and the right one in @p right; open at z = 0.
void add_room(SceneBuilder& b, const velk::vec3& size, const velk::IMaterial::Ptr& white, const velk::IMaterial::Ptr& left,
              const velk::IMaterial::Ptr& right);

/// Adds @p mesh at @p at, returning its transform.
velk::Trs add_mesh(SceneBuilder& b, const velk::IMesh::Ptr& mesh, const velk::vec3& at)
{
    auto element = velk::create_element();
    auto trs = velk::trait::transform::create_trs();
    trs.set_translate(at);
    auto visual = velk::trait::visual::create_mesh();
    visual.set_mesh(velk::Mesh(mesh));
    element.add_trait(trs);
    element.add_trait(visual);
    place(b, element);
    return trs;
}

/// Adds an instanced visual of @p mesh at @p transforms.
void add_instances(SceneBuilder& b, const velk::IMesh::Ptr& mesh, const velk::vector<velk::InstanceTransform>& transforms)
{
    auto visual = velk::trait::visual::create_instanced_mesh();
    visual.set_mesh(velk::Mesh(mesh));
    visual.add_instances({transforms.data(), transforms.size()});
    auto element = velk::create_element();
    element.add_trait(visual);
    place(b, element);
}

/// A box from @p min, @p size across, drawn as a shape (the cube visual), or with @p as_mesh as
/// the same unit cube mesh scaled to that size.
void add_shape_box(SceneBuilder& b, const velk::vec3& min, const velk::vec3& size, const velk::color& c, bool as_mesh = false)
{
    auto element = velk::create_element();
    auto trs = velk::trait::transform::create_trs();
    trs.set_translate(min);
    element.add_trait(trs);
    velk::Mesh mesh(b.ctx.build_cube());
    mesh.set_material(0, velk::material::create_standard(c, 0.f, 0.9f));
    if (as_mesh) {
        trs.set_scale(size);
        auto visual = velk::trait::visual::create_mesh();
        visual.set_mesh(mesh);
        element.add_trait(visual);
    } else {
        auto visual = velk::trait::visual::create_cube();
        visual.set_mesh(mesh);
        element.add_trait(velk::ui::trait::layout::create_fixed_size(velk::dim::px(size.x), velk::dim::px(size.y), velk::dim::px(size.z)));
        element.add_trait(visual);
    }
    place(b, element);
}

/// A sphere at @p center drawn as a shape (the sphere visual), or with @p as_mesh as the same
/// sphere mesh scaled to that size.
void add_shape_sphere(SceneBuilder& b, const velk::vec3& center, float radius, const velk::color& c, bool as_mesh = false)
{
    auto element = velk::create_element();
    auto trs = velk::trait::transform::create_trs();
    trs.set_translate({center.x - radius, center.y - radius, center.z - radius});
    element.add_trait(trs);
    velk::Mesh mesh(b.ctx.build_sphere(32));
    mesh.set_material(0, velk::material::create_standard(c, 0.f, 0.9f));
    if (as_mesh) {
        trs.set_scale({radius * 2.f, radius * 2.f, radius * 2.f});
        auto visual = velk::trait::visual::create_mesh();
        visual.set_mesh(mesh);
        element.add_trait(visual);
    } else {
        auto visual = velk::trait::visual::create_sphere();
        visual.set_mesh(mesh);
        const auto d = velk::dim::px(radius * 2.f);
        element.add_trait(velk::ui::trait::layout::create_fixed_size(d, d, d));
        element.add_trait(visual);
    }
    place(b, element);
}

/// A sun from @p rotation (degrees), with the shadow technique the reference path traces.
velk::Trs add_sun(SceneBuilder& b, const velk::vec3& rotation, float intensity, float size = 0.f)
{
    auto light = velk::trait::render::create_directional_light(velk::color{1.f, 0.96f, 0.88f, 1.f}, intensity);
    light.add_technique(velk::technique::create_rt_shadow());
    if (size > 0.f) light.set_size(size);
    auto sun = velk::create_element();
    auto trs = velk::trait::transform::create_trs();
    trs.set_rotation(rotation);
    sun.add_trait(trs);
    sun.add_trait(light);
    place(b, sun);
    return trs;
}

/// A point light of @p color at @p position, @p size in radius (0 for a point), with the shadow
/// technique the reference path traces. Returns its transform.
velk::Trs add_point(SceneBuilder& b, const velk::vec3& position, const velk::color& color, float intensity, float range,
                    float size = 0.f)
{
    auto light = velk::trait::render::create_point_light(color, intensity, range);
    light.add_technique(velk::technique::create_rt_shadow());
    if (size > 0.f) light.set_size(size);
    auto element = velk::create_element();
    auto trs = velk::trait::transform::create_trs();
    trs.set_translate(position);
    element.add_trait(trs);
    element.add_trait(light);
    place(b, element);
    return trs;
}

/// A warm white point light at @p position.
velk::Trs add_point(SceneBuilder& b, const velk::vec3& position, float intensity, float range)
{
    return add_point(b, position, velk::color{1.f, 0.96f, 0.88f, 1.f}, intensity, range);
}

/// A warm white spot light at @p position, shining along -z, its cone @p inner to @p outer degrees
/// from its axis, @p size in radius, with the shadow technique the reference path traces. Returns
/// its transform.
velk::Trs add_spot(SceneBuilder& b, const velk::vec3& position, float intensity, float range, float inner, float outer,
                   float size = 0.f)
{
    auto light = velk::trait::render::create_spot_light(velk::color{1.f, 0.96f, 0.88f, 1.f}, intensity, range, inner, outer);
    light.add_technique(velk::technique::create_rt_shadow());
    if (size > 0.f) light.set_size(size);
    auto element = velk::create_element();
    auto trs = velk::trait::transform::create_trs();
    trs.set_translate(position);
    element.add_trait(trs);
    element.add_trait(light);
    place(b, element);
    return trs;
}

/// The bytes of a Radiance HDR file of one colour, for an even sky.
velk::vector<uint8_t> build_flat_hdr(float r, float g, float b)
{
    constexpr int kSkyWidth = 64;
    constexpr int kSkyHeight = 32;
    velk::vector<uint8_t> bytes;
    char header[96];
    const int header_size = std::snprintf(header, sizeof(header), "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y %d +X %d\n", kSkyHeight, kSkyWidth);
    for (int i = 0; i < header_size; ++i) {
        bytes.push_back(static_cast<uint8_t>(header[i]));
    }
    const float largest = std::max({r, g, b});
    int exponent = 0;
    const float scale = largest > 0.f ? std::frexp(largest, &exponent) * 256.f / largest : 0.f;
    for (int i = 0; i < kSkyWidth * kSkyHeight; ++i) {
        bytes.push_back(static_cast<uint8_t>(r * scale));
        bytes.push_back(static_cast<uint8_t>(g * scale));
        bytes.push_back(static_cast<uint8_t>(b * scale));
        bytes.push_back(largest > 0.f ? static_cast<uint8_t>(exponent + 128) : uint8_t{0});
    }
    return bytes;
}

/// An even sky of one colour around the scene, so that no test depends on what none means.
void set_sky(SceneBuilder& b, const char* name, float r, float g, float bl)
{
    const velk::vector<uint8_t> sky = build_flat_hdr(r, g, bl);
    auto protocol = velk::instance().resource_store().find_protocol("memory");
    auto* memory = interface_cast<velk::IMemoryProtocol>(protocol.get());
    if (!memory) {
        return;
    }
    char file[64];
    std::snprintf(file, sizeof(file), "inspect_sky_%s.hdr", name);
    memory->add_file(velk::string_view(file, std::strlen(file)), sky.data(), sky.size());
    char url[96];
    std::snprintf(url, sizeof(url), "env:memory://%s", file);
    auto env = velk::ui::load_environment(velk::string_view(url, std::strlen(url)));
    auto* surface = interface_cast<velk::ISurface>(env.get());
    if (!surface || surface->get_dimensions().x == 0) {
        VELK_LOG(E, "inspect: the sky '%s' did not load", url);
    }
    b.camera.set_environment(env);
}

velk::IMaterial::Ptr standard(float r, float g, float b, float roughness = 0.9f)
{
    return velk::material::create_standard(velk::color{r, g, b, 1.f}, 0.f, roughness);
}

void add_room(SceneBuilder& b, const velk::vec3& size, const velk::IMaterial::Ptr& white, const velk::IMaterial::Ptr& left,
              const velk::IMaterial::Ptr& right)
{
    velk::IRenderContext& ctx = *static_cast<velk::IRenderContext::Ptr>(b.ctx);
    const float x0 = -size.x * 0.5f;
    const float x1 = size.x * 0.5f;
    const float top = -size.y;
    const float back = -size.z;
    constexpr uint32_t kCells = 16;
    velk::vector<Vertex> vertices;
    velk::vector<uint32_t> indices;
    add_grid(vertices, indices, {x0, 0.f, back}, {size.x, 0.f, 0.f}, {0.f, 0.f, size.z}, {0.f, -1.f, 0.f}, kCells);
    add_grid(vertices, indices, {x0, top, back}, {size.x, 0.f, 0.f}, {0.f, 0.f, size.z}, {0.f, 1.f, 0.f}, kCells);
    add_grid(vertices, indices, {x0, top, back}, {size.x, 0.f, 0.f}, {0.f, size.y, 0.f}, {0.f, 0.f, 1.f}, kCells);
    add_mesh(b, build(ctx, vertices, indices, white), {});
    velk::vector<Vertex> lv;
    velk::vector<uint32_t> li;
    add_grid(lv, li, {x0, top, back}, {0.f, 0.f, size.z}, {0.f, size.y, 0.f}, {1.f, 0.f, 0.f}, kCells);
    add_mesh(b, build(ctx, lv, li, left), {});
    velk::vector<Vertex> rv;
    velk::vector<uint32_t> ri;
    add_grid(rv, ri, {x1, top, back}, {0.f, 0.f, size.z}, {0.f, size.y, 0.f}, {-1.f, 0.f, 0.f}, kCells);
    add_mesh(b, build(ctx, rv, ri, right), {});
}

velk::IRenderContext& raw(SceneBuilder& b)
{
    return *static_cast<velk::IRenderContext::Ptr>(b.ctx);
}

/// A box as an importer builds one: a buffer of its own and a primitive in it with its counts,
/// layout and bounds, without a ray tree. Its bytes go with the buffer, or with @p late above 0
/// to an empty buffer at that frame (BuiltScene::late).
velk::IMesh::Ptr build_box_in_buffer(SceneBuilder& b, const velk::vec3& size, uint32_t cells, const velk::IMaterial::Ptr& material,
                                     long late)
{
    velk::vector<Vertex> vertices;
    velk::vector<uint32_t> indices;
    box_geometry(size, cells, vertices, indices);
    const size_t vbo_size = vertices.size() * sizeof(Vertex);
    const size_t ibo_size = indices.size() * sizeof(uint32_t);
    auto& builder = raw(b).get_mesh_builder();
    auto buffer = late > 0 ? builder.build_buffer(nullptr, 0, nullptr, 0)
                           : builder.build_buffer(vertices.data(), vbo_size, indices.data(), ibo_size);
    auto primitive = builder.build_primitive_in_buffer(buffer, 0, static_cast<uint32_t>(vertices.size()), 0,
                                                       static_cast<uint32_t>(indices.size()), {kAttributes, 4}, sizeof(Vertex),
                                                       velk::MeshTopology::TriangleList, bounds_of(vertices));
    velk::MeshPrimitive(primitive).set_material(material);
    if (late > 0) {
        LateBytes bytes;
        bytes.buffer = buffer;
        bytes.vbo.resize(vbo_size);
        std::memcpy(bytes.vbo.data(), vertices.data(), vbo_size);
        bytes.ibo.resize(ibo_size);
        std::memcpy(bytes.ibo.data(), indices.data(), ibo_size);
        bytes.frame = late;
        b.out.late.push_back(std::move(bytes));
    }
    velk::IMeshPrimitive::Ptr primitives[] = {primitive};
    return builder.build({primitives, 1});
}

// The scenes, simplest first.

/// One box on a plane under a sun: one hard shadow edge.
void build_cube(SceneBuilder& b)
{
    set_sky(b, "cube", 0.2f, 0.25f, 0.33f);
    add_sun(b, {50.f, 30.f, 0.f}, 0.8f);
    add_mesh(b, build_ground(raw(b), 1200.f, 64, standard(0.5f, 0.5f, 0.5f)), {});
    add_mesh(b, build_box(raw(b), {80.f, 80.f, 80.f}, 8, standard(0.75f, 0.75f, 0.75f)), {});
}

/// The frame the late box of late_bytes gets its bytes: before the first frame verify judges.
constexpr long kLateBytesFrame = 5;

/// Two boxes as an importer builds them under a sun, the right one's bytes given only at
/// kLateBytesFrame, or with @p reference from the start: drawn, shadowed and casting its shadow
/// once they arrive.
void build_late_bytes_with(SceneBuilder& b, bool reference)
{
    set_sky(b, "late_bytes", 0.2f, 0.25f, 0.33f);
    add_sun(b, {50.f, 30.f, 0.f}, 0.8f);
    add_mesh(b, build_ground(raw(b), 1200.f, 64, standard(0.5f, 0.5f, 0.5f)), {});
    add_mesh(b, build_box_in_buffer(b, {60.f, 60.f, 60.f}, 8, standard(0.75f, 0.75f, 0.75f), 0), {-70.f, 0.f, 0.f});
    add_mesh(b, build_box_in_buffer(b, {60.f, 60.f, 60.f}, 8, standard(0.75f, 0.75f, 0.75f), reference ? 0 : kLateBytesFrame),
             {70.f, 0.f, 0.f});
}

void build_late_bytes(SceneBuilder& b)
{
    build_late_bytes_with(b, false);
}

void build_late_bytes_reference(SceneBuilder& b)
{
    build_late_bytes_with(b, true);
}

/// Boxes of several sizes, some close together, under a sun and a point light: soft shadows,
/// shadows of two lights, contact shadows.
void build_cubes(SceneBuilder& b)
{
    set_sky(b, "cubes", 0.1f, 0.12f, 0.16f);
    add_sun(b, {50.f, 30.f, 0.f}, 0.5f);
    add_point(b, {-150.f, -150.f, 60.f}, 1.2f, 800.f);
    add_mesh(b, build_ground(raw(b), 1200.f, 64, standard(0.5f, 0.5f, 0.5f)), {});
    const auto box = [&](const velk::vec3& size, const velk::vec3& at) {
        add_mesh(b, build_box(raw(b), size, 8, standard(0.75f, 0.75f, 0.75f)), at);
    };
    box({60.f, 100.f, 60.f}, {0.f, 0.f, 0.f});
    box({40.f, 40.f, 40.f}, {-120.f, 0.f, 40.f});
    box({70.f, 30.f, 70.f}, {110.f, 0.f, -30.f});
    box({30.f, 60.f, 30.f}, {40.f, 0.f, 120.f});
    box({90.f, 20.f, 40.f}, {-60.f, 0.f, -120.f});
    box({12.f, 12.f, 12.f}, {48.f, 0.f, 0.f});
}

/// The shapes layout, its objects as shapes or with @p as_mesh as meshes.
void build_shapes_as(SceneBuilder& b, bool as_mesh)
{
    set_sky(b, "shapes", 0.1f, 0.12f, 0.16f);
    add_sun(b, {50.f, 30.f, 0.f}, 0.5f);
    add_point(b, {-150.f, -150.f, 60.f}, 1.2f, 800.f);
    const velk::color grey{0.5f, 0.5f, 0.5f, 1.f};
    const velk::color white{0.75f, 0.75f, 0.75f, 1.f};
    add_shape_box(b, {-600.f, 0.f, -600.f}, {1200.f, 4.f, 1200.f}, grey, as_mesh);
    const auto box = [&](const velk::vec3& size, const velk::vec3& at) {
        add_shape_box(b, {at.x - size.x * 0.5f, -size.y, at.z - size.z * 0.5f}, size, white, as_mesh);
    };
    box({60.f, 100.f, 60.f}, {0.f, 0.f, 0.f});
    box({40.f, 40.f, 40.f}, {-120.f, 0.f, 40.f});
    box({70.f, 30.f, 70.f}, {110.f, 0.f, -30.f});
    add_shape_sphere(b, {40.f, -30.f, 120.f}, 30.f, white, as_mesh);
    add_shape_sphere(b, {-60.f, -20.f, -120.f}, 20.f, white, as_mesh);
}

/// The same layout as cubes, every object a shape (cube and sphere visuals) instead of a mesh,
/// the ground too. Its reference is the same layout of meshes, which should look the same.
void build_shapes(SceneBuilder& b)
{
    build_shapes_as(b, false);
}

void build_shapes_meshes(SceneBuilder& b)
{
    build_shapes_as(b, true);
}

/// A closed room with a red and a green wall and two boxes, lit by a point light under its
/// ceiling, and no sky: bounce light and colour bleeding.
void build_cornell(SceneBuilder& b)
{
    set_sky(b, "cornell", 0.f, 0.f, 0.f);
    add_point(b, {0.f, -270.f, -150.f}, 1.f, 800.f);
    add_room(b, {300.f, 300.f, 300.f}, standard(0.73f, 0.73f, 0.73f), standard(0.63f, 0.06f, 0.05f),
             standard(0.12f, 0.45f, 0.15f));
    add_mesh(b, build_box(raw(b), {80.f, 180.f, 80.f}, 8, standard(0.73f, 0.73f, 0.73f)), {-55.f, 0.f, -190.f});
    add_mesh(b, build_box(raw(b), {80.f, 80.f, 80.f}, 8, standard(0.73f, 0.73f, 0.73f)), {60.f, 0.f, -100.f});
}

/// Four metal panels of rising roughness on a rough plane under a sun, with coloured boxes in
/// front of them, a metal one among them, and one behind the camera that only the panels show:
/// reflections, sharp to blurred.
void build_mirror(SceneBuilder& b)
{
    set_sky(b, "mirror", 0.2f, 0.25f, 0.33f);
    add_sun(b, {50.f, 30.f, 0.f}, 0.8f);
    add_mesh(b, build_ground(raw(b), 1200.f, 64, standard(0.5f, 0.5f, 0.5f)), {});
    const float roughness[4] = {0.02f, 0.1f, 0.25f, 0.5f};
    for (int i = 0; i < 4; ++i) {
        auto metal = velk::material::create_standard(velk::color{0.9f, 0.92f, 0.95f, 1.f}, 1.f, roughness[i]);
        add_mesh(b, build_box(raw(b), {70.f, 120.f, 4.f}, 8, metal), {-120.f + static_cast<float>(i) * 80.f, 0.f, -100.f});
    }
    add_mesh(b, build_box(raw(b), {40.f, 40.f, 40.f}, 8, standard(0.7f, 0.15f, 0.1f)), {-70.f, 0.f, 20.f});
    add_mesh(b, build_box(raw(b), {30.f, 60.f, 30.f}, 8, standard(0.15f, 0.55f, 0.2f)), {60.f, 0.f, 0.f});
    auto gold = velk::material::create_standard(velk::color{0.95f, 0.7f, 0.4f, 1.f}, 0.9f, 0.15f);
    add_mesh(b, build_box(raw(b), {30.f, 30.f, 30.f}, 8, gold), {0.f, 0.f, 60.f});
    add_mesh(b, build_box(raw(b), {80.f, 80.f, 80.f}, 8, standard(0.15f, 0.25f, 0.7f)), {0.f, 0.f, 520.f});
}

/// The mirror scene with a box moving across in front of the panels over the first frames, then
/// standing still, the lights fixed: reflections that follow what moves when no light changes.
void build_mirror_moving(SceneBuilder& b)
{
    build_mirror(b);
    const velk::vec3 from{-200.f, 0.f, -40.f};
    b.out.frames = 120;
    b.out.movers.push_back(
        {add_mesh(b, build_box(raw(b), {40.f, 50.f, 40.f}, 8, standard(0.8f, 0.8f, 0.2f)), from), from, {200.f, 0.f, -40.f}});
}

/// A spot light behind the camera shining away from the scene onto a white wall, no sky, and in
/// view a mirror and a white diffuse panel side by side on a plane: no direct light on anything in
/// view, so the mirror shows the reflection of the lit wall alone and the panel its bounce alone.
void build_offscreen_light(SceneBuilder& b)
{
    set_sky(b, "offscreen_light", 0.f, 0.f, 0.f);
    add_mesh(b, build_ground(raw(b), 1200.f, 64, standard(0.5f, 0.5f, 0.5f)), {});
    add_mesh(b, build_box(raw(b), {1000.f, 400.f, 8.f}, 16, standard(0.8f, 0.8f, 0.8f)), {0.f, 0.f, 560.f});
    auto mirror = velk::material::create_standard(velk::color{0.9f, 0.92f, 0.95f, 1.f}, 1.f, 0.02f);
    add_mesh(b, build_box(raw(b), {140.f, 160.f, 4.f}, 8, mirror), {-90.f, 0.f, -100.f});
    add_mesh(b, build_box(raw(b), {140.f, 160.f, 4.f}, 8, standard(0.8f, 0.8f, 0.8f)), {90.f, 0.f, -100.f});
    velk::Trs spot = add_spot(b, {0.f, -150.f, 420.f}, 2.f, 900.f, 40.f, 60.f);
    spot.set_rotation({0.f, 180.f, 0.f});
}

/// A fence of thin boards and a canopy of small leaves under a sun: detail near the size of
/// the light's spacing.
void build_thin(SceneBuilder& b)
{
    set_sky(b, "thin", 0.2f, 0.25f, 0.33f);
    add_sun(b, {50.f, 30.f, 0.f}, 0.8f);
    add_mesh(b, build_ground(raw(b), 1200.f, 64, standard(0.5f, 0.5f, 0.5f)), {});
    const velk::IMesh::Ptr board = build_box(raw(b), {3.f, 90.f, 3.f}, 2, standard(0.6f, 0.45f, 0.3f));
    for (int i = 0; i < 25; ++i) {
        add_mesh(b, board, {-150.f + static_cast<float>(i) * 12.f, 0.f, 40.f});
    }
    const velk::IMesh::Ptr leaf = build_box(raw(b), {8.f, 1.f, 8.f}, 1, standard(0.2f, 0.45f, 0.15f));
    for (int z = 0; z < 12; ++z) {
        for (int x = 0; x < 12; ++x) {
            add_mesh(b, leaf, {-96.f + static_cast<float>(x) * 16.f, -140.f, -200.f + static_cast<float>(z) * 16.f});
        }
    }
}

/// A box moving across the plane over the first frames, then standing still: how light
/// follows what moves, and settles once it stops.
void build_moving(SceneBuilder& b)
{
    set_sky(b, "moving", 0.2f, 0.25f, 0.33f);
    add_sun(b, {50.f, 30.f, 0.f}, 0.8f);
    add_mesh(b, build_ground(raw(b), 1200.f, 64, standard(0.5f, 0.5f, 0.5f)), {});
    add_mesh(b, build_box(raw(b), {50.f, 50.f, 50.f}, 8, standard(0.75f, 0.75f, 0.75f)), {-120.f, 0.f, -20.f});
    const velk::vec3 from{-200.f, 0.f, 60.f};
    b.out.frames = 120;
    b.out.movers.push_back(
        {add_mesh(b, build_box(raw(b), {60.f, 60.f, 60.f}, 8, standard(0.75f, 0.75f, 0.75f)), from), from, {150.f, 0.f, 60.f}});
}

/// The moving box's scene under a dim sky, lit only by a red and a blue point light that move
/// past each other while the box moves, then all stand still: coloured light and shadows that
/// follow moving lights and a moving box at once.
void build_moving_lights(SceneBuilder& b)
{
    set_sky(b, "moving_lights", 0.03f, 0.035f, 0.045f);
    add_mesh(b, build_ground(raw(b), 1200.f, 64, standard(0.5f, 0.5f, 0.5f)), {});
    add_mesh(b, build_box(raw(b), {50.f, 50.f, 50.f}, 8, standard(0.75f, 0.75f, 0.75f)), {-120.f, 0.f, -20.f});
    const velk::vec3 box_from{-200.f, 0.f, 60.f};
    b.out.frames = 120;
    b.out.movers.push_back({add_mesh(b, build_box(raw(b), {60.f, 60.f, 60.f}, 8, standard(0.75f, 0.75f, 0.75f)), box_from),
                            box_from, {150.f, 0.f, 60.f}});
    const velk::vec3 red_from{-220.f, -60.f, 120.f};
    const velk::vec3 blue_from{220.f, -80.f, -120.f};
    b.out.movers.push_back({add_point(b, red_from, velk::color{1.f, 0.15f, 0.1f, 1.f}, 1.5f, 700.f), red_from, {120.f, -60.f, 120.f}});
    b.out.movers.push_back({add_point(b, blue_from, velk::color{0.15f, 0.3f, 1.f, 1.f}, 1.5f, 700.f), blue_from,
                            {-120.f, -80.f, -120.f}});
}

/// A row of posts lit by two sized point lights of equal strength, a white and a blue one, and a
/// weaker green one low, off to the left and in front, under a dim sky. Still until frame 39; at
/// frame 40 a box jumps across in one frame; from frame 50 the blue light moves toward the middle.
/// Where the first two are equally strong moves across the posts' shadows, and the green one is
/// the third strongest light where its posts' shadows fall.
void build_rank_swap(SceneBuilder& b)
{
    set_sky(b, "rank_swap", 0.03f, 0.035f, 0.045f);
    add_mesh(b, build_ground(raw(b), 1200.f, 64, standard(0.5f, 0.5f, 0.5f)), {});
    const velk::IMesh::Ptr post = build_box(raw(b), {12.f, 90.f, 12.f}, 4, standard(0.75f, 0.75f, 0.75f));
    for (int i = 0; i < 5; ++i) add_mesh(b, post, {-120.f + static_cast<float>(i) * 60.f, 0.f, -40.f});
    b.out.frames = 120;
    const velk::vec3 box_from{-100.f, 0.f, 60.f};
    b.out.movers.push_back({add_mesh(b, build_box(raw(b), {50.f, 50.f, 50.f}, 8, standard(0.75f, 0.75f, 0.75f)), box_from),
                            box_from, {40.f, 0.f, 60.f}, 39, 40});
    add_point(b, {-160.f, -110.f, 60.f}, velk::color{1.f, 0.9f, 0.8f, 1.f}, 0.8f, 700.f, 6.f);
    const velk::vec3 blue_from{160.f, -110.f, 60.f};
    b.out.movers.push_back({add_point(b, blue_from, velk::color{0.8f, 0.9f, 1.f, 1.f}, 0.8f, 700.f, 6.f), blue_from,
                            {40.f, -110.f, 60.f}, 50, 120});
    add_point(b, {-250.f, -50.f, 150.f}, velk::color{0.2f, 1.f, 0.2f, 1.f}, 0.5f, 700.f, 3.f);
}

/// rank_swap's posts under a dim sky and three point lights, still, each changed at a frame: at 40
/// the left one's colour at the same luminance (red to blue), at 80 the right one's intensity
/// halved, at 120 the front one taken out of the scene. Shading that changes with no shadow
/// moving.
void build_light_steps(SceneBuilder& b)
{
    set_sky(b, "light_steps", 0.03f, 0.035f, 0.045f);
    add_mesh(b, build_ground(raw(b), 1200.f, 64, standard(0.5f, 0.5f, 0.5f)), {});
    const velk::IMesh::Ptr post = build_box(raw(b), {12.f, 90.f, 12.f}, 4, standard(0.75f, 0.75f, 0.75f));
    for (int i = 0; i < 5; ++i) add_mesh(b, post, {-120.f + static_cast<float>(i) * 60.f, 0.f, -40.f});
    b.out.frames = 160;
    const auto add_stepped = [&](const velk::vec3& at, const velk::color& c, float intensity, float size, long frame) -> LightStep& {
        auto light = velk::trait::render::create_point_light(c, intensity, 700.f);
        light.add_technique(velk::technique::create_rt_shadow());
        light.set_size(size);
        auto element = velk::create_element();
        auto trs = velk::trait::transform::create_trs();
        trs.set_translate(at);
        element.add_trait(trs);
        element.add_trait(light);
        place(b, element);
        LightStep s;
        s.light = light;
        s.element = element;
        s.scene = b.scene;
        s.root = b.root;
        s.frame = frame;
        s.before_color = c;
        s.before_intensity = intensity;
        s.color = c;
        s.intensity = intensity;
        b.out.light_steps.push_back(s);
        return b.out.light_steps.back();
    };
    // Luminance 0.4488 before and after (0.2126 r + 0.7152 g + 0.0722 b).
    add_stepped({-160.f, -110.f, 60.f}, velk::color{1.f, 0.3f, 0.3f, 1.f}, 0.8f, 6.f, 40).color = velk::color{0.25f, 0.4521f, 1.f, 1.f};
    add_stepped({160.f, -110.f, 60.f}, velk::color{0.9f, 0.9f, 0.9f, 1.f}, 0.8f, 6.f, 80).intensity = 0.4f;
    // Last among the root's children, so that taking it out leaves the other lights' order.
    add_stepped({0.f, -60.f, 160.f}, velk::color{0.9f, 1.f, 0.8f, 1.f}, 0.5f, 3.f, 120).removes = true;
}

/// A row of posts on a plane under a sun of size 2, as wide as fluent's, and a box moving
/// through their shadows, then standing still: soft shadows that follow a moving box.
void build_soft(SceneBuilder& b)
{
    set_sky(b, "soft", 0.2f, 0.25f, 0.33f);
    add_sun(b, {50.f, 30.f, 0.f}, 0.8f, 2.f);
    add_mesh(b, build_ground(raw(b), 1200.f, 64, standard(0.5f, 0.5f, 0.5f)), {});
    const velk::IMesh::Ptr post = build_box(raw(b), {12.f, 90.f, 12.f}, 4, standard(0.75f, 0.75f, 0.75f));
    for (int i = 0; i < 7; ++i) add_mesh(b, post, {-150.f + static_cast<float>(i) * 50.f, 0.f, -60.f});
    const velk::vec3 from{-200.f, 0.f, 40.f};
    b.out.frames = 120;
    b.out.movers.push_back(
        {add_mesh(b, build_box(raw(b), {60.f, 60.f, 60.f}, 8, standard(0.75f, 0.75f, 0.75f)), from), from, {150.f, 0.f, 40.f}});
}

/// A post and a box on a plane under a sun of size 2 and a point light of no size, a cooler one:
/// the point light's sharp shadows crossing the sun's penumbras.
void build_mixed_lights(SceneBuilder& b)
{
    set_sky(b, "mixed_lights", 0.2f, 0.25f, 0.33f);
    add_sun(b, {50.f, 30.f, 0.f}, 0.6f, 2.f);
    add_point(b, {140.f, -150.f, 60.f}, velk::color{0.8f, 0.9f, 1.f, 1.f}, 1.f, 800.f);
    add_mesh(b, build_ground(raw(b), 1200.f, 64, standard(0.5f, 0.5f, 0.5f)), {});
    add_mesh(b, build_box(raw(b), {12.f, 90.f, 12.f}, 4, standard(0.75f, 0.75f, 0.75f)), {-20.f, 0.f, -40.f});
    add_mesh(b, build_box(raw(b), {60.f, 60.f, 60.f}, 8, standard(0.75f, 0.75f, 0.75f)), {90.f, 0.f, -90.f});
}

/// A rock of see-through glass, turned, stretched and set off to one side, on a ground under a
/// point light and a dim sky: a blended mesh whose clusters rays see, claiming its light from its
/// first frame.
void build_blended(SceneBuilder& b)
{
    set_sky(b, "blended", 0.05f, 0.06f, 0.08f);
    add_mesh(b, build_ground(raw(b), 1200.f, 64, standard(0.5f, 0.5f, 0.5f)), {});
    const velk::IMaterial::Ptr glass = velk::material::create_standard(velk::color{0.3f, 0.6f, 0.9f, 0.55f}, 0.f, 0.4f);
    velk::Material options(interface_pointer_cast<velk::IObject>(glass));
    options.options().set_alpha_mode(velk::AlphaMode::Blend);
    velk::Trs rock = add_mesh(b, build_rock(raw(b), 70.f, 48, 24, glass), {60.f, 0.f, -40.f});
    rock.set_rotation({20.f, 35.f, -15.f});
    rock.set_scale({1.6f, 0.8f, 1.2f});
    add_point(b, {-40.f, -180.f, 80.f}, velk::color{1.f, 0.96f, 0.88f, 1.f}, 1.f, 800.f);
}

/// Four see-through panes standing one behind the other, each shifted to the side so that they
/// overlap in part, under a sun and three coloured point lights before them, and a post between
/// the lights and the panes: several lit blended layers over the same pixels, the post's shadow
/// on each.
void build_blended_layers(SceneBuilder& b)
{
    set_sky(b, "blended_layers", 0.05f, 0.06f, 0.08f);
    add_mesh(b, build_ground(raw(b), 1200.f, 64, standard(0.5f, 0.5f, 0.5f)), {});
    const velk::color tints[4] = {{0.3f, 0.6f, 0.9f, 0.45f}, {0.9f, 0.5f, 0.3f, 0.45f}, {0.4f, 0.9f, 0.4f, 0.45f},
                                  {0.85f, 0.85f, 0.85f, 0.45f}};
    for (int i = 0; i < 4; ++i) {
        const velk::IMaterial::Ptr glass = velk::material::create_standard(tints[i], 0.f, 0.3f);
        velk::Material options(interface_pointer_cast<velk::IObject>(glass));
        options.options().set_alpha_mode(velk::AlphaMode::Blend);
        add_mesh(b, build_box(raw(b), {180.f, 150.f, 2.f}, 8, glass),
                 {-75.f + static_cast<float>(i) * 50.f, 0.f, -20.f - static_cast<float>(i) * 30.f});
    }
    add_mesh(b, build_box(raw(b), {14.f, 200.f, 14.f}, 4, standard(0.6f, 0.45f, 0.3f)), {-20.f, 0.f, 60.f});
    add_sun(b, {50.f, 30.f, 0.f}, 0.4f);
    add_point(b, {-160.f, -190.f, 170.f}, velk::color{1.f, 0.85f, 0.7f, 1.f}, 1.f, 800.f);
    add_point(b, {10.f, -220.f, 200.f}, velk::color{0.7f, 0.8f, 1.f, 1.f}, 1.f, 800.f);
    add_point(b, {170.f, -170.f, 160.f}, velk::color{1.f, 1.f, 1.f, 1.f}, 0.8f, 800.f);
}

/// A fence of thin boards under one sized point light and a dim sky, and a thin board moving
/// across before the fence, then standing still: penumbras of thin blockers under a local light,
/// following a thin mover.
void build_thin_local(SceneBuilder& b)
{
    set_sky(b, "thin_local", 0.03f, 0.035f, 0.045f);
    add_mesh(b, build_ground(raw(b), 1200.f, 64, standard(0.5f, 0.5f, 0.5f)), {});
    const velk::IMesh::Ptr board = build_box(raw(b), {3.f, 90.f, 3.f}, 2, standard(0.6f, 0.45f, 0.3f));
    for (int i = 0; i < 9; ++i) add_mesh(b, board, {-80.f + static_cast<float>(i) * 20.f, 0.f, -40.f});
    add_point(b, {0.f, -160.f, 120.f}, velk::color{1.f, 0.96f, 0.88f, 1.f}, 1.f, 700.f, 6.f);
    const velk::vec3 from{-150.f, 0.f, 20.f};
    b.out.frames = 120;
    b.out.movers.push_back({add_mesh(b, board, from), from, {150.f, 0.f, 20.f}});
}

/// A building front under a dim night sky, with a railing of thin bars close before it, posts and
/// a bench, and an awning over it, lit by a string of @p lights small sized point lights hanging
/// across, wider than the view, which sway each with its own phase over frames 0 to 80 and 120 to
/// 140 and hang still between and after. A post out of view, under the string's left end, shadows
/// the ground in view. Over frames 150 to 170 a box moves under the still lights. Shadows of
/// swaying lights, of lights that stop, start again and stop, of something moving under lights
/// that just stopped, and of a caster out of view.
void build_sway_lights(SceneBuilder& b, int lights)
{
    set_sky(b, "sway", 0.03f, 0.035f, 0.045f);
    add_mesh(b, build_ground(raw(b), 1600.f, 64, standard(0.5f, 0.48f, 0.45f)), {});
    add_mesh(b, build_box(raw(b), {900.f, 300.f, 40.f}, 24, standard(0.7f, 0.66f, 0.6f)), {0.f, 0.f, -120.f});
    // The awning over the wall, from its face out.
    add_mesh(b, build_box(raw(b), {360.f, 4.f, 60.f}, 8, standard(0.55f, 0.2f, 0.15f)), {0.f, -150.f, -70.f});
    // The railing close before the wall: thin bars and a rail along their tops.
    const velk::IMesh::Ptr bar = build_box(raw(b), {2.f, 60.f, 2.f}, 1, standard(0.25f, 0.25f, 0.27f));
    for (int i = 0; i < 25; ++i) add_mesh(b, bar, {-192.f + static_cast<float>(i) * 16.f, 0.f, -80.f});
    add_mesh(b, build_box(raw(b), {388.f, 3.f, 3.f}, 4, standard(0.25f, 0.25f, 0.27f)), {0.f, -60.f, -80.f});
    // Two posts and a bench before it, and a post out of view to the left.
    const velk::IMesh::Ptr post = build_box(raw(b), {10.f, 110.f, 10.f}, 2, standard(0.3f, 0.3f, 0.32f));
    add_mesh(b, post, {-160.f, 0.f, 30.f});
    add_mesh(b, post, {175.f, 0.f, 0.f});
    add_mesh(b, post, {-320.f, 0.f, 20.f});
    add_mesh(b, build_box(raw(b), {90.f, 4.f, 25.f}, 4, standard(0.45f, 0.32f, 0.2f)), {60.f, -35.f, 10.f});
    for (float x : {20.f, 100.f}) add_mesh(b, build_box(raw(b), {4.f, 35.f, 20.f}, 2, standard(0.25f, 0.25f, 0.27f)), {x, 0.f, 10.f});
    b.out.frames = 200;
    // The string hangs across, sagging toward its middle; each light sways on its own.
    for (int i = 0; i < lights; ++i) {
        const float u = lights > 1 ? static_cast<float>(i) / static_cast<float>(lights - 1) : 0.5f;
        const float x = -420.f + u * 840.f;
        const float sag = 15.f * (1.f - (2.f * u - 1.f) * (2.f * u - 1.f));
        const velk::vec3 at{x, -200.f + sag, 40.f + 6.f * jitter(i, 3.1f)};
        Mover m{add_point(b, at, velk::color{1.f, 0.85f, 0.6f, 1.f}, 2.f / static_cast<float>(lights), 450.f, 2.f), at, at};
        m.sway = {4.f + 2.f * jitter(i, 1.9f), 1.5f, 3.f + 2.f * jitter(i, 5.3f)};
        m.sway_period = 44.f + 12.f * jitter(i, 8.3f);
        m.sway_phase = jitter(i, 2.2f) + 0.5f;
        m.sway_spans = {0, 80, 120, 140};
        b.out.movers.push_back(m);
    }
    const velk::vec3 box_from{-200.f, 0.f, 70.f};
    b.out.movers.push_back(
        {add_mesh(b, build_box(raw(b), {40.f, 40.f, 40.f}, 8, standard(0.75f, 0.75f, 0.75f)), box_from), box_from, {200.f, 0.f, 70.f}, 150, 170});
}

void build_sway(SceneBuilder& b)
{
    build_sway_lights(b, 8);
}

void build_sway_one(SceneBuilder& b)
{
    build_sway_lights(b, 1);
}

void build_sway_dense(SceneBuilder& b)
{
    build_sway_lights(b, 24);
}

/// A white material that also emits white light, @p strength times as bright.
velk::IMaterial::Ptr emissive(float strength)
{
    auto material = standard(0.8f, 0.8f, 0.8f);
    velk::StandardMaterial m(interface_pointer_cast<velk::IStandardMaterial>(material));
    m.emissive().set_factor({1.f, 1.f, 1.f, 1.f});
    m.emissive().set_strength(strength);
    return material;
}

velk::Light add_look_light(SceneBuilder& b, const velk::vec3& position, bool sun, float size, float day, float night);

/// Posts, boxes and a low wall on wide ground under a sun that turns from morning toward noon over
/// frames 0 to 120 and then stands still, and a tall tower far off toward the sun's side of the
/// view: shadows of a moving sun, the tower's falling across the box from far off, and the sun's
/// shadows once it stops.
void build_sun_move(SceneBuilder& b)
{
    set_sky(b, "sun_move", 0.2f, 0.25f, 0.33f);
    add_mesh(b, build_ground(raw(b), 3000.f, 96, standard(0.5f, 0.48f, 0.45f)), {});
    const velk::IMesh::Ptr post = build_box(raw(b), {8.f, 90.f, 8.f}, 2, standard(0.3f, 0.3f, 0.32f));
    for (int i = 0; i < 8; ++i) add_mesh(b, post, {-210.f + static_cast<float>(i) * 60.f, 0.f, -40.f + 25.f * jitter(i, 2.7f)});
    for (int i = 0; i < 5; ++i) {
        const float s = 25.f + 15.f * jitter(i, 4.1f);
        add_mesh(b, build_box(raw(b), {s, s, s}, 4, standard(0.7f, 0.6f, 0.5f)), {-160.f + static_cast<float>(i) * 80.f, 0.f, 60.f});
    }
    add_mesh(b, build_box(raw(b), {300.f, 40.f, 10.f}, 8, standard(0.65f, 0.62f, 0.58f)), {0.f, 0.f, -120.f});
    add_mesh(b, build_box(raw(b), {60.f, 900.f, 60.f}, 8, standard(0.6f, 0.6f, 0.62f)), {-900.f, 0.f, -1400.f});
    b.out.frames = 200;
    const velk::vec3 from{25.f, -60.f, 0.f};
    const velk::vec3 to{60.f, -20.f, 0.f};
    Mover m{add_sun(b, from, 1.f, 1.f), from, to, 0, 120};
    m.rotates = true;
    b.out.movers.push_back(m);
}

/// A wall behind a row of posts under a dim sky, lit from before them by a square area light that
/// moves across over frames 0 to 120 and then stands still: soft shadows of a moving area light
/// sweeping over the wall.
void build_area_move(SceneBuilder& b)
{
    set_sky(b, "area_move", 0.03f, 0.035f, 0.045f);
    add_mesh(b, build_ground(raw(b), 2000.f, 32, standard(0.5f, 0.5f, 0.5f)), {});
    add_mesh(b, build_box(raw(b), {600.f, 220.f, 20.f}, 16, standard(0.7f, 0.68f, 0.64f)), {0.f, 0.f, -120.f});
    const velk::IMesh::Ptr post = build_box(raw(b), {10.f, 160.f, 10.f}, 2, standard(0.35f, 0.35f, 0.37f));
    for (int i = 0; i < 7; ++i) add_mesh(b, post, {-210.f + static_cast<float>(i) * 70.f, 0.f, -40.f});
    b.out.frames = 200;
    auto light = velk::trait::render::create_area_light(velk::color{1.f, 0.96f, 0.88f, 1.f}, 3.f, 40.f, 2000.f);
    light.add_technique(velk::technique::create_rt_shadow());
    auto element = velk::create_element();
    auto trs = velk::trait::transform::create_trs();
    const velk::vec3 from{-220.f, -120.f, 200.f};
    const velk::vec3 to{220.f, -120.f, 200.f};
    trs.set_translate(from);
    element.add_trait(trs);
    element.add_trait(light);
    place(b, element);
    b.out.movers.push_back({trs, from, to, 0, 120});
}

/// A grove of nature's trees some way off under a dim sky, and a point light that moves across
/// above them over frames 0 to 120 and then stands still: shadows of foliage seen from afar,
/// patches of small members, from a moving light.
void build_grove_light(SceneBuilder& b)
{
    set_sky(b, "grove_light", 0.03f, 0.035f, 0.045f);
    add_mesh(b, build_ground(raw(b), 4000.f, 128, standard(0.3f, 0.32f, 0.25f)), {});
    const velk_samples::NatureTrees trees = velk_samples::build_nature_trees(raw(b), true);
    const velk::IMesh::Ptr species[] = {trees.oak, trees.birch, trees.pine};
    velk::vector<velk::InstanceTransform> transforms[3];
    for (long i = 0; i < 40; ++i) {
        const float x = -200.f + (static_cast<float>(i % 8) + 0.6f * jitter(i, 3.1f)) * 55.f;
        const float z = -320.f - (static_cast<float>(i / 8) + 0.6f * jitter(i, 5.9f)) * 55.f;
        const float s = 0.8f + (jitter(i, 8.3f) + 0.5f) * 0.4f;
        const float turn = (jitter(i, 9.7f) + 0.5f) * 2.f * kPi;
        const float c = std::cos(turn) * s;
        const float n = std::sin(turn) * s;
        const auto k = static_cast<size_t>(std::min((jitter(i, 4.4f) + 0.5f) * 3.f, 2.f));
        transforms[k].push_back(velk::InstanceTransform{{{c, 0.f, n, x}, {0.f, s, 0.f, 1.5f}, {-n, 0.f, c, z}}});
    }
    for (size_t k = 0; k < 3; ++k) add_instances(b, species[k], transforms[k]);
    // Tufts of grass among them, small enough from the camera to be patches.
    velk::vector<velk::InstanceTransform> tufts;
    for (long i = 0; i < 60 * 60; ++i) {
        const float x = -240.f + (static_cast<float>(i % 60) + 0.8f * jitter(i, 2.3f)) * 8.f;
        const float z = -300.f - (static_cast<float>(i / 60) + 0.8f * jitter(i, 6.1f)) * 8.f;
        const float turn = (jitter(i, 4.4f) + 0.5f) * 2.f * kPi;
        tufts.push_back(velk::InstanceTransform{{{std::cos(turn), 0.f, std::sin(turn), x}, {0.f, 1.f, 0.f, 0.f},
                                                 {-std::sin(turn), 0.f, std::cos(turn), z}}});
    }
    add_instances(b, build_tuft(raw(b), 12.f, 60, standard(0.35f, 0.5f, 0.2f)), tufts);
    b.out.frames = 200;
    const velk::vec3 from{-320.f, -260.f, -380.f};
    const velk::vec3 to{320.f, -260.f, -520.f};
    b.out.movers.push_back({add_point(b, from, velk::color{1.f, 0.9f, 0.75f, 1.f}, 3.f, 900.f, 2.f), from, to, 0, 120});
}

/// A meadow of grass tufts under a sun, which the camera glides through slowly at their height
/// (its view `glide`); with @p trees also a stand of trees off to one side, whose partition
/// chooses its detail again as the camera passes. Partitions around the camera choosing again,
/// alone or with one farther off that changes.
void build_meadow_with(SceneBuilder& b, bool trees)
{
    set_sky(b, trees ? "meadow_trees" : "meadow", 0.2f, 0.25f, 0.33f);
    add_sun(b, {50.f, 30.f, 0.f}, 0.8f, 2.f);
    add_mesh(b, build_ground(raw(b), 2000.f, 64, standard(0.3f, 0.32f, 0.25f)), {});
    velk::vector<velk::InstanceTransform> tufts;
    for (long i = 0; i < 30 * 30; ++i) {
        const float x = -90.f + (static_cast<float>(i % 30) + 0.8f * jitter(i, 2.3f)) * 6.f;
        const float z = 90.f - (static_cast<float>(i / 30) + 0.8f * jitter(i, 6.1f)) * 6.f;
        const float turn = (jitter(i, 4.4f) + 0.5f) * 2.f * kPi;
        tufts.push_back(velk::InstanceTransform{{{std::cos(turn), 0.f, std::sin(turn), x}, {0.f, 1.f, 0.f, 0.f},
                                                 {-std::sin(turn), 0.f, std::cos(turn), z}}});
    }
    add_instances(b, build_tuft(raw(b), 12.f, 60, standard(0.35f, 0.5f, 0.2f)), tufts);
    if (trees) {
        const velk_samples::NatureTrees nature = velk_samples::build_nature_trees(raw(b), true);
        velk::vector<velk::InstanceTransform> oaks;
        for (long i = 0; i < 6; ++i) {
            const float x = 160.f + (static_cast<float>(i % 3) + 0.6f * jitter(i, 3.1f)) * 40.f;
            const float z = 40.f - (static_cast<float>(i / 3) + 0.6f * jitter(i, 5.9f)) * 40.f;
            oaks.push_back(velk::InstanceTransform{{{1.f, 0.f, 0.f, x}, {0.f, 1.f, 0.f, 1.5f}, {0.f, 0.f, 1.f, z}}});
        }
        add_instances(b, nature.oak, oaks);
    }
    b.out.frames = 240;
}

void build_meadow(SceneBuilder& b)
{
    build_meadow_with(b, false);
}

void build_meadow_trees(SceneBuilder& b)
{
    build_meadow_with(b, true);
}

/// The sway scene's wall and ground under a dark sky, lit only by what emits: six tiny bright
/// orbs, no light of their own, swaying until frame 160 and then still, and with @p others a
/// large dim panel that emits too, and at frame 180 a point light switching on above them. The
/// bounce from small, very bright surfaces that move, from a broad one, and from a light coming
/// on; without the others, from the orbs alone.
void build_emitters_with(SceneBuilder& b, bool others)
{
    set_sky(b, others ? "emitters" : "emitters_orbs", 0.01f, 0.012f, 0.015f);
    add_mesh(b, build_ground(raw(b), 1600.f, 64, standard(0.5f, 0.48f, 0.45f)), {});
    add_mesh(b, build_box(raw(b), {900.f, 300.f, 40.f}, 24, standard(0.7f, 0.66f, 0.6f)), {0.f, 0.f, -120.f});
    if (others) add_mesh(b, build_box(raw(b), {120.f, 80.f, 4.f}, 4, emissive(1.f)), {-260.f, -40.f, -98.f});
    b.out.frames = 240;
    const velk::IMesh::Ptr orb = build_box(raw(b), {3.f, 3.f, 3.f}, 1, emissive(67.f));
    for (int i = 0; i < 6; ++i) {
        const velk::vec3 at{-250.f + static_cast<float>(i) * 100.f, -110.f + 10.f * jitter(i, 4.1f), 40.f + 6.f * jitter(i, 3.1f)};
        Mover m{add_mesh(b, orb, at), at, at};
        m.sway = {6.f + 2.f * jitter(i, 1.9f), 2.f, 4.f + 2.f * jitter(i, 5.3f)};
        m.sway_period = 44.f + 12.f * jitter(i, 8.3f);
        m.sway_phase = jitter(i, 2.2f) + 0.5f;
        m.sway_spans = {0, 160};
        b.out.movers.push_back(m);
    }
    if (!others) return;
    add_look_light(b, {0.f, -180.f, 60.f}, false, 2.f, 0.f, 1.5f);
    b.out.night_from = 180;
    b.out.night_to = 240;
}

void build_emitters(SceneBuilder& b)
{
    build_emitters_with(b, true);
}

void build_emitters_orbs(SceneBuilder& b)
{
    build_emitters_with(b, false);
}

/// A street of posts and crates leading into a corridor of boxes under a dim night sky, and a
/// spot light low on the street driving from behind the camera along it into the corridor
/// throughout, as a car's headlight: shadows of a light that never stops, crossing what it has
/// not lit before.
void build_headlight(SceneBuilder& b)
{
    set_sky(b, "headlight", 0.03f, 0.035f, 0.045f);
    add_mesh(b, build_ground(raw(b), 2400.f, 96, standard(0.45f, 0.44f, 0.42f)), {});
    const velk::IMesh::Ptr post = build_box(raw(b), {6.f, 90.f, 6.f}, 2, standard(0.3f, 0.3f, 0.32f));
    for (int i = 0; i < 10; ++i) {
        const float z = 200.f - static_cast<float>(i) * 70.f;
        add_mesh(b, post, {-70.f, 0.f, z});
        add_mesh(b, post, {70.f, 0.f, z - 35.f});
    }
    for (int i = 0; i < 6; ++i) {
        const float s = 16.f + 8.f * jitter(i, 4.4f);
        add_mesh(b, build_box(raw(b), {s, s, s}, 4, standard(0.55f, 0.4f, 0.25f)), {40.f * jitter(i, 1.1f), 0.f, 120.f - static_cast<float>(i) * 90.f});
    }
    // The corridor at the street's end: boxes along both sides, a beam across.
    const velk::IMesh::Ptr side = build_box(raw(b), {40.f, 120.f, 60.f}, 8, standard(0.65f, 0.62f, 0.58f));
    for (int i = 0; i < 4; ++i) {
        const float z = -560.f - static_cast<float>(i) * 80.f;
        add_mesh(b, side, {-90.f, 0.f, z});
        add_mesh(b, side, {90.f, 0.f, z});
    }
    add_mesh(b, build_box(raw(b), {220.f, 10.f, 10.f}, 4, standard(0.4f, 0.4f, 0.42f)), {0.f, -110.f, -600.f});
    b.out.frames = 200;
    const velk::vec3 from{0.f, -30.f, 420.f};
    b.out.movers.push_back({add_spot(b, from, 2.5f, 900.f, 18.f, 28.f, 1.f), from, {0.f, -30.f, -560.f}});
}

/// Paving of long thin triangles fanned round a corner, under a sun of size 2 as bistro's, with
/// a tall block whose shadow crosses it with a wide penumbra, buildings all round, a few posts and
/// a thin board as a sign: shadows on long thin triangles, settled, coming into view, and on
/// turning back after long enough away that what was out of view went (the turn view).
// The paving scene, its ground the fan of long thin triangles or, as a control, a square grid of
// as many triangles over the same place.
void build_paving(SceneBuilder& b, bool fan)
{
    set_sky(b, "pavement", 0.2f, 0.25f, 0.33f);
    add_sun(b, {50.f, 30.f, 0.f}, 0.8f, 2.f);
    if (fan) {
        add_mesh(b, build_fan(raw(b), {-150.f, 0.f, 150.f}, 900.f, 128, standard(0.55f, 0.55f, 0.55f)), {});
    } else {
        add_mesh(b, build_ground(raw(b), 1800.f, 8, standard(0.55f, 0.55f, 0.55f)), {-150.f, 0.f, 150.f});
    }
    add_mesh(b, build_box(raw(b), {70.f, 400.f, 260.f}, 8, standard(0.75f, 0.72f, 0.68f)), {300.f, 0.f, 120.f});
    // Buildings all round, so that every way the camera turns has shadows across the paving.
    const velk::IMesh::Ptr building = build_box(raw(b), {120.f, 300.f, 120.f}, 8, standard(0.72f, 0.7f, 0.66f));
    for (int i = 0; i < 6; ++i) {
        const float a = 2.f * kPi * (static_cast<float>(i) + 0.5f) / 6.f;
        add_mesh(b, building, {std::cos(a) * 420.f, 0.f, 300.f + std::sin(a) * 420.f});
    }
    const velk::IMesh::Ptr post = build_box(raw(b), {6.f, 70.f, 6.f}, 2, standard(0.2f, 0.2f, 0.2f));
    for (int i = 0; i < 3; ++i) add_mesh(b, post, {-120.f + static_cast<float>(i) * 70.f, 0.f, 40.f});
    add_mesh(b, build_box(raw(b), {40.f, 60.f, 3.f}, 2, standard(0.4f, 0.28f, 0.15f)), {60.f, 0.f, 70.f});
}

void build_pavement(SceneBuilder& b)
{
    build_paving(b, true);
}

void build_pavement_grid(SceneBuilder& b)
{
    build_paving(b, false);
}

/// A line of text standing on a plane under a sun: the shadow of glyphs, not of their quads.
void build_text(SceneBuilder& b)
{
    set_sky(b, "text", 0.2f, 0.25f, 0.33f);
    add_sun(b, {50.f, 30.f, 0.f}, 0.8f);
    add_mesh(b, build_ground(raw(b), 1200.f, 64, standard(0.5f, 0.5f, 0.5f)), {});
    auto element = velk::create_element();
    element.add_trait(velk::ui::trait::layout::create_fixed_size(velk::dim::px(300.f), velk::dim::px(70.f)));
    auto trs = velk::trait::transform::create_trs();
    trs.set_translate({-150.f, -70.f, -40.f});
    element.add_trait(trs);
    auto text = velk::ui::trait::visual::create_text();
    text.set_text("velk-ui");
    text.set_font_size(80.f);
    text.set_color({0.95f, 0.55f, 1.0f, 1.f});
    element.add_trait(text);
    place(b, element);
}

/// A small forest of tree sized solids and a field of pebbles, instanced: the instanced cases.
void build_forest(SceneBuilder& b)
{
    set_sky(b, "forest", 0.2f, 0.25f, 0.33f);
    add_sun(b, {50.f, 30.f, 0.f}, 0.8f);
    add_mesh(b, build_ground(raw(b), 4000.f, 128, standard(0.45f, 0.42f, 0.38f)), {});
    {
        velk::vector<velk::InstanceTransform> transforms;
        for (long i = 0; i < 30 * 30; ++i) {
            const float x = -650.f + (static_cast<float>(i % 30) + 0.8f * jitter(i, 3.1f)) * 45.f;
            const float z = -1400.f + (static_cast<float>(i / 30) + 0.8f * jitter(i, 5.9f)) * 45.f;
            const float s = 1.f + jitter(i, 8.3f) * 0.5f;
            const float turn = (jitter(i, 9.7f) + 0.5f) * 2.f * kPi;
            const float c = std::cos(turn) * s;
            const float n = std::sin(turn) * s;
            transforms.push_back(velk::InstanceTransform{{{c, 0.f, n, x}, {0.f, s * 2.5f, 0.f, 0.f}, {-n, 0.f, c, z}}});
        }
        add_instances(b, build_rock(raw(b), 24.f, 48, 24, standard(0.12f, 0.3f, 0.1f, 0.8f)), transforms);
    }
    {
        velk::vector<velk::InstanceTransform> transforms;
        for (long i = 0; i < 60 * 60; ++i) {
            const float x = 40.f + (static_cast<float>(i % 60) + jitter(i, 1.3f)) * 9.f;
            const float z = -560.f + (static_cast<float>(i / 60) + jitter(i, 2.9f)) * 9.f;
            const float s = 0.6f + jitter(i, 4.1f) * 0.6f;
            const float turn = (jitter(i, 7.7f) + 0.5f) * 2.f * kPi;
            const float c = std::cos(turn) * s;
            const float n = std::sin(turn) * s;
            transforms.push_back(velk::InstanceTransform{{{c, 0.f, n, x}, {0.f, s, 0.f, 0.f}, {-n, 0.f, c, z}}});
        }
        add_instances(b, build_rock(raw(b), 5.f, 16, 8, standard(0.35f, 0.42f, 0.25f, 0.8f)), transforms);
    }
}

/// A light of the street's look switch: a point light of @p size at @p position, or with
/// @p sun a sun from @p position as its rotation, at @p day's intensity until the switch sets it.
/// Nature's trees (velk_ui_scale's nature): its three species in the wind, as many and as far
/// apart as nature has them, 500 by 500 sixty units apart, on flat ground ahead of the camera
/// from its near edge to thirty thousand units away.
void build_trees(SceneBuilder& b)
{
    set_sky(b, "trees", 0.2f, 0.25f, 0.33f);
    add_sun(b, {50.f, 30.f, 0.f}, 0.8f);
    add_mesh(b, build_ground(raw(b), 64000.f, 256, standard(0.25f, 0.3f, 0.15f)), {});
    const velk_samples::NatureTrees trees = velk_samples::build_nature_trees(raw(b), true);
    const velk::IMesh::Ptr species[] = {trees.oak, trees.birch, trees.pine};
    velk::vector<velk::InstanceTransform> transforms[3];
    for (long i = 0; i < 500 * 500; ++i) {
        const float x = -15000.f + (static_cast<float>(i % 500) + 0.8f * jitter(i, 3.1f)) * 60.f;
        const float z = -(static_cast<float>(i / 500) + 0.8f * jitter(i, 5.9f)) * 60.f;
        const float s = 0.75f + (jitter(i, 8.3f) + 0.5f) * 0.6f;
        const float turn = (jitter(i, 9.7f) + 0.5f) * 2.f * kPi;
        const float c = std::cos(turn) * s;
        const float n = std::sin(turn) * s;
        const auto k = static_cast<size_t>(std::min((jitter(i, 4.4f) + 0.5f) * 3.f, 2.f));
        // Sunk a little into the ground, as nature plants them.
        transforms[k].push_back(velk::InstanceTransform{{{c, 0.f, n, x}, {0.f, s, 0.f, 1.5f}, {-n, 0.f, c, z}}});
    }
    for (size_t k = 0; k < 3; ++k) add_instances(b, species[k], transforms[k]);
}

/// Stand-ins for what is too small to draw, lit: groups of a tree, a rock, a wall (a slab), an
/// open roof, a card drawn from both sides, a glossy wall and a metal rock, around the origin
/// under a sun, seen from far at four headings, so lit from behind the camera, from the side and
/// from behind them, and near.
void build_stand_ins(SceneBuilder& b)
{
    set_sky(b, "stand_ins", 0.2f, 0.25f, 0.33f);
    add_sun(b, {50.f, 30.f, 0.f}, 0.8f);
    add_mesh(b, build_ground(raw(b), 20000.f, 128, standard(0.3f, 0.3f, 0.28f)), {});

    const velk_samples::NatureTrees trees = velk_samples::build_nature_trees(raw(b), false);
    const velk::IMesh::Ptr rock = build_rock(raw(b), 24.f, 48, 24, standard(0.45f, 0.42f, 0.38f));
    const velk::IMesh::Ptr wall = build_box(raw(b), {100.f, 60.f, 6.f}, 4, standard(0.7f, 0.68f, 0.62f));
    velk::IMesh::Ptr roof;
    {
        // Two slopes from a ridge 30 up down to eaves 40 to either side, open underneath.
        velk::vector<Vertex> vertices;
        velk::vector<uint32_t> indices;
        add_grid(vertices, indices, {-40.f, -30.f, 0.f}, {80.f, 0.f, 0.f}, {0.f, 30.f, -40.f}, {0.f, -0.8f, -0.6f}, 4);
        add_grid(vertices, indices, {-40.f, -30.f, 0.f}, {80.f, 0.f, 0.f}, {0.f, 30.f, 40.f}, {0.f, -0.8f, 0.6f}, 4);
        roof = build(raw(b), vertices, indices, standard(0.55f, 0.3f, 0.22f));
    }
    velk::IMesh::Ptr card;
    {
        velk::vector<Vertex> vertices;
        velk::vector<uint32_t> indices;
        add_grid(vertices, indices, {-30.f, -60.f, 0.f}, {60.f, 0.f, 0.f}, {0.f, 60.f, 0.f}, {0.f, 0.f, 1.f}, 2);
        const velk::IMaterial::Ptr both_sides = standard(0.35f, 0.5f, 0.3f);
        velk::Material options(interface_pointer_cast<velk::IObject>(both_sides));
        options.options().set_double_sided(true);
        card = build(raw(b), vertices, indices, both_sides);
    }
    // And a glossy wall and a metal rock, whose reflections a stand-in keeps.
    const velk::IMesh::Ptr glossy_wall = build_box(raw(b), {100.f, 60.f, 6.f}, 4, standard(0.6f, 0.62f, 0.66f, 0.15f));
    const velk::IMesh::Ptr metal_rock =
        build_rock(raw(b), 24.f, 48, 24, velk::material::create_standard(velk::color{0.9f, 0.75f, 0.45f, 1.f}, 1.f, 0.35f));
    const velk::IMesh::Ptr groups[] = {trees.oak, rock, wall, roof, card, glossy_wall, metal_rock};
    constexpr size_t kGroups = sizeof(groups) / sizeof(groups[0]);
    for (size_t k = 0; k < kGroups; ++k) {
        const float around = static_cast<float>(k) * 2.f * kPi / static_cast<float>(kGroups);
        const float cx = std::cos(around) * 700.f;
        const float cz = std::sin(around) * 700.f;
        velk::vector<velk::InstanceTransform> transforms;
        for (long i = 0; i < 8 * 8; ++i) {
            const float x = cx + (static_cast<float>(i % 8) - 3.5f + 0.6f * jitter(i, 3.1f + k)) * 80.f;
            const float z = cz + (static_cast<float>(i / 8) - 3.5f + 0.6f * jitter(i, 5.9f + k)) * 80.f;
            const float turn = (jitter(i, 9.7f + k) + 0.5f) * 2.f * kPi;
            const float c = std::cos(turn);
            const float n = std::sin(turn);
            transforms.push_back(velk::InstanceTransform{{{c, 0.f, n, x}, {0.f, 1.f, 0.f, 0.f}, {-n, 0.f, c, z}}});
        }
        add_instances(b, groups[k], transforms);
    }
}

/// A leaf seen from both sides: a large card drawn from both sides, standing on the ground under a
/// sun, and beside it one passing light through as a leaf does, posts on either side shadowing
/// them; seen from the side the sun lights and from the other, whose side gets no sun directly.
void build_leaf_lit(SceneBuilder& b, bool sun)
{
    set_sky(b, "leaf", 0.2f, 0.25f, 0.33f);
    if (sun) {
        add_sun(b, {50.f, 30.f, 0.f}, 0.8f);
    } else {
        // A square light before them, facing them.
        auto light = velk::trait::render::create_area_light(velk::color{1.f, 0.96f, 0.88f, 1.f}, 3.f, 40.f, 2000.f);
        light.add_technique(velk::technique::create_rt_shadow());
        auto element = velk::create_element();
        auto trs = velk::trait::transform::create_trs();
        trs.set_translate({100.f, -160.f, 260.f});
        element.add_trait(trs);
        element.add_trait(light);
        place(b, element);
    }
    add_mesh(b, build_ground(raw(b), 2000.f, 32, standard(0.5f, 0.5f, 0.5f)), {});
    velk::vector<Vertex> vertices;
    velk::vector<uint32_t> indices;
    add_grid(vertices, indices, {-80.f, -140.f, 0.f}, {160.f, 0.f, 0.f}, {0.f, 140.f, 0.f}, {0.f, 0.f, 1.f}, 8);
    const velk::IMaterial::Ptr both_sides = standard(0.3f, 0.55f, 0.2f);
    velk::Material options(interface_pointer_cast<velk::IObject>(both_sides));
    options.options().set_double_sided(true);
    add_mesh(b, build(raw(b), vertices, indices, both_sides), {});
    // And beside it one that passes light through as a leaf does.
    velk::vector<Vertex> leaf_vertices;
    velk::vector<uint32_t> leaf_indices;
    add_grid(leaf_vertices, leaf_indices, {120.f, -140.f, 0.f}, {160.f, 0.f, 0.f}, {0.f, 140.f, 0.f}, {0.f, 0.f, 1.f}, 8);
    add_mesh(b,
             build(raw(b), leaf_vertices, leaf_indices,
                   velk_samples::tree_material(velk::color{0.3f, 0.55f, 0.2f, 1.f}, 0.9f, true, false, velk_samples::kLeafTransmission)),
             {});
    // Posts on either side of it, so that each side has a shadow across it wherever the sun is.
    add_mesh(b, build_box(raw(b), {12.f, 180.f, 12.f}, 4, standard(0.6f, 0.6f, 0.6f)), {-30.f, 0.f, 60.f});
    add_mesh(b, build_box(raw(b), {12.f, 180.f, 12.f}, 4, standard(0.6f, 0.6f, 0.6f)), {30.f, 0.f, -60.f});
}

void build_leaf(SceneBuilder& b)
{
    build_leaf_lit(b, true);
}

/// The leaf scene lit by a square light before the cards instead of the sun.
void build_leaf_area(SceneBuilder& b)
{
    build_leaf_lit(b, false);
}

/// Glossy grey balls under a sun, each with its own KHR_materials_specular settings: as glTF's
/// default, half strength, a red tint, a tint above 1, and half metal.
void build_specular(SceneBuilder& b)
{
    set_sky(b, "specular", 0.2f, 0.25f, 0.33f);
    add_sun(b, {50.f, 30.f, 0.f}, 0.8f);
    add_mesh(b, build_ground(raw(b), 1200.f, 64, standard(0.5f, 0.5f, 0.5f)), {});
    const auto ball = [&](float x, float specular, const velk::color& tint, float metallic) {
        auto material = velk::material::create_standard(velk::color{0.5f, 0.5f, 0.5f, 1.f}, metallic, 0.25f);
        material.specular().set_factor(specular);
        material.specular_color().set_factor(tint);
        velk::Mesh mesh(b.ctx.build_sphere(32));
        mesh.set_material(0, material);
        const float radius = 35.f;
        auto element = velk::create_element();
        auto trs = velk::trait::transform::create_trs();
        trs.set_translate({x - radius, -2.f * radius, -radius});
        trs.set_scale({radius * 2.f, radius * 2.f, radius * 2.f});
        element.add_trait(trs);
        auto visual = velk::trait::visual::create_mesh();
        visual.set_mesh(mesh);
        element.add_trait(visual);
        place(b, element);
    };
    ball(-180.f, 1.f, velk::color{1.f, 1.f, 1.f, 1.f}, 0.f);
    ball(-90.f, 0.5f, velk::color{1.f, 1.f, 1.f, 1.f}, 0.f);
    ball(0.f, 1.f, velk::color{1.f, 0.5f, 0.5f, 1.f}, 0.f);
    ball(90.f, 1.f, velk::color{2.f, 1.f, 1.f, 1.f}, 0.f);
    ball(180.f, 0.5f, velk::color{1.f, 1.f, 1.f, 1.f}, 0.5f);
}

velk::Light add_look_light(SceneBuilder& b, const velk::vec3& position, bool sun, float size, float day, float night)
{
    auto light = sun ? velk::trait::render::create_directional_light(velk::color{1.f, 0.96f, 0.88f, 1.f}, day)
                     : velk::trait::render::create_point_light(velk::color{1.f, 0.78f, 0.5f, 1.f}, day, 320.f);
    light.add_technique(velk::technique::create_rt_shadow());
    light.set_size(size);
    auto element = velk::create_element();
    auto trs = velk::trait::transform::create_trs();
    if (sun) {
        trs.set_rotation(position);
    } else {
        trs.set_translate(position);
    }
    element.add_trait(trs);
    element.add_trait(light);
    place(b, element);
    b.out.look.push_back({light, day, night});
    return light;
}

/// A street of detailed building fronts, each its own mesh, with crates along it, under a sun by
/// day and two strings of small lights with a size by night, switched by intensity alone, as
/// bistro's look is: in a run, day, then night from frame 200, then day again from frame 400;
/// in verify its views, day, night, and day again after the night against the day's reference.
/// For the light trace in a scene like bistro: partitions of more records for rays than their
/// trees sort, a point's rays to many lights, and lights going dark and coming back.
void build_street(SceneBuilder& b)
{
    set_sky(b, "street", 0.2f, 0.25f, 0.33f);
    add_mesh(b, build_ground(raw(b), 3000.f, 96, standard(0.4f, 0.38f, 0.35f)), {});
    for (long i = 0; i < 24; ++i) {
        const float side = i % 2 == 0 ? -1.f : 1.f;
        const float z = 250.f - static_cast<float>(i / 2) * 110.f;
        const velk::vec3 size{70.f + 30.f * jitter(i, 2.3f), 220.f + 80.f * jitter(i, 4.7f), 100.f};
        const float shade = 0.6f + 0.3f * jitter(i, 6.1f);
        add_mesh(b, build_box(raw(b), size, 40, standard(shade, shade * 0.9f, shade * 0.8f)), {side * (150.f + size.x * 0.5f), 0.f, z});
    }
    for (long i = 0; i < 40; ++i) {
        const float x = 90.f * jitter(i, 1.7f) * 2.f;
        const float z = 250.f - static_cast<float>(i) * 32.f + 10.f * jitter(i, 3.3f);
        const float s = 14.f + 8.f * jitter(i, 5.5f);
        add_mesh(b, build_box(raw(b), {s, s, s}, 4, standard(0.55f, 0.4f, 0.25f)), {x, 0.f, z});
    }
    add_look_light(b, {50.f, 30.f, 0.f}, true, 2.f, 0.8f, 0.f);
    for (long i = 0; i < 48; ++i) {
        const float side = i % 2 == 0 ? -1.f : 1.f;
        const float z = 250.f - static_cast<float>(i / 2) * 55.f;
        add_look_light(b, {side * 110.f, -150.f + 10.f * jitter(i, 7.9f), z}, false, 3.f, 0.f, 0.6f);
    }
    b.out.night_from = 200;
    b.out.night_to = 400;
}

/// Two streets crossing, lined with building fronts, thousands of props along them, wet paving and
/// awnings that run past many fronts, and strings of small lights by night. For walks of the trees
/// for rays: enough objects for several partitions (kPartitionRecords each), wide ones overlapping
/// them, and surfaces smooth enough to reflect.
void build_town(SceneBuilder& b)
{
    set_sky(b, "town", 0.2f, 0.25f, 0.33f);
    constexpr float kLength = 1500.f;  // each street runs from -kLength to kLength
    constexpr float kHalfWidth = 150.f;
    constexpr float kCrossing = 200.f; // no fronts within this of the crossing
    // The wet ground, and paving slabs along both streets, each running past many fronts.
    add_mesh(b, build_ground(raw(b), 2.f * kLength + 600.f, 96, standard(0.3f, 0.3f, 0.32f, 0.2f)), {});
    auto paving = standard(0.25f, 0.24f, 0.24f, 0.12f);
    for (long i = 0; i < 4; ++i) {
        const float along = (static_cast<float>(i % 2) - 0.5f) * kLength;
        const auto slab = build_box(raw(b), {2.f * kHalfWidth, 2.f, kLength}, 24, paving);
        if (i < 2) {
            add_mesh(b, slab, {0.f, 0.f, along});
        } else {
            add_mesh(b, build_box(raw(b), {kLength, 2.f, 2.f * kHalfWidth}, 24, paving), {along, 0.f, 0.f});
        }
    }
    // The fronts: a few shapes, along both sides of both streets.
    velk::vector<velk::IMesh::Ptr> fronts;
    for (long k = 0; k < 6; ++k) {
        const float shade = 0.55f + 0.3f * jitter(k, 6.1f);
        fronts.push_back(build_box(raw(b), {100.f + 20.f * jitter(k, 2.3f), 220.f + 80.f * jitter(k, 4.7f), 100.f}, 48,
                                   standard(shade, shade * 0.9f, shade * 0.8f)));
    }
    auto awning = standard(0.5f, 0.15f, 0.12f, 0.6f);
    long front = 0;
    for (long street = 0; street < 2; ++street) {
        for (long side = 0; side < 2; ++side) {
            const float out = (side == 0 ? -1.f : 1.f) * (kHalfWidth + 50.f);
            for (float along = -kLength + 60.f; along < kLength - 60.f; along += 120.f, ++front) {
                if (std::abs(along) < kCrossing) continue;
                const velk::vec3 at = street == 0 ? velk::vec3{out, 0.f, along} : velk::vec3{along, 0.f, out};
                add_mesh(b, fronts[static_cast<size_t>(front % 6)], at);
            }
            // An awning along each half of the side, past several fronts.
            for (long half = 0; half < 2; ++half) {
                const float mid = (half == 0 ? -1.f : 1.f) * (kCrossing + kLength) * 0.5f;
                const float run = kLength - kCrossing;
                const float lift = (side == 0 ? -1.f : 1.f) * (kHalfWidth - 15.f);
                const auto mesh = street == 0 ? build_box(raw(b), {30.f, 3.f, run}, 16, awning)
                                              : build_box(raw(b), {run, 3.f, 30.f}, 16, awning);
                const velk::vec3 at = street == 0 ? velk::vec3{lift, -90.f, mid} : velk::vec3{mid, -90.f, lift};
                add_mesh(b, mesh, at);
            }
        }
    }
    // The props: posts, crates, benches and planters along the pavements of both streets.
    const velk::IMesh::Ptr props[4] = {
        build_box(raw(b), {4.f, 40.f, 4.f}, 10, standard(0.2f, 0.2f, 0.22f, 0.4f)),
        build_box(raw(b), {14.f, 14.f, 14.f}, 10, standard(0.55f, 0.4f, 0.25f)),
        build_box(raw(b), {40.f, 10.f, 12.f}, 10, standard(0.45f, 0.3f, 0.2f, 0.7f)),
        build_box(raw(b), {20.f, 15.f, 20.f}, 10, standard(0.35f, 0.38f, 0.3f)),
    };
    for (long i = 0; i < 12000; ++i) {
        const long street = i % 2;
        const float side = (i / 2) % 2 == 0 ? -1.f : 1.f;
        const float along = -kLength + 2.f * kLength * (0.5f + jitter(i, 1.9f));
        const float across = side * (40.f + 95.f * (0.5f + jitter(i, 3.1f)));
        const velk::vec3 at = street == 0 ? velk::vec3{across, 0.f, along} : velk::vec3{along, 0.f, across};
        add_mesh(b, props[i % 4], at);
    }
    add_look_light(b, {50.f, 30.f, 0.f}, true, 2.f, 0.8f, 0.f);
    for (long i = 0; i < 48; ++i) {
        const long street = (i / 2) % 2;
        const float side = i % 2 == 0 ? -1.f : 1.f;
        const float along = -kLength + 2.f * kLength * static_cast<float>(i / 4) / 12.f + 60.f;
        const float height = -150.f + 10.f * jitter(i, 7.9f);
        const velk::vec3 at = street == 0 ? velk::vec3{side * 110.f, height, along} : velk::vec3{along, height, side * 110.f};
        add_look_light(b, at, false, 3.f, 0.f, 0.6f);
    }
}

/// The large field: rocks at rising distances, pebbles, tree sized solids and tufts of blades out
/// to where they are a pixel or two, plain rocks and a wall, under a strong sun.
void build_field(SceneBuilder& b)
{
    set_sky(b, "field", 0.2f, 0.25f, 0.33f);
    add_sun(b, {35.f, 25.f, 0.f}, 2.5f);
    auto ground_material = standard(0.45f, 0.42f, 0.38f);
    auto rock_material = standard(0.55f, 0.5f, 0.44f, 0.8f);
    auto pebble_material = standard(0.35f, 0.42f, 0.25f, 0.8f);
    auto wall_material = standard(0.6f, 0.58f, 0.55f, 0.7f);
    auto tree_material = standard(0.12f, 0.3f, 0.1f, 0.8f);
    auto tuft_material = velk::material::create_standard(velk::color{0.5f, 0.6f, 0.15f, 1.f}, 0.f, 0.8f);
    // Blades are seen from both sides.
    tuft_material.options().set_double_sided(true);

    add_mesh(b, build_ground(raw(b), 32000.f, 512, ground_material), {});
    const velk::IMesh::Ptr rock = build_rock(raw(b), 60.f, 160, 80, rock_material);
    for (float z : {150.f, -100.f, -600.f, -1600.f, -3500.f}) {
        add_mesh(b, rock, {-60.f, 0.f, z});
    }
    {
        constexpr long kColumns = 200;
        velk::vector<velk::InstanceTransform> transforms;
        for (long i = 0; i < kColumns * kColumns; ++i) {
            const float x = 40.f + (static_cast<float>(i % kColumns) + jitter(i, 1.3f)) * 9.f;
            const float z = -1500.f + (static_cast<float>(i / kColumns) + jitter(i, 2.9f)) * 9.f;
            const float s = 0.6f + jitter(i, 4.1f) * 0.6f;
            const float turn = (jitter(i, 7.7f) + 0.5f) * 2.f * kPi;
            const float c = std::cos(turn) * s;
            const float n = std::sin(turn) * s;
            transforms.push_back(velk::InstanceTransform{{{c, 0.f, n, x}, {0.f, s, 0.f, 0.f}, {-n, 0.f, c, z}}});
        }
        add_instances(b, build_rock(raw(b), 5.f, 16, 8, pebble_material), transforms);
    }
    {
        constexpr long kColumns = 80;
        constexpr long kRows = 333;
        velk::vector<velk::InstanceTransform> transforms;
        for (long i = 0; i < kColumns * kRows; ++i) {
            const float x = -4000.f + (static_cast<float>(i % kColumns) + 0.8f * jitter(i, 3.1f)) * 45.f;
            const float z = -15000.f + (static_cast<float>(i / kColumns) + 0.8f * jitter(i, 5.9f)) * 45.f;
            const float s = 1.f + jitter(i, 8.3f) * 0.5f;
            const float turn = (jitter(i, 9.7f) + 0.5f) * 2.f * kPi;
            const float c = std::cos(turn) * s;
            const float n = std::sin(turn) * s;
            transforms.push_back(velk::InstanceTransform{{{c, 0.f, n, x}, {0.f, s * 2.5f, 0.f, 0.f}, {-n, 0.f, c, z}}});
        }
        add_instances(b, build_rock(raw(b), 24.f, 48, 24, tree_material), transforms);
    }
    {
        constexpr long kColumns = 80;
        constexpr long kRows = 409;
        velk::vector<velk::InstanceTransform> transforms;
        for (long i = 0; i < kColumns * kRows; ++i) {
            const float x = 2200.f + (static_cast<float>(i % kColumns) + 0.8f * jitter(i, 2.3f)) * 22.f;
            const float z = -9000.f + (static_cast<float>(i / kColumns) + 0.8f * jitter(i, 6.1f)) * 22.f;
            const float turn = (jitter(i, 4.4f) + 0.5f) * 2.f * kPi;
            const float c = std::cos(turn);
            const float n = std::sin(turn);
            transforms.push_back(velk::InstanceTransform{{{c, 0.f, n, x}, {0.f, 1.f, 0.f, 0.f}, {-n, 0.f, c, z}}});
        }
        add_instances(b, build_tuft(raw(b), 20.f, 100, tuft_material), transforms);
    }
    {
        const velk::IMesh::Ptr small_rock = build_rock(raw(b), 8.f, 16, 8, rock_material);
        for (long i = 0; i < 40 * 50; ++i) {
            const float x = 400.f + (static_cast<float>(i % 40) + 0.8f * jitter(i, 7.1f)) * 40.f;
            const float z = -1800.f - (static_cast<float>(i / 40) + 0.8f * jitter(i, 8.9f)) * 110.f;
            add_mesh(b, small_rock, {x, 0.f, z});
        }
    }
    add_mesh(b, build_box(raw(b), {900.f, 260.f, 30.f}, 24, wall_material), {500.f, 0.f, -700.f});
}

} // namespace

const velk::vector<SceneSpec>& scenes()
{
    static const velk::vector<SceneSpec> list = {
        {"cube", "one box on a plane, a sun: one hard shadow edge",
         {{"front", {{0.f, -110.f, 300.f}, 0.f, -15.f}}, {"above", {{180.f, -380.f, 220.f}, 35.f, -50.f}},
          {"close", {{-78.2f, -31.3f, 49.8f}, -10.4f, -35.4f}}},
         build_cube},
        {"late_bytes", "two boxes as an importer builds them, the right one's bytes given a few frames after it is in the scene: drawn, shadowed and casting its shadow once they arrive",
         {{"front", {{0.f, -110.f, 300.f}, 0.f, -15.f}, {}, 0, false, nullptr, 0, 0, true}},
         build_late_bytes, build_late_bytes_reference},
        {"cubes","boxes of several sizes, a sun and a point light: soft, double and contact shadows",
         {{"front", {{0.f, -130.f, 360.f}, 0.f, -18.f}, {{30.f, -120.f, 300.f}, 8.f, -19.f}, 10},
          {"low", {{260.f, -60.f, 260.f}, 45.f, -8.f}}},
         build_cubes},
        {"shapes", "the cubes layout as cube and sphere shapes, the ground too",
         {{"front", {{0.f, -130.f, 360.f}, 0.f, -18.f}}, {"low", {{260.f, -60.f, 260.f}, 45.f, -8.f}}},
         build_shapes, build_shapes_meshes},
        {"cornell", "a closed room, a red and a green wall, a point light: bounce and colour bleeding",
         {{"front", {{0.f, -150.f, 420.f}, 0.f, 0.f}}},
         build_cornell},
        {"mirror", "metal panels from sharp to rough, coloured boxes before them and behind the camera: reflections",
         {{"front", {{0.f, -90.f, 330.f}, 0.f, -8.f}}, {"angle", {{240.f, -80.f, 230.f}, 40.f, -8.f}}},
         build_mirror},
        {"mirror_moving", "the mirror scene, a box moving across before the panels, then still, the lights fixed: reflections following what moves",
         {{"front", {{0.f, -90.f, 330.f}, 0.f, -8.f}}},
         build_mirror_moving},
        {"offscreen_light", "a spot light behind the camera lighting a wall there, a mirror and a white panel in view: reflection and bounce of light that lights nothing in view",
         {{"front", {{0.f, -90.f, 330.f}, 0.f, -8.f}}},
         build_offscreen_light},
        {"thin", "a fence of thin boards and a canopy of small leaves: detail near the light's spacing",
         {{"front", {{0.f, -100.f, 320.f}, 0.f, -15.f}}, {"above", {{150.f, -320.f, 250.f}, 30.f, -45.f}},
          {"glide", {{0.f, -100.f, 320.f}, 0.f, -15.f}, {{183.f, -100.f, 262.f}, 35.f, -15.f}, 0, false, nullptr, 0, 180}},
         build_thin},
        {"moving", "a box moving across, then standing still: light follows and settles",
         {{"front", {{0.f, -120.f, 320.f}, 0.f, -15.f}},
          {"glide", {{0.f, -120.f, 320.f}, 0.f, -15.f}, {{-160.f, -120.f, 277.f}, -30.f, -15.f}, 0, false, nullptr, 0, 180}},
         build_moving},
        {"moving_lights", "the moving box, lit by a red and a blue point light moving past each other: light following both",
         {{"front", {{0.f, -120.f, 320.f}, 0.f, -15.f}}},
         build_moving_lights},
        {"rank_swap", "posts lit by two equal sized point lights, one moving, and a weaker third, a box jumping across: lights changing rank",
         {{"front", {{0.f, -120.f, 320.f}, 0.f, -15.f}}},
         build_rank_swap, nullptr, false},
        {"light_steps", "posts under three point lights, still, one changing colour at the same luminance, one dimming, one taken out: shading that changes with no shadow moving",
         {{"front", {{0.f, -120.f, 320.f}, 0.f, -15.f}}},
         build_light_steps, nullptr, false},
        {"blended", "a turned, stretched rock of see-through glass under a point light: a blended mesh's clusters claiming their light from the first frame",
         {{"front", {{0.f, -120.f, 320.f}, 0.f, -15.f}}},
         build_blended, nullptr, false},
        {"blended_layers", "four see-through panes overlapping one behind the other under a sun and three point lights, a post's shadow on them: several lit blended layers over the same pixels",
         {{"front", {{0.f, -120.f, 320.f}, 0.f, -15.f}}},
         build_blended_layers, nullptr, false},
        {"soft", "a row of posts and a box moving through their shadows under a wide sun: soft shadows following a mover",
         {{"front", {{0.f, -120.f, 320.f}, 0.f, -15.f}}},
         build_soft},
        {"mixed_lights", "a post and a box under a wide sun and a point light of no size: sharp shadows crossing soft ones",
         {{"front", {{0.f, -120.f, 320.f}, 0.f, -15.f}}},
         build_mixed_lights},
        {"thin_local", "a fence of thin boards and a thin board moving before it under a sized point light: thin penumbras following a mover",
         {{"front", {{0.f, -120.f, 320.f}, 0.f, -15.f}}},
         build_thin_local},
        {"sway", "a building front, railing, posts and an awning under a string of eight small swaying lights that stop, sway again and stop, a box passing under them still, a sign out of view: shadows of moving lights and their handover",
         {{"front", {{0.f, -120.f, 320.f}, 0.f, -15.f}},
          {"glide", {{0.f, -120.f, 320.f}, 0.f, -15.f}, {{-150.f, -110.f, 220.f}, -25.f, -12.f}, 0, false, nullptr, 0, 200}},
         build_sway},
        {"sway_one", "the sway scene with one swaying light: the cost of one moving light",
         {{"front", {{0.f, -120.f, 320.f}, 0.f, -15.f}}},
         build_sway_one, nullptr, false},
        {"sway_dense", "the sway scene with twenty-four swaying lights: the cost of many overlapping moving lights",
         {{"front", {{0.f, -120.f, 320.f}, 0.f, -15.f}}},
         build_sway_dense, nullptr, false},
        {"area_move", "a wall behind posts lit by a square area light moving across before them, then still: soft shadows of a moving area light",
         {{"front", {{0.f, -110.f, 420.f}, 0.f, -8.f}}},
         build_area_move, nullptr, false},
        {"meadow", "a meadow of grass the camera glides through slowly at their height: partitions around the camera choosing their detail again, nothing farther off changing",
         {{"glide", {{-40.f, -10.f, 60.f}, 0.f, -4.f}, {{40.f, -10.f, -40.f}, 20.f, -4.f}, 0, false, nullptr, 0, 240}},
         build_meadow, nullptr, false},
        {"meadow_trees", "the meadow with a stand of trees off to one side: partitions around the camera choosing again, and one farther off that changes",
         {{"glide", {{-40.f, -10.f, 60.f}, 0.f, -4.f}, {{40.f, -10.f, -40.f}, 20.f, -4.f}, 0, false, nullptr, 0, 240}},
         build_meadow_trees, nullptr, false},
        {"grove_light", "a grove of trees and grass and a point light moving across above them, then still: foliage shadows from a moving light, near as clusters, far as patches",
         {{"front", {{0.f, -60.f, 120.f}, 0.f, -6.f}}, {"far", {{0.f, -500.f, 1800.f}, 0.f, -14.f}}},
         build_grove_light, nullptr, false},
        {"sun_move", "posts, boxes and a wall under a sun that turns and then stops, a tall tower far off toward the sun: shadows of a moving sun",
         {{"front", {{0.f, -150.f, 420.f}, 0.f, -18.f}},
          {"glide", {{0.f, -150.f, 420.f}, 0.f, -18.f}, {{-260.f, -120.f, 260.f}, -30.f, -14.f}, 0, false, nullptr, 0, 200}},
         build_sun_move},
        {"emitters", "a wall and ground lit by six tiny bright swaying orbs and a large dim panel, then a light switching on: bounce from small bright emitters",
         {{"front", {{0.f, -120.f, 320.f}, 0.f, -15.f}}},
         build_emitters, nullptr, false},
        {"emitters_orbs", "the emitters scene with the orbs alone: bounce from small bright emitters that are all the light",
         {{"front", {{0.f, -120.f, 320.f}, 0.f, -15.f}}},
         build_emitters_orbs, nullptr, false},
        {"headlight", "a spot light driving along a street of posts into a corridor of boxes throughout: shadows of a light that never stops",
         {{"front", {{160.f, -200.f, 350.f}, 20.f, -25.f}}},
         build_headlight},
        {"pavement", "paving of long thin triangles under a wide sun, a tall block's shadow across it: shadows on long triangles",
         {{"front", {{0.f, -110.f, 300.f}, -35.f, -15.f}},
          {"turn", {{0.f, -110.f, 300.f}, -35.f, -15.f}, {{0.f, -110.f, 300.f}, 145.f, -15.f}, 10, false, nullptr, 1100},
          {"glide", {{0.f, -110.f, 300.f}, -35.f, -15.f}, {{0.f, -110.f, 300.f}, 145.f, -15.f}, 0, false, nullptr, 0, 180}},
         build_pavement},
        {"pavement_grid", "the paving scene with a square grid of as many triangles in place of the fan: a control for shadows on long thin triangles",
         {{"turn", {{0.f, -110.f, 300.f}, -35.f, -15.f}, {{0.f, -110.f, 300.f}, 145.f, -15.f}, 10}},
         build_pavement_grid, nullptr, false},
        {"specular", "glossy balls with KHR_materials_specular strengths and tints under a sun: highlights and reflections by material",
         {{"front", {{0.f, -90.f, 330.f}, 0.f, -10.f}}},
         build_specular},
        {"text", "a line of text standing on a plane under a sun: glyph shadows",
         {{"front", {{0.f, -110.f, 300.f}, 0.f, -15.f}}, {"low", {{200.f, -50.f, 200.f}, 40.f, -8.f}}},
         build_text},
        {"trees", "nature's trees in the wind, a forest from near to far: far trees as specks of the wrong colour (#49)",
         {{"near", {{0.f, -25.f, 60.f}, 0.f, -3.f}}, {"far", {{0.f, -1500.f, 1500.f}, 0.f, -10.f}},
          {"glide", {{0.f, -25.f, 60.f}, 0.f, -3.f}, {{0.f, -1500.f, 1500.f}, 0.f, -10.f}, 0, false, nullptr, 0, 180}},
         build_trees, nullptr, false},
        {"leaf", "two cards drawn from both sides under a sun, one passing light through, posts shadowing either side: the side seen is the side shaded",
         {{"front", {{100.f, -90.f, 520.f}, 0.f, -8.f}}, {"back", {{100.f, -90.f, -520.f}, 180.f, -8.f}}},
         build_leaf, nullptr, false},
        {"leaf_area", "the leaf scene under a square light before the cards: the side seen, shaded by an area light",
         {{"front", {{100.f, -90.f, 520.f}, 0.f, -8.f}}, {"back", {{100.f, -90.f, -520.f}, 180.f, -8.f}}},
         build_leaf_area, nullptr, false},
        {"stand_ins", "a tree, a rock, a wall, a roof and a card far away, lit from the camera's side, across and from behind: stand-ins' light",
         {{"y0", {{0.f, -630.f, 4500.f}, 0.f, -8.f}},
          {"y90", {{4500.f, -630.f, 0.f}, 90.f, -8.f}},
          {"y180", {{0.f, -630.f, -4500.f}, 180.f, -8.f}},
          {"y270", {{-4500.f, -630.f, 0.f}, 270.f, -8.f}},
          {"near", {{0.f, -200.f, 1700.f}, 0.f, -8.f}}},
         build_stand_ins, nullptr, false},
        {"forest", "instanced tree sized solids and pebbles",
         {{"near", {{0.f, -60.f, 250.f}, 0.f, -8.f}}, {"far", {{0.f, -260.f, 500.f}, 0.f, -20.f}}},
         build_forest},
        {"field", "the large field: instances out to a pixel or two, tufts of blades, a wall",
         {{"start", {{0.f, -60.f, 300.f}, 0.f, -8.f}}, {"far", {{0.f, -400.f, 300.f}, 0.f, -15.f}}},
         build_field},
        {"street", "a street of detailed fronts, a sun by day and strings of small lights by night: the light trace as in bistro",
         {{"day", {{0.f, -80.f, 380.f}, 0.f, -6.f}},
          {"night", {{0.f, -80.f, 380.f}, 0.f, -6.f}, {}, 0, true},
          {"again", {{0.f, -80.f, 380.f}, 0.f, -6.f}, {}, 0, false, "day"}},
         build_street, nullptr, false},
        {"town", "two crossing streets of fronts, thousands of props, wet paving and long awnings, strings of lights by night: rays walking many overlapping partitions, with reflections",
         {{"square", {{350.f, -70.f, 350.f}, 45.f, -6.f}, {}, 0, true},
          {"street", {{0.f, -60.f, 1400.f}, 0.f, -4.f}, {}, 0, true},
          {"glide", {{0.f, -60.f, 1400.f}, 0.f, -4.f}, {{350.f, -70.f, 350.f}, 45.f, -6.f}, 0, true, nullptr, 0, 180}},
         build_town, nullptr, false},
    };
    return list;
}

const SceneSpec* find_scene(const char* name)
{
    for (const SceneSpec& spec : scenes()) {
        if (std::strcmp(spec.name, name) == 0) {
            return &spec;
        }
    }
    return nullptr;
}

BuiltScene build_scene(const SceneSpec& spec, velk::Scene& scene, velk::Element& root, velk::RenderContext& ctx,
                       velk::Camera& camera, bool reference)
{
    BuiltScene out;
    SceneBuilder b{scene, root, ctx, camera, out};
    (reference && spec.build_reference ? spec.build_reference : spec.build)(b);
    return out;
}

namespace {

// How far @p m swings from its place at frame @p now of the scene's movement (Mover::sway).
velk::vec3 sway_of(const Mover& m, float now)
{
    if (m.sway_period <= 0.f) return {};
    for (size_t k = 0; k + 1 < m.sway_spans.size(); k += 2) {
        const float first = static_cast<float>(m.sway_spans[k]);
        const float past = static_cast<float>(m.sway_spans[k + 1]);
        if (now < first || now >= past) continue;
        const float ease = static_cast<float>(kSwayEase);
        const float in = std::clamp((now - first) / ease, 0.f, 1.f);
        const float out = std::clamp((past - now) / ease, 0.f, 1.f);
        const float weight = std::min(in, out);
        const float s = std::sin(2.f * kPi * (now / m.sway_period + m.sway_phase)) * weight * weight * (3.f - 2.f * weight);
        return m.sway * s;
    }
    return {};
}

// Each of @p built's movers where it is @p t of the way through the scene's movement, 0 to 1:
// the share of its own frames (Mover::begin, Mover::end) that has passed, and its sway then.
void place_movers_along(BuiltScene& built, float t)
{
    const float frames = static_cast<float>(built.frames);
    for (Mover& m : built.movers) {
        float along = t;
        const float now = t * frames;
        if (built.frames > 0) {
            const float begin = static_cast<float>(m.begin);
            const float end = m.end < 0 ? frames : static_cast<float>(m.end);
            along = end > begin ? std::clamp((now - begin) / (end - begin), 0.f, 1.f) : (now >= end ? 1.f : 0.f);
        }
        const velk::vec3 at = m.from + (m.to - m.from) * along + sway_of(m, now);
        if (m.rotates) {
            m.trs.set_rotation(at);
        } else {
            m.trs.set_translate(at);
        }
    }
    // The lights it changes, as they are at that frame; each set only when its state changes.
    const float now = t * frames;
    for (LightStep& s : built.light_steps) {
        const int state = now >= static_cast<float>(s.frame) ? 1 : 0;
        if (state == s.state) continue;
        if (s.removes) {
            if (state == 1) {
                for (size_t i = 0;; ++i) {
                    velk::Element child = s.scene.child_at(s.root, i);
                    if (!child) break;
                    if (child.get().get() == s.element.get().get()) {
                        s.index = i;
                        break;
                    }
                }
                s.scene.remove(s.element);
            } else if (s.state == 1) {
                s.scene.insert(s.root, s.index, s.element);
            }
        } else {
            s.light.set_color(state == 1 ? s.color : s.before_color);
            s.light.set_intensity(state == 1 ? s.intensity : s.before_intensity);
        }
        s.state = state;
        VELK_LOG(I, "inspect: light step at frame %.0f: %s", static_cast<double>(now),
                 s.removes ? (state == 1 ? "removed" : "put back") : (state == 1 ? "changed" : "as built"));
    }
}

} // namespace

void deliver_late(BuiltScene& built)
{
    ++built.rendered;
    for (LateBytes& bytes : built.late) {
        if (bytes.given || built.rendered < bytes.frame || !bytes.buffer) continue;
        bytes.buffer->set_data(bytes.vbo.data(), bytes.vbo.size(), bytes.ibo.data(), bytes.ibo.size());
        bytes.given = true;
        VELK_LOG(I, "inspect: gave a mesh buffer its bytes at frame %ld (%zu vertex bytes, %zu index bytes)", built.rendered,
                 bytes.vbo.size(), bytes.ibo.size());
    }
}

void place_movers(BuiltScene& built, long frame)
{
    place_movers_along(built, built.frames > 0 ? std::min(static_cast<float>(frame) / static_cast<float>(built.frames), 1.f) : 1.f);
}

void set_look(BuiltScene& built, bool night)
{
    if (built.night == (night ? 1 : 0)) return;
    built.night = night ? 1 : 0;
    for (LookLight& l : built.look) l.light.set_intensity(night ? l.night : l.day);
}

Place motion_place(const ViewSpec& view, int k)
{
    if (view.move_frames <= 0 || k <= 0) {
        return view.place;
    }
    const float t = std::min(static_cast<float>(k) / static_cast<float>(view.move_frames), 1.f);
    Place p;
    p.at = view.place.at + (view.move_to.at - view.place.at) * t;
    p.yaw = view.place.yaw + (view.move_to.yaw - view.place.yaw) * t;
    p.pitch = view.place.pitch + (view.move_to.pitch - view.place.pitch) * t;
    return p;
}

Place glide_place(const ViewSpec& view, long frame)
{
    if (view.glide_frames <= 0 || frame <= 0) {
        return view.place;
    }
    const float t = std::min(static_cast<float>(frame) / static_cast<float>(view.glide_frames), 1.f);
    const float s = t * t * (3.f - 2.f * t);
    Place p;
    p.at = view.place.at + (view.move_to.at - view.place.at) * s;
    p.yaw = view.place.yaw + (view.move_to.yaw - view.place.yaw) * s;
    p.pitch = view.place.pitch + (view.move_to.pitch - view.place.pitch) * s;
    return p;
}

void place_glide_movers(BuiltScene& built, const ViewSpec& view, long frame)
{
    // A fraction of the motion, so that they move a little every frame whatever the two lengths.
    place_movers_along(built, view.glide_frames > 0 ? std::clamp(static_cast<float>(frame) / static_cast<float>(view.glide_frames), 0.f, 1.f)
                                                     : 1.f);
}

velk::vec3 forward_of(float yaw_degrees, float pitch_degrees)
{
    const float yaw = yaw_degrees * kPi / 180.f;
    const float pitch = pitch_degrees * kPi / 180.f;
    return {-std::sin(yaw) * std::cos(pitch), -std::sin(pitch), -std::cos(yaw) * std::cos(pitch)};
}

} // namespace inspect
