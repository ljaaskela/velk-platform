#ifndef VELK_RENDER_FRAME_INSTANCE_CULL_PASS_H
#define VELK_RENDER_FRAME_INSTANCE_CULL_PASS_H

#include <velk-render/frame/debug_switches.h>
#include <velk-render/frame/instance_cull_layout.h>
#include <velk-render/frame/instance_cull_shaders.h>

namespace velk {

/**
 * @brief One view's GPU culling passes, kept by the render path. Set @c dirty when the
 *        view's batches change.
 */
struct InstanceCullPass
{
    /// The culling, in one pass: which partitions keep their records; for those that do not,
    /// counting their records (with the copies for those that do), placing them and writing
    /// them, each place written on the cut's carry list; the partitions' trees for rays, built
    /// binary then collapsed into wide nodes, and the top tree over them; and the draw lists.
    IRenderPass::Ptr pass;
    bool dirty = true;
    /// The view is chosen as another camera: its passes are timed under "other:" names.
    bool chosen_by_other = false;
    /// Whether queued partitions' trees for rays are built by clustering (modes 12 and 13 of
    /// instance_cut_large_src) rather than as radix trees. VELK_TREE_BUILD=lbvh turns it off.
    bool tree_by_clustering = true;
    vector<uint32_t> count_words;  ///< Reset before every cull.
    IGpuBuffer* arena_buffer = nullptr;
    size_t arena_size = 0;
    uint32_t arena_generation = 0;  ///< Changes when the arena's buffer is replaced, which draws naming it must follow.
    /// What reserve_instance_cull worked out this frame, for emit_instance_cull_pass to record:
    /// whether it reserved, whether the recording must be made again, and whether the scene's
    /// objects have a kept cut.
    bool reserved = false;
    bool reserved_record = false;
    bool reserved_plain_cut = false;
    uint64_t partition_tables = 0;  ///< Which tables the recording uses.
    /// The batches culled together, plain objects: see instance_cull_compute_src. Holds the
    /// clusters chosen, the entries, the items (kPlainItemWords: instance index, slot, table, draw; no table for one
    /// drawn by its own pass that rays see), each item's
    /// object id, each item's next item of the same object, by object slot its first item, and
    /// by item the word of the kept cut record of one drawn by its own pass, 0 for none, written
    /// each frame.
    ArenaRegion together;
    /// Each batch drawn by its own pass that rays see, its first item (in `word`) and its items.
    vector<CutDrawWords::OwnRecords> own_items;
    /// Each batch drawn by its own pass whose clusters (IBatch::get_ray_cull) the culling lays out.
    vector<const IBatch*> own_clusters;
    uint32_t together_items = 0;
    uint32_t together_entries = 0;
    uint32_t together_chosen = 0;  ///< How many records fit.
    uint32_t together_object_slots = 0;  ///< Object slots the first items are by.
    /// Items whose mesh had no ray data yet when they were made (kPlainItemWords): asked again
    /// each frame until it has.
    struct PendingMesh
    {
        IMeshPrimitive::Ptr primitive;
        uint32_t first_item = 0;
        uint32_t count = 0;
        aabb bounds{};  ///< Its batch's world box.
    };
    vector<PendingMesh> pending_meshes;
    /// The world boxes of meshes whose ray data came this frame, after items were made without
    /// it: what rays found there before is out of date, and the light lists them as changes.
    vector<aabb> ray_data_arrived;
    /// Meshes that waited for their ray data and were last taken by rays as a whole (their
    /// items name no table), by primitive: when their items are made again with a table, rays
    /// take them by their clusters, and ray_data_arrived lists them once more. Only these are
    /// watched, so the lists are as long as the meshes that came late.
    vector<const void*> watched_forms;
    /// With VELK_MESH_ARRIVED_FRAMES: arrivals listed again, and on how many frames more.
    struct RepeatedArrival
    {
        aabb bounds{};
        int frames = 0;
    };
    vector<RepeatedArrival> repeated_arrivals;
    /// The instanced visuals' items, the last of the items: where they start and how many, and
    /// their descriptors (kItemDescriptorHeaderWords then kItemMeshWords a mesh each), as last
    /// written, in their region, which instance_items_src reads. And each visual's slots when its
    /// items were made, by key: more slots make the items again.
    uint32_t instanced_first_item = 0;
    uint32_t instanced_items = 0;
    vector<uint32_t> item_descriptors;
    uint32_t item_descriptor_count = 0;
    ArenaRegion item_descriptor_region;
    vector<std::pair<const void*, uint32_t>> instanced_slots;
    /// Whether any of the items is moved by a motion function, which rays walking the cut are told.
    bool items_move = false;
    ArenaRegion retest;            ///< What failed the first occlusion test.
    uint32_t retest_capacity = 0;
    uint64_t counts_logged = 0;  ///< The frame VELK_CULL_COUNTS last logged.
    /// Where clusters with triangles too small on screen for the hardware go, set by the path
    /// before culling: see kTinyHeaderWords. kCullNoSlot for none.
    uint32_t tiny_word = kCullNoSlot;
    uint32_t tiny_capacity = 0;
    float tiny_pixels = 0.f;  ///< Clusters whose mean triangle is less than this across on screen go to compute.
    uint32_t recorded_tiny_word = kCullNoSlot;  ///< What the recordings use.
    float recorded_tiny_pixels = 0.f;
    bool recorded_whole_cut = false;
    uint32_t pyramid_word = kCullNoSlot;  ///< Which pyramid the recording reads, in the depth pyramid arena.
    IRenderPass::Ptr retest_pass;
    bool retest_dirty = true;
    /// A partitioned visual's kept cut for this view: see kCutHeaderWords.
    struct Cut
    {
        const void* key = nullptr;  ///< The visual, as InstanceCullInfo::key.
        ArenaRegion region;
        uint32_t partitions = 0;
        uint32_t capacity = 0;      ///< Records the pool holds, kCutPageRecords a page.
        uint32_t node_capacity = 0; ///< Tree nodes the pool holds, kCutPageNodes a page.
        uint64_t made_frame = 0;    ///< The frame it was made, for watching its pool closely at first.
        bool short_pages = false;   ///< Partitions lately asked for pages they did not get.
        uint32_t large_word = 0;    ///< The word of its sort of long ray lists (kCutLargeHeaderWords).
        uint32_t record_pool = 0;   ///< The word of its records (kCutRecordPool).
        uint32_t carry_word = 0;    ///< The word of its carry list (kCutCarryWord).
    };
    vector<Cut> cuts;
    /// The view's quads drawn (kQuadListHeaderWords), filled each frame by the draw pass from
    /// the kept cuts' quad records, and how many it holds.
    ArenaRegion quads;
    uint32_t quad_capacity = 0;
    /// The top tree for rays over all the cuts' partitions (kRayTopHeaderWords), and what its
    /// cuts and leaves were written for.
    ArenaRegion ray_top;
    uint64_t ray_top_layout = 0;
    bool ray_top_fresh = false;  ///< Made this frame for a new layout, its words still to be written.
    /// The top tree's cuts' words, in its order (kRayTopCutWords), for passes over each cut.
    vector<uint32_t> ray_top_cuts;
    /// Visuals whose pools were too small, with the records they wanted: theirs are made
    /// again with room for those.
    vector<std::pair<const void*, uint32_t>> cut_growth;
    uint64_t cut_check_frame = 0;  ///< When the pools' needs were last read back.
    uint64_t cut_log_frame = 0;    ///< When the count of partitions choosing again was last logged.
    uint32_t cut_moves = 0;        ///< What the count was then.
    uint32_t cut_kept = 0;         ///< And the count of those that chose what they had and kept it.
    uint32_t cut_built[6] = {};    ///< And the trees for rays built, and their records, by who built them (kCutShortBuilt on).
    bool cut_moves_known = false;  ///< Whether that count is comparable with the next.

    /// The trace of one pixel (kTraceHeaderWords): its region in the debug arena
    /// (IRenderBackend::kGlobalDebug), made when the path asks for one by setting trace_x, which
    /// it is then written with, and when it was last logged.
    ArenaRegion trace;
    uint32_t trace_x = kTraceNone;
    uint32_t trace_y = 0;
    uint32_t trace_entry = kTraceNone;  ///< A cluster entry whose walks are noted wherever they go.
    uint64_t trace_log_frame = 0;

    /// The GPU check (kGpuCheckWords) in the debug arena while VELK_GPU_CHECK=1, and when it was
    /// last logged.
    ArenaRegion check;
    uint64_t check_log_frame = 0;

    /// What kept cut records name in the batches, as the batches were last made, so that a cut
    /// outlives batches made again (instance_cut_rename_src): each batch's tables, by their
    /// word, with each mesh's first cluster entry and how many, and the visual for one that has
    /// a kept cut of its own.
    struct BatchTables
    {
        const void* key = nullptr;
        uint32_t table_word = 0;
        vector<uint32_t> first_entry;
        vector<uint32_t> entry_count;
    };
    vector<BatchTables> batch_tables;
    /// The items as last made: whose object each is, which mesh (none for one drawn by its own
    /// pass, an instanced visual's key for its items), which of that object's items with that
    /// mesh, and its batch's tables.
    struct ItemName
    {
        uint32_t object = 0;
        const void* primitive = nullptr;
        uint32_t ordinal = 0;
        uint32_t table_word = 0;
    };
    vector<ItemName> item_names;
    /// Kept cuts whose records name the batches made again this frame, and what each old word
    /// and item becomes, for one frame.
    struct Rename
    {
        const void* key = nullptr;
        vector<uint32_t> pairs;  ///< Old word, new word, sorted by the old.
        vector<uint32_t> items;  ///< By old item, the new one: plain items only.
        /// The instanced visuals' blocks of items that carry over, three words each: the old
        /// first item, how many carry over and the new first item. An item past the plain items
        /// in none of them is of a visual that went.
        vector<uint32_t> blocks;
        uint32_t pairs_word = 0; ///< Where they are in rename_words.
        uint32_t items_word = 0;
        uint32_t blocks_word = 0;
    };
    vector<Rename> renames;
    ArenaRegion rename_words;
    bool renamed = false;  ///< The recording renames, so the next frame records without.

    /// The draw record words culling owns (kClusterEntryDrawWord in a batch's cluster entry,
    /// kQuadListDraw beside the quad list), as publish_draw_links last wrote them, by batch, in
    /// the order of their addresses: the batch set's, and those that left it, until cleared.
    struct DrawLink
    {
        const IBatch* batch = nullptr;
        IBatch::WeakPtr alive;               ///< Whether the batch still exists.
        uint32_t record = kCullNoSlot;       ///< The word last written: its draw record, or none.
        uint32_t entry_word = kCullNoSlot;   ///< The cluster entry it was written to, or none.
        bool in_set = true;                  ///< In the batch set; out of it, its word is cleared.
    };
    vector<DrawLink> draw_links;
    /// Batches or the quad list made again since the last publish: every word is written again.
    bool draw_links_reset = true;
    uint32_t quad_draw = kCullNoSlot;       ///< The quad list's draw word as last written.
    uint32_t quad_draw_word = kCullNoSlot;  ///< The quad list it was written to.

    /// While VELK_HOLD_MESH is set (log_held_draw): the batch of the held mesh, fixed the first
    /// time it is seen without its geometry, and its draw word as publish_draw_links last wrote
    /// it and on which frame.
    IBatch::WeakPtr held_batch;
    uint32_t held_written = kCullNoSlot;
    uint64_t held_written_frame = 0;
    bool held_written_known = false;
};

/// Words per mesh in a batch's culling table: VELK_BATCH_TABLE (cull_layout.h).
inline constexpr uint32_t kBatchTableWords = kTableEnd;

/// Whether VELK_GPU_CHECK=1 asks for the GPU check (InstanceCullPass::check).
inline bool gpu_check_from_env()
{
    const char* val = std::getenv("VELK_GPU_CHECK");
    return val && val[0] == '1';
}

/// The word of @p state's GPU check (kGpuCheckWords) in the debug arena, or kTraceNone.
inline uint32_t instance_check_word(const InstanceCullPass& state)
{
    return state.check.valid() ? static_cast<uint32_t>(state.check.offset() / sizeof(uint32_t)) : kTraceNone;
}

/**
 * Lays out the runs of draws by cluster and fills them, after a phase of culling. The work after
 * it orders itself after the fill.
 */
template <class Command>
inline void record_cluster_layout(Command& cmd, InstanceCullPass& state, IGpuPipeline* runs_pipeline,
                                  IGpuPipeline* fill_pipeline, IGpuBuffer* arena_buffer, uint32_t together_word,
                                  uint32_t together_entries_word, bool second_phase)
{
    // VELK_CULL_COUNTS=1 (debug): the runs and the fill timed apart, in the pass that records them.
    const char* counts_env = std::getenv("VELK_CULL_COUNTS");
    const bool timed = counts_env && counts_env[0] == '1';
    if (state.together_items == 0) {
        return;
    }
    // No clustered entries: the runs would dispatch no groups, so the words the fill takes its
    // groups from would not be written this frame.
    if (state.together_entries == 0) {
        VELK_LOG(I, "instance cull: %u items and no clustered entries, no cluster layout (%s phase)",
                 state.together_items, second_phase ? "second" : "first");
        return;
    }
    struct RunsPushC
    {
        uint32_t entry;
        uint32_t entries_word;
        uint32_t entry_count;
        uint32_t chosen_word;
        uint32_t second_phase;
        uint32_t check_word;
    };
    const uint32_t check_word = instance_check_word(state);
    const auto record_runs = [&](const RunsPushC& pc, uint32_t groups) {
        DispatchCall dc{};
        dc.pipeline = runs_pipeline;
        dc.groups_x = groups;
        dc.groups_y = 1;
        dc.groups_z = 1;
        dc.root_constants_size = sizeof(pc);
        std::memcpy(dc.root_constants, &pc, sizeof(pc));
        cmd.record_dispatch(dc);
    };
    const uint32_t phase = second_phase ? 1u : 0u;
    // A group an entry, its clusters taken by the group's threads (instance_cluster_runs_src), in
    // dispatches of at most the groups every device takes in one.
    constexpr uint32_t kMostGroups = 65535u;
    for (uint32_t first = 0; first < state.together_entries; first += kMostGroups) {
        const uint32_t count = std::min(state.together_entries - first, kMostGroups);
        record_runs({0u, together_entries_word + first, count, together_word, phase, check_word}, count);
    }
    // The fill takes its groups and runs from what the runs wrote.
    cmd.record_barrier(GpuWork::Compute, GpuWork::Compute | GpuWork::Indirect);
    if (timed) cmd.record_timestamp(second_phase ? "runs" : "runs (first)");
    struct FillPushC
    {
        uint32_t chosen_word;
        uint32_t chosen_capacity;
        uint32_t check_word;
    };
    const auto record_fill = [&](const FillPushC& pc) {
        DispatchCall dc{};
        dc.pipeline = fill_pipeline;
        dc.groups_x = 1;
        dc.groups_y = 1;
        dc.groups_z = 1;
        dc.root_constants_size = sizeof(pc);
        std::memcpy(dc.root_constants, &pc, sizeof(pc));
        cmd.record_dispatch_indirect(dc, arena_buffer, uint64_t(pc.chosen_word + kChosenListGroups) * sizeof(uint32_t));
    };
    record_fill({together_word, state.together_chosen, check_word});
    if (timed) {
        cmd.record_barrier(GpuWork::Compute, GpuWork::Compute);
        cmd.record_timestamp(second_phase ? "fill" : "fill (first)");
    }
}

/// What the kept cut of a view's plain objects is found by, among the visuals' (InstanceCullPass::Cut::key).
inline constexpr int kPlainCutKey = 0;

/// The word of @p state's kept cut of the visual @p key, or kCullNoSlot when it has none.
inline uint32_t instance_cut_word(const InstanceCullPass& state, const void* key)
{
    for (const auto& cut : state.cuts) {
        if (cut.key == key) {
            return static_cast<uint32_t>(cut.region.offset() / sizeof(uint32_t));
        }
    }
    return kCullNoSlot;
}

/// The word of @p state's quad list (kQuadListHeaderWords), or kCullNoSlot.
inline uint32_t instance_quad_word(const InstanceCullPass& state)
{
    return state.quads.valid() ? static_cast<uint32_t>(state.quads.offset() / sizeof(uint32_t)) : kCullNoSlot;
}

/// The word of the items the records of @p state's kept cut of the scene's objects name
/// (kPlainItemWords an item), as its culling passes are given it.
inline uint32_t instance_items_word(const InstanceCullPass& state)
{
    const uint32_t together_word = state.together_items != 0 ? static_cast<uint32_t>(state.together.offset() / sizeof(uint32_t)) : 0u;
    return together_word + kCullChosenHeaderWords + state.together_chosen * kCullChosenRecordWords + state.together_entries;
}

/// What the top tree over @p state's kept cuts holds, as a hash: its cut (the scene's objects',
/// when @p plain_cut, over @p plain_count partitions), where that cut's items are, and the quad
/// list. Its region is made again when this changes.
inline uint64_t instance_ray_top_layout(const InstanceCullPass& state, bool plain_cut, uint32_t plain_count)
{
    uint64_t layout = 0xcbf29ce484222325ULL;
    if (!plain_cut) {
        return layout;
    }
    uint32_t cut = kCullNoSlot;
    for (const auto& c : state.cuts) {
        if (c.key == &kPlainCutKey) {
            cut = static_cast<uint32_t>(c.region.offset() / sizeof(uint32_t));
        }
    }
    if (cut == kCullNoSlot) {
        return layout;
    }
    const uint32_t items_word = instance_items_word(state);
    for (uint32_t v : {cut, 0u, items_word, plain_count, state.items_move ? 1u : 0u, instance_quad_word(state)}) {
        layout = (layout ^ v) * 0x100000001b3ULL;
    }
    return layout;
}

/// The word of @p state's records of the items drawn by their own pass (InstanceCullPass::together),
/// one an item, or kCullNoSlot.
inline uint32_t instance_item_records_word(const InstanceCullPass& state)
{
    if (!state.together.valid() || state.together_items == 0) {
        return kCullNoSlot;
    }
    return static_cast<uint32_t>(state.together.offset() / sizeof(uint32_t)) + kCullChosenHeaderWords
         + state.together_chosen * kCullChosenRecordWords + state.together_entries
         + state.together_items * (kPlainItemWords + 2u) + state.together_object_slots;
}

/// What @p state leaves for the draws its batches' own culling does not list (CutDrawWords).
inline CutDrawWords instance_cut_draw_words(const InstanceCullPass& state)
{
    CutDrawWords words;
    words.quads_word = instance_quad_word(state);
    words.quad_capacity = state.quad_capacity;
    const uint32_t records = instance_item_records_word(state);
    if (records != kCullNoSlot) {
        for (const auto& own : state.own_items) {
            words.own_records.push_back({own.batch, records + own.word, own.count});
        }
    }
    words.own_clusters = state.own_clusters;
    words.check_word = state.check.valid() ? static_cast<uint32_t>(state.check.offset() / sizeof(uint32_t)) : kNoVisibleList;
    return words;
}

/// Makes @p kept what @p state leaves for the draws now (instance_cut_draw_words), and returns
/// whether that changed, which draws recorded with the old words must follow. The links and
/// failures @p kept holds stay.
inline bool update_cut_draw_words(CutDrawWords& kept, const InstanceCullPass& state)
{
    CutDrawWords words = instance_cut_draw_words(state);
    if (words.quads_word == kept.quads_word && words.quad_capacity == kept.quad_capacity && words.check_word == kept.check_word
        && words.own_records.size() == kept.own_records.size()
        && std::equal(words.own_records.begin(), words.own_records.end(), kept.own_records.begin())
        && words.own_clusters.size() == kept.own_clusters.size()
        && std::equal(words.own_clusters.begin(), words.own_clusters.end(), kept.own_clusters.begin())) {
        return false;
    }
    words.links = std::move(kept.links);
    words.failures = std::move(kept.failures);
    kept = std::move(words);
    return true;
}

/**
 * Queues the draw record words culling owns from what the view's draw emission put in @p words
 * (CutDrawWords::links and failures), then empties those lists. Each path calls it after its draw
 * emission, before the frame's buffer writes are flushed. A batch's word, in its cluster entry
 * and, for the batch that draws the quads, beside the quad list, is written when its link is new
 * or changed, or the entry or the list was made again; a failure, or a batch gone from the batch
 * set, clears it. A batch the emission did not name, as when a recording is replayed without
 * emitting, keeps the word last written.
 */
/// What this frame's draw emission said of the held mesh's batch (VELK_HOLD_MESH), for
/// log_held_draw.
struct HeldDrawNote
{
    const IBatch* batch = nullptr;  ///< Null while the switch is off or no batch is held.
    bool failed = false;            ///< Its header write failed.
    bool linked = false;            ///< Its header was written, to `record`.
    uint32_t record = kCullNoSlot;
    uint32_t matching = 0;          ///< Batches of the set with the held triangle count.
    uint32_t resident = 0;          ///< Of those, the ones whose geometry is resident.
};

/// Whether @p batch draws a mesh of @p triangles triangles, and if so whether its geometry is
/// resident.
inline bool held_mesh_batch(const IBatch& batch, uint32_t triangles, bool& resident)
{
    auto primitive = batch.primitive();
    auto buffer = primitive ? primitive->get_buffer() : nullptr;
    if (!buffer || buffer->get_ibo_size() / 12u != triangles) return false;
    resident = get_gpu_ref(buffer).kind == GpuRef::Kind::Index;
    return true;
}

/// While VELK_HOLD_MESH is set: finds the held mesh's batch, the first of the set with its
/// triangle count and no geometry, and notes what @p words say of it. Before publish_draw_links
/// empties them.
inline HeldDrawNote note_held_draw(InstanceCullPass& state, const CutDrawWords& words, FrameContext& ctx)
{
    HeldDrawNote note;
    const HoldMeshSwitch& hold = hold_mesh_switch();
    if (hold.triangles == 0u || ctx.present_counter > hold.release + 8u) return note;
    IBatch::Ptr held = state.held_batch.lock();
    for (const auto& link : state.draw_links) {
        const IBatch::Ptr batch = link.alive.lock();
        bool resident = false;
        if (!batch || !link.in_set || !held_mesh_batch(*batch, hold.triangles, resident)) continue;
        ++note.matching;
        note.resident += resident ? 1u : 0u;
        if (!held && !resident) {
            held = batch;
            state.held_batch = batch;
            VELK_LOG(I, "hold draw: frame %llu batch %p of the held mesh, cluster entry %u",
                     static_cast<unsigned long long>(ctx.present_counter), static_cast<const void*>(batch.get()),
                     link.entry_word);
        }
    }
    if (!held) return note;
    note.batch = held.get();
    note.failed = std::find(words.failures.begin(), words.failures.end(), note.batch) != words.failures.end();
    for (const auto& link : words.links) {
        if (link.batch == note.batch) {
            note.linked = true;
            note.record = link.draw_record;
        }
    }
    return note;
}

/// While VELK_HOLD_MESH is set: logs the held mesh's batch this frame, what the emission said of
/// it, its draw word as last written and as read back from the culling arena (as the GPU has it,
/// some frames late), and from the release frame on the header of the draw record it names, as
/// read back from the draw data arena.
inline void log_held_draw(const InstanceCullPass& state, const HeldDrawNote& note, FrameContext& ctx)
{
    const HoldMeshSwitch& hold = hold_mesh_switch();
    if (hold.triangles == 0u || ctx.present_counter > hold.release + 8u) return;
    if (!note.batch) {
        VELK_LOG(I, "hold draw: frame %llu no batch of the held mesh; %u of %u triangles in the set, %u resident",
                 static_cast<unsigned long long>(ctx.present_counter), note.matching, hold.triangles, note.resident);
        return;
    }
    const InstanceCullPass::DrawLink* link = nullptr;
    for (const auto& l : state.draw_links) {
        if (l.batch == note.batch) link = &l;
    }
    const uint32_t entry = link ? link->entry_word : kCullNoSlot;
    uint32_t read = kCullNoSlot;
    const IGpuArena* culling = ctx.resources ? ctx.resources->shared_view(IRenderBackend::kGlobalCulling) : nullptr;
    if (culling && entry != kCullNoSlot) {
        culling->read_at(uint64_t(entry + kClusterEntryDrawWord) * sizeof(uint32_t), &read, sizeof(read));
    }
    VELK_LOG(I, "hold draw: frame %llu batch %p %s; link record %u, entry %u, word written %u at frame %lld, read back %u",
             static_cast<unsigned long long>(ctx.present_counter), static_cast<const void*>(note.batch),
             note.failed ? "header write failed" : note.linked ? "header written" : "not emitted",
             link ? link->record : kCullNoSlot, entry, state.held_written,
             state.held_written_known ? static_cast<long long>(state.held_written_frame) : -1ll, read);
    const uint32_t record = note.linked ? note.record : link ? link->record : kCullNoSlot;
    const IGpuArena* draws = ctx.resources ? ctx.resources->shared_view(IRenderBackend::kGlobalDrawData) : nullptr;
    if (ctx.present_counter >= hold.release && record != kCullNoSlot && draws) {
        DrawDataHeader header{};
        draws->read_at(uint64_t(record) * sizeof(DrawDataHeader), &header, sizeof(header));
        VELK_LOG(I, "hold draw: frame %llu draw record %u read back: flags 0x%x, visible_base %u, record_count %u, vbo_base %u",
                 static_cast<unsigned long long>(ctx.present_counter), record, header.flags, header.visible_base,
                 header.record_count, header.vbo_base);
    }
}

inline void publish_draw_links(InstanceCullPass& state, CutDrawWords& words, FrameContext& ctx)
{
    const bool reset = state.draw_links_reset;
    const HeldDrawNote held = note_held_draw(state, words, ctx);
    if (!reset && words.links.empty() && words.failures.empty()) {
        log_held_draw(state, held, ctx);
        return;
    }
    auto arena = ctx.resources ? ctx.resources->shared_arena(IRenderBackend::kGlobalCulling, "culling", sizeof(uint32_t)) : nullptr;
    if (!arena) {
        words.links.clear();
        words.failures.clear();
        return;
    }
    // What the emission said of each batch this frame: 1 a failure, 2 a link, which outweighs a
    // failure since its header was written.
    const size_t count = state.draw_links.size();
    vector<uint8_t> named(count, 0u);
    vector<uint32_t> named_record(count, kCullNoSlot);
    const auto find = [&](const IBatch* batch) -> size_t {
        InstanceCullPass::DrawLink key;
        key.batch = batch;
        const auto it = std::lower_bound(state.draw_links.begin(), state.draw_links.end(), key,
                                         [](const InstanceCullPass::DrawLink& a, const InstanceCullPass::DrawLink& b) {
                                             return std::less<const IBatch*>()(a.batch, b.batch);
                                         });
        return it != state.draw_links.end() && it->batch == batch ? size_t(it - state.draw_links.begin()) : count;
    };
    for (const IBatch* batch : words.failures) {
        const size_t i = find(batch);
        if (i < count && named[i] == 0u) named[i] = 1u;
    }
    for (const auto& link : words.links) {
        const size_t i = find(link.batch);
        if (i < count) {
            named[i] = 2u;
            named_record[i] = link.draw_record;
        }
    }
    words.links.clear();
    words.failures.clear();

    const auto write = [&](uint32_t word, uint32_t value) {
        arena->update_at(uint64_t(word) * sizeof(uint32_t), &value, sizeof(value));
    };
    uint32_t quad_value = kCullNoSlot;
    bool gone = false;
    for (size_t i = 0; i < count; ++i) {
        InstanceCullPass::DrawLink& link = state.draw_links[i];
        const IBatch::Ptr batch = link.alive.lock();
        const uint32_t value = !link.in_set ? kCullNoSlot : named[i] == 2u ? named_record[i] : named[i] == 1u ? kCullNoSlot : link.record;
        // The cluster entry of a batch drawn by cluster or with clusters for rays only.
        uint32_t entry = kCullNoSlot;
        if (batch) {
            InstanceCullInfo info{};
            if (!batch->get_instance_cull(info) || info.cluster_count == 0) {
                InstanceCullInfo ray{};
                info = batch->get_ray_cull(ray) ? ray : InstanceCullInfo{};
            }
            if (info.cluster_count != 0) entry = info.cluster_entry_word;
        }
        if (entry != kCullNoSlot && (reset || value != link.record || entry != link.entry_word)) {
            write(entry + kClusterEntryDrawWord, value);
            if (held.batch && link.batch == held.batch) {
                state.held_written = value;
                state.held_written_frame = ctx.present_counter;
                state.held_written_known = true;
            }
        }
        link.record = value;
        link.entry_word = entry;
        if (link.in_set && batch && batch->draws_quads()) quad_value = value;
        gone = gone || !link.in_set;
    }
    const uint32_t quads_word = instance_quad_word(state);
    if (quads_word != kCullNoSlot && (reset || quads_word != state.quad_draw_word || quad_value != state.quad_draw)) {
        write(quads_word + kQuadListDraw, quad_value);
    }
    state.quad_draw = quad_value;
    state.quad_draw_word = quads_word;
    // Cleared, those gone from the set are not written again.
    if (gone) {
        state.draw_links.erase(std::remove_if(state.draw_links.begin(), state.draw_links.end(),
                                              [](const InstanceCullPass::DrawLink& l) { return !l.in_set; }),
                               state.draw_links.end());
    }
    state.draw_links_reset = false;
    log_held_draw(state, held, ctx);
}

/// The word of @p state's top tree for rays (kRayTopHeaderWords), or kCullNoSlot.
inline uint32_t instance_ray_top_word(const InstanceCullPass& state)
{
    return state.ray_top.valid() ? static_cast<uint32_t>(state.ray_top.offset() / sizeof(uint32_t)) : kCullNoSlot;
}

/// Tells the shaders of the view at @p view_globals_base where its top tree for rays is
/// (FrameGlobals::ray_top). The globals are written again every frame before the render path
/// runs, so this goes after every culling.
inline void publish_ray_top(const InstanceCullPass& state, uint32_t view_globals_base, FrameContext& ctx)
{
    if (!ctx.globals_arena) {
        return;
    }
    const uint32_t word = instance_ray_top_word(state);
    ctx.globals_arena->update_at(uint64_t(view_globals_base) * sizeof(FrameGlobals) + offsetof(FrameGlobals, ray_top), &word,
                                 sizeof(word));
}

/// The view's kept cut whose records are by place in the light's record table (the scene's
/// objects'), or null.
inline const InstanceCullPass::Cut* instance_plain_cut(const InstanceCullPass& state)
{
    for (const auto& c : state.cuts) {
        if (c.key == &kPlainCutKey) return &c;
    }
    return nullptr;
}

/// Tells the shaders of the view whose globals are at @p globals_base where its kept cut's
/// records are (FrameGlobals::record_pool), which the light finds a record's place by. The
/// globals are written again every frame before the render path runs, so this goes after every
/// culling.
inline void publish_record_pool(const InstanceCullPass& state, uint32_t globals_base, FrameContext& ctx)
{
    if (!ctx.globals_arena) {
        return;
    }
    const InstanceCullPass::Cut* cut = instance_plain_cut(state);
    const uint32_t word = cut ? cut->record_pool : kCullNoSlot;
    ctx.globals_arena->update_at(uint64_t(globals_base) * sizeof(FrameGlobals) + offsetof(FrameGlobals, record_pool), &word,
                                 sizeof(word));
}

/// The pixel VELK_TRACE_PIXEL=x,y names for the culling's trace (InstanceCullPass::trace), a
/// diagnostic logged every 60 frames; @p x is kTraceNone without it.
inline void trace_pixel_from_env(uint32_t& x, uint32_t& y)
{
    x = kTraceNone;
    y = 0;
    unsigned px = 0;
    unsigned py = 0;
#ifdef _WIN32
    char* val = nullptr;
    size_t len = 0;
    if (_dupenv_s(&val, &len, "VELK_TRACE_PIXEL") != 0 || !val) return;
    const bool read = std::sscanf(val, "%u,%u", &px, &py) == 2;
    std::free(val);
#else
    const char* val = std::getenv("VELK_TRACE_PIXEL");
    const bool read = val && std::sscanf(val, "%u,%u", &px, &py) == 2;
#endif
    if (read) {
        x = px;
        y = py;
    }
}

/// The cluster entry VELK_TRACE_ENTRY names, whose walks the trace notes wherever they go, as
/// the trace's log prints entries; kTraceNone without it.
inline uint32_t trace_entry_from_env()
{
    unsigned entry = 0;
#ifdef _WIN32
    char* val = nullptr;
    size_t len = 0;
    if (_dupenv_s(&val, &len, "VELK_TRACE_ENTRY") != 0 || !val) return kTraceNone;
    const bool read = std::sscanf(val, "%u", &entry) == 1;
    std::free(val);
#else
    const char* val = std::getenv("VELK_TRACE_ENTRY");
    const bool read = val && std::sscanf(val, "%u", &entry) == 1;
#endif
    return read ? entry : kTraceNone;
}

/// Tells the shaders of the view at @p view_globals_base where its trace and its GPU check are in
/// the debug arena (FrameGlobals::trace and check, kTraceNone for none). Before the culling runs,
/// after the globals are written for the frame.
inline void publish_trace(const InstanceCullPass& state, uint32_t view_globals_base, FrameContext& ctx)
{
    if (!ctx.globals_arena) {
        return;
    }
    const uint32_t word = state.trace.valid() && state.trace_x != kTraceNone
        ? static_cast<uint32_t>(state.trace.offset() / sizeof(uint32_t))
        : kTraceNone;
    ctx.globals_arena->update_at(uint64_t(view_globals_base) * sizeof(FrameGlobals) + offsetof(FrameGlobals, trace), &word,
                                 sizeof(word));
    const uint32_t check = instance_check_word(state);
    ctx.globals_arena->update_at(uint64_t(view_globals_base) * sizeof(FrameGlobals) + offsetof(FrameGlobals, check), &check,
                                 sizeof(check));
}

/// How many tree nodes the pool of @p state's kept cut of @p key holds, 0 without one.
inline uint32_t instance_cut_node_capacity(const InstanceCullPass& state, const void* key)
{
    for (const auto& cut : state.cuts) {
        if (cut.key == key) {
            return cut.node_capacity;
        }
    }
    return 0;
}

/// What an item of @p batch says for rays (kPlainItemWords 3 to 5): its draw's index in the draw
/// data, its ray shape kind (a triangle mesh is tested as one; anything else as its instance's
/// rect, unless its visual names an analytic shape of its own), and its mesh's ray data,
/// kInvalidMeshStaticBase until the mesh has it.
inline void batch_ray_words(IBatch& batch, FrameContext& ctx, uint32_t& draw, uint32_t& kind, uint32_t& mesh)
{
    draw = batch.draw_data_region_size() != 0 ? static_cast<uint32_t>(batch.draw_data_region_offset() / sizeof(DrawDataHeader))
                                              : kCullNoSlot;
    auto primitive_ptr = batch.primitive();
    const bool triangles = primitive_ptr && primitive_ptr->get_topology() == MeshTopology::TriangleList
                        && primitive_ptr->get_index_count() != 0;
    kind = triangles ? kRayShapeMesh : kRayShapeRect;
    if (auto* analytic = interface_cast<IAnalyticShape>(batch.shader_source().get())) {
        const uint32_t registered = ctx.snippets ? ctx.snippets->register_intersect(analytic, *ctx.render_ctx) : 0u;
        kind = registered != 0 ? registered : analytic->get_shape_kind();
    }
    mesh = kInvalidMeshStaticBase;
    if (auto* primitive = kind == kRayShapeMesh ? interface_cast<IMeshPrimitiveInternal>(primitive_ptr.get()) : nullptr) {
        mesh = primitive->ensure_rt_data(*ctx.resources);
    }
}

/**
 * @brief Adds @p batches' GPU culling to @p graph, if any of them are culled. Runs
 *        before the passes that draw them. With @p whole_cut, all of each kept cut is drawn, in
 *        view or not, for a view that shows another camera's choice. @p plain_table_word and
 *        @p plain_count are the scene's plain partitions (IBvh::get_plain_partitions): plain
 *        objects get a kept cut over them; without, plain objects are chosen every frame.
 */
/**
 * Everything a view's culling allocates this frame, and the work on the CPU that decides it:
 * called for every view before any view's passes are recorded (IRenderPath::reserve), since
 * growing the culling arena replaces the buffer that recorded passes name.
 * emit_instance_cull_pass then records what this worked out.
 */
inline void reserve_instance_cull(InstanceCullPass& state, const vector<IBatch::Ptr>* batches, FrameContext& ctx,
                                  uint32_t plain_table_word = kCullNoSlot, uint32_t plain_count = 0)
{
    VELK_PERF_SCOPE("instance_cull.reserve");
    state.reserved = false;
    state.ray_data_arrived.clear();
    {
        const char* build = std::getenv("VELK_TREE_BUILD");
        state.tree_by_clustering = !(build && std::strcmp(build, "lbvh") == 0);
    }
    if (!batches || !ctx.resources || !ctx.backend || !ctx.render_ctx) {
        return;
    }

    auto arena = ctx.resources->shared_arena(IRenderBackend::kGlobalCulling, "culling", sizeof(uint32_t));
    if (!arena) {
        return;
    }

    // VELK_CULL_COUNTS=1 (debug): what the retest and the tiny list held, as the frames in flight
    // left them, every 60 frames.
    if (const char* counts = std::getenv("VELK_CULL_COUNTS");
        counts && counts[0] == '1' && state.retest.valid() && state.together.valid()
        && (state.counts_logged == 0 || ctx.present_counter >= state.counts_logged + 60u) && ctx.present_counter > 2u) {
        state.counts_logged = ctx.present_counter;
        uint32_t retest[kCullRetestHeaderWords] = {};
        arena->read_at(state.retest.offset(), retest, sizeof(retest));
        uint32_t tiny[kTinyHeaderWords] = {};
        if (state.tiny_word != kCullNoSlot) {
            arena->read_at(uint64_t(state.tiny_word) * sizeof(uint32_t), tiny, sizeof(tiny));
        }
        // The clustered entries the layout's runs walk, and their clusters.
        const uint64_t together_word = state.together.offset() / sizeof(uint32_t);
        uint32_t chosen_second = 0;
        arena->read_at((together_word + kChosenListCount) * sizeof(uint32_t), &chosen_second, sizeof(chosen_second));
        vector<uint32_t> entries(state.together_entries, 0u);
        if (!entries.empty()) {
            arena->read_at((together_word + kCullChosenHeaderWords + uint64_t(state.together_chosen) * kCullChosenRecordWords)
                               * sizeof(uint32_t),
                           entries.data(), entries.size() * sizeof(uint32_t));
        }
        uint64_t clusters_sum = 0;
        uint32_t clusters_most = 0;
        for (uint32_t entry : entries) {
            uint32_t clusters = 0;
            arena->read_at((uint64_t(entry) + kClusterEntryClustersWord) * sizeof(uint32_t), &clusters, sizeof(clusters));
            clusters_sum += clusters;
            clusters_most = std::max(clusters_most, clusters);
        }
        VELK_LOG(I, "cull counts (frame %llu): retest listed %u of room %u, %u whole instances, %u passed the pyramid; "
                    "tiny list %u before the retest, %u after, %u drawn (room %u); %zu clustered entries, %llu clusters, "
                    "the most %u in one; chosen %u in the first phase, %u in the second (room %u)",
                 static_cast<unsigned long long>(ctx.present_counter), retest[kRetestListCount], state.retest_capacity,
                 retest[kRetestListInstances], retest[kRetestListPassed], retest[kRetestListTinyBefore], tiny[kTinyListCount],
                 tiny[kTinyListDrawn], state.tiny_capacity, entries.size(), static_cast<unsigned long long>(clusters_sum),
                 clusters_most, retest[kRetestListChosenFirst], chosen_second, state.together_chosen);
    }

    bool record = false;
    // Last frame's recording named records again; this one does not.
    if (state.renamed) {
        state.renamed = false;
        state.renames.clear();
        record = true;
    }
    // An instanced visual with another number of slots than when its items were made: its
    // items made again.
    for (const auto& batch : *batches) {
        InstanceCullInfo info{};
        if (!batch || !batch->get_instance_cull(info) || !info.instanced) {
            continue;
        }
        const auto known = std::find_if(state.instanced_slots.begin(), state.instanced_slots.end(),
                                        [&](const auto& k) { return k.first == info.key; });
        if (known == state.instanced_slots.end() || known->second != info.slot_table_count) {
            if (!state.dirty) {
                VELK_LOG(I, "instance culling: items made again, a visual's slots %u, were %u", info.slot_table_count,
                         known == state.instanced_slots.end() ? 0u : known->second);
            }
            state.dirty = true;
        }
    }
    const bool batches_changed = state.dirty;
    // What the kept cuts' records named in the batches before they were made again.
    vector<InstanceCullPass::BatchTables> old_tables;
    vector<InstanceCullPass::ItemName> old_items;
    if (state.dirty) {
        VELK_PERF_SCOPE("instance_cull.items");
        state.dirty = false;
        record = true;
        state.count_words.clear();
        // Meshes still waiting for their ray data: one that has it now that its items are made
        // again has come this frame too.
        vector<IMeshPrimitive::Ptr> was_pending;
        for (const auto& pending : state.pending_meshes) {
            was_pending.push_back(pending.primitive);
        }
        state.pending_meshes.clear();
        // The late meshes rays took as a whole: one taken by its clusters now has come in
        // another form. Those reported are watched no more, whatever another batch of theirs is.
        const vector<const void*> old_watched = std::move(state.watched_forms);
        state.watched_forms.clear();
        vector<const void*> reported_forms;
        state.own_items.clear();
        state.own_clusters.clear();
        old_tables = std::move(state.batch_tables);
        old_items = std::move(state.item_names);
        state.batch_tables.clear();
        state.item_names.clear();
        // A batch's tables, read as it wrote them, once each.
        const auto note_tables = [&](const InstanceCullInfo& info) {
            for (const auto& t : state.batch_tables) {
                if (t.table_word == info.table_word) return;
            }
            InstanceCullPass::BatchTables t;
            t.key = info.cull_together ? nullptr : info.key;
            t.table_word = info.table_word;
            for (uint32_t m = 0; m < info.table_count; ++m) {
                uint32_t words[2] = {};
                arena->read_at((uint64_t(info.table_word) + uint64_t(m) * kBatchTableWords + kTableFirstEntry) * sizeof(uint32_t),
                               words, sizeof(words));
                t.first_entry.push_back(words[0]);
                t.entry_count.push_back(words[1]);
            }
            state.batch_tables.push_back(std::move(t));
        };
        vector<uint32_t> items;
        vector<uint32_t> item_objects;  ///< By item: its object id.
        vector<uint32_t> entries;
        uint64_t chosen = 0;
        // An entry once, however many batches name it: the pass that lays out its draws
        // (instance_cluster_runs_src) takes each entry in one workgroup.
        const auto add_entry = [&](const InstanceCullInfo& info) {
            if (std::find(entries.begin(), entries.end(), info.cluster_entry_word) == entries.end()) {
                chosen += info.cluster_capacity;
                entries.push_back(info.cluster_entry_word);
            }
        };
        uint64_t retest_records = 0;
        vector<const void*> counted;
        // A plain item for each instance of @p batch: its index, its slot, its table, its
        // draw, what rays test it as, its mesh's ray data and how far it can move
        // (kPlainItemWords), and its object id, the last word of its ElementInstance.
        const auto add_items = [&](IBatch& batch, uint32_t instances_base, uint32_t slot_count, uint32_t table_word) {
            const array_view<const uint8_t> instances = batch.instance_data();
            const uint32_t stride = batch.instance_stride();
            uint32_t draw;
            uint32_t kind;
            uint32_t mesh;
            batch_ray_words(batch, ctx, draw, kind, mesh);
            if (kind == kRayShapeMesh && mesh == kInvalidMeshStaticBase && slot_count != 0) {
                state.pending_meshes.push_back(
                    {batch.primitive(), static_cast<uint32_t>(items.size() / kPlainItemWords), slot_count, batch.world_aabb()});
            } else if (kind == kRayShapeMesh && !was_pending.empty()
                       && std::find(was_pending.begin(), was_pending.end(), batch.primitive()) != was_pending.end()) {
                state.ray_data_arrived.push_back(batch.world_aabb());
            }
            // A late mesh's form for rays: watched while it is taken as a whole, reported once
            // when it is taken by its clusters.
            if (kind == kRayShapeMesh) {
                const void* primitive = batch.primitive().get();
                const bool late = mesh == kInvalidMeshStaticBase
                    || std::find(old_watched.begin(), old_watched.end(), primitive) != old_watched.end();
                const bool reported = std::find(reported_forms.begin(), reported_forms.end(), primitive) != reported_forms.end();
                if ((late || reported) && mesh != kInvalidMeshStaticBase && table_word != kCullNoSlot) {
                    // Every batch of it taken by its clusters now, wherever it is.
                    state.ray_data_arrived.push_back(batch.world_aabb());
                    if (!reported) reported_forms.push_back(primitive);
                    const auto watched = std::find(state.watched_forms.begin(), state.watched_forms.end(), primitive);
                    if (watched != state.watched_forms.end()) state.watched_forms.erase(watched);
                } else if (late && !reported
                           && std::find(state.watched_forms.begin(), state.watched_forms.end(), primitive) == state.watched_forms.end()) {
                    state.watched_forms.push_back(primitive);
                }
            }
            for (uint32_t slot = 0; slot < slot_count; ++slot) {
                const size_t at = items.size();
                items.resize(at + kPlainItemWords, 0u);
                items[at + kPlainItemInstance] = instances_base + slot;
                items[at + kPlainItemSlot] = slot;
                items[at + kPlainItemTable] = table_word;
                items[at + kPlainItemDraw] = draw;
                items[at + kPlainItemKind] = kind;
                items[at + kPlainItemMesh] = mesh;
                items[at + kPlainItemRest] = kCullNoSlot;
                uint32_t object = kCullNoSlot;
                if (stride >= 128u && size_t(slot + 1u) * stride <= instances.size()) {
                    std::memcpy(&object, instances.begin() + size_t(slot) * stride + 124u, sizeof(object));
                }
                item_objects.push_back(object);
                // Drawn by its own pass, its mesh is no part of what its record names.
                state.item_names.push_back({object, table_word != kCullNoSlot ? batch.primitive().get() : nullptr, 0u, table_word});
            }
        };
        // The instanced visuals, each once, whose items come after the plain ones: an item per
        // slot, its object id the visual's base plus the slot.
        struct InstancedVisual
        {
            const void* key;
            uint32_t slots;
            uint32_t object_base;
            uint32_t table_word;
            float displacement;
        };
        vector<InstancedVisual> instanced;
        for (const auto& batch : *batches) {
            InstanceCullInfo info{};
            if (!batch) {
                continue;
            }
            if (!batch->get_instance_cull(info)) {
                // Drawn by its own pass, but rays see it, by its clusters when it has them for
                // that (a blended batch): an item with its table for the plain objects' kept cut,
                // whose clusters' draws the culling lays out for its pass (kLodRaysOnly).
                // Only a mesh: an analytic shape (a glyph) keeps its own intersect.
                uint32_t ray_draw;
                uint32_t ray_kind;
                uint32_t ray_mesh;
                batch_ray_words(*batch, ctx, ray_draw, ray_kind, ray_mesh);
                if (plain_table_word != kCullNoSlot && ray_kind == kRayShapeMesh && batch->get_ray_cull(info)) {
                    note_tables(info);
                    add_entry(info);
                    state.own_clusters.push_back(batch.get());
                    add_items(*batch, info.instances_base, info.slot_count, info.table_word);
                    continue;
                }
                // Else an item without a table.
                if (plain_table_word != kCullNoSlot && batch->instance_stride() == 128u && batch->instance_count() != 0
                    && batch->instance_region_size() != 0) {
                    state.own_items.push_back(
                        {batch.get(), static_cast<uint32_t>(items.size() / kPlainItemWords), batch->instance_count()});
                    add_items(*batch, static_cast<uint32_t>(batch->instance_region_offset() / 128u), batch->instance_count(),
                              kCullNoSlot);
                }
                continue;
            }
            if (std::find(counted.begin(), counted.end(), info.key) == counted.end()) {
                counted.push_back(info.key);
                retest_records += uint64_t(info.slot_count) + info.chosen_capacity + info.cluster_capacity;
            }
            note_tables(info);
            if (info.instanced) {
                // Its clusters go to the one chosen list and are laid out by their entry's draw;
                // a mesh without clusters is drawn from its visible list by its count.
                if (info.cluster_count != 0) {
                    add_entry(info);
                } else if (std::find(state.count_words.begin(), state.count_words.end(), info.count_word)
                           == state.count_words.end()) {
                    state.count_words.push_back(info.count_word);
                }
                if (std::find_if(instanced.begin(), instanced.end(), [&](const InstancedVisual& v) { return v.key == info.key; })
                    == instanced.end()) {
                    instanced.push_back({info.key, info.slot_table_count, info.object_base, info.table_word, info.max_displacement});
                }
            } else if (info.cull_together) {
                add_entry(info);
                add_items(*batch, info.instances_base, info.slot_count, info.table_word);
            } else if (std::find(state.count_words.begin(), state.count_words.end(), info.count_word)
                       == state.count_words.end()) {
                state.count_words.push_back(info.count_word);
            }
        }
        // The instanced visuals' items, an item per slot after the plain items: instance_items_src
        // writes them whole each frame, with their objects and next words, from the visuals'
        // descriptors, so they are only counted here. The visuals keep their order, new ones
        // after, and each one's block of items is renamed as one.
        const uint32_t old_plain_items = state.instanced_first_item;
        const vector<std::pair<const void*, uint32_t>> old_instanced = std::move(state.instanced_slots);
        vector<std::pair<const void*, uint32_t>> instanced_slots;
        for (const auto& [key, slots] : old_instanced) {
            for (const InstancedVisual& v : instanced) {
                if (v.key == key) instanced_slots.push_back({v.key, v.slots});
            }
        }
        for (const InstancedVisual& v : instanced) {
            const bool known = std::find_if(instanced_slots.begin(), instanced_slots.end(),
                                            [&](const std::pair<const void*, uint32_t>& s) { return s.first == v.key; })
                            != instanced_slots.end();
            if (!known) instanced_slots.push_back({v.key, v.slots});
        }
        state.items_move = false;
        uint32_t instanced_items = 0;
        for (const InstancedVisual& v : instanced) {
            state.items_move = state.items_move || v.displacement > 0.f;
            instanced_items += v.slots;
        }
        state.instanced_slots = std::move(instanced_slots);
        state.instanced_first_item = static_cast<uint32_t>(items.size() / kPlainItemWords);
        state.instanced_items = instanced_items;
        // Each visual still here: its old first item, the slots that carry over, its new first.
        vector<uint32_t> blocks;
        {
            uint32_t old_first = old_plain_items;
            for (const auto& [key, old_slots] : old_instanced) {
                uint32_t new_first = state.instanced_first_item;
                for (const auto& [new_key, new_slots] : state.instanced_slots) {
                    if (new_key == key) {
                        blocks.push_back(old_first);
                        blocks.push_back(std::min(old_slots, new_slots));
                        blocks.push_back(new_first);
                        break;
                    }
                    new_first += new_slots;
                }
                old_first += old_slots;
            }
        }
        // Which of its object's items with that mesh each item is.
        {
            vector<uint32_t> order(state.item_names.size());
            for (uint32_t i = 0; i < order.size(); ++i) order[i] = i;
            const auto& names = state.item_names;
            std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
                if (names[a].object != names[b].object) return names[a].object < names[b].object;
                if (names[a].primitive != names[b].primitive) return names[a].primitive < names[b].primitive;
                return a < b;
            });
            for (size_t k = 0; k < order.size(); ++k) {
                const bool same = k > 0 && names[order[k]].object == names[order[k - 1]].object
                               && names[order[k]].primitive == names[order[k - 1]].primitive;
                state.item_names[order[k]].ordinal = same ? state.item_names[order[k - 1]].ordinal + 1u : 0u;
            }
        }

        // What each kept cut's records name in the old batches, named in the new: each visual's
        // tables, and the plain items with theirs. A cut whose names do not all carry over is made
        // again below.
        state.renames.clear();
        const auto find_tables = [](const vector<InstanceCullPass::BatchTables>& all, uint32_t word) {
            const InstanceCullPass::BatchTables* found = nullptr;
            for (const auto& t : all) {
                found = t.table_word == word ? &t : found;
            }
            return found;
        };
        const auto pair_tables = [](const InstanceCullPass::BatchTables& from, const InstanceCullPass::BatchTables& to,
                                    vector<std::pair<uint32_t, uint32_t>>& pairs) {
            if (from.first_entry.size() != to.first_entry.size() || from.entry_count != to.entry_count) return false;
            for (uint32_t m = 0; m < from.first_entry.size(); ++m) {
                pairs.push_back({from.table_word + m * kBatchTableWords, to.table_word + m * kBatchTableWords});
                for (uint32_t e = 0; e < from.entry_count[m]; ++e) {
                    pairs.push_back({from.first_entry[m] + e * kClusterEntryWords, to.first_entry[m] + e * kClusterEntryWords});
                }
            }
            return true;
        };
        const auto add_rename = [&](const void* key, vector<std::pair<uint32_t, uint32_t>>& pairs, vector<uint32_t> item_map,
                                    vector<uint32_t> blocks) {
            std::sort(pairs.begin(), pairs.end());
            InstanceCullPass::Rename rename;
            rename.key = key;
            for (const auto& [from, to] : pairs) {
                rename.pairs.push_back(from);
                rename.pairs.push_back(to);
            }
            rename.items = std::move(item_map);
            rename.blocks = std::move(blocks);
            state.renames.push_back(std::move(rename));
        };
        for (const auto& from : old_tables) {
            if (!from.key) continue;
            for (const auto& to : state.batch_tables) {
                vector<std::pair<uint32_t, uint32_t>> pairs;
                if (to.key == from.key && pair_tables(from, to, pairs)) {
                    add_rename(from.key, pairs, {}, {});
                    break;
                }
            }
        }
        // The plain items by name; the instanced visuals' items, while those are as they were, as
        // a block after the plain items, moved by however many more or fewer plain items there
        // are. Instanced visuals that changed make the cut again.
        if (!old_items.empty() || !old_instanced.empty()) {
            // The new items by object, mesh and which of those, to look the old ones up in.
            vector<uint32_t> by_name(state.item_names.size());
            for (uint32_t i = 0; i < by_name.size(); ++i) by_name[i] = i;
            const auto& names = state.item_names;
            const auto less = [](const InstanceCullPass::ItemName& a, const InstanceCullPass::ItemName& b) {
                if (a.object != b.object) return a.object < b.object;
                if (a.primitive != b.primitive) return a.primitive < b.primitive;
                return a.ordinal < b.ordinal;
            };
            std::sort(by_name.begin(), by_name.end(), [&](uint32_t a, uint32_t b) { return less(names[a], names[b]); });
            // What carries over is named again; what does not (an item gone, a table whose entries
            // changed) is left out, and the partitions whose records name it choose again
            // (instance_cut_stale_src).
            vector<uint32_t> item_map(old_items.size(), kCullNoSlot);
            vector<std::pair<uint32_t, uint32_t>> table_pairs;
            vector<uint32_t> unpaired;  ///< Old tables that went to more than one new table.
            for (uint32_t i = 0; i < old_items.size(); ++i) {
                const auto& name = old_items[i];
                const auto* at = std::lower_bound(by_name.begin(), by_name.end(), name,
                                                  [&](uint32_t j, const InstanceCullPass::ItemName& n) { return less(names[j], n); });
                if (name.object == kCullNoSlot || at == by_name.end() || less(name, names[*at])) continue;
                item_map[i] = *at;
                if (name.table_word == kCullNoSlot) continue;
                const uint32_t to = names[*at].table_word;
                const auto* known = std::find_if(table_pairs.begin(), table_pairs.end(),
                                                 [&](const std::pair<uint32_t, uint32_t>& p) { return p.first == name.table_word; });
                if (known == table_pairs.end()) {
                    table_pairs.push_back({name.table_word, to});
                } else if (known->second != to) {
                    unpaired.push_back(name.table_word);
                }
            }
            vector<std::pair<uint32_t, uint32_t>> pairs;
            for (const auto& [from_word, to_word] : table_pairs) {
                if (std::find(unpaired.begin(), unpaired.end(), from_word) != unpaired.end()) continue;
                const auto* from = find_tables(old_tables, from_word);
                const auto* to = find_tables(state.batch_tables, to_word);
                if (from && to) pair_tables(*from, *to, pairs);
            }
            // The instanced visuals' tables, which the block's items name.
            for (const auto& [key, slots] : state.instanced_slots) {
                for (const auto& from : old_tables) {
                    if (from.key != key) continue;
                    const auto* to = std::find_if(state.batch_tables.begin(), state.batch_tables.end(),
                                                  [&](const InstanceCullPass::BatchTables& t) { return t.key == key; });
                    if (to != state.batch_tables.end()) pair_tables(from, *to, pairs);
                }
            }
            add_rename(&kPlainCutKey, pairs, std::move(item_map), std::move(blocks));
        }

        const uint32_t plain_items = static_cast<uint32_t>(items.size() / kPlainItemWords);
        state.together_items = plain_items + state.instanced_items;
        state.together_entries = static_cast<uint32_t>(entries.size());
        state.together_chosen = static_cast<uint32_t>(chosen);
        state.together = {};
        // Which plain items each object has, by the slot of its id: the first, then each one's
        // next. An instanced object is found through its visual's descriptor instead.
        uint32_t object_slots = 0;
        for (uint32_t object : item_objects) {
            if (object != kCullNoSlot) {
                object_slots = std::max(object_slots, (object & kObjectSlotMask) + 1u);
            }
        }
        vector<uint32_t> heads(object_slots, kCullNoSlot);
        vector<uint32_t> nexts(item_objects.size(), kCullNoSlot);
        for (uint32_t item = static_cast<uint32_t>(item_objects.size()); item-- > 0;) {
            const uint32_t object = item_objects[item];
            if (object != kCullNoSlot) {
                nexts[item] = heads[object & kObjectSlotMask];
                heads[object & kObjectSlotMask] = item;
            }
        }
        state.together_object_slots = object_slots;
        if (state.together_items != 0) {
            const uint64_t list_words = kCullChosenHeaderWords + chosen * kCullChosenRecordWords;
            const uint64_t all = state.together_items;
            // Entries, items, their objects and next words, the heads, then the item records,
            // written every frame. The instanced visuals' parts are written by instance_items_src.
            const uint64_t words = list_words + entries.size() + all * (kPlainItemWords + 3u) + heads.size();
            state.together = arena->alloc(words * sizeof(uint32_t));
            if (state.together.valid()) {
                const uint64_t entries_at = state.together.offset() + list_words * sizeof(uint32_t);
                const uint64_t items_at = entries_at + entries.size() * sizeof(uint32_t);
                const uint64_t objects_at = items_at + all * kPlainItemWords * sizeof(uint32_t);
                const uint64_t nexts_at = objects_at + all * sizeof(uint32_t);
                const uint64_t heads_at = nexts_at + all * sizeof(uint32_t);
                arena->write_at(entries_at, entries.data(), entries.size() * sizeof(uint32_t));
                arena->write_at(items_at, items.data(), items.size() * sizeof(uint32_t));
                arena->write_at(objects_at, item_objects.data(), item_objects.size() * sizeof(uint32_t));
                arena->write_at(nexts_at, nexts.data(), nexts.size() * sizeof(uint32_t));
                arena->write_at(heads_at, heads.data(), heads.size() * sizeof(uint32_t));
            } else {
                state.together_items = 0;
                state.together_entries = 0;
            }
        }
        state.retest_capacity = static_cast<uint32_t>(std::min<uint64_t>(retest_records, kCullRetestMaxRecords));
        state.retest = arena->alloc((uint64_t(kCullRetestHeaderWords) + uint64_t(state.retest_capacity) * kCullRetestRecordWords)
                                    * sizeof(uint32_t));
        if (!state.retest.valid()) {
            state.retest_capacity = 0;
        }
    }
    // Meshes whose ray data has come since their items were made.
    if (!state.pending_meshes.empty() && state.together.valid()) {
        const uint64_t items_byte = state.together.offset()
            + (uint64_t(kCullChosenHeaderWords) + uint64_t(state.together_chosen) * kCullChosenRecordWords
               + state.together_entries) * sizeof(uint32_t);
        for (size_t i = 0; i < state.pending_meshes.size();) {
            const auto& pending = state.pending_meshes[i];
            auto* primitive = interface_cast<IMeshPrimitiveInternal>(pending.primitive.get());
            const uint32_t mesh = primitive ? primitive->ensure_rt_data(*ctx.resources) : kInvalidMeshStaticBase;
            if (mesh == kInvalidMeshStaticBase && primitive) {
                ++i;
                continue;
            }
            for (uint32_t k = 0; k < pending.count; ++k) {
                arena->update_at(items_byte + (uint64_t(pending.first_item + k) * kPlainItemWords + kPlainItemMesh) * sizeof(uint32_t),
                                 &mesh, sizeof(mesh));
            }
            state.ray_data_arrived.push_back(pending.bounds);
            state.pending_meshes.erase(state.pending_meshes.begin() + static_cast<ptrdiff_t>(i));
        }
    }
    // VELK_MESH_ARRIVED_FRAMES=N (debug): each arrival's box is listed again on the N frames after
    // it, to tell when what rays walk has the mesh.
    if (const char* repeat = std::getenv("VELK_MESH_ARRIVED_FRAMES")) {
        const long frames = std::strtol(repeat, nullptr, 10);
        // This frame's own arrivals, before the earlier ones listed again join them.
        const size_t fresh = state.ray_data_arrived.size();
        vector<InstanceCullPass::RepeatedArrival> still;
        for (auto& again : state.repeated_arrivals) {
            state.ray_data_arrived.push_back(again.bounds);
            if (--again.frames > 0) still.push_back(again);
        }
        state.repeated_arrivals = std::move(still);
        for (size_t k = 0; frames > 0 && k < fresh; ++k) {
            state.repeated_arrivals.push_back({state.ray_data_arrived[k], static_cast<int>(frames)});
        }
    }
    // The instanced visuals' descriptors, which instance_items_src reads to write their items:
    // made each frame from their batches, since a slot table moves as its visual grows and a
    // mesh's ray data can come late, and written when they change.
    {
        VELK_PERF_SCOPE("instance_cull.descriptors");
        vector<uint32_t> descriptors;
        uint32_t first = state.instanced_first_item;
        for (const auto& [key, slots] : state.instanced_slots) {
            const size_t header = descriptors.size();
            descriptors.resize(header + kItemDescriptorHeaderWords, 0u);
            descriptors[header + kItemDescriptorFirst] = first;
            descriptors[header + kItemDescriptorSlots] = slots;
            descriptors[header + kItemDescriptorRest] = kCullNoSlot;
            uint32_t meshes = 0;
            for (const auto& batch : *batches) {
                InstanceCullInfo info{};
                if (!batch || !batch->get_instance_cull(info) || !info.instanced || info.key != key) {
                    continue;
                }
                descriptors[header + kItemDescriptorInstances] = info.instances_base;
                descriptors[header + kItemDescriptorSlotTable] = info.slot_table_count >= slots ? info.slot_table_word : 0u;
                descriptors[header + kItemDescriptorTable] = info.table_word;
                std::memcpy(&descriptors[header + kItemDescriptorMotion], &info.max_displacement, sizeof(uint32_t));
                descriptors[header + kItemDescriptorObjectBase] = info.object_base != 0u ? info.object_base : kCullNoSlot;
                descriptors[header + kItemDescriptorRest] = info.rest_word;
                if (info.mesh_index >= meshes) {
                    descriptors.resize(header + kItemDescriptorHeaderWords + size_t(info.mesh_index + 1u) * kItemMeshWords, 0u);
                    for (uint32_t m = meshes; m <= info.mesh_index; ++m) {
                        uint32_t* words = descriptors.data() + header + kItemDescriptorHeaderWords + size_t(m) * kItemMeshWords;
                        words[kItemMeshDraw] = kCullNoSlot;
                        words[kItemMeshKind] = kRayShapeMesh;
                        words[kItemMeshMesh] = kInvalidMeshStaticBase;
                    }
                    meshes = info.mesh_index + 1u;
                }
                uint32_t* words = descriptors.data() + header + kItemDescriptorHeaderWords + size_t(info.mesh_index) * kItemMeshWords;
                batch_ray_words(*batch, ctx, words[kItemMeshDraw], words[kItemMeshKind], words[kItemMeshMesh]);
            }
            descriptors[header + kItemDescriptorMeshes] = meshes;
            first += slots;
        }
        if (descriptors != state.item_descriptors) {
            const uint64_t bytes = descriptors.size() * sizeof(uint32_t);
            const bool fresh = !state.item_descriptor_region.valid() || state.item_descriptor_region.size() < bytes;
            if (fresh && bytes != 0) {
                state.item_descriptor_region = arena->alloc(bytes * 2u);
                record = true;
            }
            if (state.item_descriptor_region.valid() && bytes != 0) {
                if (fresh) {
                    arena->write_at(state.item_descriptor_region.offset(), descriptors.data(), bytes);
                } else {
                    arena->update_at(state.item_descriptor_region.offset(), descriptors.data(), bytes);
                }
            }
            record = record || state.item_descriptor_count != state.instanced_slots.size();
            state.item_descriptor_count = static_cast<uint32_t>(state.instanced_slots.size());
            state.item_descriptors = std::move(descriptors);
        }
    }

    if (state.count_words.empty() && state.together_items == 0) {
        return;
    }

    // The BVH replaces the scene's table when it fills up.
    uint64_t partition_tables = 0;
    partition_tables = partition_tables * 31u + plain_table_word;
    partition_tables = partition_tables * 31u + plain_count;
    // The scene's objects, plain and instanced, get a kept cut when the scene has partitions.
    const bool plain_cut = plain_table_word != kCullNoSlot && plain_count != 0 && state.together_items != 0;
    const bool tables_changed = partition_tables != state.partition_tables;
    record = record || tables_changed;
    state.partition_tables = partition_tables;

    // Whether a cut's pool was too small lately: every frame for kCutYoungFrames after it is made
    // and while partitions ask for pages they do not get, else now and then, reading the arena
    // being slow. Until it grows, partitions that find no free pages keep their old records.
    constexpr uint64_t kCutCheckFrames = 16;
    constexpr uint64_t kCutYoungFrames = 32;
    if (!state.cuts.empty()) {
        const bool now_and_then = ctx.present_counter >= state.cut_check_frame + kCutCheckFrames;
        if (now_and_then) {
            state.cut_check_frame = ctx.present_counter;
        }
        for (auto& cut : state.cuts) {
            if (!now_and_then && !cut.short_pages && ctx.present_counter >= cut.made_frame + kCutYoungFrames) {
                continue;
            }
            uint32_t short_pages = 0;
            arena->read_at(cut.region.offset() + uint64_t(kCutShortPages) * sizeof(uint32_t), &short_pages, sizeof(short_pages));
            cut.short_pages = short_pages != 0;
            uint32_t wanted_pages = 0;
            arena->read_at(cut.region.offset() + uint64_t(kCutPagesWanted) * sizeof(uint32_t), &wanted_pages, sizeof(wanted_pages));
            const uint32_t wanted = wanted_pages * kCutPageRecords;
            if (wanted > cut.capacity) {
                state.cut_growth.push_back({cut.key, wanted});
            }
        }
    }

    // The scene's partitions get a kept cut for this view, every partition choosing on its first
    // frame. It is made again when the partitions may have been laid out again, so that none
    // keeps records meant for another, or when its pool needs room; else it carries over.
    // (`dirty` also follows the camera, so it alone says nothing about partitions.)
    bool quads_made = false;
    if (batches_changed || tables_changed || !state.cut_growth.empty()) {
        record = true;
        // What gets a cut: the scene's objects, by their items, whose indices change with the
        // batches.
        struct Wants
        {
            const void* key;
            uint32_t partitions;
            uint32_t members;  ///< Objects, which its partitions' chunks hold.
            bool by_item;
        };
        vector<Wants> wants;
        if (plain_cut) {
            wants.push_back({&kPlainCutKey, plain_count, state.together_items, true});
        }
        vector<InstanceCullPass::Cut> kept;
        vector<const void*> renamed_keys;  ///< Cuts kept across batches made again.
        for (const Wants& info : wants) {
            uint32_t wanted = 0;
            for (const auto& [key, records] : state.cut_growth) {
                wanted = key == info.key ? std::max(wanted, records) : wanted;
            }
            auto old = std::find_if(state.cuts.begin(), state.cuts.end(),
                                    [&](const InstanceCullPass::Cut& c) { return c.key == info.key; });
            // Batches made again keep a cut whose records can all be named in the new ones.
            const bool named = !batches_changed
                            || std::find_if(state.renames.begin(), state.renames.end(),
                                            [&](const InstanceCullPass::Rename& r) { return r.key == info.key; })
                                   != state.renames.end();
            if (!tables_changed && wanted == 0 && named && old != state.cuts.end() && old->partitions == info.partitions) {
                kept.push_back(std::move(*old));
                if (batches_changed) {
                    renamed_keys.push_back(info.key);
                }
                continue;
            }
            // Made again from nothing: every record chooses again and its light starts over.
            if (old != state.cuts.end()) {
                VELK_LOG(I, "kept cut made again:%s%s%s%s", tables_changed ? " tables changed" : "",
                         wanted != 0 ? " out of room" : "", !named ? " its batches' words did not carry over" : "",
                         old->partitions != info.partitions ? " partitions changed" : "");
            }
            InstanceCullPass::Cut cut;
            cut.key = info.key;
            cut.partitions = info.partitions;
            cut.made_frame = ctx.present_counter;
            // The pool: whole pages, room for the records kept, and for the new and the old records
            // of the partitions choosing again at once, with a page a partition for the part-filled
            // last pages of both.
            const uint32_t capacity = std::max({info.members * 2u + 4096u + info.partitions * kCutPageRecords, wanted + wanted / 2u,
                                                old != state.cuts.end() ? old->capacity : 0u});
            const uint32_t pages = (capacity + kCutPageRecords - 1u) / kCutPageRecords;
            cut.capacity = pages * kCutPageRecords;
            cut.node_capacity = pages * kCutPageNodes;
            // Every partition's chunks at most: each one's members, and a part-filled chunk each.
            const uint32_t chunks = (info.members + kCullChunkSlots - 1u) / kCullChunkSlots + info.partitions;
            const uint32_t choose_word = kCutHeaderWords;
            const uint32_t counts_word = choose_word + chunks * kCullChunkListWords;
            const uint32_t state_word = counts_word + chunks;
            // The pages' headers, the free stack and the page marks, then the two page tables.
            const uint32_t headers_word = state_word + info.partitions * kCutPartitionWords;
            const uint32_t stack_word = headers_word + pages * kCutPageWords;
            const uint32_t page_marks_word = stack_word + pages;
            const uint32_t tables_word = page_marks_word + pages / 32u + 1u;
            // The pool's records and ray list entries; its tree nodes come last.
            const uint32_t record_pool = tables_word + pages * 2u;
            const uint32_t ray_pool = record_pool + cut.capacity * kCutRecordWords;
            // The takeover table: two entries a record (by what it is, and by the group it was made
            // from), at least two slots each, so that lookups stay short.
            uint32_t takeover_slots = 1;
            while (takeover_slots < cut.capacity * 4u) takeover_slots <<= 1;
            const uint32_t takeover_word = ray_pool + cut.capacity * kCutRayWords;
            // The ray marks, a bit a record of the pool.
            const uint32_t marks_word = takeover_word + takeover_slots * kCutTakeoverWords;
            // Which records rays took, a bit a record of the pool, as each tree for rays listed them.
            const uint32_t in_rays_word = marks_word + cut.capacity / 32u + 1u;
            // The runs the drawing walks, two words each.
            const uint32_t visible_word = in_rays_word + cut.capacity / 32u + 1u;
            // The carry list (VELK_CARRY_LIST), an entry for each place at most.
            const uint32_t carry_word = visible_word + cut_visible_runs(cut.capacity, info.partitions) * 2u;
            // The sort of its ray lists past kRaySortMax, when its pool holds that many records.
            const bool has_large = cut_has_large_lists(cut.capacity);
            const uint32_t large_room = has_large ? cut_large_room(cut.capacity) : 0u;
            const uint32_t large_word = carry_word + kCarryListEntries + cut.capacity * kCarryWords;
            // The tree nodes last, kCutWideWords a slot from a word the slot size divides, so that
            // a node takes as few cache lines as it can.
            const uint32_t node_area = large_word + (has_large ? cut_large_words(info.partitions, large_room) : 0u);
            const size_t words = size_t(node_area) + kCutWideWords - 1u + size_t(cut.node_capacity) * kCutWideWords;
            cut.region = arena->alloc(words * sizeof(uint32_t));
            if (!cut.region.valid()) {
                VELK_LOG(E, "instance culling: no room for a kept cut of %u records", cut.capacity);
                continue;
            }
            const auto base = static_cast<uint32_t>(cut.region.offset() / sizeof(uint32_t));
            const uint32_t node_pool = (base + node_area + kCutWideWords - 1u) / kCutWideWords * kCutWideWords - base;
            vector<uint32_t> initial;
            initial.resize(tables_word, 0u);
            for (uint32_t args : {kCutChooseGroups, kCutDrawGroups, kCutVisibleGroups}) {
                initial[args + 1u] = 1u;
                initial[args + 2u] = 1u;
            }
            initial[kCutPages] = pages;
            initial[kCutFreePages] = pages;
            initial[kCutCapacity] = cut.capacity;
            initial[kCutRecordPool] = base + record_pool;
            initial[kCutRayPool] = base + ray_pool;
            initial[kCutNodePool] = base + node_pool;
            initial[kCutPageHeaders] = base + headers_word;
            initial[kCutStackWord] = base + stack_word;
            initial[kCutPageMarks] = base + page_marks_word;
            initial[kCutTables] = base + tables_word;
            initial[kCutTables + 1u] = base + tables_word + pages;
            initial[kCutPartitions] = info.partitions;
            initial[kCutChooseWord] = base + choose_word;
            initial[kCutStatesWord] = base + state_word;
            initial[kCutChunkCountsWord] = base + counts_word;
            initial[kCutTakeoverWord] = base + takeover_word;
            initial[kCutTakeoverSlots] = takeover_slots;
            initial[kCutRayMarksWord] = base + marks_word;
            initial[kCutInRaysWord] = base + in_rays_word;
            initial[kCutVisibleWord] = base + visible_word;
            initial[kCutLargeWord] = has_large ? base + large_word : kCullNoSlot;
            initial[kCutCarryWord] = base + carry_word;
            cut.large_word = has_large ? base + large_word : kCullNoSlot;
            cut.record_pool = base + record_pool;
            cut.carry_word = base + carry_word;
            // Every page free, the lowest taken first; the marks clear.
            for (uint32_t p = 0; p < pages; ++p) {
                initial[headers_word + p * kCutPageWords + kCutPageOwner] = kCullNoSlot;
                initial[stack_word + p] = pages - 1u - p;
            }
            // Chosen from nowhere, and from a table entry no partition has: all choose.
            constexpr float kFar = 1e30f;
            uint32_t far_bits;
            std::memcpy(&far_bits, &kFar, sizeof(far_bits));
            for (uint32_t p = 0; p < info.partitions; ++p) {
                uint32_t* partition = initial.data() + state_word + p * kCutPartitionWords;
                partition[kPartFrom] = partition[kPartFrom + 1u] = partition[kPartFrom + 2u] = far_bits;
                partition[kPartChunkFirst] = kCullNoSlot;
            }
            arena->write_at(cut.region.offset(), initial.data(), initial.size() * sizeof(uint32_t));
            // The long lists' sort: nothing queued, its room, and its dispatches' other group counts.
            if (has_large) {
                uint32_t large[kCutLargeHeaderWords] = {};
                large[kCutLargeCap] = large_room;
                for (uint32_t args : {kCutLargeListGroups, kCutLargeBlockGroups}) {
                    large[args + 1u] = 1u;
                    large[args + 2u] = 1u;
                }
                arena->write_at(cut.region.offset() + uint64_t(large_word) * sizeof(uint32_t), large, sizeof(large));
            }
            // The carry list empty, its dispatch one group high and deep.
            {
                uint32_t carry[kCarryListEntries] = {};
                carry[kCarryListGroups + 1u] = 1u;
                carry[kCarryListGroups + 2u] = 1u;
                arena->write_at(cut.region.offset() + uint64_t(carry_word) * sizeof(uint32_t), carry, sizeof(carry));
            }
            // The takeover table starts empty: no slot of frame 0, which the begin pass leaves at once.
            vector<uint32_t> empty_table(size_t(takeover_slots) * kCutTakeoverWords, 0u);
            arena->write_at(cut.region.offset() + uint64_t(takeover_word) * sizeof(uint32_t), empty_table.data(),
                            empty_table.size() * sizeof(uint32_t));
            kept.push_back(std::move(cut));
            // The total of the counts is not comparable with the last one any more.
            state.cut_log_frame = ctx.present_counter;
            state.cut_moves_known = false;
        }
        state.cuts = std::move(kept);
        state.cut_growth.clear();

        // The kept cuts' records named in the new batches, by the recording, this frame only.
        vector<InstanceCullPass::Rename> renames;
        uint64_t rename_words = 0;
        for (auto& rename : state.renames) {
            if (std::find(renamed_keys.begin(), renamed_keys.end(), rename.key) != renamed_keys.end()) {
                rename_words += rename.pairs.size() + rename.items.size() + rename.blocks.size();
                renames.push_back(std::move(rename));
            }
        }
        state.renames = std::move(renames);
        state.rename_words = rename_words != 0 ? arena->alloc(rename_words * sizeof(uint32_t)) : ArenaRegion{};
        if (!state.rename_words.valid()) {
            state.renames.clear();
        }
        uint64_t at = state.rename_words.valid() ? state.rename_words.offset() / sizeof(uint32_t) : 0u;
        for (auto& rename : state.renames) {
            rename.pairs_word = static_cast<uint32_t>(at);
            arena->write_at(at * sizeof(uint32_t), rename.pairs.data(), rename.pairs.size() * sizeof(uint32_t));
            at += rename.pairs.size();
            rename.items_word = static_cast<uint32_t>(at);
            arena->write_at(at * sizeof(uint32_t), rename.items.data(), rename.items.size() * sizeof(uint32_t));
            at += rename.items.size();
            rename.blocks_word = static_cast<uint32_t>(at);
            arena->write_at(at * sizeof(uint32_t), rename.blocks.data(), rename.blocks.size() * sizeof(uint32_t));
            at += rename.blocks.size();
        }
        state.renamed = !state.renames.empty();

        // The view's quad list: room for a quad per member of every kept cut, instances and
        // plain objects alike, which no set of quads that each stand for members of their own
        // can pass, and one per partition, whose chunks may be part filled.
        uint32_t quads = 0;
        for (const Wants& info : wants) {
            quads += info.members + info.partitions;
        }
        if (quads != state.quad_capacity) {
            state.quad_capacity = 0;
            // A quad's word, and after them all each one's record.
            state.quads = quads != 0 ? arena->alloc((uint64_t(kQuadListHeaderWords) + uint64_t(quads) * 2u) * sizeof(uint32_t))
                                     : ArenaRegion{};
            if (state.quads.valid()) {
                uint32_t header[kQuadListHeaderWords] = {};
                header[kQuadListVertices] = 4u;
                header[kQuadListDrawCount] = 1u;
                header[kQuadListDraw] = kCullNoSlot;
                arena->write_at(state.quads.offset(), header, sizeof(header));
                state.quad_capacity = quads;
            }
            quads_made = true;
        }
    }
    // The batches whose draw record words publish_draw_links writes: those of the batch set, and
    // those that left it and still exist, whose words it clears. A batch that no longer exists
    // took its cluster entries with it.
    if (batches_changed) {
        const auto by_batch = [](const InstanceCullPass::DrawLink& a, const InstanceCullPass::DrawLink& b) {
            return std::less<const IBatch*>()(a.batch, b.batch);
        };
        vector<InstanceCullPass::DrawLink> links;
        links.reserve(batches->size());
        vector<uint8_t> carried(state.draw_links.size(), 0u);
        for (const auto& batch : *batches) {
            if (!batch) continue;
            InstanceCullPass::DrawLink link;
            link.batch = batch.get();
            link.alive = batch;
            const auto old = std::lower_bound(state.draw_links.begin(), state.draw_links.end(), link, by_batch);
            if (old != state.draw_links.end() && old->batch == batch.get() && old->alive.lock() == batch) {
                link.record = old->record;
                link.entry_word = old->entry_word;
                carried[size_t(old - state.draw_links.begin())] = 1u;
            }
            links.push_back(std::move(link));
        }
        for (size_t i = 0; i < state.draw_links.size(); ++i) {
            if (!carried[i] && state.draw_links[i].alive.lock()) {
                state.draw_links[i].in_set = false;
                links.push_back(std::move(state.draw_links[i]));
            }
        }
        std::sort(links.begin(), links.end(), by_batch);
        // A batch listed twice keeps one link.
        links.erase(std::unique(links.begin(), links.end(),
                                [](const InstanceCullPass::DrawLink& a, const InstanceCullPass::DrawLink& b) { return a.batch == b.batch; }),
                    links.end());
        state.draw_links = std::move(links);
    }
    // Made again, an entry or the quad list may hold none of the words last written to it.
    state.draw_links_reset = state.draw_links_reset || batches_changed || quads_made;
    const auto cut_word = [&](const void* key) {
        for (const auto& c : state.cuts) {
            if (c.key == key) {
                return static_cast<uint32_t>(c.region.offset() / sizeof(uint32_t));
            }
        }
        return kCullNoSlot;
    };

    // How often partitions chose again lately, now and then.
    constexpr uint64_t kCutLogFrames = 120;
    if (!state.cuts.empty() && ctx.present_counter >= state.cut_log_frame + kCutLogFrames) {
        uint32_t moves = 0;
        uint32_t kept = 0;
        uint32_t partitions = 0;
        uint32_t records = 0;
        uint32_t for_rays = 0;
        uint32_t pages = 0;
        uint32_t pages_used = 0;
        uint32_t built[6] = {};
        for (const auto& c : state.cuts) {
            uint32_t header[kCutHeaderWords] = {};
            arena->read_at(c.region.offset(), header, sizeof(header));
            moves += header[kCutChoseAgain];
            kept += header[kCutKeptAgain];
            for (uint32_t k = 0; k < 6u; ++k) built[k] += header[kCutShortBuilt + k];
            partitions += c.partitions;
            const uint32_t light = header[kCutLastForRaysRecords];
            for_rays += light;
            pages += header[kCutPages];
            pages_used += header[kCutPages] - std::min(header[kCutFreePages], header[kCutPages]);
            vector<uint32_t> states(size_t(c.partitions) * kCutPartitionWords);
            arena->read_at(uint64_t(header[kCutStatesWord]) * sizeof(uint32_t), states.data(), states.size() * sizeof(uint32_t));
            for (uint32_t p = 0; p < c.partitions; ++p) records += states[size_t(p) * kCutPartitionWords + kPartCount];
        }
        const auto frames = static_cast<double>(ctx.present_counter - state.cut_log_frame);
        if (state.cut_moves_known) {
            VELK_LOG(I, "kept cut: %u records on %u of %u pages, %u for rays only; partitions choosing again: %.1f a frame, "
                        "%.1f of them choosing what they had and keeping it; of %u table entries",
                     records, pages_used, pages, for_rays, static_cast<double>(moves - state.cut_moves) / frames,
                     static_cast<double>(kept - state.cut_kept) / frames, partitions);
            // Trees for rays built again, a frame, and their records, by who built them.
            double per[6];
            for (uint32_t k = 0; k < 6u; ++k) per[k] = static_cast<double>(built[k] - state.cut_built[k]) / frames;
            VELK_LOG(I, "trees for rays built again a frame, and the records they were chosen from: %.1f by their own "
                        "group sorting up to %u entries in its memory (%.0f records), %.1f by their own group sorting "
                        "more in its pages (%.0f), %.1f by the queue of long lists (%.0f)",
                     per[0], kRaySortMax, per[1], per[2], per[3], per[4], per[5]);
            if (state.quads.valid()) {
                uint32_t quads = 0;
                uint32_t in_cut = 0;
                arena->read_at(state.quads.offset() + kQuadListCount * sizeof(uint32_t), &quads, sizeof(quads));
                arena->read_at(state.quads.offset() + kQuadListInCuts * sizeof(uint32_t), &in_cut, sizeof(in_cut));
                VELK_LOG(I, "quads %u in cut, %u in view", in_cut, quads);
            }
        }
        state.cut_moves = moves;
        state.cut_kept = kept;
        for (uint32_t k = 0; k < 6u; ++k) state.cut_built[k] = built[k];
        state.cut_moves_known = true;
        state.cut_log_frame = ctx.present_counter;
    }

    // The debug arena, which holds the GPU check and the trace, taken only while either is asked for.
    auto debug = gpu_check_from_env() || state.trace_x != kTraceNone
        ? ctx.resources->shared_arena(IRenderBackend::kGlobalDebug, "debug", sizeof(uint32_t))
        : IGpuArena::Ptr{};

    // The GPU check, while VELK_GPU_CHECK=1: made at once, before anything is recorded with its
    // word; read every frame, so that a value out of range is logged before what it leads to,
    // and its live texture slots written every frame. One line: the first logged at once, later
    // ones at most every 60 frames, then the counts cleared.
    if (gpu_check_from_env() && debug) {
        if (!state.check.valid()) {
            state.check = debug->alloc(size_t(kGpuCheckWords) * sizeof(uint32_t));
            if (state.check.valid()) {
                const uint32_t none[kGpuCheckWords] = {};
                debug->update_at(state.check.offset(), none, sizeof(none));
                VELK_LOG(I, "GPU check on, at word %u", instance_check_word(state));
            }
        } else {
            uint32_t note[kGpuCheckLive] = {};
            debug->read_at(state.check.offset(), note, sizeof(note));
            if (note[0] != 0u && (state.check_log_frame == 0 || ctx.present_counter >= state.check_log_frame + 60u)) {
                static constexpr const char* kSites[] = {
                    "?", "cluster entry past the culling arena", "cluster past its entry's clusters",
                    "instance past the instance arena", "cluster's chosen count past its entry's room",
                    "cluster's count or cursor word past the culling arena", "list position past the culling arena",
                    "?", "?", "?", "vertex: draw record past the draw data", "vertex: cluster list word past the culling arena",
                    "vertex: cluster record past the culling arena", "vertex: vertex index past its cluster's vertices",
                    "vertex: vertex words past the mesh words", "vertex: visible list word past the culling arena",
                    "vertex: instance past the instance arena", "vertex: second uv or colour word past the mesh words",
                    "vertex: quad past the culling arena", "vertex: out of its cluster's sphere or not finite (dropped)",
                    "fragment: draw record past the draw data",
                    "fragment: material record past the material arena", "fragment: texture id past the bindless slots",
                    "fragment: texture slot holds no texture", "cluster command's indices past the mesh words",
                    "cluster command past the culling arena", "CPU: indexed draw's indices past its index buffer",
                    "CPU: draw arguments in per-frame staging, replayed by a recorded pass",
                    "cluster's triangles past the most a cluster has (not drawn)",
                    "entry's cluster table past the culling arena (not drawn)"};
                const uint32_t site = note[1];
                const uint32_t sites = static_cast<uint32_t>(sizeof(kSites) / sizeof(kSites[0]));
                char by_site[256] = {};
                size_t used = 0;
                for (uint32_t s = 0; s < kGpuCheckSites && used + 24 < sizeof(by_site); ++s) {
                    const uint32_t n = note[kGpuCheckSiteCounts + s];
                    if (n != 0u) used += static_cast<size_t>(std::snprintf(by_site + used, sizeof(by_site) - used, " %u:%u", s, n));
                }
                VELK_LOG(W, "GPU check, frame %llu: %u out of range since the last log; the first: %s (site %u), %u not "
                            "below %u, then %u, %u; by site:%s",
                         static_cast<unsigned long long>(ctx.present_counter), note[0], site < sites ? kSites[site] : "?",
                         site, note[2], note[3], note[4], note[5], by_site);
                const uint32_t none[kGpuCheckLive] = {};
                debug->update_at(state.check.offset(), none, sizeof(none));
                state.check_log_frame = ctx.present_counter;
            }
        }
        if (state.check.valid()) {
            uint32_t live[kGpuCheckLiveSlots / 32] = {};
            ctx.backend->get_bindless_live(live, kGpuCheckLiveSlots / 32);
            debug->update_at(state.check.offset() + uint64_t(kGpuCheckLive) * sizeof(uint32_t), live, sizeof(live));
        }
    }

    // The trace of one pixel, while the path asks for one: made at once, in the debug arena; its
    // notes logged every 60 frames, summed by what they say, then cleared.
    if (state.trace_x != kTraceNone && debug) {
        if (!state.trace.valid()) {
            state.trace = debug->alloc((size_t(kTraceHeaderWords) + size_t(kTraceCapacity) * kTraceNoteWords) * sizeof(uint32_t));
            if (state.trace.valid()) {
                const uint32_t header[kTraceHeaderWords] = {state.trace_x, state.trace_y, 0u, kTraceCapacity, state.trace_entry, 0u};
                debug->update_at(state.trace.offset(), header, sizeof(header));
                state.trace_log_frame = ctx.present_counter;
            }
        } else if (ctx.present_counter >= state.trace_log_frame + 60u) {
            state.trace_log_frame = ctx.present_counter;
            uint32_t count = 0;
            debug->read_at(state.trace.offset() + 2u * sizeof(uint32_t), &count, sizeof(count));
            const uint32_t made = count;
            count = std::min(count, kTraceCapacity);
            vector<uint32_t> notes(size_t(count) * kTraceNoteWords);
            if (count != 0) {
                debug->read_at(state.trace.offset() + kTraceHeaderWords * sizeof(uint32_t), notes.data(),
                               notes.size() * sizeof(uint32_t));
            }
            const uint32_t none = 0;
            debug->update_at(state.trace.offset() + 2u * sizeof(uint32_t), &none, sizeof(none));
            // Summed by what came of what: stage and outcome, then entry and cluster, or partition.
            struct Sum
            {
                uint32_t what, a, b, c, n;
            };
            vector<Sum> sums;
            for (uint32_t i = 0; i < count; ++i) {
                const uint32_t* n = notes.data() + size_t(i) * kTraceNoteWords;
                auto it = std::find_if(sums.begin(), sums.end(),
                                       [&](const Sum& s) { return s.what == n[0] && s.a == n[1] && s.b == n[2] && s.c == n[3]; });
                if (it == sums.end()) {
                    sums.push_back({n[0], n[1], n[2], n[3], 1u});
                } else {
                    ++it->n;
                }
            }
            std::sort(sums.begin(), sums.end(), [](const Sum& l, const Sum& r) {
                return l.what != r.what ? (l.what & 255u) < (r.what & 255u) || ((l.what & 255u) == (r.what & 255u) && l.what < r.what)
                                        : l.a != r.a ? l.a < r.a : l.b < r.b;
            });
            VELK_LOG(I, "trace at pixel %u,%u: %u notes since the last log%s", state.trace_x, state.trace_y, made,
                     made > kTraceCapacity ? " (only the first kept)" : "");
            static constexpr const char* kChoose[] = {"chosen", "LEFT OUT past its count"};
            static constexpr const char* kPartition[] = {"listed", "OUTSIDE the view", "runs PAST THE ROOM"};
            static constexpr const char* kDraw[] = {"chosen", "OUTSIDE the view", "held back by occlusion", "compute raster",
                                                    "CHOSEN LIST FULL"};
            static constexpr const char* kRaster[] = {"reached the shader", "CUT OUT by its alpha", "written"};
            for (const Sum& s : sums) {
                const uint32_t stage = s.what & 255u;
                const uint32_t outcome = s.what >> 8u;
                if (stage == kTracePartition) {
                    VELK_LOG(I, "  partition %u (%u records): %s, %u times", s.a, s.b, outcome < 3u ? kPartition[outcome] : "?",
                             s.n);
                    continue;
                }
                if (stage == kTraceNumbers) {
                    float stored = 0.f;
                    float pixels = 0.f;
                    std::memcpy(&stored, &s.b, sizeof(stored));
                    std::memcpy(&pixels, &s.c, sizeof(pixels));
                    const uint32_t which = s.a & 0x0F000000u;
                    const uint32_t ref = s.a & ~0x0F000000u;
                    const char* name = which == 0x08000000u ? "least error under"
                                     : which == 0x04000000u ? "largest parent error under"
                                     : which == 0x02000000u ? "own error of cluster"
                                                            : "parent error of cluster";
                    VELK_LOG(I, "  numbers: %s %s %u: stored %g, %.3f px, %u times", name,
                             which >= 0x04000000u ? ((ref & 0x80000000u) != 0u ? "leaf" : "node") : "",
                             ref & 0x7FFFFFFFu, stored, pixels, s.n);
                    continue;
                }
                if (stage == kTraceShape) {
                    VELK_LOG(I, "  shape: %s %u is child %u of node %u", (s.a & 0x80000000u) != 0u ? "cluster" : "node",
                             s.a & 0x7FFFFFFFu, s.c, s.b);
                    continue;
                }
                if (stage == kTraceInstance) {
                    static constexpr const char* kInstance[] = {"walked", "TOO FAR", "OUTSIDE the view", "held back by occlusion"};
                    uint32_t triangles = 0;
                    for (const auto& batch : *batches) {
                        InstanceCullInfo info{};
                        if (batch && batch->get_instance_cull(info) && info.cluster_entry_word == s.a) {
                            if (auto* primitive = batch->primitive().get()) triangles = primitive->get_index_count() / 3u;
                            break;
                        }
                    }
                    VELK_LOG(I, "  instance of entry %u (%u triangles, %u entries) slot %u, culled every frame: %s, %u times", s.a,
                             triangles, s.c, s.b, outcome < 4u ? kInstance[outcome] : "?", s.n);
                    continue;
                }
                if (stage == kTraceBlended) {
                    uint32_t triangles = 0;
                    for (const auto& batch : *batches) {
                        if (batch && batch->draw_data_region_offset() / sizeof(DrawDataHeader) == s.a) {
                            if (auto* primitive = batch->primitive().get()) triangles = primitive->get_index_count() / 3u;
                            break;
                        }
                    }
                    float opacity = 0.f;
                    std::memcpy(&opacity, &s.c, sizeof(opacity));
                    VELK_LOG(I, "  blended draw %u (%u triangles) ids %08x drawn over it with opacity %.3f, %u times", s.a,
                             triangles, s.b, opacity, s.n);
                    continue;
                }
                if (stage == kTraceResolve && outcome == 2u) {
                    VELK_LOG(I, "  resolve: cluster word %u, draw's index base %u, cluster's first index %u, %u times", s.a, s.b,
                             s.c, s.n);
                    continue;
                }
                if (stage == kTraceResolve && outcome == 3u) {
                    VELK_LOG(I, "  resolve: triangle %u of the cluster's %u, first vertex word %u, %u times", s.a, s.b, s.c, s.n);
                    continue;
                }
                if (stage == kTraceResolve && outcome == 4u) {
                    VELK_LOG(I, "  resolve: corners %u %u %u, %u times", s.a, s.b, s.c, s.n);
                    continue;
                }
                if (stage == kTraceResolve) {
                    VELK_LOG(I, "  resolve: took the %s raster's ids %08x %08x (draw %d), %u times",
                             outcome == 0u ? "hardware" : "compute", s.a, s.b,
                             s.a == 0u ? -1 : int((s.a & 0x007FFFFFu) - 1u), s.n);
                    continue;
                }
                if (stage == kTraceForward) {
                    uint32_t triangles = 0;
                    bool blended = false;
                    for (const auto& batch : *batches) {
                        if (batch && batch->draw_data_region_offset() / sizeof(DrawDataHeader) == s.a) {
                            if (auto* primitive = batch->primitive().get()) triangles = primitive->get_index_count() / 3u;
                            blended = batch->pipeline_options().blend_mode == BlendMode::Alpha;
                            break;
                        }
                    }
                    float depth = 0.f;
                    std::memcpy(&depth, &s.c, sizeof(depth));
                    VELK_LOG(I, "  forward draw %u (%u triangles%s) ids %08x depth %.6f: drawn, %u times", s.a, triangles,
                             blended ? ", blended" : "", s.b, depth, s.n);
                    continue;
                }
                if (stage == kTraceRaster) {
                    // The batch whose draw record it is: its triangles, and whether blended.
                    uint32_t triangles = 0;
                    for (const auto& batch : *batches) {
                        if (batch && batch->draw_data_region_offset() / sizeof(DrawDataHeader) == s.a) {
                            if (auto* primitive = batch->primitive().get()) triangles = primitive->get_index_count() / 3u;
                            break;
                        }
                    }
                    float depth = 0.f;
                    std::memcpy(&depth, &s.c, sizeof(depth));
                    VELK_LOG(I, "  raster draw %u (%u triangles) ids %08x depth %.6f: %s, %u times", s.a, triangles, s.b, depth,
                             outcome < 3u ? kRaster[outcome] : "?", s.n);
                    continue;
                }
                // The batch whose entry it is: its triangles, and whether blended.
                uint32_t triangles = 0;
                bool blended = false;
                uint64_t draw = 0;
                for (const auto& batch : *batches) {
                    InstanceCullInfo info{};
                    if (!batch || !(batch->get_instance_cull(info) || batch->get_ray_cull(info))
                        || info.cluster_entry_word != s.a) {
                        continue;
                    }
                    if (auto* primitive = batch->primitive().get()) triangles = primitive->get_index_count() / 3u;
                    blended = batch->pipeline_options().blend_mode == BlendMode::Alpha;
                    draw = batch->draw_data_region_offset() / sizeof(DrawDataHeader);
                    break;
                }
                static constexpr const char* kWalk[] = {"?", "?", "chosen", "for rays only", "skipped, all under its node too coarse",
                                                        "skipped, all under its node have a parent that will do",
                                                        "too coarse", "its parent will do",
                                                        "NODE skipped, all under it too coarse",
                                                        "NODE skipped, all under it have a parent that will do",
                                                        "NODE skipped, out of view, all under it have a parent at the light's level",
                                                        "chosen as a root record"};
                const char* how = stage == kTraceChoose ? (outcome < 2u ? kChoose[outcome] : "?")
                                : stage == kTraceDraw  ? (outcome < 5u ? kDraw[outcome] : "?")
                                : stage == kTraceWalk  ? (outcome < 12u ? kWalk[outcome] : "?")
                                                       : "?";
                if (stage == kTraceWalk) {
                    VELK_LOG(I, "  walk entry %u (draw %llu, %u triangles) %s %u, partition state %u: %s, %u times", s.a,
                             static_cast<unsigned long long>(draw), triangles, (s.b & 0x40000000u) != 0u ? "node" : "cluster",
                             s.b & ~0x40000000u, s.c, how, s.n);
                    continue;
                }
                VELK_LOG(I, "  %s entry %u (draw %llu, %u triangles%s) cluster %u: %s, %u times",
                         stage == kTraceChoose ? "choose" : stage == kTraceDraw ? "draw" : "?", s.a,
                         static_cast<unsigned long long>(draw), triangles, blended ? ", blended" : "", s.b, how, s.n);
            }
        }
    }

    // The top tree over the kept cuts rays walk: when what it holds changes, a new region with
    // room for its header, its cuts, its leaves and its nodes, which emit_instance_cull_pass
    // writes. A new one, since earlier frames may still read the old.
    const uint64_t ray_top_layout = instance_ray_top_layout(state, plain_cut, plain_count);
    if (!plain_cut) {
        state.ray_top = {};
        state.ray_top_layout = 0;
        state.ray_top_fresh = false;
    } else if (!state.ray_top.valid() || ray_top_layout != state.ray_top_layout) {
        const uint32_t cut_count = plain_cut ? 1u : 0u;
        const uint32_t leaves = plain_cut ? plain_count : 0u;
        const uint64_t words = uint64_t(kRayTopHeaderWords) + uint64_t(cut_count) * kRayTopCutWords + uint64_t(leaves) * kRayTopLeafWords
                             + uint64_t(top_tree_nodes(leaves)) * kCutNodeWords;
        state.ray_top = arena->alloc(words * sizeof(uint32_t));
        state.ray_top_layout = ray_top_layout;
        state.ray_top_fresh = state.ray_top.valid();
        // The passes name its word.
        record = true;
    }

    state.reserved = true;
    state.reserved_record = record;
    state.reserved_plain_cut = plain_cut;
}

/**
 * Records a view's culling as reserve_instance_cull worked it out this frame; nothing when it
 * did not. Allocates nothing, so the culling arena's buffer it names stays the frame's.
 * @p pyramid_word is the depth pyramid's word in the depth pyramid arena, or kCullNoSlot for none.
 */
inline void emit_instance_cull_pass(InstanceCullPass& state, const vector<IBatch::Ptr>* batches,
                                    uint32_t view_globals_base, FrameContext& ctx, IRenderGraph& graph,
                                    uint32_t pyramid_word = kCullNoSlot, bool whole_cut = false,
                                    uint32_t plain_table_word = kCullNoSlot, uint32_t plain_count = 0)
{
    VELK_PERF_SCOPE("instance_cull.emit");
    if (!state.reserved || !batches || !ctx.resources || !ctx.backend || !ctx.render_ctx) {
        return;
    }
    state.reserved = false;
    auto arena = ctx.resources->shared_arena(IRenderBackend::kGlobalCulling, "culling", sizeof(uint32_t));
    if (!arena) {
        return;
    }
    bool record = state.reserved_record;
    const bool plain_cut = state.reserved_plain_cut;
    const auto cut_word = [&](const void* key) {
        for (const auto& c : state.cuts) {
            if (c.key == key) {
                return static_cast<uint32_t>(c.region.offset() / sizeof(uint32_t));
            }
        }
        return kCullNoSlot;
    };

    IGpuBuffer* arena_buffer = arena->buffer();
    if (!arena_buffer) {
        return;
    }
    // The copies below name the arena's buffer, which growing it replaces.
    // A grown arena's new buffer can have the old one's address, so its size counts too.
    if (arena_buffer != state.arena_buffer || arena_buffer->size_bytes() != state.arena_size) {
        record = true;
        ++state.arena_generation;
    }
    state.arena_buffer = arena_buffer;
    state.arena_size = arena_buffer->size_bytes();
    if (state.retest_capacity == 0) {
        pyramid_word = kCullNoSlot;
    }
    record = record || pyramid_word != state.pyramid_word;
    state.pyramid_word = pyramid_word;
    if (state.tiny_word == kCullNoSlot || state.tiny_capacity == 0) {
        state.tiny_word = kCullNoSlot;
        state.tiny_pixels = 0.f;
    }
    record = record || state.tiny_word != state.recorded_tiny_word || state.tiny_pixels != state.recorded_tiny_pixels
          || whole_cut != state.recorded_whole_cut;
    state.recorded_whole_cut = whole_cut;
    state.recorded_tiny_word = state.tiny_word;
    state.recorded_tiny_pixels = state.tiny_pixels;
    state.retest_dirty = state.retest_dirty || record;

    // A mesh's count of visible slots, and at 7 words on, those the second phase added.
    const uint32_t zero = 0;
    for (uint32_t word : state.count_words) {
        arena->update_at(uint64_t(word) * sizeof(uint32_t), &zero, sizeof(zero));
        arena->update_at(uint64_t(word + 7u) * sizeof(uint32_t), &zero, sizeof(zero));
    }

    record = record || !state.pass;
    CachedPassRecording cull_rec;
    const auto record_all = [&]() {
        CachedPassRecording& rec = cull_rec;
        const auto pipeline_for = [&](string_view src, uint64_t key) {
            auto found = ctx.render_ctx->pipelines().find(PipelineCacheKey{key, PixelFormat::RGBA8, DepthFormat::None, 0});
            return found ? found : ctx.render_ctx->pipelines().compile_compute(src, key);
        };
        auto pipeline = pipeline_for(instance_cull_compute_src, 0x4375'6c6c'496e'7374ULL);
        auto partition_pipeline = pipeline_for(instance_partition_cull_src, 0x4375'6c6c'5061'7274ULL);
        auto runs_pipeline = pipeline_for(instance_cluster_runs_src, 0x4375'6c6c'5275'6e73ULL);
        auto fill_pipeline = pipeline_for(instance_cluster_fill_src, 0x4375'6c6c'4669'6c6cULL);
        auto begin_pipeline = pipeline_for(instance_cut_begin_src, 0x4375'7442'6567'696eULL);
        auto pages_pipeline = pipeline_for(instance_cut_pages_src, 0x4375'7450'6167'6573ULL);
        auto choose_pipeline = pipeline_for(instance_cut_choose_src, 0x4375'7443'686f'6f73ULL);
        auto place_pipeline = pipeline_for(instance_cut_place_src, 0x4375'7450'6c61'6365ULL);
        auto draw_pipeline = pipeline_for(instance_cut_draw_src, 0x4375'7444'7261'7720ULL);
        auto visible_pipeline = pipeline_for(instance_cut_visible_src, 0x4375'7456'6973'6962ULL);
        auto tree_pipeline = pipeline_for(instance_cut_tree_src, 0x4375'7454'7265'6520ULL);
        auto top_pipeline = pipeline_for(instance_cut_top_src, 0x4375'7454'6f70'2020ULL);
        auto large_pipeline = pipeline_for(instance_cut_large_src, 0x4375'744c'6172'6765ULL);
        auto scan_pipeline = pipeline_for(instance_cut_scan_src, 0x4375'7453'6361'6e20ULL);
        auto rename_pipeline = pipeline_for(instance_cut_rename_src, 0x4375'7452'656e'616dULL);
        auto items_pipeline = pipeline_for(instance_items_src, 0x4375'6c6c'4974'656dULL);
        auto stale_pipeline = pipeline_for(instance_cut_stale_src, 0x4375'7453'7461'6c65ULL);
        const bool have_pipelines = pipeline && partition_pipeline && runs_pipeline && fill_pipeline && begin_pipeline
                                 && pages_pipeline && choose_pipeline && place_pipeline && draw_pipeline
                                 && visible_pipeline && tree_pipeline && top_pipeline && large_pipeline && scan_pipeline
                                 && rename_pipeline
                                 && items_pipeline && stale_pipeline;
        IGpuCommandBuffer::Ptr cull_cmd = have_pipelines ? ctx.backend->create_command_buffer() : nullptr;
        if (!cull_cmd) {
            return;
        }
        IGpuCommandBuffer* cmd = cull_cmd.get();
        cmd->begin_recording();
        cmd->push_label("Instance culling");
        // What the work before read, wrote and took arguments from, before the work after. All of
        // the culling's work is compute, clears and copies, and indirect dispatches.
        constexpr GpuWork kCullWork = GpuWork::Compute | GpuWork::Transfer | GpuWork::Indirect;
        const auto order = [&]() { cmd->record_barrier(kCullWork, kCullWork); };
        // With partitions to choose, the pass times its choosing, its trees for rays and the rest.
        bool timed = false;

        const bool together = state.together_items != 0;
        const auto together_word = together ? static_cast<uint32_t>(state.together.offset() / sizeof(uint32_t)) : 0u;
        const uint32_t together_entries_word =
            together_word + kCullChosenHeaderWords + state.together_chosen * kCullChosenRecordWords;
        const uint32_t together_items_word = together_entries_word + state.together_entries;
        if (together) {
            cmd->record_clear_buffer(arena_buffer, uint64_t(together_word) * sizeof(uint32_t), sizeof(uint32_t));
        }
        // The records of items drawn by their own pass: none unless the draw pass finds one.
        const uint32_t item_records_word = instance_item_records_word(state);
        if (item_records_word != kCullNoSlot) {
            cmd->record_clear_buffer(arena_buffer, uint64_t(item_records_word) * sizeof(uint32_t),
                                     uint64_t(state.together_items) * sizeof(uint32_t));
        }
        if (state.retest.valid()) {
            cmd->record_clear_buffer(arena_buffer, state.retest.offset(), uint64_t(kCullRetestHeaderWords) * sizeof(uint32_t));
        }
        // Only the count: the rest of the header holds what the last frame drew until
        // instance_tiny_args_src writes it again.
        if (state.tiny_word != kCullNoSlot) {
            cmd->record_clear_buffer(arena_buffer, uint64_t(state.tiny_word) * sizeof(uint32_t), sizeof(uint32_t));
        }
        // The quad list's instance count.
        const uint32_t quads_word = instance_quad_word(state);
        if (quads_word != kCullNoSlot) {
            cmd->record_clear_buffer(arena_buffer, uint64_t(quads_word + kQuadListCount) * sizeof(uint32_t), sizeof(uint32_t));
            cmd->record_clear_buffer(arena_buffer, uint64_t(quads_word + kQuadListInCuts) * sizeof(uint32_t), sizeof(uint32_t));
        }
        order();

        const auto dispatch =[&](IGpuPipeline* used, const void* pc, uint32_t pc_size, uint32_t groups,
                                  uint32_t args_word = kCullNoSlot) {
            DispatchCall dc{};
            dc.pipeline = used;
            dc.groups_x = groups;
            dc.groups_y = 1;
            dc.groups_z = 1;
            dc.root_constants_size = pc_size;
            std::memcpy(dc.root_constants, pc, pc_size);
            if (args_word != kCullNoSlot) {
                cmd->record_dispatch_indirect(dc, arena_buffer, uint64_t(args_word) * sizeof(uint32_t));
            } else {
                cmd->record_dispatch(dc);
            }
        };

        // The instanced visuals' items, from their slot tables, before anything reads them.
        if (together && state.instanced_items != 0 && state.item_descriptor_region.valid()) {
            const uint32_t objects_word = together_items_word + state.together_items * kPlainItemWords;
            const uint32_t items_pc[7] = {static_cast<uint32_t>(state.item_descriptor_region.offset() / sizeof(uint32_t)),
                                          state.item_descriptor_count, together_items_word, state.instanced_first_item,
                                          state.instanced_items, objects_word, objects_word + state.together_items};
            dispatch(items_pipeline.get(), items_pc, sizeof(items_pc), (state.instanced_items + 63u) / 64u);
            order();
        }

        // The kept cut: the scene's objects', by item.
        struct CutJob
        {
            uint32_t cut;
            uint32_t partition_table;
            uint32_t partition_count;
            float max_distance;
            uint32_t instances_base;
            uint32_t slot_count;
            uint32_t table_word;
            uint32_t chosen_word;
            uint32_t chosen_capacity;
            uint32_t items_word;  ///< The items.
            float pad;            ///< What its tree's boxes grow by besides each item's own: see instance_cut_tree_src.
            uint32_t large_word;  ///< Its sort of long ray lists (kCutLargeHeaderWords), kCullNoSlot without.
        };
        // The word of the sort of long ray lists of the cut whose region starts at `cut`.
        const auto large_word_of = [&](uint32_t cut) {
            for (const auto& c : state.cuts) {
                if (static_cast<uint32_t>(c.region.offset() / sizeof(uint32_t)) == cut) return c.large_word;
            }
            return kCullNoSlot;
        };
        const uint32_t together_objects_word = together_items_word + state.together_items * kPlainItemWords;
        const uint32_t together_next_word = together_objects_word + state.together_items;
        const uint32_t together_head_word = together_next_word + state.together_items;
        vector<CutJob> jobs;
        const uint32_t plain_cut_word = plain_cut ? cut_word(&kPlainCutKey) : kCullNoSlot;
        if (plain_cut_word != kCullNoSlot) {
            jobs.push_back({plain_cut_word, plain_table_word, plain_count, 0.f, 0u, 0u, 0u, together_word, state.together_chosen,
                            together_items_word, 0.f, large_word_of(plain_cut_word)});
        }
        for (const CutJob& job : jobs) {
            dispatch(begin_pipeline.get(), &job.cut, sizeof(job.cut), 1u);
        }
        order();

        // Records named in batches made again this frame, before anything reads them.
        if (!state.renames.empty()) {
            for (const auto& rename : state.renames) {
                for (const auto& c : state.cuts) {
                    if (c.key != rename.key) continue;
                    const uint32_t pc[7] = {static_cast<uint32_t>(c.region.offset() / sizeof(uint32_t)), rename.pairs_word,
                                            static_cast<uint32_t>(rename.pairs.size() / 2u), rename.items_word,
                                            static_cast<uint32_t>(rename.items.size()), rename.blocks_word,
                                            static_cast<uint32_t>(rename.blocks.size() / 3u)};
                    dispatch(rename_pipeline.get(), pc, sizeof(pc), (c.capacity + 63u) / 64u);
                }
            }
            order();
            // Partitions with records that did not carry over choose again.
            for (const auto& rename : state.renames) {
                for (const auto& c : state.cuts) {
                    if (c.key != rename.key || c.partitions == 0) continue;
                    const uint32_t cut_pc = static_cast<uint32_t>(c.region.offset() / sizeof(uint32_t));
                    dispatch(stale_pipeline.get(), &cut_pc, sizeof(cut_pc), c.partitions);
                }
            }
            order();
        }

        // Partitions next: whether they keep their records.
        struct PartitionPushC
        {
            uint32_t table_word;
            uint32_t entry_count;
            uint32_t globals_base;
            uint32_t cut_word;
            float refresh;
        };
        for (const CutJob& job : jobs) {
            const PartitionPushC pc{job.partition_table, job.partition_count, view_globals_base, job.cut, kCutRefresh};
            dispatch(partition_pipeline.get(), &pc, sizeof(pc), (job.partition_count + 63u) / 64u);
        }
        order();

        // The kept cuts: records counted for the partitions that choose again, placed, written,
        // then drawn from; those that keep theirs keep their pages.
        if (!jobs.empty()) {
            struct ChoosePushC
            {
                uint32_t cut_word;
                uint32_t instances_base;
                uint32_t slot_count;
                uint32_t table_word;
                uint32_t globals_base;
                float lod_max_pixels;
                uint32_t write;
                uint32_t items_word;
                uint32_t objects_word;
                uint32_t next_word;
                uint32_t head_word;
                uint32_t object_slots;
                uint32_t partition_table;
                float quad_pixels;
                float light_pixels;
                uint32_t descriptors_word;
                uint32_t descriptor_count;
            };
            const auto choose = [&](const CutJob& job, uint32_t write) {
                const uint32_t partition_table = job.partition_table;
                const ChoosePushC pc{job.cut, job.instances_base, job.slot_count, job.table_word, view_globals_base,
                                     kLodMaxErrorPixels, write, job.items_word, together_objects_word, together_next_word,
                                     together_head_word, state.together_object_slots, partition_table, kQuadPixels,
                                     kLodMaxErrorPixels * kLightPixels / kLodElementPixels,
                                     state.item_descriptor_region.valid()
                                         ? static_cast<uint32_t>(state.item_descriptor_region.offset() / sizeof(uint32_t))
                                         : 0u,
                                     state.item_descriptor_region.valid() ? state.item_descriptor_count : 0u};
                dispatch(choose_pipeline.get(), &pc, sizeof(pc), 1u, job.cut + kCutChooseGroups);
            };
            for (const CutJob& job : jobs) {
                choose(job, 0u);
            }
            order();
            for (const CutJob& job : jobs) {
                dispatch(place_pipeline.get(), &job.cut, sizeof(job.cut), (job.partition_count + 63u) / 64u);
            }
            order();
            for (const CutJob& job : jobs) {
                choose(job, 1u);
            }
            order();
            cmd->record_timestamp("choose");
            timed = true;
            // Then the trees for rays over the partitions that chose again: those with records past
            // kRaySortMax that the cut's queue of long lists has room for are queued for it, which
            // starts each frame empty, and scanned, sorted and built after it.
            struct TreePushC
            {
                uint32_t cut_word;
                uint32_t instances_base;
                uint32_t items_word;
                float pad;
                uint32_t globals_base;
                float light_pixels;
                uint32_t mode;
            };
            // A cut whose pool cannot hold a list past kRaySortMax has no sort of long lists; with
            // none, none of its passes are recorded.
            bool any_large = false;
            for (const CutJob& job : jobs) {
                const uint32_t large = job.large_word;
                if (large != kCullNoSlot) {
                    cmd->record_clear_buffer(arena_buffer, uint64_t(large + kCutLargeLists) * sizeof(uint32_t), 2u * sizeof(uint32_t));
                    any_large = true;
                }
            }
            if (any_large) order();
            const auto tree = [&](const CutJob& job, uint32_t mode, uint32_t args_word) {
                const TreePushC pc{job.cut, job.instances_base, job.items_word, job.pad, view_globals_base,
                                   kLodMaxErrorPixels * kLightPixels / kLodElementPixels, mode};
                dispatch(tree_pipeline.get(), &pc, sizeof(pc), job.partition_count, args_word);
            };
            for (const CutJob& job : jobs) {
                tree(job, 0u, kCullNoSlot);
            }
            order();
            // The long lists' sort, its passes sized from its queue, then their trees.
            struct LargePushC
            {
                uint32_t cut_word;
                uint32_t instances_base;
                uint32_t items_word;
                float pad;
                uint32_t mode;
                uint32_t shift;
                uint32_t source;
            };
            const auto large_pass = [&](uint32_t mode, uint32_t shift, uint32_t source, uint32_t args) {
                for (const CutJob& job : jobs) {
                    const uint32_t large = job.large_word;
                    if (large == kCullNoSlot) continue;
                    const LargePushC pc{job.cut, job.instances_base, job.items_word, job.pad, mode, shift, source};
                    dispatch(large_pipeline.get(), &pc, sizeof(pc), 1u, args == kCullNoSlot ? kCullNoSlot : large + args);
                }
                order();
            };
            // The queued partitions' scan: each block's records, each list's sums, the entries.
            struct ScanPushC
            {
                uint32_t cut_word;
                uint32_t instances_base;
                uint32_t items_word;
                float pad;
                uint32_t globals_base;
                float light_pixels;
                uint32_t mode;
            };
            const auto scan_pass = [&](uint32_t mode, uint32_t args) {
                for (const CutJob& job : jobs) {
                    const uint32_t large = job.large_word;
                    if (large == kCullNoSlot) continue;
                    const ScanPushC pc{job.cut, job.instances_base, job.items_word, job.pad, view_globals_base,
                                       kLodMaxErrorPixels * kLightPixels / kLodElementPixels, mode};
                    dispatch(scan_pipeline.get(), &pc, sizeof(pc), 1u, large + args);
                }
                order();
            };
            // The queued lists' trees made by instance_cut_tree_src, a group a list.
            const auto tree_lists = [&](uint32_t mode) {
                for (const CutJob& job : jobs) {
                    if (job.large_word != kCullNoSlot) tree(job, mode, job.large_word + kCutLargeListGroups);
                }
                order();
            };
            if (any_large) {
                large_pass(0u, 0u, 0u, kCullNoSlot);
                scan_pass(0u, kCutLargeBlockGroups);
                scan_pass(1u, kCutLargeListGroups);
                scan_pass(2u, kCutLargeBlockGroups);
                // Those the scan left kRaySortMax entries or fewer, as a partition's own group builds
                // them; the rest sorted and built over many groups.
                tree_lists(1u);
                large_pass(1u, 0u, 0u, kCutLargeBlockGroups);
                for (uint32_t digit = 0; digit < 4u; ++digit) {
                    large_pass(2u, digit * 8u, digit & 1u, kCutLargeBlockGroups);
                    large_pass(3u, digit * 8u, digit & 1u, kCutLargeListGroups);
                    large_pass(4u, digit * 8u, digit & 1u, kCutLargeBlockGroups);
                }
                large_pass(5u, 0u, 0u, kCutLargeBlockGroups);
                large_pass(6u, 0u, 0u, kCutLargeBlockGroups);
                // Their trees.
                if (state.tree_by_clustering) {
                    // By clustering in two levels: chunks of the sorted leaves a group each, then
                    // what they left a group a list.
                    large_pass(12u, 0u, 0u, kCutLargeBlockGroups);
                    large_pass(13u, 0u, 0u, kCutLargeListGroups);
                } else {
                    // As radix trees: the leaves' keys, then for the sorted tree and again for
                    // those built balanced instead, each node's children, the boxes from the
                    // leaves up, and the root.
                    large_pass(7u, 0u, 0u, kCutLargeBlockGroups);
                    for (uint32_t attempt = 0; attempt < 2u; ++attempt) {
                        large_pass(8u, 0u, attempt, kCutLargeBlockGroups);
                        large_pass(9u, 0u, attempt, kCutLargeBlockGroups);
                        large_pass(10u, 0u, attempt, kCutLargeListGroups);
                    }
                }
            }
            order();

            // Each tree built this frame, collapsed into wide nodes (VELK_CUT_WIDE).
            for (const CutJob& job : jobs) {
                tree(job, 2u, kCullNoSlot);
            }
            order();

            // And the top tree over them all, its cuts and leaves written into the region
            // reserve_instance_cull made when they changed (instance_ray_top_layout).
            uint32_t leaves = 0;
            for (const CutJob& job : jobs) {
                leaves += job.partition_count;
            }
            if (state.ray_top.valid() && state.ray_top_fresh) {
                state.ray_top_fresh = false;
                const auto cut_count = static_cast<uint32_t>(jobs.size());
                const uint32_t node_count = top_tree_nodes(leaves);
                vector<uint32_t> words;
                words.resize(size_t(kRayTopHeaderWords) + size_t(cut_count) * kRayTopCutWords + size_t(leaves) * kRayTopLeafWords, 0u);
                words[kRayTopCuts] = cut_count;
                words[kRayTopLeaves] = leaves;
                words[kRayTopNodes] = node_count;
                words[kRayTopRoot] = node_count - 1u;
                uint32_t leaf = 0;
                for (uint32_t c = 0; c < cut_count; ++c) {
                    const CutJob& job = jobs[c];
                    uint32_t* cut = words.data() + kRayTopHeaderWords + size_t(c) * kRayTopCutWords;
                    cut[kRayTopCutCut] = job.cut;
                    cut[kRayTopCutInstancesBase] = job.instances_base;
                    cut[kRayTopCutItems] = job.items_word;
                    cut[kRayTopCutPartitions] = job.partition_count;
                    cut[kRayTopCutFirstLeaf] = leaf;
                    cut[kRayTopCutMoves] = state.items_move ? 1u : 0u;
                    cut[kRayTopCutQuads] = quads_word;
                    for (uint32_t p = 0; p < job.partition_count; ++p, ++leaf) {
                        uint32_t* at = words.data() + kRayTopHeaderWords + size_t(cut_count) * kRayTopCutWords + size_t(leaf) * kRayTopLeafWords;
                        at[kRayTopLeafCut] = c;
                        at[kRayTopLeafPartition] = p;
                    }
                }
                arena->write_at(state.ray_top.offset(), words.data(), words.size() * sizeof(uint32_t));
                state.ray_top_cuts.clear();
                for (const CutJob& job : jobs) state.ray_top_cuts.push_back(job.cut);
            }
            if (state.ray_top.valid()) {
                const uint32_t top_word = instance_ray_top_word(state);
                dispatch(top_pipeline.get(), &top_word, sizeof(top_word), 1u);
            }
            order();
            cmd->record_timestamp("trees");

            // The pages no page table names are free again, for the next frame's choosing, and
            // the passes over the pools' records go up to the last page in use.
            for (const CutJob& job : jobs) {
                uint32_t pool_pages = 0;
                for (const auto& c : state.cuts) {
                    if (static_cast<uint32_t>(c.region.offset() / sizeof(uint32_t)) == job.cut) pool_pages = c.capacity / kCutPageRecords;
                }
                const uint32_t mark_pc[2] = {job.cut, 0u};
                dispatch(pages_pipeline.get(), mark_pc, sizeof(mark_pc), (pool_pages + 63u) / 64u + 1u);
            }
            order();
            for (const CutJob& job : jobs) {
                uint32_t pool_pages = 0;
                for (const auto& c : state.cuts) {
                    if (static_cast<uint32_t>(c.region.offset() / sizeof(uint32_t)) == job.cut) pool_pages = c.capacity / kCutPageRecords;
                }
                const uint32_t sweep_pc[2] = {job.cut, 1u};
                dispatch(pages_pipeline.get(), sweep_pc, sizeof(sweep_pc), (pool_pages / 32u + 1u + 63u) / 64u);
            }
            order();
        } else {
            state.ray_top = {};
            state.ray_top_layout = 0;
            state.ray_top_cuts.clear();
        }

        struct PushC
        {
            uint32_t instances_base;
            uint32_t slot_count;
            uint32_t table_word;
            uint32_t globals_base;
            float max_distance;
            float lod_max_pixels;
            uint32_t items_word;
            uint32_t chosen_word;
            uint32_t chosen_capacity;
            uint32_t pyramid_word;
            uint32_t retest_word;
            uint32_t retest_capacity;
            uint32_t tiny_word;
            uint32_t tiny_capacity;
            float tiny_pixels;
        };
        const auto retest_word = static_cast<uint32_t>(state.retest.offset() / sizeof(uint32_t));
        struct DrawPushC
        {
            uint32_t cut_word;
            uint32_t instances_base;
            uint32_t table_word;
            uint32_t globals_base;
            float max_distance;
            float lod_max_pixels;
            uint32_t chosen_word;
            uint32_t chosen_capacity;
            uint32_t pyramid_word;
            uint32_t retest_word;
            uint32_t retest_capacity;
            uint32_t tiny_word;
            uint32_t tiny_capacity;
            float tiny_pixels;
            uint32_t whole;
            uint32_t items_word;
            uint32_t quads_word;
            uint32_t quad_capacity;
            float quad_pad;
            uint32_t item_records_word;
        };
        // The records of partitions in view, in runs, then those drawn.
        for (const CutJob& job : jobs) {
            if (job.partition_count == 0) continue;
            const uint32_t visible_pc[4] = {job.cut, view_globals_base, whole_cut ? 1u : 0u, quads_word};
            dispatch(visible_pipeline.get(), visible_pc, sizeof(visible_pc), (job.partition_count + 63u) / 64u);
        }
        if (!jobs.empty()) order();
        for (const CutJob& job : jobs) {
            const DrawPushC pc{job.cut, job.instances_base, job.table_word, view_globals_base, job.max_distance,
                               kLodMaxErrorPixels, job.chosen_word, job.chosen_capacity,
                               pyramid_word, retest_word, state.retest_capacity,
                               state.tiny_word, state.tiny_capacity, state.tiny_pixels, whole_cut ? 1u : 0u, job.items_word,
                               quads_word, state.quad_capacity, job.pad, item_records_word};
            dispatch(draw_pipeline.get(), &pc, sizeof(pc), 1u, job.cut + kCutVisibleGroups);
        }
        // Without the scene's plain partitions, plain objects are chosen every frame.
        if (together && plain_cut_word == kCullNoSlot) {
            const PushC pc{0u, state.together_items, 0u, view_globals_base, 0.f, kLodMaxErrorPixels,
                           together_items_word, together_word, state.together_chosen,
                           pyramid_word, retest_word, state.retest_capacity,
                           state.tiny_word, state.tiny_capacity, state.tiny_pixels};
            dispatch(pipeline.get(), &pc, sizeof(pc), (state.together_items + 63u) / 64u);
        }
        order();

        // Draws by cluster: lay out each one's runs, then fill them.
        record_cluster_layout(*cmd, state, runs_pipeline.get(), fill_pipeline.get(), arena_buffer, together_word,
                              together_entries_word, false);
        order();

        // Each other batch's indirect args take the count of its list.
        constexpr uint64_t kInstanceCountOffset = BatchBufferLayout::kArgsOffset + sizeof(uint32_t);
        for (const auto& batch : *batches) {
            InstanceCullInfo info{};
            if (!batch || !batch->get_instance_cull(info) || info.cluster_count != 0) {
                continue;
            }
            auto* entry = batch->storage_buffer() ? ctx.resources->find_buffer(batch->storage_buffer()) : nullptr;
            auto args = entry ? entry->buffer.lock() : nullptr;
            if (args) {
                cmd->record_copy_buffer(arena_buffer, uint64_t(info.count_word) * sizeof(uint32_t), args.get(),
                                        kInstanceCountOffset, sizeof(uint32_t));
            }
        }
        if (timed) cmd->record_timestamp("draws");

        cmd->pop_label();
        cmd->end_recording();
        rec.cmd = std::move(cull_cmd);
        // Earlier views' draws may still read the lists and arguments it writes.
        rec.declare(kCullWork, {{GpuWork::All, kCullWork}});
        rec.held.push_back(std::move(pipeline));
        rec.held.push_back(std::move(partition_pipeline));
        rec.held.push_back(std::move(runs_pipeline));
        rec.held.push_back(std::move(fill_pipeline));
        rec.held.push_back(std::move(begin_pipeline));
        rec.held.push_back(std::move(pages_pipeline));
        rec.held.push_back(std::move(choose_pipeline));
        rec.held.push_back(std::move(place_pipeline));
        rec.held.push_back(std::move(tree_pipeline));
        rec.held.push_back(std::move(top_pipeline));
        rec.held.push_back(std::move(large_pipeline));
        rec.held.push_back(std::move(scan_pipeline));
        rec.held.push_back(std::move(draw_pipeline));
        rec.held.push_back(std::move(visible_pipeline));
        rec.held.push_back(std::move(rename_pipeline));
        rec.held.push_back(std::move(items_pipeline));
        rec.held.push_back(std::move(stale_pipeline));
    };
    if (record) record_all();
    bool cull_dirty = record;
    emit_cached_view_pass(state.pass, cull_dirty, state.chosen_by_other ? "other:instance" : "instance", graph,
                          [&](CachedPassRecording& rec) { rec = std::move(cull_rec); });
}

/**
 * @brief Adds the second phase of culling to @p graph, after what passed the first has been
 *        drawn and @p state's pyramid built from it. Only meaningful after
 *        emit_instance_cull_pass was given a pyramid.
 */
inline void emit_instance_retest_pass(InstanceCullPass& state, const vector<IBatch::Ptr>* batches,
                                      uint32_t view_globals_base, FrameContext& ctx, IRenderGraph& graph)
{
    if (!batches || state.pyramid_word == kCullNoSlot || !state.retest.valid() || !ctx.backend || !ctx.render_ctx) {
        return;
    }
    auto arena = ctx.resources->shared_arena(IRenderBackend::kGlobalCulling, "culling", sizeof(uint32_t));
    IGpuBuffer* arena_buffer = arena ? arena->buffer() : nullptr;
    if (!arena_buffer) {
        return;
    }

    const char* name = state.chosen_by_other ? "other:instance.retest" : "instance.retest";
    emit_cached_view_pass(state.retest_pass, state.retest_dirty, name, graph, [&](CachedPassRecording& rec) {
        const auto pipeline_for = [&](string_view src, uint64_t key) {
            auto found = ctx.render_ctx->pipelines().find(PipelineCacheKey{key, PixelFormat::RGBA8, DepthFormat::None, 0});
            return found ? found : ctx.render_ctx->pipelines().compile_compute(src, key);
        };
        // VELK_CULL_COUNTS=1 (debug): the retest counts what it tests and passes (VELK_RETEST_LIST),
        // which reserve_instance_cull logs, and its test and its layout are timed apart.
        const char* counts_env = std::getenv("VELK_CULL_COUNTS");
        const bool counts = counts_env && counts_env[0] == '1';
        string counted_src;
        if (counts) {
            const string_view src(instance_retest_compute_src);
            const size_t line_end = src.find('\n', src.find(string_view("#version")));
            counted_src.append(src.substr(0, line_end + 1));
            counted_src.append(string_view("#define VELK_CULL_COUNTS\n"));
            counted_src.append(src.substr(line_end + 1));
        }
        auto pipeline = counts ? pipeline_for(string_view(counted_src), 0x4375'6c6c'5265'7443ULL)
                               : pipeline_for(instance_retest_compute_src, 0x4375'6c6c'5265'7473ULL);
        auto runs_pipeline = pipeline_for(instance_cluster_runs_src, 0x4375'6c6c'5275'6e73ULL);
        auto fill_pipeline = pipeline_for(instance_cluster_fill_src, 0x4375'6c6c'4669'6c6cULL);
        auto cmd = pipeline && runs_pipeline && fill_pipeline ? ctx.backend->create_command_buffer() : nullptr;
        if (!cmd) {
            return;
        }

        const bool together = state.together_items != 0;
        const auto together_word = together ? static_cast<uint32_t>(state.together.offset() / sizeof(uint32_t)) : 0u;
        const uint32_t together_entries_word =
            together_word + kCullChosenHeaderWords + state.together_chosen * kCullChosenRecordWords;

        cmd->begin_recording();
        cmd->push_label("Instance retest");
        if (together) {
            if (counts) {
                cmd->record_copy_buffer(arena_buffer, uint64_t(together_word + kChosenListCount) * sizeof(uint32_t), arena_buffer,
                                        state.retest.offset() + uint64_t(kRetestListChosenFirst) * sizeof(uint32_t), sizeof(uint32_t));
                cmd->record_barrier(GpuWork::Transfer, GpuWork::Transfer);
            }
            cmd->record_clear_buffer(arena_buffer, uint64_t(together_word) * sizeof(uint32_t), sizeof(uint32_t));
            cmd->record_barrier(GpuWork::Transfer, GpuWork::Compute);
        }

        struct PushC
        {
            uint32_t retest_word;
            uint32_t retest_capacity;
            uint32_t globals_base;
            uint32_t pyramid_word;
            float lod_max_pixels;
            uint32_t tiny_word;
            uint32_t tiny_capacity;
            float tiny_pixels;
        };
        const PushC pc{static_cast<uint32_t>(state.retest.offset() / sizeof(uint32_t)), state.retest_capacity, view_globals_base,
                       state.pyramid_word, kLodMaxErrorPixels, state.tiny_word, state.tiny_capacity, state.tiny_pixels};
        DispatchCall dc{};
        dc.pipeline = pipeline.get();
        dc.groups_x = (state.retest_capacity + 63u) / 64u;
        dc.groups_y = 1;
        dc.groups_z = 1;
        dc.root_constants_size = sizeof(pc);
        std::memcpy(dc.root_constants, &pc, sizeof(pc));
        if (counts && state.tiny_word != kCullNoSlot) {
            cmd->record_copy_buffer(arena_buffer, uint64_t(state.tiny_word) * sizeof(uint32_t), arena_buffer,
                                    state.retest.offset() + uint64_t(kRetestListTinyBefore) * sizeof(uint32_t), sizeof(uint32_t));
            cmd->record_barrier(GpuWork::Transfer, GpuWork::Compute);
        }
        cmd->record_dispatch(dc);
        cmd->record_barrier(GpuWork::Compute, GpuWork::Compute | GpuWork::Transfer);
        if (counts) cmd->record_timestamp("test");

        record_cluster_layout(*cmd, state, runs_pipeline.get(), fill_pipeline.get(), arena_buffer, together_word,
                              together_entries_word, true);
        // The copies below take the counts the retest and the fill wrote.
        cmd->record_barrier(GpuWork::Compute, GpuWork::Transfer);

        // A plain instanced draw continues its list where the first phase stopped.
        for (const auto& batch : *batches) {
            InstanceCullInfo info{};
            if (!batch || !batch->get_instance_cull(info) || info.cluster_count != 0 || info.second_args_word == kCullNoSlot) {
                continue;
            }
            const uint64_t word = sizeof(uint32_t);
            cmd->record_copy_buffer(arena_buffer, uint64_t(info.count_word + 7u) * word, arena_buffer,
                                    uint64_t(info.second_args_word + 1u) * word, sizeof(uint32_t));
            cmd->record_copy_buffer(arena_buffer, uint64_t(info.count_word) * word, arena_buffer,
                                    uint64_t(info.second_args_first_word) * word, sizeof(uint32_t));
        }
        if (counts) cmd->record_timestamp("layout");

        cmd->pop_label();
        cmd->end_recording();
        rec.cmd = std::move(cmd);
        rec.held.push_back(std::move(pipeline));
        rec.held.push_back(std::move(runs_pipeline));
        rec.held.push_back(std::move(fill_pipeline));
        // It reads the pyramid built from the first phase's drawing, and writes the second
        // phase's draw lists and arguments, which that phase's draws may still have read from
        // the first.
        rec.declare(GpuWork::Compute | GpuWork::Transfer | GpuWork::Indirect,
                    {{GpuWork::All, GpuWork::Compute | GpuWork::Transfer}});
    });
}

} // namespace velk

#endif // VELK_RENDER_FRAME_INSTANCE_CULL_PASS_H
