#include "mesh/mesh_buffer.h"

#include <velk-render/interface/intf_gpu_resource_manager.h>
#include <velk-render/interface/intf_render_backend.h>
#include <velk/api/velk.h>

#include <cstdlib>
#include <cstring>

namespace velk::impl {

namespace {

/// Geometry is bulk and arena growth recopies the whole buffer, so the
/// mesh-word arena starts large enough that a typical scene never grows it.
/// Growth still works (doubling), it just costs a full copy when it happens.
constexpr uint64_t kMeshArenaReserve = uint64_t(32) << 20;  // 32 MiB

/// Word granularity: bases are 32-bit word indices, which is what the RT
/// shader adds to reach a vertex float or an index uint.
constexpr uint32_t kMeshWordSize = 4;

/// Regions are 16-byte aligned. This was required while raster read vertices
/// through a buffer_reference block, whose ADDRESS had to satisfy the block's
/// own alignment (16 for a vertex struct containing a vec4). Both paths now
/// read by index, so word alignment would suffice; 16 is kept because it costs
/// a few bytes per mesh and keeps vertex records from straddling cache lines.
constexpr uint64_t kMeshRegionAlign = 16;

} // namespace

void MeshBuffer::set_data(const void* vbo_data, size_t vbo_size,
                          const void* ibo_data, size_t ibo_size)
{
    auto& data = mutable_data();
    data.resize(vbo_size + ibo_size);
    if (vbo_size > 0 && vbo_data) {
        std::memcpy(data.data(), vbo_data, vbo_size);
    }
    if (ibo_size > 0 && ibo_data) {
        std::memcpy(data.data() + vbo_size, ibo_data, ibo_size);
    }
    vbo_size_ = vbo_size;
    ibo_size_ = ibo_size;
    set_dirty();
}

bool MeshBuffer::ensure_geometry(IGpuResourceManager& resources)
{
    const uint64_t need = vbo_size_ + ibo_size_;
    if (need == 0) return false;

    auto arena = resources.shared_arena(IRenderBackend::kGlobalMeshWords, "mesh", kMeshWordSize, true, kMeshArenaReserve);
    if (!arena) return false;
    arena_ = arena;

    // A size change takes a fresh region; the old one retires on the fence.
    const bool fresh = region_.size() != need;
    if (fresh) {
        region_ = arena->alloc(need, kMeshRegionAlign);
        if (!region_.valid()) return false;
        // VELK_MESH_TRACE=1 (debug): each region a buffer's bytes take.
        const char* trace = std::getenv("VELK_MESH_TRACE");
        if (trace && trace[0] == '1') {
            VELK_LOG(I, "mesh trace: buffer %p takes a region of %llu bytes at word %llu (vbo %zu, ibo %zu)",
                     static_cast<const void*>(this), static_cast<unsigned long long>(need),
                     static_cast<unsigned long long>(region_.offset() / kMeshWordSize), vbo_size_, ibo_size_);
        }
    }

    const uint8_t* bytes = get_data();
    if (!bytes) return false;
    // A fresh region is read by nothing yet; the region in use may be read by frames in flight,
    // so new bytes for it are queued, to be copied in order with the frame's work.
    if (fresh) {
        arena->write_at(region_.offset(), bytes, need);
    } else {
        arena->update_at(region_.offset(), bytes, need);
    }
    return true;
}

bool MeshBuffer::read_geometry(vector<uint8_t>& out) const
{
    const size_t size = vbo_size_ + ibo_size_;
    if (size == 0) return false;
    if (const uint8_t* bytes = get_data()) {
        out.assign(bytes, bytes + size);
        return true;
    }
    auto arena = arena_.lock();
    if (!arena || !region_.valid()) return false;
    out.resize(size);
    arena->read_at(region_.offset(), out.data(), size);
    return true;
}

ReturnValue MeshBuffer::update_vertex_range(size_t byte_offset, const void* data, size_t size)
{
    if (byte_offset + size > vbo_size_) return ReturnValue::Fail;

    // Before the first upload the bytes are still only here, and go up with the rest.
    if (is_dirty()) {
        std::memcpy(mutable_data().data() + byte_offset, data, size);
        return ReturnValue::Success;
    }
    auto arena = arena_.lock();
    if (!arena || !region_.valid()) return ReturnValue::Fail;
    arena->update_at(region_.offset() + byte_offset, data, size);
    return ReturnValue::Success;
}

GpuRef MeshBuffer::gpu_ref() const
{
    auto arena = arena_.lock();
    if (!arena || !region_.valid()) return {};
    return GpuRef::from_index(arena->slot(),
                              static_cast<uint32_t>(region_.offset() / kMeshWordSize));
}

} // namespace velk::impl
