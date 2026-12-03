#ifndef VELK_RAY_GEOMETRY
#define VELK_RAY_GEOMETRY
// What rays read beside the culling arena (velk_trace.glsl and the frame's intersects), for every
// shader that traces, compute or fragment: each primitive's ray geometry (set 1 slot 11) and the
// trees it points at (slots 12 and 13), allocated once at load and never moved; and the material
// records as raw words (slot 4), which a ray reads for a blended draw's opacity and an intersect
// for its shape's record. A raster shader compiled for one material also binds slot 4 as a typed
// block (velk_materials): two names for one buffer.
layout(set = 1, binding = 11, std430) readonly buffer VelkMeshStatic { MeshStaticData data[]; } velk_mesh_static_records;
layout(set = 1, binding = 12, std430) readonly buffer VelkMeshNodes { VelkMeshNode data[]; } velk_mesh_nodes;
layout(set = 1, binding = 13, std430) readonly buffer VelkClusterWords { uint data[]; } velk_cluster_words;
layout(set = 1, binding = 4, std430) readonly buffer VelkMaterialWords { uint data[]; } velk_material_words;
#endif
