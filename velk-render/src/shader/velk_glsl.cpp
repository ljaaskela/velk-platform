#include "shader/velk_glsl.h"

#include <velk-render/frame/cull_layout.h>
#include <velk-render/glsl/arena_culling.inc>
#include <velk-render/glsl/arena_debug.inc>
#include <velk-render/glsl/arena_pixels.inc>

namespace velk {

// Framework-level shader declarations registered automatically into every
// RenderContext as the "velk.glsl" virtual include. Exposed so the shader
// cache can include its content in the cache key hash.
// NOTE: the GLSL below is registered as the "velk.glsl" virtual include and its
// bytes are hashed into every shader's cache key, so keep prose in C++ comments
// BETWEEN the chunks rather than inside the string literals. Comments inside
// would ship in the binary, be re-lexed on every cold compile, count against
// MSVC's 16 KB raw-string limit, and invalidate the whole shader cache whenever
// they are edited. Adjacent string literals concatenate, so the GLSL the
// compiler sees is one continuous file.
const string_view kVelkGlsl = R"(
#extension GL_EXT_nonuniform_qualifier : require
#extension GL_EXT_scalar_block_layout : require
)"
// The words of the culling's lists and kept cuts, as cull_layout.h names them.
VELK_CULL_LAYOUT_GLSL
// An analytic shape, in its instance's own space: what rays test a visual drawn by its
// own pass as (velk_instance_shape), and what intersect snippets are given.
R"(
struct RtShape {
    vec4 origin;
    vec4 u_axis;
    vec4 v_axis;
    vec4 w_axis;
    vec4 color;
    vec4 params;
    uint material_id;
    uint texture_id;
    uint shape_param;
    uint shape_kind;  // 0 = rect, 1 = cube, 2 = sphere, 255 = mesh
    uint material_base;       // word index of its material's record in the material arena
    uint _pad0;
    uint _pad1;
    uint _pad2;
};

)"
// BVH node, used both by the scene-wide TLAS and by the per-mesh BLAS that
// lives in a primitive's MeshStaticData buffer. Inner nodes have first_child /
// child_count; leaves have first_shape / shape_count (in the TLAS those index
// the shape array; in a BLAS they index a trailing flat triangle-index array).
R"(
struct BvhNode {
    vec4 aabb_min;      // .w padding
    vec4 aabb_max;      // .w padding
    uint first_shape;
    uint shape_count;
    uint first_child;
    uint child_count;
};

// A node of a mesh's tree, in one cache line: the boxes of its two children, packed as left
// min, left max, right min, right max, then in refs the left and right child and each one's
// surface, its packed normal. A child with
// VELK_BLAS_LEAF set is a word offset to a leaf's first triangle word, its counts and its
// positions.
struct VelkMeshNode {
    vec4 a;
    vec4 b;
    vec4 c;
    uvec4 refs;
};
#define VELK_BLAS_LEAF 0x80000000u
// On a child of a mesh's tree without VELK_BLAS_LEAF: one cluster of its level of detail
// hierarchy, with the word of its header in velk_cluster_words over four (kBlasClusterRef).
// Without that either: a node of the tree over those clusters, with its index in
// velk_mesh_nodes (kBlasUpperRef). Anything else is a node of the tree being walked.
#define VELK_BLAS_CLUSTER 0x40000000u
#define VELK_BLAS_UPPER 0x20000000u

// child_count of a node of the scene's tree that stands for a partition with its
// instances: the far instance splat goes no further.
#define VELK_PARTITION_REF 0xFFFFFFFFu

)"
// Mesh-static metadata, owned by the IMeshPrimitive as a persistent region of
// the shared mesh-static arena (set = 1 slot 11), so its element index is
// stable across frames. Mirrors MeshStaticData in gpu_data.h. The BLAS it
// describes lives in its own arenas (slots 12 / 13), reached by blas_node_base
// / cluster_word_base rather than by trailing this record.
R"(
struct MeshStaticData {
    uint     vbo_base;        // word base of this primitive's first vertex in velk_mesh_words
    uint     flags;           // VELK_MESH_DOUBLE_SIDED, VELK_MESH_DEFORMING
    uint     triangle_count;
    uint     vertex_stride;   // bytes per vertex, from the primitive (48 for VelkVertex3D)
    uint     blas_root;       // root index within this primitive's BLAS node run
    uint     blas_node_count; // length of this primitive's BLAS node run; 0 = no BLAS
    uint     blas_node_base;  // element base of the node run in velk_blas_nodes
    uint     cluster_word_base; // element base of this primitive's clusters in velk_cluster_words
    uint     surface_word_base; // its tree's surface table in velk_cluster_words: blas_surface_table
    uint     _pad_static0;
    uint     _pad_static1;
    uint     _pad_static2;
};

)"
R"(
// Words per cluster draw entry: kClusterEntryWords.
#define VELK_CLUSTER_ENTRY_WORDS VELK_CLUSTER_ENTRY_END
// Words per partition in a partition table: kCullEntryWords.
#define VELK_CULL_ENTRY_WORDS VELK_PARTITION_ENTRY_END
// A kept cut's record of a quad has this for its entry: kCutQuad.
#define VELK_CUT_QUAD 0xFFFFFFFEu
// A kept cut's record of a patch of small members for rays only: kCutRayQuad.
#define VELK_CUT_RAY_QUAD 0xFFFFFFFDu
// A kept cut's record whose batch words did not carry over when its batches were made again:
// kCutStale. Its partition chooses again before anything reads it.
#define VELK_CUT_STALE 0xFFFFFFFCu
// A kept cut's record of a cluster that rays see and is not drawn has this on its entry:
// kCutForRays. Test with velk_cut_for_rays, since a quad's, a ray quad's and a whole mesh's
// entries have it too.
#define VELK_CUT_FOR_RAYS 0x80000000u
#define velk_cut_for_rays(entry) ((entry) < VELK_CUT_STALE && ((entry) & VELK_CUT_FOR_RAYS) != 0u)
// A partition's tree leaves are the finest it has: kQuadLeavesOnly.
#define VELK_QUAD_LEAVES_ONLY 0x80000000u
// Words per partition state of a kept cut: kCutPartitionWords.
#define VELK_CUT_PARTITION_WORDS VELK_PART_END
// Records, and ray list entries, a page of a kept cut's pool holds: kCutPageRecords. Tree nodes:
// kCutPageNodes.
#define VELK_CUT_PAGE_RECORDS 64u
#define VELK_CUT_PAGE_NODES 16u
// Entries a block of the sort of ray lists past kRaySortMax takes: kCutLargeBlockEntries.
#define VELK_CUT_LARGE_BLOCK_ENTRIES 256u
// Words from one node of the tree over a hierarchy's clusters to the next. A node is
// kLodNodeWords, and rays' node with its children's boxes sits before each.
#define VELK_LOD_NODE_STRIDE 32u
// On a tree node's child: it is a cluster (kLodLeaf), or not there (kLodNoChild).
#define VELK_LOD_LEAF 0x80000000u
#define VELK_LOD_NO_CHILD 0xFFFFFFFFu
// In a cluster draw entry's flags: the mesh deforms (kLodDeforming).
#define VELK_LOD_DEFORMING 0x80000000u
// In a cluster draw entry's flags: its material moves vertices (kLodMoved).
#define VELK_LOD_MOVED 0x40000000u
// In a cluster draw entry's flags: its clusters are for rays only, never drawn (kLodRaysOnly).
#define VELK_LOD_RAYS_ONLY 0x20000000u

)"
// mesh_static_base value for a mesh whose static record is not resolvable yet
// (geometry not uploaded, no BLAS built). Mirrors kInvalidMeshStaticBase in
// gpu_data.h.
R"(
#define VELK_INVALID_MESH_STATIC 0xFFFFFFFFu
#define VELK_MESH_DOUBLE_SIDED 2u
#define VELK_MESH_DEFORMING 4u
)"
// Every mesh's VBO + IBO bytes as raw 32-bit words (set = 1 slot 14). Both
// paths read geometry from here: RT walks it by triangle, raster fetches the
// current vertex. Declared here rather than per-shader since every stage can
// see set = 1.
R"(
layout(set = 1, binding = 14, std430) readonly buffer VelkMeshWords { uint data[]; } velk_mesh_words;
)"
// Mesh geometry accessors over that arena, for the RT side, which reaches a
// primitive's runs through its MeshStaticData record.
//
// Vertices: a flat float array reached by word. Caller indexes using
// `vertex_stride / 4` words per vertex and reads pos[0..2], normal[3..5],
// uv[6..7]. Those sit at the same offsets in VelkVertex3D, whose trailing
// tangent RT does not read, so both paths share one layout. The words are
// float bits, and uintBitsToFloat is a reinterpret, not a conversion.
//   float x = velk_mesh_vertex(st, o0 + 0u);
R"(
#define velk_mesh_vertex(st, i) uintBitsToFloat(velk_mesh_words.data[(st).vbo_base + (i)])
)"
// Framework-level bindless texture array. Every pipeline in the engine shares
// this descriptor set binding; individual shaders reference a texture by index
// rather than declaring their own samplers.
R"(
layout(set = 0, binding = 0) uniform sampler2D velk_textures[];
)"
// Per-view FrameGlobals as a value type. `GlobalData` is the element of the
// set = 1 globals buffer (velk_globals below); shaders reach it by index
// (`velk_globals.data[globals_base]`) via velk_global_data(root). Layout
// matches the FrameGlobals struct in gpu_data.h byte-for-byte under scalar
// layout.
R"(
struct GlobalData {
    mat4 view_projection;
    mat4 inverse_view_projection;
    vec4 viewport;
    vec4 cam_pos;
    uint trace;              // the culling's trace of one pixel in the debug arena, or 0xFFFFFFFF
    uint check;              // the GPU check in the debug arena (kGpuCheckWords), or 0xFFFFFFFF
    uint present_counter;
    float lod_scale;         // pixels an error of one unit covers at one unit away, over the most a drawn surface may be off by
    mat4 prev_view_projection;
    vec3 cam_moved;          // how far the camera moved since the previous frame
    uint ray_top;            // the view's top tree for rays in the culling arena, or 0xFFFFFFFF
    uint record_pool;        // the view's kept cut's records in the culling arena, or 0xFFFFFFFF
    uint record_light;       // the light of those records in the light arena (velk_record_light), or 0xFFFFFFFF
    uint node_light;         // the light of the quad trees' nodes in the light arena (velk_node_light), or 0xFFFFFFFF
    uint pad;
};

// Shaders position things relative to the camera, so that large world coordinates
// cancel before they lose precision. view_projection and G-buffer positions are in
// that space; cam_pos is the camera's world position.
vec3 velk_rel_position(mat4 world, vec3 local, GlobalData globals)
{
    return mat3(world) * local + (world[3].xyz - globals.cam_pos.xyz);
}

// An instance's world matrix with its offset and size in it, as its vertices are placed
// (offset + local * size, then the world): what a mesh's own coordinates are under. A size of 0
// counts as 1.
mat4 velk_sized_world(mat4 world, vec3 offset, vec3 size)
{
    vec3 s = mix(size, vec3(1.0), equal(size, vec3(0.0)));
    return world * mat4(vec4(s.x, 0.0, 0.0, 0.0), vec4(0.0, s.y, 0.0, 0.0), vec4(0.0, 0.0, s.z, 0.0), vec4(offset, 1.0));
}

)"
R"(
// Where unit direction `dir` is in an equirectangular image: u around the vertical axis, v up
// it. Straight up or down, where the angle around has no value, u is 0.5.
vec2 velk_equirect_uv(vec3 dir)
{
    float around = dir.x == 0.0 && dir.z == 0.0 ? 0.0 : atan(dir.z, dir.x);
    return vec2(around / 6.28318531 + 0.5, asin(clamp(dir.y, -1.0, 1.0)) / 3.14159265 + 0.5);
}

)"
// Frame-invariant per-view globals, bound at set = 1 slot 2 and read by index
// in every stage (graphics via velk_global_data(root), compute via the
// per-source VELK_GLOBALS macro). Declared once here: set = 1 is visible to
// graphics as well as compute, so this does not leak a compute-only descriptor
// into raster pipelines.
//
// Storage-image arrays for compute imageStore are declared locally per-shader
// (rgba8 -> binding 1, rgba32f -> binding 2, rgba16f -> binding 3) rather than
// here. Putting them in the prelude leaks the declarations into fragment
// shaders that include velk.glsl, which then reflect those bindings into the
// pipeline layout; the descriptor set layout marks bindings 1..3 as
// COMPUTE-only, so the resulting mismatch silently breaks pipeline creation.
R"(
layout(set = 1, binding = 2, scalar) readonly buffer VelkGlobals { GlobalData data[]; } velk_globals;
)"
// Sample the bindless texture array by id. nonuniformEXT is always required
// because texture ids vary per draw / per shape.
R"(
#ifdef VELK_COMPUTE
// Compute has no implicit derivatives. A pass that knows a pixel's footprint sets how each
// uv set changes per pixel; otherwise, as for rays, textures are read at their finest level.
vec2 velk_uv_dx[2] = vec2[2](vec2(0.0), vec2(0.0));
vec2 velk_uv_dy[2] = vec2[2](vec2(0.0), vec2(0.0));
uint velk_uv_set = 0u;

vec4 velk_texture(uint id, vec2 uv)
{
    return textureGrad(velk_textures[nonuniformEXT(id)], uv, velk_uv_dx[velk_uv_set], velk_uv_dy[velk_uv_set]);
}

// Stands in for fwidth of the first uv set, with a fixed estimate where the footprint is unknown.
vec2 velk_uv_fwidth()
{
    vec2 width = abs(velk_uv_dx[0]) + abs(velk_uv_dy[0]);
    return width.x + width.y > 0.0 ? width : vec2(1.0 / 32.0);
}
#else
#ifdef VELK_FRAGMENT_CHECK
void velk_texture_check(uint id);
#endif
vec4 velk_texture(uint id, vec2 uv)
{
#ifdef VELK_FRAGMENT_CHECK
    velk_texture_check(id);
#endif
    return texture(velk_textures[nonuniformEXT(id)], uv);
}
#endif
)"
// Standard vertex layout used by every visual (2D and 3D). 48-byte tight
// C-style packing (vec3 pos + vec3 normal + vec2 uv + vec4 tangent) via scalar
// layout; the default std430 rule would pad the vec3s to 16 bytes. Enabled by
// the Vulkan `scalarBlockLayout` feature (see vk_backend). 2D visuals use the
// unit quad mesh (z = 0, normal = +Z); 3D meshes use full xyz.
// tangent = glTF TANGENT (xyz world-space dir + w handedness), synthesized for
// procedural meshes that carry none.
//
// VELK_VERTEX3D_WORDS is 12 floats (pos 0..2, normal 3..5, uv 6..7, tangent
// 8..11). The RT side reads only the first 8 and so is indifferent to the
// tangent, which is why it can share this layout.
R"(
struct VelkVertex3D { vec3 position; vec3 normal; vec2 uv; vec4 tangent; };
#define VELK_VERTEX3D_WORDS 12u

// A stand-in for small pieces (a quad build_mesh_lod made) has its vertices' normals authored
// shorter than unit length, from 0.5 for pieces facing every way to 0.98 for pieces in one
// plane (kLodStandInShortest and kLodStandInLongest): their flatness, 0 to 1. Below 0 for any
// other surface: one whose normals are of unit length, or have none.
float velk_stand_in_flatness(float normal_length)
{
    if (normal_length >= 0.99 || normal_length < 0.25) return -1.0;
    return clamp((normal_length - 0.5) / 0.48, 0.0, 1.0);
}

// A pixel's stand-in flatness as the G-buffer's material keeps it (its fourth channel): 0 for a
// surface as drawn, else from 1/255 for flatness 1 up to 1 for flatness 0.
float velk_stand_in_pack(float flatness)
{
    return flatness < 0.0 ? 0.0 : (1.0 + 254.0 * (1.0 - clamp(flatness, 0.0, 1.0))) / 255.0;
}

float velk_stand_in_unpack(float packed)
{
    float steps = floor(packed * 255.0 + 0.5);
    return steps < 0.5 ? -1.0 : 1.0 - (steps - 1.0) / 254.0;
}

// How much light from `L` a rough ball reflects toward `V`, both unit and away from it, over the
// part of it seen: 2/3 lit from behind the viewer, none lit from straight behind it. A fit, within
// 0.001, of (2 / (3 pi)) (sin a + (pi - a) cos a) for the angle a between them.
float velk_ball_response(vec3 L, vec3 V)
{
    float x = clamp(dot(L, V), -1.0, 1.0);
    float s = x * x;
    return 0.21220659 + x / 3.0 + s * (0.10012674 + 0.021 * s);
}

// The diffuse light a surface facing `n` takes from `L`, seen along `V`: N.L, or for a stand-in
// (`stand_in` its flatness, velk_stand_in_flatness) a rough ball's, toward its face's, turned to
// the viewer, as it is flatter.
float velk_diffuse_response(vec3 n, vec3 L, vec3 V, float stand_in)
{
    if (stand_in < 0.0) return max(dot(n, L), 0.0);
    vec3 face = dot(n, V) < 0.0 ? -n : n;
    return mix(velk_ball_response(L, V), max(dot(face, L), 0.0), stand_in);
}

// A view's quad's surface word (VELK_QUAD_NODE_SURFACE, MeshQuad::surface): what it stands for,
// its flatness in bits 0-15 and its mean roughness squared in bits 16-23.
float velk_surface_flatness(uint surface)
{
    return float(surface & 0xFFFFu) / 65535.0;
}

float velk_surface_roughness(uint surface)
{
    return sqrt(float((surface >> 16u) & 0xFFu) / 255.0);
}

uint velk_surface_pack(float flatness, float alpha)
{
    return uint(clamp(flatness, 0.0, 1.0) * 65535.0 + 0.5) | (uint(clamp(alpha, 0.0, 1.0) * 255.0 + 0.5) << 16u);
}
)"
// Vertex-shader helper: fetch the current gl_VertexIndex from the mesh-word
// arena at the draw's vertex base. velk_vertex3d is a macro, not a function,
// so velk.glsl does not reference gl_VertexIndex at namespace scope (which
// would break fragment shaders that also include this file). The words are
// float bits; uintBitsToFloat is a reinterpret, not a conversion.
R"(
float velk_vertex_word(uint base, uint w)
{
    return uintBitsToFloat(velk_mesh_words.data[base + w]);
}

VelkVertex3D velk_unpack_vertex3d(uint base)
{
    VelkVertex3D v;
    v.position = vec3(velk_vertex_word(base, 0u), velk_vertex_word(base, 1u),
                      velk_vertex_word(base, 2u));
    v.normal   = vec3(velk_vertex_word(base, 3u), velk_vertex_word(base, 4u),
                      velk_vertex_word(base, 5u));
    v.uv       = vec2(velk_vertex_word(base, 6u), velk_vertex_word(base, 7u));
    v.tangent  = vec4(velk_vertex_word(base, 8u), velk_vertex_word(base, 9u),
                      velk_vertex_word(base, 10u), velk_vertex_word(base, 11u));
    return v;
}

)"
// Every accessor below takes the draw handle declared by VELK_DRAW_DATA(Name)
// and reaches its record through velk_draw() (defined at the bottom of this
// file, next to the record type).
//
// velk_uv1 fetches the current vertex's UV1, a vec2 stream parallel to the
// main VBO. When a primitive has no UV1, `uv1_base` points at a context-owned
// single-vertex fallback (vec2(0,0)) and the draw's flags lack VELK_DRAW_UV1, so
// this reads vertex 0.
//
// A draw by cluster reads the vertices and second uvs of the cluster this instance of the
// command draws, which its indices count from: see velk_cluster_vertex_word. It draws without
// indices, three corners a triangle, and takes each corner's index from the cluster's indices
// itself (velk_vertex_id), so that its triangle is its first corner over three (v_triangle).
//
// With VELK_VERTEX_CHECK defined (the GPU check, VELK_GPU_CHECK=1), each read is checked first
// (velk_vertex_check below).
R"(
#define velk_vertex_id(root)                                                                       \
    (velk_cluster(root) == VELK_NO_CLUSTER                                                         \
         ? uint(gl_VertexIndex)                                                                    \
         : velk_mesh_words.data[velk_culling.data[velk_cluster(root) + VELK_LOD_CLUSTER_INDEX]    \
                                + uint(gl_VertexIndex)])

#ifdef VELK_VERTEX_CHECK
#define velk_vertex3d(root) \
    velk_unpack_vertex3d(velk_checked_vertex_word((root).draw_base, uint(gl_InstanceIndex), velk_vertex_id(root)))

#define velk_uv1(root) \
    velk_read_uv1(velk_checked_uv1_word((root).draw_base, uint(gl_InstanceIndex), velk_vertex_id(root)))

#define velk_vertex_color(root) \
    velk_read_color(velk_checked_color_word((root).draw_base, uint(gl_InstanceIndex), velk_vertex_id(root)))
#else
#define velk_vertex3d(root) \
    velk_unpack_vertex3d(velk_cluster_vertex_word(velk_draw(root), velk_cluster(root)) \
                         + velk_vertex_id(root) * VELK_VERTEX3D_WORDS)

#define velk_uv1(root) \
    velk_read_uv1(velk_cluster_uv1_word(velk_draw(root), velk_cluster(root), velk_vertex_id(root)))

#define velk_vertex_color(root) \
    velk_read_color(velk_cluster_color_word(velk_draw(root), velk_cluster(root), velk_vertex_id(root)))
#endif

)"
// Per-view FrameGlobals for this draw. The header's `globals_base` is an index
// into the set = 1 globals buffer; the macro hides the field so callers stay
// decoupled from the header layout.
//   GlobalData globals = velk_global_data(root);
R"(
#define velk_global_data(root) (velk_globals.data[velk_draw(root).globals_base])
)"
// Per-shader typed view of the shared instance arena (set = 1 slot 3). Declare
// once at file scope with the shader's instance struct:
//   VELK_INSTANCES(ElementInstance)
//   ElementInstance inst = velk_instance(root);
// The buffer holds every batch's instance data; each draw reads its own run at
// `instances_base`, by gl_InstanceIndex or, for a culled draw, by the visible
// list in the culling arena. Different shaders bind the same slot with their own
// element type (the buffer is raw bytes; each pipeline interprets its own run).
// velk_instance is vertex-stage only.
R"(
#define VELK_INSTANCES(InstancesType) \
    layout(set = 1, binding = 3, scalar) readonly buffer VelkInstances { InstancesType data[]; } velk_instances;

#define VELK_NO_VISIBLE_LIST 0xFFFFFFFFu

#ifdef VELK_VERTEX_CHECK
#define velk_instance_slot(root) velk_checked_slot((root).draw_base, uint(gl_InstanceIndex))
#else
#define velk_instance_slot(root)                                                     \
    (velk_draw(root).visible_base == VELK_NO_VISIBLE_LIST                            \
         ? uint(gl_InstanceIndex)                                                    \
         : velk_culling.data[velk_draw(root).visible_base + uint(gl_InstanceIndex)])
#endif

#define velk_instance(root) (velk_instances.data[velk_draw(root).instances_base + velk_instance_slot(root)])
)"
// Per-pipeline typed view of the shared material arena (set = 1 slot 4).
// Declare once at file scope with this pipeline's material struct:
//   VELK_MATERIAL(CheckerParams)
//   CheckerParams m = velk_material(root);
// The buffer holds every material's draw data; this draw reads its own record
// at `material_base`. Each graphics pipeline binds the same slot with its own
// material struct (the arena is raw bytes; each material's region is aligned to
// its record size so the element index lands on it). Raster only: the RT /
// deferred compute path serves many material types from one shader, so its
// composer replaces the VELK_MATERIAL line with a generated velk_unpack_<T>
// that rebuilds the struct from the arena's raw words.
R"(
#define VELK_MATERIAL(MaterialType) \
    layout(set = 1, binding = 4, std430) readonly buffer VelkMaterials { MaterialType data[]; } velk_materials;

#define velk_material(root) (velk_materials.data[velk_draw(root).material_base])
)"
// Per-draw header: 64 bytes of indices and counts, one record per batch in the
// set = 1 draw-data arena (slot 15). Mirrors DrawDataHeader in gpu_data.h.
// Shader bodies reach these through accessors that hide the layout rather than
// naming the fields: velk_global_data(root), velk_instance(root),
// velk_material(root), velk_vertex3d(root), velk_uv1(root). The two fields with
// no accessor of their own, texture_id and material_base, are read by the
// composed raster drivers via velk_draw(root).
R"(
struct VelkDrawData {
    uint globals_base;
    uint instances_base;
    uint texture_id;
    uint visible_base;
    uint vbo_base;
    uint uv1_base;
    uint flags;
    uint material_base;
    uint record_base;
    uint triangle_bits;
    uint material_id;
    uint material_words;
    uint index_base;
    uint cluster_base;
    uint color_base;
    uint record_count;
};

// VelkDrawData::flags (kDrawFlag in gpu_data.h).
#define VELK_DRAW_UV1 1u
#define VELK_DRAW_COLOR 2u
#define VELK_DRAW_QUADS 4u
// Rays read the draw's opacity in its material's record: the factor's word and the texture id's
// word, a byte each at these shifts (kDrawFlagOpacity).
#define VELK_DRAW_OPACITY 8u
#define VELK_DRAW_DOUBLE_SIDED 16u
// The draw's pipeline culls triangles wound so on screen (kDrawFlagCullClockwise).
#define VELK_DRAW_CULL_CW 32u
#define VELK_DRAW_CULL_CCW 64u
#define VELK_DRAW_OPACITY_FACTOR_SHIFT 8u
#define VELK_DRAW_OPACITY_TEXTURE_SHIFT 16u

layout(set = 1, binding = 15, std430) readonly buffer VelkDrawDataBuf { VelkDrawData data[]; } velk_draw_data;
)" VELK_ARENA_CULLING_GLSL R"(

// A cluster is the word of its record in its hierarchy's table, in the culling arena, or
// VELK_NO_CLUSTER for what is not drawn by cluster. The record says where the cluster's
// indices, vertices and second uvs are in the mesh-word arena; its indices count from its
// first vertex.
#define VELK_NO_CLUSTER 0xFFFFFFFFu

// Vertex stage only: the cluster this instance of the command draws.
#ifdef VELK_VERTEX_CHECK
#define velk_cluster(root) velk_checked_cluster((root).draw_base, uint(gl_InstanceIndex))
#else
#define velk_cluster(root)                                                           \
    (velk_draw(root).cluster_base == VELK_NO_CLUSTER                                 \
         ? VELK_NO_CLUSTER                                                           \
         : velk_culling.data[velk_draw(root).cluster_base + uint(gl_InstanceIndex)])
#endif

// The word of the first vertex that indices of `cluster` in draw `d` count from.
uint velk_cluster_vertex_word(VelkDrawData d, uint cluster)
{
    return cluster == VELK_NO_CLUSTER ? d.vbo_base : velk_culling.data[cluster + VELK_LOD_CLUSTER_VERTEX];
}

// The word of the second uv of vertex `index`. The draw's own when the cluster has none,
// which is one for all vertices when the mesh has none either.
uint velk_cluster_uv1_word(VelkDrawData d, uint cluster, uint index)
{
    uint own = cluster == VELK_NO_CLUSTER ? VELK_NO_CLUSTER : velk_culling.data[cluster + VELK_LOD_CLUSTER_UV1];
    uint each = (d.flags & VELK_DRAW_UV1) != 0u ? index * 2u : 0u;
    return own == VELK_NO_CLUSTER ? d.uv1_base + each : own + index * 2u;
}

vec2 velk_read_uv1(uint word)
{
    return vec2(velk_vertex_word(word, 0u), velk_vertex_word(word, 1u));
}

// The word of the colour of vertex `index` (IMeshPrimitive::get_color_buffer). The draw's own
// when the cluster has none, which is one white word for all vertices when the mesh has none.
uint velk_cluster_color_word(VelkDrawData d, uint cluster, uint index)
{
    uint own = cluster == VELK_NO_CLUSTER ? VELK_NO_CLUSTER : velk_culling.data[cluster + VELK_LOD_CLUSTER_COLOR];
    uint each = (d.flags & VELK_DRAW_COLOR) != 0u ? index : 0u;
    return own == VELK_NO_CLUSTER ? d.color_base + each : own + index;
}

vec4 velk_read_color(uint word)
{
    return unpackUnorm4x8(velk_mesh_words.data[word]);
}

)"
R"(
// The GPU check (VELK_GPU_CHECK=1): what each site reads, checked against the buffer it reads or
// the count it is under, before the read. Values out of range since the CPU last looked are
// noted in the debug arena at FrameGlobals::check (kGpuCheckWords): how many, then the first's
// site, its value, its limit and two words the site says, then from VELK_CHECK_SITE_COUNTS a
// count a site, and from VELK_CHECK_LIVE a bit for each bindless texture slot holding a texture,
// which the CPU writes. Only noted, never changed, except the draw commands below. Compute
// sites (VELK_GPU_CHECK_GLSL):
#define VELK_CHECK_ENTRY 1u           // a cluster entry's words past the culling arena; entry, cluster
#define VELK_CHECK_CLUSTER 2u         // a cluster past its entry's clusters; entry, slot
#define VELK_CHECK_INSTANCE 3u        // an instance past the instance arena; slot, entry
#define VELK_CHECK_RUN 4u             // a cluster's chosen count past its entry's room; entry, cluster
#define VELK_CHECK_COUNTS 5u          // a cluster's count or cursor word past the culling arena; entry, cluster
#define VELK_CHECK_LIST 6u            // a position's words in its entry's list past the culling arena; entry, cluster
// Vertex sites, with VELK_VERTEX_CHECK:
#define VELK_CHECK_DRAW 10u           // a draw record past the draw data; 0, 0
#define VELK_CHECK_CLUSTER_LIST 11u   // the word of an instance's cluster past the culling arena; draw, instance
#define VELK_CHECK_CLUSTER_RECORD 12u // a cluster record's words past the culling arena; draw, instance
#define VELK_CHECK_VERTEX_INDEX 13u   // a vertex index past its cluster's own vertices, where it has a run; draw, cluster
#define VELK_CHECK_VERTEX_WORD 14u    // a vertex's words past the mesh words; draw, cluster
#define VELK_CHECK_VISIBLE 15u        // the word of an instance's slot past the culling arena; draw, instance
#define VELK_CHECK_SLOT 16u           // an instance past the instance arena; the draw's instances base, slot
#define VELK_CHECK_STREAM_WORD 17u    // a vertex's second uv or colour word past the mesh words; draw, cluster
#define VELK_CHECK_QUAD 18u           // a quad's words past the culling arena; the draw's instances base, slot
#define VELK_CHECK_POSITION 19u       // a vertex out of its cluster's sphere, or not finite (dropped); draw, cluster
// Fragment sites, with VELK_FRAGMENT_CHECK:
#define VELK_CHECK_FRAGMENT_DRAW 20u  // a draw record past the draw data; 0, 0
#define VELK_CHECK_MATERIAL 21u       // a material record's first word past the material arena; draw, material id
#define VELK_CHECK_TEXTURE 22u        // a texture id past the bindless textures; draw, 0
#define VELK_CHECK_TEXTURE_GONE 23u   // a texture id whose slot holds no texture (1 not below 1); draw, id
// Compute sites for the draws' commands (VELK_GPU_CHECK_GLSL):
#define VELK_CHECK_INDEX_RUN 24u      // a cluster command's indices past the mesh words; entry, cluster
#define VELK_CHECK_COMMAND 25u        // a cluster command's words past the culling arena; entry, cluster
// 26 and 27 are the CPU's (kGpuCheckIndexBuffer, kGpuCheckStagedArgs in gpu_data.h).
#define VELK_CHECK_TRIANGLES 28u      // a cluster's triangles past the most a cluster has; entry, cluster
#define VELK_CHECK_TABLE 29u          // an entry's cluster table past the culling arena; entry, clusters
// A command whose arguments fail a check at sites 24, 25, 28 or 29 is not drawn, so that the
// frame lives to report it.
#define VELK_CLUSTER_MAX_TRIANGLES 256u  // kClusterMaxTriangles in blas.h
#define VELK_CLUSTER_MAX_VERTICES 256u   // kClusterMaxVertices in blas.h
#define VELK_CHECK_SITE_COUNTS 8u
#define VELK_CHECK_SITES 32u
#define VELK_CHECK_LIVE 40u
#define VELK_CHECK_LIVE_SLOTS 1024u

// The limit a word must be below for `words` words from it to be in a buffer of `length` words.
uint velk_check_limit(uint length, uint words)
{
    return length >= words ? length - words + 1u : 0u;
}

#if defined(VELK_VERTEX_CHECK) || defined(VELK_FRAGMENT_CHECK)
)" VELK_ARENA_DEBUG_GLSL R"(
// Notes `value` at `site` when it is not below `limit`, in the check of the view whose globals
// are at `globals`, or of the first view for globals out of their buffer, in the debug arena.
void velk_raster_check_in(uint globals, uint site, uint value, uint limit, uint a, uint b)
{
    if (value < limit) return;
    uint check = velk_globals.data[globals < uint(velk_globals.data.length()) ? globals : 0u].check;
    if (check == 0xFFFFFFFFu) return;
    atomicAdd(velk_debug.data[check + VELK_CHECK_SITE_COUNTS + min(site, VELK_CHECK_SITES - 1u)], 1u);
    if (atomicAdd(velk_debug.data[check], 1u) != 0u) return;
    velk_debug.data[check + 1u] = site;
    velk_debug.data[check + 2u] = value;
    velk_debug.data[check + 3u] = limit;
    velk_debug.data[check + 4u] = a;
    velk_debug.data[check + 5u] = b;
}

// The globals of draw `draw_base`, or the first view's for a draw out of the draw data.
uint velk_check_globals(uint draw_base)
{
    return draw_base < uint(velk_draw_data.data.length()) ? velk_draw_data.data[draw_base].globals_base : 0u;
}

// The same for draw `draw_base`'s view.
void velk_vertex_check(uint draw_base, uint site, uint value, uint limit, uint a, uint b)
{
    if (value < limit) return;
    velk_raster_check_in(velk_check_globals(draw_base), site, value, limit, a, b);
}
#endif

)"
R"(
#ifdef VELK_FRAGMENT_CHECK
layout(set = 1, binding = 4, std430) readonly buffer VelkCheckMaterialWords { uint data[]; } velk_check_material_words;

// The draw the fragment is of, which velk_texture's check names.
uint velk_check_draw = 0xFFFFFFFFu;

// At the start of a visibility fragment shader: its draw record, and its material's.
void velk_fragment_check(uint draw_base)
{
    velk_check_draw = draw_base;
    velk_vertex_check(draw_base, VELK_CHECK_FRAGMENT_DRAW, draw_base, uint(velk_draw_data.data.length()), 0u, 0u);
    VelkDrawData d = velk_draw_data.data[draw_base];
    if (d.material_words != 0u) {
        velk_vertex_check(draw_base, VELK_CHECK_MATERIAL, d.material_words, uint(velk_check_material_words.data.length()),
                          draw_base, d.material_id);
    }
}

void velk_texture_check(uint id)
{
    uint globals = velk_check_globals(velk_check_draw);
    velk_raster_check_in(globals, VELK_CHECK_TEXTURE, id, VELK_CHECK_LIVE_SLOTS, velk_check_draw, 0u);
    uint check = velk_globals.data[globals < uint(velk_globals.data.length()) ? globals : 0u].check;
    if (check == 0xFFFFFFFFu || id >= VELK_CHECK_LIVE_SLOTS) return;
    uint live = (velk_debug.data[check + VELK_CHECK_LIVE + id / 32u] >> (id % 32u)) & 1u;
    velk_raster_check_in(globals, VELK_CHECK_TEXTURE_GONE, 1u - live, 1u, velk_check_draw, id);
}
#else
void velk_fragment_check(uint draw_base) {}
#endif

#ifdef VELK_VERTEX_CHECK

uint velk_checked_cluster(uint draw_base, uint instance)
{
    uint culling = uint(velk_culling.data.length());
    velk_vertex_check(draw_base, VELK_CHECK_DRAW, draw_base, uint(velk_draw_data.data.length()), 0u, 0u);
    VelkDrawData d = velk_draw_data.data[draw_base];
    if (d.cluster_base == VELK_NO_CLUSTER) return VELK_NO_CLUSTER;
    velk_vertex_check(draw_base, VELK_CHECK_CLUSTER_LIST, d.cluster_base + instance, culling, draw_base, instance);
    uint cluster = velk_culling.data[d.cluster_base + instance];
    velk_vertex_check(draw_base, VELK_CHECK_CLUSTER_RECORD, cluster, velk_check_limit(culling, VELK_LOD_CLUSTER_WORDS),
                      draw_base, instance);
    return cluster;
}

// The word of vertex `index` of what instance `instance` of draw `draw_base` draws.
uint velk_checked_vertex_word(uint draw_base, uint instance, uint index)
{
    uint cluster = velk_checked_cluster(draw_base, instance);
    // A cluster without a run of its own (0 vertices) names the mesh's, as a deforming mesh's do.
    uint vertices = cluster != VELK_NO_CLUSTER ? velk_culling.data[cluster + VELK_LOD_CLUSTER_VERTICES] : 0u;
    if (vertices != 0u) {
        velk_vertex_check(draw_base, VELK_CHECK_VERTEX_INDEX, index, vertices, draw_base, cluster);
    }
    uint word = velk_cluster_vertex_word(velk_draw_data.data[draw_base], cluster) + index * VELK_VERTEX3D_WORDS;
    velk_vertex_check(draw_base, VELK_CHECK_VERTEX_WORD, word,
                      velk_check_limit(uint(velk_mesh_words.data.length()), VELK_VERTEX3D_WORDS), draw_base, cluster);
    return word;
}

uint velk_checked_uv1_word(uint draw_base, uint instance, uint index)
{
    uint cluster = velk_checked_cluster(draw_base, instance);
    uint word = velk_cluster_uv1_word(velk_draw_data.data[draw_base], cluster, index);
    velk_vertex_check(draw_base, VELK_CHECK_STREAM_WORD, word, velk_check_limit(uint(velk_mesh_words.data.length()), 2u),
                      draw_base, cluster);
    return word;
}

uint velk_checked_color_word(uint draw_base, uint instance, uint index)
{
    uint cluster = velk_checked_cluster(draw_base, instance);
    uint word = velk_cluster_color_word(velk_draw_data.data[draw_base], cluster, index);
    velk_vertex_check(draw_base, VELK_CHECK_STREAM_WORD, word, uint(velk_mesh_words.data.length()), draw_base, cluster);
    return word;
}

uint velk_checked_slot(uint draw_base, uint instance)
{
    velk_vertex_check(draw_base, VELK_CHECK_DRAW, draw_base, uint(velk_draw_data.data.length()), 0u, 0u);
    VelkDrawData d = velk_draw_data.data[draw_base];
    if (d.visible_base == VELK_NO_VISIBLE_LIST) return instance;
    velk_vertex_check(draw_base, VELK_CHECK_VISIBLE, d.visible_base + instance, uint(velk_culling.data.length()), draw_base,
                      instance);
    return velk_culling.data[d.visible_base + instance];
}

// Whether a vertex may be drawn: its clip position finite, and, for a cluster with a run of
// vertices of its own, its position `local` (as read, before the vertex function) in the
// cluster's own sphere, which was made from those same positions. Notes it at
// VELK_CHECK_POSITION otherwise; the caller then drops the vertex, so that the frame lives to
// report it.
bool velk_vertex_sane(uint draw_base, uint instance, vec3 local, vec4 clip, bool own_positions)
{
    bool sane = !any(isnan(clip)) && !any(isinf(clip));
    uint cluster = velk_checked_cluster(draw_base, instance);
    if (own_positions && cluster != VELK_NO_CLUSTER && velk_culling.data[cluster + VELK_LOD_CLUSTER_VERTICES] != 0u) {
        uint s = cluster + VELK_LOD_CLUSTER_OWN_SPHERE;
        vec3 center = vec3(uintBitsToFloat(velk_culling.data[s]), uintBitsToFloat(velk_culling.data[s + 1u]),
                           uintBitsToFloat(velk_culling.data[s + 2u]));
        float radius = uintBitsToFloat(velk_culling.data[s + 3u]);
        sane = sane && length(local - center) <= radius * 1.01 + 1e-4 * max(1.0, length(center));
    }
    velk_vertex_check(draw_base, VELK_CHECK_POSITION, sane ? 0u : 1u, 1u, draw_base, cluster);
    return sane;
}
#endif

)"
VELK_ARENA_PIXELS_GLSL
R"(
// What each pixel shows, VELK_PIXEL_RECORD_WORDS words a pixel, row by row from `ids_word` in
// the pixels arena, as the deferred path's visibility resolve leaves it. Its first two words,
// its ids: 0 for nothing, else its draw data record plus one. Drawn by the hardware, the second
// word is the position in the draw's visible list shifted up by its triangle bits, over the
// triangle. Drawn in compute (instance_tiny_draw_src), the first word also has VELK_IDS_TINY and
// the triangle in the cluster at VELK_IDS_TRIANGLE_SHIFT, and the second is the word of the
// cluster's record. Its last two, the second and third of its weights in its triangle, floats
// (velk_pixel_weights).
#define VELK_IDS_TINY 0x80000000u
#define VELK_IDS_TRIANGLE_SHIFT 23u
#define VELK_IDS_DRAW_MASK 0x7FFFFFu
#define VELK_PIXEL_RECORD_WORDS 4u

uvec2 velk_pixel_ids(uint ids_word, uint width, ivec2 coord)
{
    uint at = ids_word + VELK_PIXEL_RECORD_WORDS * (uint(coord.y) * width + uint(coord.x));
    return uvec2(velk_pixels.data[at], velk_pixels.data[at + 1u]);
}

// Where a pixel that shows something is in its triangle, as weights of its three corners,
// each from 0 to 1 and adding up to 1, as the resolve found them where the view ray meets the
// triangle as drawn.
vec3 velk_pixel_weights(uint ids_word, uint width, ivec2 coord)
{
    uint at = ids_word + VELK_PIXEL_RECORD_WORDS * (uint(coord.y) * width + uint(coord.x));
    vec2 w = vec2(uintBitsToFloat(velk_pixels.data[at + 2u]), uintBitsToFloat(velk_pixels.data[at + 3u]));
    return vec3(1.0 - w.x - w.y, w.x, w.y);
}

// The draw data record of a pixel that shows something.
uint velk_ids_draw(uvec2 ids)
{
    return (ids.x & VELK_IDS_DRAW_MASK) - 1u;
}

// Which part of its draw a pixel shows: its position in the visible list, or its cluster's
// record. Equal for pixels of the same instance's same cluster.
uint velk_ids_part(VelkDrawData d, uvec2 ids)
{
    return (ids.x & VELK_IDS_TINY) != 0u ? ids.y : ids.y >> d.triangle_bits;
}

// The slot of the instance a pixel shows, under its draw's instances_base.
uint velk_ids_slot(VelkDrawData d, uvec2 ids)
{
    if ((ids.x & VELK_IDS_TINY) != 0u) return velk_culling.data[ids.y + 2u];
    uint position = ids.y >> d.triangle_bits;
    return d.visible_base == VELK_NO_VISIBLE_LIST ? position : velk_culling.data[d.visible_base + position];
}

// The triangle a pixel shows, counted from its cluster's first index, or from the draw's
// first vertex or index when it is not drawn by cluster.
uint velk_ids_triangle(VelkDrawData d, uvec2 ids)
{
    if ((ids.x & VELK_IDS_TINY) != 0u) return (ids.x & ~VELK_IDS_TINY) >> VELK_IDS_TRIANGLE_SHIFT;
    return ids.y & ((1u << d.triangle_bits) - 1u);
}

// The cluster a pixel shows, or VELK_NO_CLUSTER when it is not drawn by cluster.
uint velk_ids_cluster(VelkDrawData d, uvec2 ids)
{
    if ((ids.x & VELK_IDS_TINY) != 0u) return velk_culling.data[ids.y + 1u];
    if (d.cluster_base == VELK_NO_CLUSTER) return VELK_NO_CLUSTER;
    return velk_culling.data[d.cluster_base + (ids.y >> d.triangle_bits)];
}

// The word of the first index of `cluster`, under the draw's index_base. 0 for none.
uint velk_cluster_first_index(uint cluster)
{
    return cluster == VELK_NO_CLUSTER ? 0u : velk_culling.data[cluster];
}

// A kept cut record (VELK_CUT_RECORD), as the word of it in the culling arena, or none.
#define VELK_NO_RECORD 0xFFFFFFFFu

// The kept cut record what a pixel shows is from, or VELK_NO_RECORD for what was not drawn from
// one. Valid for the frame the pixel was drawn in: records move between frames.
uint velk_ids_record(VelkDrawData d, uvec2 ids)
{
    uint position = ids.y >> d.triangle_bits;
    uint record = (ids.x & VELK_IDS_TINY) != 0u ? velk_culling.data[ids.y + VELK_TINY_CUT_RECORD]
                : d.record_base == VELK_NO_VISIBLE_LIST || position >= d.record_count ? VELK_NO_RECORD
                : velk_culling.data[d.record_base + position];
    // No record is ever at word 0, which a list that was cleared holds.
    return record == 0u ? VELK_NO_RECORD : record;
}

// How far the surface of `cluster` (VELK_NO_CLUSTER for a whole mesh) may be from the full
// mesh, in world units, for an instance whose largest axis is scaled by `scale`.
float velk_cluster_error(uint cluster, float scale)
{
    return cluster == VELK_NO_CLUSTER ? 0.0 : uintBitsToFloat(velk_culling.data[cluster + 7u]) * scale;
}
)"
// Declares a raster shader's push constant and names it. Put it at file scope,
// once per shader (a shader may have only one push-constant block):
//   VELK_DRAW_DATA(root)
// after which `root` is what every accessor above takes. A raster pipeline is
// handed nothing else; everything hangs off `root`.
//
// The accessors require only that their argument has a `draw_base` member, not
// that it IS this block, so a future GPU-driven path can select a record per
// draw (from gl_DrawID, say) by passing a local struct instead, leaving every
// shader body unchanged.
//
// velk_draw is the record itself. Shaders normally go through the field
// accessors above; use it only for a header field that has no accessor, as the
// composed raster drivers do for texture_id / material_base:
//   uint tex = velk_draw(root).texture_id;
R"(
#define VELK_DRAW_DATA(Name) \
    layout(push_constant, std430) uniform VelkPC { uint draw_base; } Name;

#define velk_draw(r) (velk_draw_data.data[(r).draw_base])
)"
// The varyings `element_vertex_src` writes and every composed raster fragment
// driver reads. One declaration each side, so adding a varying is a single edit
// here rather than one per shader. A fragment may ignore any of them; the
// vertex stage always writes all nine.
//
//   VELK_VARYINGS_OUT   // in a vertex shader
//   VELK_VARYINGS_IN    // in a fragment shader
//
// Shaders that supply BOTH stages themselves may declare their own set instead;
// these describe the shared contract, not a requirement. primitive_shaders.h is
// the one such pair in the tree.
R"(
#define VELK_VARYINGS_OUT                           \
    layout(location = 0) out vec4 v_color;            \
    layout(location = 1) out vec2 v_local_uv;         \
    layout(location = 2) flat out vec2 v_size;        \
    layout(location = 3) out vec3 v_rel_pos;          \
    layout(location = 4) out vec3 v_world_normal;     \
    layout(location = 5) flat out uint v_shape_param; \
    layout(location = 6) out vec2 v_uv1;              \
    layout(location = 7) out vec4 v_world_tangent;    \
    layout(location = 8) flat out uint v_instance;    \
    layout(location = 9) flat out uint v_triangle;

#define VELK_VARYINGS_IN                             \
    layout(location = 0) in vec4 v_color;            \
    layout(location = 1) in vec2 v_local_uv;         \
    layout(location = 2) flat in vec2 v_size;        \
    layout(location = 3) in vec3 v_rel_pos;          \
    layout(location = 4) in vec3 v_world_normal;     \
    layout(location = 5) flat in uint v_shape_param; \
    layout(location = 6) in vec2 v_uv1;              \
    layout(location = 7) in vec4 v_world_tangent;    \
    layout(location = 8) flat in uint v_instance;    \
    layout(location = 9) flat in uint v_triangle;

)"
// VELK_FRAG_OUT is the single-target colour output, for forward and any full
// fragment shader. It takes the name so the identifier a shader assigns to is
// one it declared:
//   VELK_FRAG_OUT(frag_color)
//
// VELK_VISIBILITY_OUT is the visibility buffer's attachments, and
// VELK_WRITE_VISIBILITY(root) fills them: the draw record's index plus one, 0 where
// nothing was drawn, then the draw instance and the triangle, split at the record's
// triangle_bits, and the depth.
R"(
#define VELK_FRAG_OUT(Name) layout(location = 0) out vec4 Name;

#define VELK_VISIBILITY_OUT                    \
    layout(location = 0) out uvec2 g_visibility; \
    layout(location = 1) out float g_depth;

// The triangle a visibility fragment is of, from the first corner of its triangle (v_triangle)
// where the draw has no indices, so that the fragment needs no gl_PrimitiveID: a list, as every
// cluster draw is (VELK_LIST_TRIANGLE), has three corners a triangle, a strip (VELK_STRIP_TRIANGLE) starts
// triangle i at corner i. VELK_NO_PRIMITIVE_ID (VELK_VISIBILITY_NO_PRIMITIVE_ID=1) writes 0
// instead, which draws wrong, to tell a fault that needs gl_PrimitiveID from others.
#if defined(VELK_LIST_TRIANGLE)
#define VELK_VISIBILITY_PRIMITIVE (v_triangle / 3u)
#elif defined(VELK_STRIP_TRIANGLE)
#define VELK_VISIBILITY_PRIMITIVE v_triangle
#elif defined(VELK_NO_PRIMITIVE_ID)
#define VELK_VISIBILITY_PRIMITIVE 0u
#else
#define VELK_VISIBILITY_PRIMITIVE uint(gl_PrimitiveID)
#endif

#define VELK_WRITE_VISIBILITY(root)                                                                              \
    g_visibility = uvec2((root).draw_base + 1u, (v_instance << velk_draw(root).triangle_bits) | VELK_VISIBILITY_PRIMITIVE); \
    g_depth = gl_FragCoord.z
)";

} // namespace velk
