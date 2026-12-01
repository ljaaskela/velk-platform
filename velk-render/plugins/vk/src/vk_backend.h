#ifndef VELK_VK_BACKEND_H
#define VELK_VK_BACKEND_H

#include <velk/ext/object.h>
#include <velk/vector.h>

#include <atomic>
#include <deque>
#include <mutex>
#include <unordered_map>
#include <velk-render/interface/intf_render_backend.h>
#include <velk-render/plugins/vk/plugin.h>
#include <vma/vk_mem_alloc.h>
#include <volk/volk.h>

namespace velk::vk {

class VkCommandBuffer;
class IVkGpuTexture;
class IVkRenderTargetGroup;

class VkBackend : public ext::Object<VkBackend, IRenderBackend>
{
public:
    VELK_CLASS_UID(ClassId::VkBackend, "VkBackend");

    ~VkBackend() override;

    // IRenderBackend
    bool init(void* params) override;
    void shutdown() override;
    void wait_idle() override;
    bool supports_primitive_id() const override { return primitive_id_supported_; }
    bool supports_buffer_int64_atomics() const override { return buffer_int64_atomics_supported_; }
    bool supports_fragment_stores() const override { return fragment_stores_supported_; }
    bool supports_compute_subgroup_ballot() const override { return compute_subgroup_ballot_; }
    bool supports_vertex_stores() const override { return vertex_stores_supported_; }
    void get_bindless_live(uint32_t* words, uint32_t count) override;
    uint64_t frame_completion_marker() const override;
    void wait_for_frame_completion(uint64_t marker) override;
    uint64_t pending_frame_completion_marker() const override;
    uint64_t closed_frame_completion_marker() const override;
    bool is_frame_complete(uint64_t marker) const override;

    uint64_t create_surface(const SurfaceDesc& desc) override;
    void destroy_surface(uint64_t surface_id) override;
    void resize_surface(uint64_t surface_id, int width, int height) override;
    void recreate_surface(uint64_t surface_id, void* native_handle,
                          int width, int height) override;
    IRenderTarget::Ptr acquire_swapchain_texture(uint64_t surface_id) override;

    uint64_t device_memory_bytes() const override;
    uint32_t compute_fill_threads() const override;
    uint64_t memory_in_use() const override;
    IGpuBuffer::Ptr create_gpu_buffer(const GpuBufferDesc& desc) override;
    void defer_destroy_gpu_buffer(IGpuBuffer* gb,
                                  uint64_t completion_marker) override;
    void record_buffer_update(IGpuBuffer& target, size_t offset,
                              size_t size, const void* data) override;

    void set_global_buffer(uint32_t binding, IGpuBuffer* buffer) override;

    IGpuTexture::Ptr create_texture(const TextureDesc& desc) override;
    void upload_texture(IGpuTexture& texture, const uint8_t* pixels, int width, int height,
                        uint32_t levels = 1) override;
    bool supports_sampling(PixelFormat format) const override;
    void begin_upload_batch() override;
    void end_upload_batch() override;
    bool read_texture(IGpuTexture& texture, vector<uint8_t>& out_pixels,
                      PixelFormat& out_format, uvec2& out_dims) override;

    IRenderTextureGroup::Ptr create_render_target_group(const TextureGroupDesc& desc) override;
    void defer_destroy_gpu_render_target_group(IRenderTextureGroup* group,
                                               uint64_t completion_marker) override;

    IGpuPipeline::Ptr create_pipeline_dynamic(
        const PipelineDesc& desc,
        array_view<const PixelFormat> color_formats,
        DepthFormat depth_format) override;
    IGpuPipeline::Ptr create_compute_pipeline(const ComputePipelineDesc& desc) override;
    void defer_destroy_gpu_pipeline(IGpuPipeline* pipeline) override;
    void defer_destroy_gpu_texture(IGpuTexture* texture,
                                   uint64_t completion_marker) override;
    IGpuTexture::Ptr create_depth_attachment_texture(int width, int height,
                                                     DepthFormat format) override;

    void begin_frame() override;
    void blit_to_texture(IGpuTexture& source, IGpuTexture& dest, rect dst_rect) override;

    IGpuCommandBuffer::Ptr create_command_buffer() override;
    void execute(const IGpuCommandBuffer::Ptr& cmd) override;

    // VkCommandBuffer needs access to internal lookup maps + handles
    // to record vkCmd* against producer-recorded draw calls.
    friend class VkCommandBuffer;

    /// Per-draw `vkCmd*` recording loop. Called by
    /// `VkCommandBuffer::record_draws` to emit BindPipeline +
    /// PushConstants + optional BindIndexBuffer + Draw*IndirectCount
    /// per call against the backend's pipeline / buffer maps.
    void record_draw_loop(::VkCommandBuffer cb,
                          array_view<const DrawCall> calls);

    /// Records BindPipeline + PushConstants + vkCmdDispatch into @p cb
    /// for one compute call. Shared by `VkCommandBuffer::record_dispatch`
    /// (producer-recorded path) and the legacy `dispatch`.
    void record_dispatch_call(::VkCommandBuffer cb, const DispatchCall& call);
    /// Binds a compute call's pipeline and push constants. Returns whether it could.
    bool bind_dispatch(::VkCommandBuffer cb, const DispatchCall& call);

    /// Records the layout-transition + vkCmdBlitImage + final-layout
    /// transition sequence for blitting a texture into a destination
    /// texture (NOT a surface). Surface-destination blits require
    /// per-frame swapchain acquisition state and remain on the legacy
    /// `blit_to_surface` primary path. Returns false if the target id
    /// does not resolve to a known texture.
    /// Records the layout-transition + vkCmdBlitImage + final-layout
    /// transition sequence for blitting one IGpuTexture into another.
    /// Surface destinations live on the legacy primary blit_to_surface
    /// path (per-frame swapchain acquisition can't be baked in).
    void record_blit_to_texture(::VkCommandBuffer cb, IGpuTexture& source,
                                IGpuTexture& dest, rect dst_rect);

    /// Defers `vkFreeCommandBuffers` for a persistent-pool secondary
    /// to the next time the current frame slot rolls around — i.e.
    /// after `kFrameOverlap` more frame submissions have all
    /// completed. Called by `VkCommandBuffer::~VkCommandBuffer` when
    /// a producer drops its Ptr, since the GPU may still be running
    /// commands from the last submission that referenced it.
    void defer_free_persistent_secondary(::VkCommandBuffer cb);
    void barrier(GpuWork before, GpuWork after) override;
    void queue_buffer_write(const IGpuBuffer::Ptr& dst, uint64_t offset,
                            const void* data, uint64_t size) override;
    void retarget_buffer_writes(const IGpuBuffer* from, const IGpuBuffer::Ptr& to) override;
    void copy_gpu_buffer(IGpuBuffer* src, IGpuBuffer* dst, uint64_t size) override;
    void flush_buffer_writes() override;
    void close_frame() override;
    void submit_frame() override;

    void set_gpu_timing_enabled(bool enabled) override { gpu_timing_enabled_ = enabled; }
    bool gpu_timing_enabled() const override { return gpu_timing_enabled_; }
    void begin_gpu_timer(const char* label) override;
    void end_gpu_timer() override;
    array_view<const GpuPassTiming> last_gpu_timings() const override
    {
        return {last_timings_.data(), last_timings_.size()};
    }

    /// @name Debug-utils label helpers.
    /// Wrap the VK_EXT_debug_utils calls so call sites don't have to
    /// build VkDebugUtilsLabelEXT structs or null-check the function
    /// pointer. No-op when the extension isn't available.
    /// @{
    static void cmd_push_label(::VkCommandBuffer cb, const char* name);
    /// Records a barrier making @p after work wait for @p before work (IGpuCommandBuffer::record_barrier).
    static void cmd_barrier(::VkCommandBuffer cb, GpuWork before, GpuWork after);
    /// VELK_FULL_BARRIERS_INPASS=1 (debug): the barriers passes record wait for all work, and
    /// every dispatch, copy and clear in a pass is followed by one.
    static bool full_barriers();
    static void cmd_full_barrier(::VkCommandBuffer cb);
    static void cmd_pop_label(::VkCommandBuffer cb);
    /// @}

public:
    /// @name Dynamic-rendering entry points
    /// Resolved once after device creation. Dynamic rendering is Vulkan 1.3
    /// core but is also reachable on a 1.2 device through
    /// `VK_KHR_dynamic_rendering`, and only one of the two symbols is loaded
    /// depending on which path the device took, so recorders call through
    /// these rather than naming either directly.
    /// @{
    PFN_vkCmdBeginRendering cmd_begin_rendering() const { return cmd_begin_rendering_; }
    PFN_vkCmdEndRendering   cmd_end_rendering() const { return cmd_end_rendering_; }
    /// @}

private:
    /// Picks whichever of the core / KHR dynamic-rendering symbols volk
    /// managed to load. Call after volkLoadDevice.
    bool resolve_dynamic_rendering();

    /// True if the selected physical device exposes @p name.
    bool has_device_extension(const char* name) const;

    /// Verifies the physical device supports everything create_device is about
    /// to ask for, naming whatever is missing. Without this a missing feature
    /// surfaces only as a bare vkCreateDevice failure.
    bool check_required_features(
        const VkPhysicalDeviceVulkan12Features& wanted12,
        const VkPhysicalDeviceDynamicRenderingFeatures& wanted_dynamic_rendering);

    // Vulkan core
    VkInstance instance_ = VK_NULL_HANDLE;
    uint32_t instance_api_version_ = 0;
    PFN_vkCmdBeginRendering cmd_begin_rendering_ = nullptr;
    PFN_vkCmdEndRendering   cmd_end_rendering_ = nullptr;
    VkPhysicalDevice physical_device_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue graphics_queue_ = VK_NULL_HANDLE;
    uint32_t graphics_family_ = 0;
    VmaAllocator allocator_ = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT debug_messenger_ = VK_NULL_HANDLE;

    // Per-frame GPU completion timeline. Each end_frame's submit signals
    // this semaphore at `next_frame_value_` and increments. Renderer
    // grabs the value via frame_completion_marker() right after end_frame
    // and stores it on its FrameSlot, then calls wait_for_frame_completion
    // before reusing the slot — replacing the prior CPU-counter heuristic
    // with a real GPU fence.
    VkSemaphore frame_timeline_ = VK_NULL_HANDLE;
    // Atomic because end_frame (render thread) updates these while prepare
    // (main thread) may read frame_completion_marker concurrently.
    std::atomic<uint64_t> next_frame_value_{1};
    std::atomic<uint64_t> last_frame_value_{0};

    // Command submission with double-buffered sync objects.
    // Even with single frame-in-flight, we need 2 sets because the present
    // engine may still reference the previous frame's semaphores.
    VkCommandPool command_pool_ = VK_NULL_HANDLE;

    /// Long-lived pool for SECONDARY command buffers held by producers
    /// across frames (cached IRenderPass cmd buffers via
    /// `IGpuCommandBuffer`). Allocations from this pool persist until
    /// the producer drops the cmd buffer Ptr; the impl's destructor
    /// frees back here.
    VkCommandPool persistent_secondary_pool_ = VK_NULL_HANDLE;

    static constexpr uint32_t kFrameOverlap = 3;
    static constexpr uint32_t kMaxSwapchainImages = 8;

    // Per-frame-in-flight sync: fence + command buffer + per-frame state.
    // Each in-flight frame owns its own slot so prepare() (main thread)
    // and submit() (render thread) never touch the same one concurrently.
    struct FrameSync
    {
        VkFence fence = VK_NULL_HANDLE;
        // Qualified `::VkCommandBuffer` everywhere — `VkCommandBuffer`
        // resolves to our impl class inside `velk::vk`.
        ::VkCommandBuffer command_buffer = VK_NULL_HANDLE;
        /// Per-slot pool so begin_frame (main thread) and end_frame
        /// (render thread, on a different slot) never touch the same
        /// pool concurrently — Vulkan requires pool ops to be externally
        /// synchronized.
        VkCommandPool command_pool = VK_NULL_HANDLE;
        /// Persistent-pool secondaries queued for free at this slot
        /// when their owning `IGpuCommandBuffer` Ptr drops. Drained at
        /// the top of `begin_frame` for this slot, after the slot's
        /// fence has fired — guarantees kFrameOverlap frames of
        /// in-flight grace before vkFreeCommandBuffers runs.
        ::velk::vector<::VkCommandBuffer> deferred_persistent_frees;
        /// Mark ranges (mark_pool_) freed with their recordings, released the same way.
        ::velk::vector<uint32_t> deferred_mark_frees;
        /// Source of this frame's queued buffer writes. Per-slot because the
        /// GPU reads it until the slot's fence fires.
        ::velk::IGpuBuffer::Ptr write_staging;
        uint64_t write_staging_size = 0;
        /// Surface picked at acquire time; consumed by submit_frame. Per-slot
        /// so a second prepare() can pick a different surface without
        /// trampling the one a concurrent submit needs.
        uint64_t present_surface_id = 0;
        /// Index into image_available_ for the acquire semaphore tied to
        /// this frame's swapchain acquire. Per-slot for the same reason.
        uint32_t present_acquire_sem_idx = 0;
        /// Acquired swap image index for this frame (set by record_present_blit
        /// on the render thread); also indexes render_finished_.
        uint32_t present_image_index = 0;
        /// Present target snapshotted at `close_frame` (main thread) so
        /// submit_frame (render thread) does acquire + present-blit + present
        /// without reading shared SurfaceData (which prepare may be mutating).
        /// The composite blit is layout-neutral (returns it to SHADER_READ), so
        /// close_frame updates the composite's tracked layout and the render
        /// thread never writes shared composite state. present_swapchain ==
        /// VK_NULL_HANDLE means nothing to present this frame.
        VkSwapchainKHR present_swapchain = VK_NULL_HANDLE;
        VkImage present_composite_image = VK_NULL_HANDLE;
        VkImageLayout present_composite_layout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkImage present_images[kMaxSwapchainImages]{};
        uint32_t present_image_count = 0;
        int present_width = 0;
        int present_height = 0;
        /// Coalesced TRANSFER → SHADER_READ barrier flag for this frame's
        /// vkCmdUpdateBuffer calls; set during recording, consumed at the
        /// next begin_pass.
        bool pending_buffer_update_barrier = false;
    };
    FrameSync frame_sync_[kFrameOverlap]{};

    /// Buffer writes waiting for flush_buffer_writes. Recording thread only.
    struct QueuedBufferWrite
    {
        ::velk::IGpuBuffer::Ptr dst;
        uint64_t dst_offset = 0;
        uint64_t src_offset = 0;  ///< Into queued_write_bytes_.
        uint64_t size = 0;
        size_t order = 0;  ///< Its place in the queue: of writes that overlap, the later wins.
    };
    ::velk::vector<QueuedBufferWrite> queued_writes_;
    ::velk::vector<uint8_t> queued_write_bytes_;

    /// Slot currently being prepared/recorded on the main thread. Advances
    /// at begin_frame. Main thread only — no lock needed.
    uint32_t recording_slot_ = kFrameOverlap - 1;

    /// FIFO queue of slots between begin_frame and end_frame. begin_frame
    /// pushes; end_frame pops. Bridges the prepare (main) → submit (render)
    /// thread split so end_frame knows which slot to consume.
    std::deque<uint32_t> in_flight_slots_;
    /// Guards in_flight_slots_, and makes a submit's pop and its timeline value one step, so
    /// that a closed frame is either queued or has its value (closed_frame_completion_marker).
    mutable std::mutex in_flight_mutex_;

    // pending_buffer_update_barrier moved into FrameSync (per-slot).

    // Per-swapchain-image semaphores to avoid present engine conflicts.
    // Indexed by the acquired image index, not the frame sync index.
    // Bumped from 4 to 8 because Android compositors commonly return 5–6
    // swapchain images, which would OOB the smaller bound.
    VkSemaphore image_available_[kMaxSwapchainImages]{};
    VkSemaphore render_finished_[kMaxSwapchainImages]{};
    uint32_t acquire_semaphore_index_ = 0;

    // Bindless textures
    static constexpr uint32_t kMaxBindlessTextures = 1024;
    VkDescriptorPool descriptor_pool_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout descriptor_layout_ = VK_NULL_HANDLE;
    VkDescriptorSet descriptor_set_ = VK_NULL_HANDLE;

    // "Global buffer" descriptor set (set = 1): scene-global storage
    // buffers (BVH nodes/shapes today; GpuArena/GpuHive pages later) that
    // compute shaders read by index rather than by buffer_device_address.
    // A SINGLE frame-invariant set, bound by the primary and by every
    // (simultaneous-use) secondary command buffer that records compute.
    // Per-frame data variance lives in the buffer CONTENTS (refreshed in
    // place via IGpuArena), not the descriptor: producers rewrite the
    // descriptor only when a buffer's address changes (first bind + the
    // rare growth realloc), so steady state never touches it. The arena
    // writes it during prepare, after the set was bound, so the binding
    // is UPDATE_AFTER_BIND.
    VkDescriptorPool bound_buffer_pool_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout bound_buffer_layout_ = VK_NULL_HANDLE;
    VkDescriptorSet bound_buffer_set_ = VK_NULL_HANDLE;
    VkSampler linear_sampler_ = VK_NULL_HANDLE;  ///< Default Repeat+Linear sampler. Kept as the fallback when no per-texture desc is supplied.
    uint32_t next_bindless_index_ = 1; // 0 reserved for "no texture"

    /// Recycled bindless slots from destroyed textures. `create_texture`
    /// pops from here before bumping `next_bindless_index_`; a slot is
    /// returned only once its texture's frame-completion marker resolves
    /// (in `drain_deferred_textures`), so no in-flight frame can still
    /// reference it when it is handed out again. Touched only on the main
    /// thread (create_texture + begin_frame's drain), so it needs no lock.
    ::velk::vector<uint32_t> free_bindless_indices_;
    /// A bit for each bindless slot that holds a texture not yet destroyed, for the GPU check
    /// (get_bindless_live). Under deferred_gpu_textures_mutex_.
    uint32_t bindless_live_[kMaxBindlessTextures / 32] = {};
    bool bindless_overflow_logged_ = false;  ///< A slot past kMaxBindlessTextures was logged.

    /// Per-(SamplerDesc) sampler cache. Lookup key is the byte pattern of
    /// the desc (struct is POD with no padding for our enum sizes), so
    /// distinct addressing/filter combinations each materialise exactly
    /// once.
    struct SamplerKey
    {
        SamplerDesc desc{};
        bool operator==(const SamplerKey& o) const { return desc == o.desc; }
    };
    struct SamplerKeyHash
    {
        size_t operator()(const SamplerKey& k) const noexcept;
    };
    std::unordered_map<SamplerKey, VkSampler, SamplerKeyHash> sampler_cache_;

    /// Returns a VkSampler matching @p desc, creating + caching on first use.
    VkSampler get_or_create_sampler(const SamplerDesc& desc);

    // Shared pipeline layout (push constants + bindless set)
    VkPipelineLayout pipeline_layout_ = VK_NULL_HANDLE;

    // Surfaces — the swapchain images are only used as transfer
    // destinations for the per-surface composite blit at end_frame.
    // No render pass / framebuffer / surface depth.
    struct SurfaceData
    {
        VkSurfaceKHR surface = VK_NULL_HANDLE;
        VkSwapchainKHR swapchain = VK_NULL_HANDLE;
        vector<VkImage> images;
        vector<VkImageView> image_views;
        VkFormat image_format = VK_FORMAT_UNDEFINED;
        int width = 0;
        int height = 0;
        uint32_t image_index = 0;
        UpdateRate update_rate = UpdateRate::VSync;
        SurfaceColorFormat color_format = SurfaceColorFormat::RGBA8_SRGB;

        /// Per-surface composite intermediate. Producers render here
        /// as if it were any IGpuTexture; backend emits a final
        /// composite-to-swap blit at end_frame whenever it was
        /// rendered this frame. Stable VkImage so cached cmd buffers
        /// work.
        ::velk::IGpuTexture::Ptr composite;
        /// Set by `acquire_swapchain_texture`; reset at `begin_frame`.
        /// Tells `end_frame` whether to emit a present blit for this
        /// surface. Lets multi-window apps with paused windows skip
        /// presenting un-rendered frames.
        bool composite_acquired_this_frame = false;
    };

    std::unordered_map<uint64_t, SurfaceData> surfaces_;
    uint64_t next_surface_id_ = 1;

    /// Surface-create callback retained from init (VulkanInitParams). Stored
    /// so `recreate_surface` can build a fresh VkSurfaceKHR from a new native
    /// window (Android suspend/resume). Signature matches CreateSurfaceFn:
    /// bool(vk_instance, out_VkSurfaceKHR, user_data=native_handle).
    bool (*surface_create_fn_)(void*, void*, void*) = nullptr;
    // present_surface_id, present_acquire_sem_idx moved into FrameSync.
    bool frame_open_ = false;             ///< True between begin_frame/end_frame (debug flag only).
    bool device_fault_supported_ = false; ///< VK_EXT_device_fault is enabled.
    bool pass_markers_supported_ = false; ///< VK_AMD_buffer_marker is enabled and its buffer made.
    /// Words the GPU writes as it starts (0) and finishes (1) each timed pass, read on a lost
    /// device. See pass_marker.
    VkBuffer pass_marker_buffer_ = VK_NULL_HANDLE;
    VmaAllocation pass_marker_allocation_ = VK_NULL_HANDLE;
    volatile uint32_t* pass_markers_ = nullptr;
    /// The marker for timed pass `index` of the frame being recorded: the frame's low 16 bits,
    /// the frame slot, the index.
    uint32_t pass_marker(uint32_t index) const;
    /// VELK_DRAW_MARKERS=1: each recorded draw is marked as the GPU starts (word 2) and finishes
    /// (word 3) it, with its recording's number in the high 16 bits and its index plus one in the
    /// low; what each draw was is kept here, by recording, for the report of a lost device.
    struct MarkedDraw
    {
        uint32_t draw_base = 0;  ///< The draw record, the first root constant.
        uint32_t max_draw_count = 0;
        uint32_t args_stride = 0;
        bool indexed = false;
        uint64_t args_offset = 0;
        uint64_t count_offset = 0;
        uint64_t index_offset = 0;
        const void* pipeline = nullptr;
        /// The argument and count buffers' mapped memory and sizes, or null: read on a lost
        /// device for what the draw last drew, which assumes they still live.
        const uint8_t* args_mapped = nullptr;
        size_t args_size = 0;
        const uint8_t* count_mapped = nullptr;
        size_t count_size = 0;
    };
    std::mutex marked_draws_mutex_;
    vector<vector<MarkedDraw>> marked_draws_;
    bool primitive_id_supported_ = false; ///< The device's geometryShader feature is enabled.
    bool buffer_int64_atomics_supported_ = false; ///< shaderBufferInt64Atomics is enabled.
    bool fragment_stores_supported_ = false; ///< fragmentStoresAndAtomics is enabled.
    bool compute_subgroup_ballot_ = false;   ///< Subgroup ballot operations in compute shaders.
    bool vertex_stores_supported_ = false;   ///< vertexPipelineStoresAndAtomics is enabled.
    bool device_lost_ = false;            ///< A lost device has already been reported.
    vector<IVkRenderTargetGroup*> live_render_target_groups_; ///< Walked at begin_frame to clear cleared-flags.

    /// Pending `vmaDestroyBuffer` calls keyed by the
    /// frame-completion marker captured at drop time.
    struct DeferredGpuBufferDestroy
    {
        ::VkBuffer    buffer;
        VmaAllocation allocation;
        uint64_t      completion_marker;
    };
    ::velk::vector<DeferredGpuBufferDestroy> deferred_gpu_buffers_;
    std::mutex deferred_gpu_buffers_mutex_;

    /// Releases entries whose completion marker has been signalled.
    void drain_deferred_buffers();

    // Textures: state lives entirely on the VkGpuTexture / VkRenderTexture
    // wrappers. Backend keeps one non-owning sidecar:
    //  * `live_render_targets_` — list of renderable wrappers walked at
    //    `begin_frame` to clear their per-frame "cleared" flag.
    vector<IVkGpuTexture*> live_render_targets_;

    // MRT render target groups: state lives on `VkRenderTargetGroup`
    // wrappers (mirrors the texture pattern). The backend keeps no
    // owning map; lifecycle flows through Ptr drops.

    /// Pending `vkDestroyPipeline` calls keyed by the
    /// frame-completion marker captured at drop time.
    struct DeferredGpuPipelineDestroy
    {
        ::VkPipeline pipeline;
        uint64_t     completion_marker;
    };
    ::velk::vector<DeferredGpuPipelineDestroy> deferred_gpu_pipelines_;
    std::mutex deferred_gpu_pipelines_mutex_;

    void drain_deferred_pipelines();

    /// Pending texture-resource frees keyed by completion marker.
    /// Captured in `defer_destroy_gpu_texture` from a dying
    /// VkGpuTexture / VkRenderTexture. `bindless_index` is returned to
    /// `free_bindless_indices_` for reuse once the marker resolves
    /// (UINT32_MAX / 0 = no slot, e.g. depth attachments).
    struct DeferredGpuTextureDestroy
    {
        ::VkImage         image;
        ::VkImageView     view;
        VmaAllocation     allocation;
        uint32_t          bindless_index;
        uint64_t          completion_marker;
    };
    ::velk::vector<DeferredGpuTextureDestroy> deferred_gpu_textures_;
    std::mutex deferred_gpu_textures_mutex_;

    void drain_deferred_textures();

    bool initialized_ = false;

    /// @name GPU timing (per-pass timestamp queries)
    /// One timestamp query pool shared across frame slots; each slot owns
    /// the contiguous range `[slot * 2*kMaxTimedPasses, ...)` so a slot's
    /// queries are only read after that slot's fence has fired. Disabled
    /// by default: when off nothing is recorded or read.
    /// @{
    static constexpr uint32_t kMaxTimedPasses = 48; ///< Max timed regions per frame.
    VkQueryPool timestamp_pool_ = VK_NULL_HANDLE;
    float timestamp_period_ns_ = 0.f;  ///< ns per timestamp tick; 0 = unsupported.
    bool gpu_timing_enabled_ = false;
    bool timer_region_open_ = false;   ///< True between begin/end_gpu_timer (main thread only).

    /// Per-slot recorded-region bookkeeping. `count` is the number of
    /// closed regions this slot recorded; `labels` tags each region for
    /// aggregation. `begin_frame` reads the prior frame's results using
    /// the surviving count, then resets count to 0 for the new frame.
    struct TimerSlot
    {
        uint32_t count = 0;
        const char* labels[kMaxTimedPasses] = {};
    };
    TimerSlot timer_slots_[kFrameOverlap];

    /// Timestamps passes write inside their own command buffers (record_timestamp). A
    /// recording that marks takes a range of kMarksPerBuffer queries in `mark_pool_` and keeps
    /// it until it is destroyed; a recording replays every frame, so every execute resets its
    /// range first, and close_frame copies the frame's marks into the slot's readback buffer.
    /// One bit a range in `mark_ranges_used_`.
    static constexpr uint32_t kMarksPerBuffer = 8;
    static constexpr uint32_t kMarkRanges = 64;
    static constexpr uint32_t kMaxMarkedExecutes = 16; ///< Executes with marks a frame.
    static constexpr uint32_t kNoMarkRange = 0xFFFFFFFFu;
    VkQueryPool mark_pool_ = VK_NULL_HANDLE;
    uint64_t mark_ranges_used_ = 0;
    /// An execute of a recording with marks: its range, how many it marked, their labels, and
    /// the timed region it ran in (kMaxTimedPasses for none).
    struct MarkedExecute
    {
        uint32_t range = 0;
        uint32_t count = 0;
        uint32_t region = 0;
        const char* labels[kMarksPerBuffer] = {};
    };
    struct MarkSlot
    {
        uint32_t count = 0;
        MarkedExecute executes[kMaxMarkedExecutes];
        VkBuffer readback = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        const uint64_t* mapped = nullptr;
    };
    MarkSlot mark_slots_[kFrameOverlap];
    /// A free range, marked used; kNoMarkRange when all are taken.
    uint32_t take_mark_range();
    /// Frees @p range once every frame that may still write it has completed.
    void defer_free_mark_range(uint32_t range);

    /// Last fully-resolved frame's per-pass durations, aggregated by
    /// label. Written at `begin_frame`, read by the overlay. Main thread.
    ::velk::vector<GpuPassTiming> last_timings_;

    /// Reads a completed slot's timestamps and aggregates them by label
    /// into `last_timings_`. Called at `begin_frame` after the slot's
    /// fence wait, before the pool range is reset.
    void resolve_gpu_timings(uint32_t slot);
    /// @}

    // Internal helpers
    bool create_vk_instance();
    bool select_physical_device();
    bool create_device();
    bool create_allocator();
    bool create_command_pool();
    bool create_sync_objects();
    bool create_bindless_descriptor();
    bool create_bound_buffer_descriptor();
    bool create_pipeline_layout();

    bool create_swapchain(SurfaceData& sd);
    void destroy_swapchain(SurfaceData& sd);

    /// Allocate the per-surface composite intermediate sized to the
    /// swapchain. Called after create_swapchain settles dimensions.
    bool create_surface_composite(uint64_t surface_id, SurfaceData& sd);
    void destroy_surface_composite(SurfaceData& sd);

    /// Acquires the next swap image and records the composite-to-swap blit
    /// onto the slot's primary, entirely from the @p sync snapshot taken at
    /// close_frame. Runs on the render thread (from submit_frame) so acquire +
    /// present stay on one thread and no shared SurfaceData is touched.
    /// Returns false if the swapchain is out of date (skip present).
    bool record_present_blit(FrameSync& sync);
    /// Logs a failed Vulkan call. A lost device is reported once, with what the
    /// driver says about the fault when it supports that.
    void report_failure(const char* call, VkResult result);

    ::VkCommandBuffer begin_one_shot_commands();
    void end_one_shot_commands(::VkCommandBuffer cb);
    void transition_image_layout(::VkCommandBuffer cb, VkImage image, VkImageLayout old_layout,
                                 VkImageLayout new_layout, uint32_t mip_levels = 1);

    /// Submits the open batch command buffer (if any), waits for it, and
    /// releases the staging buffers it referenced. Safe to call with nothing
    /// pending.
    void flush_upload_batch();

    /// A staging buffer that must outlive recording and stay alive until the
    /// batch it belongs to has been submitted and completed.
    struct PendingStaging
    {
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
    };

    /// Open batch state. `upload_batching_` distinguishes "inside a batch"
    /// from "one-shot upload", which still submits immediately.
    bool upload_batching_ = false;
    ::VkCommandBuffer upload_cb_ = VK_NULL_HANDLE;
    vector<PendingStaging> pending_staging_;
    size_t pending_staging_bytes_ = 0;

    /// Staging budget before a batch flushes itself. Bounds host memory while
    /// still collapsing a scene's texture set into a handful of submits.
    static constexpr size_t kUploadBatchBudget = 256ull * 1024ull * 1024ull;
};

} // namespace velk::vk

#endif // VELK_VK_BACKEND_H
