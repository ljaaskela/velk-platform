#ifndef VELK_RENDER_FRAME_LIGHT_MAP_LAYOUT_H
#define VELK_RENDER_FRAME_LIGHT_MAP_LAYOUT_H

#include <cstdint>

namespace velk {

/// Moving lights' shadow maps: the lights that have one this frame, and what each casts its
/// shadows with, from the records shadow rays trace (light_cull_main_src).

/// Lights with a map at once, at most. A moving light past them keeps the light points' shadows.
inline constexpr uint32_t kLightMapLights = 32;
/// Frames a moving light stands still before it hands its shadows back to the light points, and
/// frames it then keeps its map while they take over.
inline constexpr uint32_t kLightStillFrames = 20;
inline constexpr uint32_t kLightHandBackFrames = 30;
/// The atlas of the maps: square tiles of kLightMapTilePixels, kLightMapAtlasColumns a row, six for
/// each light with a map (a point light's cube faces; a spot light uses the first).
inline constexpr uint32_t kLightMapTilePixels = 256;
inline constexpr uint32_t kLightMapAtlasColumns = 16;
inline constexpr uint32_t kLightMapAtlasRows = (kLightMapLights * 6 + kLightMapAtlasColumns - 1) / kLightMapAtlasColumns;
/// What the atlas holds where nothing was drawn: no caster.
inline constexpr float kLightMapNothing = 1e30f;
/// Records a light's caster list holds. A light whose casters do not fit gets no map this frame.
inline constexpr uint32_t kLightCasterCapacity = 16384;

/// The table of lights with a map (kLightMapTable): a header, then kLightMapEntryWords a light.
inline constexpr uint32_t kLightMapTableCount = 0;          ///< How many lights it lists.
inline constexpr uint32_t kLightMapTableHeaderWords = 4;
/// A light of the table.
inline constexpr uint32_t kLightMapEntryLight = 0;          ///< Its index in the frame's lights.
inline constexpr uint32_t kLightMapEntryKind = 1;           ///< LightType: 1 point, 2 spot.
inline constexpr uint32_t kLightMapEntryPosition = 2;       ///< Where it is, three floats, in the world.
inline constexpr uint32_t kLightMapEntryRange = 5;          ///< Its range, a float; 0 for none.
inline constexpr uint32_t kLightMapEntryDirection = 6;      ///< Which way a spot shines, three floats.
inline constexpr uint32_t kLightMapEntryCosOuter = 9;       ///< A spot's cone, the cosine of its outer angle.
inline constexpr uint32_t kLightMapEntryCasters = 10;       ///< The word of its caster list.
inline constexpr uint32_t kLightMapEntryWords = 12;

/// A light's caster list (kLightCasters): a header, then a draw command a record
/// (kLightCasterCommandWords, as VkDrawIndirectCommand), then what each draws
/// (kLightCasterRecordWords), both kLightCasterCapacity long.
inline constexpr uint32_t kLightCastersCount = 0;           ///< Records listed, the commands' count.
inline constexpr uint32_t kLightCastersOverflow = 1;        ///< 1 when some did not fit.
inline constexpr uint32_t kLightCastersTriangles = 2;       ///< Triangles the listed records draw.
inline constexpr uint32_t kLightCastersClusters = 3;        ///< Of the records rays trace in its reach: clusters,
inline constexpr uint32_t kLightCastersQuads = 4;           ///< quads,
inline constexpr uint32_t kLightCastersPatches = 5;         ///< patches of small members, which no map draws,
inline constexpr uint32_t kLightCastersMeshes = 6;          ///< whole meshes and
inline constexpr uint32_t kLightCastersShapes = 7;          ///< analytic shapes, neither drawn yet.
inline constexpr uint32_t kLightCastersHeaderWords = 8;
inline constexpr uint32_t kLightCasterCommandWords = 4;
/// What a listed record draws: a cluster's triangles or a quad's two.
inline constexpr uint32_t kLightCasterInstance = 0;         ///< Its instance; a quad's node word.
inline constexpr uint32_t kLightCasterCluster = 1;          ///< Its cluster's word; kCullNoSlot for a quad.
inline constexpr uint32_t kLightCasterRecordWords = 2;
/// Words of a caster list.
inline constexpr uint32_t kLightCastersWords
    = kLightCastersHeaderWords + kLightCasterCapacity * (kLightCasterCommandWords + kLightCasterRecordWords);

} // namespace velk

#endif // VELK_RENDER_FRAME_LIGHT_MAP_LAYOUT_H
