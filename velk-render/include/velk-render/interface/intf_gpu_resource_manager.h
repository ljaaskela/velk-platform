#ifndef VELK_RENDER_INTF_GPU_RESOURCE_MANAGER_H
#define VELK_RENDER_INTF_GPU_RESOURCE_MANAGER_H

#include <velk/interface/intf_interface.h>
#include <velk/uid.h>

#include <velk-render/interface/intf_buffer.h>
#include <velk-render/interface/intf_gpu_arena.h>
#include <velk-render/interface/intf_gpu_resource.h>
#include <velk-render/interface/intf_mesh.h>
#include <velk-render/interface/intf_program.h>
#include <velk-render/interface/intf_render_backend.h>
#include <velk-render/interface/intf_render_target.h>
#include <velk-render/interface/intf_render_texture_group.h>
#include <velk-render/interface/intf_texture_resolver.h>
#include <velk-render/plugin.h>
#include <velk-render/render_types.h>

namespace velk {

class ISurface;

/**
 * @brief Tracks GPU resources for a renderer instance.
 *
 * Pipeline-side surface only: factories that produce managed
 * `IGpuResource::Ptr`s, plus the lookup tables consumed during data
 * upload. Lifecycle bookkeeping (deferred-destroy queues, observer
 * forwarding, drain, shutdown) lives behind the framework-internal
 * `IGpuResourceManagerInternal` interface — pipelines never call those
 * directly; the dtor of a managed Ptr drives them automatically.
 *
 * Also provides ISurface->TextureId resolution (sibling base
 * `ITextureResolver`) so materials can embed bindless texture ids in
 * their UBOs via IDrawData::write_draw_data without coupling to the
 * concrete manager.
 */
class IGpuResourceManager
    : public Interface<IGpuResourceManager, IInterface,
                       VELK_UID("04f21ebb-d725-457b-97de-3a8d81262b9f")>,
      public ITextureResolver
{
public:
    /** @brief GPU storage tracked per CPU IBuffer. The IBuffer
     *         wrapper owns the strong ref; the manager keeps a
     *         non-owning view so it can lock + introspect without
     *         extending lifetime. */
    struct BufferEntry
    {
        IGpuBuffer::WeakPtr buffer;
        size_t              size{};
    };

    /// Allocates a managed GPU buffer. The manager observes the
    /// returned IGpuBuffer for lifetime tracking; dropping the last
    /// Ptr defers the backend allocation for destruction.
    virtual IGpuBuffer::Ptr create_gpu_buffer(const GpuBufferDesc& desc) = 0;

    /// Returns the one arena bound to set = 1 @p slot for its owner, the subsystem named
    /// @p owner, creating it on first ask with @p element_size. Only the owner allocates
    /// regions in a slot's arena: a call naming another owner than the first is an error,
    /// and gets null. The manager holds the arena for its own lifetime; @p element_size,
    /// @p index_buffer and @p reserve_bytes are ignored after the first call.
    virtual IGpuArena::Ptr shared_arena(uint32_t slot, const char* owner, uint32_t element_size,
                                        bool index_buffer, uint64_t reserve_bytes) = 0;
    /// The owner's arena at @p slot, as `shared_arena` with no index buffer use or reserve.
    IGpuArena::Ptr shared_arena(uint32_t slot, const char* owner, uint32_t element_size)
    {
        return shared_arena(slot, owner, element_size, false, 0);
    }

    /// The arena at set = 1 @p slot as a const view, for other subsystems that read its words
    /// on the CPU (IGpuArena::read_at) without allocating or writing in it. Null until its
    /// owner made the arena.
    virtual const IGpuArena* shared_view(uint32_t slot) const = 0;

    /// The buffer of the arena at set = 1 @p slot, for other subsystems that bind it,
    /// name it in a recording or compare it. Null until its owner made the arena.
    IGpuBuffer* shared_buffer(uint32_t slot) const
    {
        const IGpuArena* arena = shared_view(slot);
        return arena ? arena->buffer() : nullptr;
    }

    /// Logs how much of each shared arena is in use.
    virtual void log_arena_memory() const = 0;

    /// The bytes of the arena at @p slot (IRenderBackend::kGlobal*): its buffer's, and those of
    /// it in regions. 0 for both when there is none.
    virtual void arena_bytes(uint32_t slot, uint64_t& capacity, uint64_t& used) const = 0;

    /// How many bytes of mesh detail may be on the GPU at once: the levels of detail that
    /// meshes load by need. 0, the default, takes a quarter of the device's own memory. A mesh
    /// always keeps its coarsest level, whatever the budget.
    virtual void set_geometry_budget(uint64_t bytes) = 0;

    /// Counts @p bytes of mesh detail against the budget. False, counting nothing, when they
    /// do not fit, unless @p always.
    virtual bool reserve_geometry(uint64_t bytes, bool always = false) = 0;

    /// Gives back bytes counted by `reserve_geometry`.
    virtual void release_geometry(uint64_t bytes) = 0;

    /// How many bytes of mesh detail may be loaded in one frame once things are running. 0,
    /// the default, takes 4 MiB.
    virtual void set_geometry_frame_limit(uint64_t bytes) = 0;

    /// Whether @p bytes more may be loaded this frame, counting them if so. The first load of
    /// a frame always may, so that no group is too large to ever load.
    virtual bool take_geometry_frame(uint64_t bytes) = 0;

    /// How many frames mesh detail may go unused before it can be dropped to make room. 0,
    /// the default, takes 64.
    virtual void set_geometry_idle_frames(uint32_t frames) = 0;
    virtual uint32_t geometry_idle_frames() const = 0;

    /// Whether mesh detail is short of room: something did not fit lately, or more is loaded
    /// than the budget. While it is, meshes drop detail that has gone unused that long.
    virtual bool geometry_pressure() const = 0;

    /// Has `update_geometry` call the primitive's `update_lod` each frame, for as long as it
    /// lives.
    virtual void track_geometry(const IMeshPrimitiveInternal::WeakPtr& primitive) = 0;

    /// Once a frame, before anything is drawn: lets the tracked primitives load what was
    /// asked for. @p frame is the frame's present counter (IMeshPrimitiveInternal::update_lod).
    virtual void update_geometry(uint32_t frame) = 0;

    /// Creates a backend texture, wraps it in a RenderTexture, registers
    /// it for lifecycle tracking, and returns the Ptr. When the last
    /// reference drops, the backend handle is auto-deferred for destroy
    /// using the current `pending_frame_completion_marker()`. Pipelines
    /// and paths use this instead of calling `IRenderBackend::create_texture`
    /// directly — they never see a raw `TextureId`.
    virtual IRenderTarget::Ptr create_render_texture(const TextureDesc& desc) = 0;

    /// Creates a multi-attachment render-target group, wraps it in a
    /// RenderTextureGroup, populates the attachments, and registers it
    /// for lifecycle tracking. Dropping the last Ptr auto-defers the
    /// backend group handle for destroy (which cascades to all its
    /// attachments). Pipelines never see a raw `RenderTargetGroup`.
    virtual IRenderTextureGroup::Ptr create_render_texture_group(
        const TextureGroupDesc& desc) = 0;

    // Texture mapping. The manager owns the IGpuTexture::Ptr keyed by
    // ISurface*; lookups return a non-owning view valid until the
    // surface is unregistered (or destroyed).
    virtual IGpuTexture* find_texture(ISurface* surf) const = 0;
    virtual void register_texture(ISurface* surf, IGpuTexture::Ptr tex) = 0;
    virtual void unregister_texture(ISurface* surf) = 0;

    /// Bumped whenever a surface's bindless id is assigned or dropped.
    ///
    /// Records that embed a resolved TextureId (every material with a texture)
    /// are written once and then left alone, so an id that changes afterwards
    /// would leave them pointing at nothing. Nothing notifies on
    /// `set_gpu_handle`, and having each material track which surfaces its
    /// record embeds would mean per-material-type wiring. Instead consumers
    /// compare this counter against the value they last serialised at, and
    /// re-serialise everything on the frames where it moved. Registration
    /// happens at load and on render-target resize, so that is rare.
    virtual uint64_t texture_generation() const = 0;

    /// Ensures @p surf has a backend texture allocated and registered.
    /// Returns the existing IGpuTexture* on cache hit; allocates fresh +
    /// registers + stamps `set_gpu_handle(Default, ...)` on first sight;
    /// returns nullptr on backend allocation failure. The pixel upload
    /// itself remains the caller's responsibility (this only resolves
    /// the backend handle; CPU bytes -> GPU is a separate step).
    virtual IGpuTexture* ensure_texture_storage(ISurface* surf,
                                                const TextureDesc& desc) = 0;

    // Buffer mapping
    virtual BufferEntry* find_buffer(IBuffer* buf) = 0;
    virtual void register_buffer(IBuffer* buf, const BufferEntry& entry) = 0;
    virtual void unregister_buffer(IBuffer* buf) = 0;

    /// Ensures @p buf has backend storage matching @p desc.size. Reuses
    /// the existing entry when sizes match; reallocates (deferring the
    /// prior handle for destroy at the current pending frame marker)
    /// when they differ; allocates fresh when none exists. Stamps the
    /// buffer's GPU virtual address into `set_gpu_handle(Default, ...)`.
    /// Returns the resolved BufferEntry* (matching @p desc.size), or
    /// nullptr on backend allocation failure.
    virtual BufferEntry* ensure_buffer_storage(IBuffer* buf,
                                               const GpuBufferDesc& desc) = 0;

    // Environment resource bookkeeping (textures referenced by env material;
    // not tracked through the element cache so they need a sidecar list).
    // Unsubscription happens automatically inside `shutdown()` on the
    // internal interface.
    virtual void add_env_observer(const IBuffer::WeakPtr& res) = 0;
};

} // namespace velk

#endif // VELK_RENDER_INTF_GPU_RESOURCE_MANAGER_H
