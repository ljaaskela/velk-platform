#ifndef VELK_RENDER_FRAME_INSTANCE_CULL_LOG_H
#define VELK_RENDER_FRAME_INSTANCE_CULL_LOG_H

#include <velk/api/velk.h>

#include <velk-render/frame/instance_cull_pass.h>
#include <velk-render/interface/intf_gpu_arena.h>

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace velk {

/**
 * Logs what the culling of a view, @p state, holds in @p culling_arena: the choosing's longest
 * walk last frame, the arena in use and this view's part, the ray lists from the partitions'
 * states, and the ray top tree. Reads the arena back on the CPU: for a debug switch only.
 */
inline void log_instance_cull(const InstanceCullPass& state, const IGpuArena& culling_arena)
{
    uint32_t longest = 0;
    uint32_t most = 0;
    for (const auto& c : state.cuts) {
        uint32_t words[2] = {};
        culling_arena.read_at(c.region.offset() + uint64_t(kCutLastLongestWalk) * sizeof(uint32_t), words, sizeof(words));
        longest = std::max(longest, words[0]);
        most = std::max(most, words[1]);
    }
    VELK_LOG(I, "choosing: last frame the longest walk of one thread visited %u hierarchy nodes, the most "
                "records one walk chose %u",
             longest, most);

    // What the culling arena holds: in use of its buffer, and this view's part.
    uint64_t cut_bytes = 0;
    for (const auto& c : state.cuts) cut_bytes += c.region.size();
    const uint64_t view_other = state.together.size() + state.item_descriptor_region.size() + state.retest.size()
                              + state.quads.size() + state.ray_top.size() + state.rename_words.size();
    VELK_LOG(I, "culling arena: %.1f of %.1f MB in use; this view's cut stores %.1f MB, other %.1f MB",
             double(culling_arena.capacity() - culling_arena.free_bytes()) / 1e6, double(culling_arena.capacity()) / 1e6,
             double(cut_bytes) / 1e6, double(view_other) / 1e6);

    // The ray lists: records rays trace against all records, from the partitions' states.
    uint32_t traced_records = 0;
    uint32_t all_records = 0;
    uint32_t most_traced = 0;
    uint32_t unsorted = 0;
    uint32_t balanced = 0;
    uint32_t tried_most = 0;
    uint32_t limit_least = 0xFFFFFFFFu;
    for (const auto& c : state.cuts) {
        uint32_t header[kCutHeaderWords] = {};
        culling_arena.read_at(c.region.offset(), header, sizeof(header));
        vector<uint32_t> states(size_t(c.partitions) * kCutPartitionWords);
        culling_arena.read_at(uint64_t(header[kCutStatesWord]) * sizeof(uint32_t), states.data(), states.size() * sizeof(uint32_t));
        for (uint32_t p = 0; p < c.partitions; ++p) {
            const uint32_t ray_count = states[size_t(p) * kCutPartitionWords + kPartRayCount];
            traced_records += ray_count;
            all_records += states[size_t(p) * kCutPartitionWords + kPartCount];
            most_traced = std::max(most_traced, ray_count);
            unsorted += ray_count > kRaySortMax ? 1u : 0u;
            const uint32_t tried = states[size_t(p) * kCutPartitionWords + kPartBalanced];
            if (ray_count > 4u && tried != 0u) {
                ++balanced;
                tried_most = std::max(tried_most, tried);
                // As velk_lbvh_build_bounded: a balanced tree's height and 16 more.
                const uint32_t leaves = (ray_count + 3u) / 4u;
                uint32_t bits = 0;
                while (leaves > 1u && (1u << bits) < leaves) ++bits;
                limit_least = std::min(limit_least, bits + 16u);
            }
        }
    }
    VELK_LOG(I, "ray lists: %u of %u records; at most %u in a partition, %u partitions past %u sorted in their pages, "
                "%u trees balanced for being too deep sorted (sorted heights up to %u, limits from %u)",
             traced_records, all_records, most_traced, unsorted, kRaySortMax, balanced, tried_most,
             balanced != 0u ? limit_least : 0u);

    // The top tree's partitions: how many have records for rays, and how much their boxes
    // overlap, as the sum of their volumes over the volume of the box around them all.
    if (state.ray_top.valid()) {
        vector<uint32_t> top(size_t(state.ray_top.size() / sizeof(uint32_t)));
        culling_arena.read_at(state.ray_top.offset(), top.data(), top.size() * sizeof(uint32_t));
        const uint32_t cut_count = top[0];
        const uint32_t leaves = top[1];
        const uint32_t node_count = top[2];
        const size_t nodes_at = kRayTopHeaderWords + size_t(cut_count) * kRayTopCutWords + size_t(leaves) * kRayTopLeafWords;
        double volume = 0.0;
        double lo[3] = {1e30, 1e30, 1e30};
        double hi[3] = {-1e30, -1e30, -1e30};
        uint32_t boxes = 0;
        for (uint32_t n = 0; n < node_count && nodes_at + (size_t(n) + 1u) * kCutNodeWords <= top.size(); ++n) {
            const uint32_t* node = top.data() + nodes_at + size_t(n) * kCutNodeWords;
            for (uint32_t k = 0; k < 2; ++k) {
                if ((node[12u + k] & kCutLeaf) == 0 || node[12u + k] == 0xFFFFFFFFu) continue;
                float b[6];
                std::memcpy(b, node + k * 6u, sizeof(b));
                if (b[0] > b[3] || b[1] > b[4] || b[2] > b[5]) continue;
                volume += double(b[3] - b[0]) * double(b[4] - b[1]) * double(b[5] - b[2]);
                for (int a = 0; a < 3; ++a) {
                    lo[a] = std::min(lo[a], double(b[a]));
                    hi[a] = std::max(hi[a], double(b[3 + a]));
                }
                ++boxes;
            }
        }
        const double around = boxes != 0 ? (hi[0] - lo[0]) * (hi[1] - lo[1]) * (hi[2] - lo[2]) : 0.0;
        VELK_LOG(I, "ray top tree: %u partitions with records for rays of %u, their boxes' volumes %.1f times the "
                    "box around them all (%.0f by %.0f by %.0f)",
                 boxes, leaves, around > 0.0 ? volume / around : 0.0, hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]);
    }
}

} // namespace velk

#endif // VELK_RENDER_FRAME_INSTANCE_CULL_LOG_H
