#ifndef VELK_RENDER_FRAME_LIGHT_POOL_LAYOUT_H
#define VELK_RENDER_FRAME_LIGHT_POOL_LAYOUT_H

#include <velk-render/frame/cull_layout.h>

#include <cstdint>

namespace velk {

/// No word: an empty slot, a region not made, a light not named.
inline constexpr uint32_t kLightNone = 0xFFFFFFFFu;

#define VELK_LIGHT_LIMITS(X, cp, gp) \
    X(cp, gp, Slots, SLOTS, 8)       \
    X(cp, gp, Changes, CHANGES, 128)

/// What changed this frame for the light (kChangeList, VELK_CHANGE_LIST), then a VELK_CHANGE
/// for each change.
#define VELK_CHANGE_LIST(X, cp, gp)                                                                \
    X(cp, gp, Count, COUNT, 0)                                                                 \
    X(cp, gp, Flags, FLAGS, 1)                  /* VELK_CHANGE_LIST_FLAG bits */               \
    X(cp, gp, Changes, CHANGES, 4)

/// The bits of a change list's flags (kChangeListFlag, VELK_CHANGE_LIST_FLAG).
#define VELK_CHANGE_LIST_FLAG(X, cp, gp)                                                           \
    X(cp, gp, All, ALL, 1)                      /* everything counts as changed */             \
    X(cp, gp, DirectAll, DIRECT_ALL, 2)         /* lights changed that the list had no room for, \
                                                   none waking the probes: for the direct light \
                                                   everything changed; the probes ignore it */

/// A change carries a world-space box and a light index relative to this view's lights_base
/// in the scene light buffer (set 1, slot 5). kLightNone marks a geometry change in the box.
/// Wake bit k selects probe cells of width 2^(k - 3) (kProbeCellLevels).
#define VELK_CHANGE(X, cp, gp)                                                                     \
    X(cp, gp, Min, MIN, 0)                      /* three floats */                             \
    X(cp, gp, Light, LIGHT, 3)                                                                 \
    X(cp, gp, Max, MAX, 4)                      /* three floats */                             \
    X(cp, gp, Wakes, WAKES, 7)                                                                 \
    X(cp, gp, Words, WORDS, 8)

VELK_LIGHT_LIMITS(VELK_LAYOUT_CPP_WORD, Light, LIGHT)
VELK_CHANGE_LIST(VELK_LAYOUT_CPP_WORD, ChangeList, CHANGE_LIST)
VELK_CHANGE_LIST_FLAG(VELK_LAYOUT_CPP_WORD, ChangeListFlag, CHANGE_LIST_FLAG)
VELK_CHANGE(VELK_LAYOUT_CPP_WORD, Change, CHANGE)

#define VELK_LIGHT_LIST_LAYOUT_GLSL \
    VELK_LIGHT_LIMITS(VELK_LAYOUT_GLSL_WORD, Light, LIGHT) \
    VELK_CHANGE_LIST(VELK_LAYOUT_GLSL_WORD, ChangeList, CHANGE_LIST) \
    VELK_CHANGE_LIST_FLAG(VELK_LAYOUT_GLSL_WORD, ChangeListFlag, CHANGE_LIST_FLAG) \
    VELK_CHANGE(VELK_LAYOUT_GLSL_WORD, Change, CHANGE)

/// Pixels VELK_LIGHT_READ can name, whose probes the lighting and the probes' passes write
/// (VELK_LIGHT_DEBUG_BLOCK), and the words of each one's probes (VELK_PROBE_READ_WORDS).
inline constexpr uint32_t kLightReadPixels = 4;
inline constexpr uint32_t kLightProbeReadWords = 128;

/// The change-list header, followed by one entry per change, in the light arena.
inline constexpr uint32_t kLightChangeHeaderWords = kChangeListChanges;
inline constexpr uint32_t kLightChangeWords = kChangeWords;

/// Bounce light from screen probes: a probe per kLightProbePixels square of the screen, at the
/// surface its middle pixel shows. kLightProbeWords each (VELK_PROBE): its light as 12 halves
/// (velk_probe_read), its position relative to the camera (3 floats), its normal (snorm 16 bits
/// each, octahedral) and how many frames it has gathered (a float, 0 for no surface). Its light
/// is the mean radiance arriving at its own normal, weighted by cosine, as the lighting takes it,
/// and for each colour the direction it mostly comes from (L1), which carries it to other normals
/// (velk_probe_eval). Three stores: this frame's rays, and the filtered light of this frame and
/// the last, swapping.
inline constexpr uint32_t kLightProbePixels = 16;
inline constexpr uint32_t kLightProbeWords = kProbeWords;
/// Rays a probe traces a frame, each in its own quarter of the hemisphere.
inline constexpr uint32_t kLightProbeRays = 4;
/// Threads in a work group of the probes' gather: a 2 by 2 tile of probes, kLightProbeRays each.
inline constexpr uint32_t kLightProbeGroupThreads = 16;
/// Threads in a work group of the reflections' trace: 8 by 4 blocks of 2 by 2 pixels, a block each.
inline constexpr uint32_t kReflectGroupThreads = 32;
/// The most frames a glossy reflection blends (reflect_resolve_src): few while the camera moves,
/// more while it stands still; and the still frames after which the reflections are kept as they
/// are, neither traced nor resolved: the blend full, then each block's four pixels once more.
inline constexpr uint32_t kReflectMovingFrames = 16;
inline constexpr uint32_t kReflectSettledFrames = 64;
inline constexpr uint32_t kReflectStillFrames = kReflectSettledFrames + 4;
/// The probes' light kept in world space (VELK_PROBE_CELL_GLSL): a cell for a place and the way a
/// surface there faces, as wide as a probe's square is at its distance from the camera, found by
/// a hash. A probe whose cell has kProbeCellSettled samples and nothing changed since casts no
/// rays and takes its light; else one probe a frame adds its rays to it. Cells unread for
/// kProbeCellKeepFrames are let go of. A light or a box that changed near a cell
/// (kProbeCellLevels), or everything changing, starts its light moving again, from
/// kProbeCellWoken samples.
inline constexpr uint32_t kProbeCellSlots = 1u << 17;
inline constexpr uint32_t kProbeCellWords = 12;
inline constexpr uint32_t kProbeCellSettled = 64;
inline constexpr uint32_t kProbeCellWoken = 4;
inline constexpr uint32_t kProbeCellKeepFrames = 240;
/// The widths a cell can have, 2^(k - 3) for k below this: the bits of a change's VELK_CHANGE_WAKES.
/// A light wakes the cells of a width once it moved that far since it last woke them, or its
/// brightness changed: the light it casts around moves by as much, and a cell does not see a
/// move smaller than itself.
inline constexpr uint32_t kProbeCellLevels = 32;
/// The list of probes that cast rays this frame (light_probes_main_src): how many, then the
/// trace's dispatch arguments, then the probes' summed light and how many it holds, by frame
/// parity (VELK_PROBE_LIST_SUM), then two words a probe.
inline constexpr uint32_t kProbeListHeaderWords = 8;
inline constexpr uint32_t kProbeListEntryWords = 2;
static_assert(kLightProbeRays * 4u == kLightProbeGroupThreads, "a group is a 2 by 2 tile of probes");

/// A view's counts of what the screen probes and the reflections did, for the log, a region of
/// its own in the light arena: each word's name in C++ (kProbeCount, then the first name) and in
/// the shaders (VELK_PROBE_COUNT_, then the second), and its place. "Summed": added up until the
/// log reads and clears it.
#define VELK_PROBE_COUNTS(X)                                                                                         \
    X(ProbesRead, PROBES_READ, 0)        /* summed: screen probes that read their cell without rays, that added      \
                                            rays to it, that cast rays alone, and settled cells a change woke:       \
                                            four words */                                                            \
    X(DeepestProbes, DEEPEST_PROBES, 4)  /* the deepest walk stack in the screen probes, until the log */            \
    X(Reflect, REFLECT, 5)               /* summed: the reflection trace's blocks, the rays they cast, those of a    \
                                            mirror (roughness under 0.05), those of roughness 0.05 to 0.15, and      \
                                            those from a surface 5 to 20 and over 20 away from the camera: six words */ \
    X(ReflectScreen, REFLECT_SCREEN, 11) /* summed: the reflection trace's rays the screen answered */               \
    X(WalkProbes, WALK_PROBES, 12)       /* summed: the screen probes' rays, and their walks' top tree nodes,        \
                                            partitions entered, partition tree nodes, mesh tree nodes and triangles  \
                                            tested, nodes and triangles in sixteens: six words */                    \
    X(WalkReflect, WALK_REFLECT, 18)     /* likewise the reflection trace's: six words */                            \
    X(WalkDropped, WALK_DROPPED, 24)     /* entries the probes' and reflections' walks dropped for a full stack,     \
                                            until the log */                                                         \
    X(ProbePrior, PROBE_PRIOR, 25)       /* summed, with VELK_PROBE_PRIOR_COUNTS: screen probes that added to a new  \
                                            cell, of them those that found the last frame's probe at their place,    \
                                            those that did not take it as a change came since, those whose cell the  \
                                            next width up held light, and that cell's samples; then of all adders,   \
                                            those that showed the last frame's probe, the frames it counted for, and \
                                            those it counted for 8 or more: eight words */                           \
    X(Debug, DEBUG, 33)                  /* the word of the probe reads (VELK_LIGHT_DEBUG_BLOCK) while              \
                                            VELK_LIGHT_READ names pixels, kLightNone otherwise */                    \
    X(End, END, 34)

#define VELK_PROBE_COUNT_CPP_WORD(cpp, glsl, word) inline constexpr uint32_t kProbeCount##cpp = word;
VELK_PROBE_COUNTS(VELK_PROBE_COUNT_CPP_WORD)
#undef VELK_PROBE_COUNT_CPP_WORD
inline constexpr uint32_t kProbeCountWords = kProbeCountEnd;

/// The probe reads, a region of its own made only while VELK_LIGHT_READ names pixels (its word in
/// the counts' DEBUG): each word's name in C++ (kLightDebug, then the first name) and in the
/// shaders (VELK_DEBUG_, then the second), and its place in the block.
#define VELK_LIGHT_DEBUG_BLOCK(X)                                                                                    \
    X(ReadPixels, READ_PIXELS, 0)        /* VELK_LIGHT_READ's pixels, x | y << 16, kLightNone for none:              \
                                            kLightReadPixels words */                                                \
    X(ProbeReads, PROBE_READS, 4)        /* the probes they read and the rays of the one under them,                 \
                                            kLightProbeReadWords each (VELK_PROBE_READ_*) */                         \
    X(End, END, 516)

#define VELK_LIGHT_DEBUG_CPP_WORD(cpp, glsl, word) inline constexpr uint32_t kLightDebug##cpp = word;
VELK_LIGHT_DEBUG_BLOCK(VELK_LIGHT_DEBUG_CPP_WORD)
#undef VELK_LIGHT_DEBUG_CPP_WORD
static_assert(kLightDebugProbeReads == kLightDebugReadPixels + kLightReadPixels
                  && kLightDebugEnd == kLightDebugProbeReads + kLightReadPixels * kLightProbeReadWords,
              "the read pixels' words, then their probes");

/// The counts' and the probe reads' words, for the shaders: a #define VELK_PROBE_COUNT_ or
/// VELK_DEBUG_ each.
#define VELK_PROBE_COUNT_GLSL_WORD(cpp, glsl, word) "#define VELK_PROBE_COUNT_" #glsl " " #word "u\n"
#define VELK_LIGHT_DEBUG_GLSL_WORD(cpp, glsl, word) "#define VELK_DEBUG_" #glsl " " #word "u\n"
#define VELK_PROBE_COUNTS_GLSL VELK_PROBE_COUNTS(VELK_PROBE_COUNT_GLSL_WORD) VELK_LIGHT_DEBUG_BLOCK(VELK_LIGHT_DEBUG_GLSL_WORD)

} // namespace velk

#endif // VELK_RENDER_FRAME_LIGHT_POOL_LAYOUT_H
