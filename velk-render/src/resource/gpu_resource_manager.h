#ifndef VELK_UI_GPU_RESOURCE_MANAGER_H
#define VELK_UI_GPU_RESOURCE_MANAGER_H

#include <velk/ext/core_object.h>
#include <velk/vector.h>

#include <unordered_map>
#include <mutex>

#include <velk-render/detail/intf_gpu_resource_manager_internal.h>
#include <velk-render/interface/intf_gpu_resource_manager.h>
#include <velk-render/interface/intf_render_target.h>
#include <velk-render/interface/intf_surface.h>
#include <velk-render/plugin.h>

namespace velk {

/**
 * @brief Concrete IGpuResourceManager backed by std::unordered_map plus
 *        per-resource deferred-destroy queues protected by a mutex.
 *
 * Owned by Renderer as `IGpuResourceManager::Ptr`; instantiated through
 * the velk type registry so the allocation participates in the hive.
 */
class GpuResourceManager
    : public ext::ObjectCore<GpuResourceManager,
                             IGpuResourceManagerInternal,
                             IGpuResourceObserver>
{
public:
    VELK_CLASS_UID(ClassId::GpuResourceManager, "GpuResourceManager");

    ~GpuResourceManager() override;

    // ITextureResolver
    TextureId resolve(ISurface* surf) const override
    {
        if (!surf) return 0;
        if (auto* gt = find_texture(surf)) {
            return get_texture_id(gt);
        }
        uint64_t rt_id = ::velk::get_render_target_id(surf);
        if (rt_id != 0) return static_cast<TextureId>(rt_id);
        return 0;
    }

    // IGpuResourceManager
    void init(IRenderBackend* backend) override;
    void enable_transient_pool() override;
    IGpuBuffer::Ptr create_gpu_buffer(const GpuBufferDesc& desc) override;
    void log_arena_memory() const override;
    void arena_bytes(uint32_t slot, uint64_t& capacity, uint64_t& used) const override;
    void set_geometry_budget(uint64_t bytes) override { geometry_budget_ = bytes; }
    bool reserve_geometry(uint64_t bytes, bool always = false) override;
    void release_geometry(uint64_t bytes) override;
    void set_geometry_frame_limit(uint64_t bytes) override { geometry_frame_limit_ = bytes; }
    bool take_geometry_frame(uint64_t bytes) override;
    void set_geometry_idle_frames(uint32_t frames) override { geometry_idle_frames_ = frames; }
    uint32_t geometry_idle_frames() const override { return geometry_idle_frames_ != 0 ? geometry_idle_frames_ : 64u; }
    bool geometry_pressure() const override;
    void track_geometry(const IMeshPrimitiveInternal::WeakPtr& primitive) override;
    void update_geometry(uint32_t frame) override;
    using IGpuResourceManager::shared_arena;
    IGpuArena::Ptr shared_arena(uint32_t slot, const char* owner, uint32_t element_size, bool index_buffer,
                                uint64_t reserve_bytes) override;
    IGpuBuffer* shared_buffer(uint32_t slot) const override;
    const IGpuArena* shared_view(uint32_t slot) const override;
    uint64_t texture_generation() const override { return texture_generation_; }
    IRenderTarget::Ptr create_render_texture(const TextureDesc& desc) override;
    IRenderTextureGroup::Ptr create_render_texture_group(
        const TextureGroupDesc& desc) override;

    // IGpuResourceObserver
    void on_gpu_resource_destroyed(IGpuResource* resource) override;

    IGpuTexture* find_texture(ISurface* surf) const override;
    void register_texture(ISurface* surf, IGpuTexture::Ptr tex) override;
    void unregister_texture(ISurface* surf) override;
    IGpuTexture* ensure_texture_storage(ISurface* surf, const TextureDesc& desc) override;

    BufferEntry* find_buffer(IBuffer* buf) override;
    void register_buffer(IBuffer* buf, const BufferEntry& entry) override;
    void unregister_buffer(IBuffer* buf) override;
    BufferEntry* ensure_buffer_storage(IBuffer* buf, const GpuBufferDesc& desc) override;

    void add_env_observer(const IBuffer::WeakPtr& res) override;

    void drain_deferred(IRenderBackend& backend) override;

    void on_resource_destroyed(IGpuResource* resource,
                               uint64_t completion_marker) override;

    void shutdown() override;

    size_t deferred_texture_count() const override { return 0; }
    size_t deferred_group_count() const override { return 0; }

private:

    /// Number of consecutive `drain_deferred` ticks an idle transient
    /// pool entry may survive before falling through to deferred
    /// destroy. Active only when `transient_mode_` is set.
    static constexpr uint32_t kMaxIdleFrames = 8;

    /// Stored copy of `TextureGroupDesc` for the transient pool.
    /// The original `TextureGroupDesc::formats` is a non-owning view.
    struct StoredGroupDesc
    {
        int width;
        int height;
        DepthFormat depth;
        vector<PixelFormat> formats;
    };

    struct PooledTexture
    {
        TextureDesc desc;
        IGpuTexture::Ptr handle;
        uint64_t completion_marker;
        uint32_t idle_frames;
    };

    struct PooledGroup
    {
        StoredGroupDesc desc;
        IRenderTextureGroup::Ptr handle;
        uint64_t completion_marker;
        uint32_t idle_frames;
    };

    static bool transient_desc_matches(const TextureDesc& a, const TextureDesc& b);
    static bool transient_group_matches(const StoredGroupDesc& a, const TextureGroupDesc& b);
    static StoredGroupDesc store_group_desc(const TextureGroupDesc& d);

    /// Wraps an already-allocated `IGpuTexture::Ptr` in a fresh
    /// `IRenderTarget` shell, registers it for tracking, and subscribes
    /// the observer. Mirrors the tail of `create_render_texture` past
    /// backend allocation.
    IRenderTarget::Ptr wrap_pooled_texture(IGpuTexture::Ptr tex, const TextureDesc& desc);
    IRenderTextureGroup::Ptr wrap_pooled_group(IRenderTextureGroup::Ptr group,
                                               const StoredGroupDesc& desc);

    IRenderBackend* backend_ = nullptr;

    std::unordered_map<ISurface*, IGpuTexture::Ptr> texture_map_;
    std::unordered_map<IBuffer*, BufferEntry> buffer_map_;
    /// Live IGpuBuffers handed out by `create_gpu_buffer`. Raw
    /// pointers; populated on creation, removed by the observer
    /// callback on destruction. Owning Ptrs live with the callers.
    std::unordered_map<IGpuResource*, IGpuBuffer*> tracked_gpu_buffers_;
    mutable std::mutex deferred_mutex_;
    vector<IBuffer::WeakPtr> observed_env_resources_;

    /// Bumped on every bindless id assignment / drop; see texture_generation().
    uint64_t texture_generation_ = 0;

    /// The budget for mesh detail as set, 0 for a share of the device's memory, and how
    /// much of it is counted as in use.
    uint64_t geometry_budget_ = 0;
    uint64_t geometry_used_ = 0;
    uint64_t geometry_refused_ = 0;  ///< Bytes asked for that did not fit, for the log.
    /// The most to load in a frame as set, 0 for the default, and what this frame has loaded.
    uint64_t geometry_frame_limit_ = 0;
    uint64_t geometry_frame_used_ = 0;
    /// For the log: how often a group was asked for with room in the budget, and the bytes
    /// loaded that way.
    uint64_t geometry_asked_ = 0;
    uint64_t geometry_loaded_by_need_ = 0;
    uint64_t geometry_dropped_ = 0;
    /// How long detail may go unused as set, 0 for the default, a count of `update_geometry`
    /// calls, and its value when something last did not fit, or none.
    uint32_t geometry_idle_frames_ = 0;
    uint64_t geometry_frame_ = 0;
    uint64_t geometry_refused_frame_ = ~uint64_t(0);
    /// Primitives whose hierarchies load by need.
    vector<IMeshPrimitiveInternal::WeakPtr> tracked_geometry_;

    /// The budget in effect.
    uint64_t geometry_budget() const;

    /// Arenas vended by shared_arena, one per set = 1 slot. Strong: no single
    /// caller owns a slot, so the manager outlives every user of it.
    std::unordered_map<uint32_t, IGpuArena::Ptr> shared_arenas_;
    /// The owner each slot's arena was made for (shared_arena).
    std::unordered_map<uint32_t, string> slot_owners_;

    /// Makes the arena at @p slot; shared_arena is its only caller.
    IGpuArena::Ptr create_arena(uint32_t slot, uint32_t element_size, bool index_buffer, uint64_t reserve_bytes);

    /// Arenas created via create_arena; weak so the caller owns lifetime.
    /// drain_deferred ticks each live arena's deferred region reclaim.
    vector<IGpuArena::WeakPtr> arenas_;

    /// Transient-pool state. Empty / inactive when `transient_mode_`
    /// is false (the default for the renderer's persistent manager).
    bool transient_mode_ = false;
    std::unordered_map<IGpuResource*, TextureDesc> transient_texture_descs_;
    std::unordered_map<IGpuResource*, StoredGroupDesc> transient_group_descs_;
    vector<PooledTexture> transient_pool_textures_;
    vector<PooledGroup>   transient_pool_groups_;
};

} // namespace velk

#endif // VELK_UI_GPU_RESOURCE_MANAGER_H
