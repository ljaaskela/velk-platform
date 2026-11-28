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
/// The atlas of the maps: square tiles of kLightMapTilePixels, six for each light with a map, as a
/// block of kLightMapSlotColumns by kLightMapSlotRows tiles, kLightMapSlotsAcross blocks a row (a
/// point light's cube faces; a spot light uses the first; a directional light's cascades, the
/// nearest first).
inline constexpr uint32_t kLightMapTilePixels = 256;
inline constexpr uint32_t kLightMapSlotColumns = 3;
inline constexpr uint32_t kLightMapSlotRows = 2;
inline constexpr uint32_t kLightMapSlotsAcross = 4;
inline constexpr uint32_t kLightMapAtlasColumns = kLightMapSlotsAcross * kLightMapSlotColumns;
inline constexpr uint32_t kLightMapAtlasRows = (kLightMapLights + kLightMapSlotsAcross - 1) / kLightMapSlotsAcross * kLightMapSlotRows;
/// Where the tile of face @p face of the map in slot @p slot starts in the atlas, in tiles, across
/// and down (light_map_read.glsl's velk_light_map_tile alike).
inline constexpr uint32_t light_map_tile_x(uint32_t slot, uint32_t face)
{
    return (slot % kLightMapSlotsAcross) * kLightMapSlotColumns + face % kLightMapSlotColumns;
}
inline constexpr uint32_t light_map_tile_y(uint32_t slot, uint32_t face)
{
    return (slot / kLightMapSlotsAcross) * kLightMapSlotRows + face / kLightMapSlotColumns;
}
/// What the atlas holds where nothing was drawn: no caster.
inline constexpr float kLightMapNothing = 1e30f;
/// Records a light's caster list holds. A light whose casters do not fit gets no map this frame.
inline constexpr uint32_t kLightCasterCapacity = 16384;

/// The table of lights with a map (kLightMapTable): a header, then kLightMapEntryWords a light, then
/// a word for each light of the frame (kLightMapTableIndex) saying which map it has and how it moves.
/// The light header's word kLightHeaderMapTable names it.
inline constexpr uint32_t kLightMapTableCount = 0;          ///< How many lights it lists.
inline constexpr uint32_t kLightMapTableAtlas = 1;          ///< The atlas's texture id, kCullNoSlot before it is made.
inline constexpr uint32_t kLightMapTableLights = 2;         ///< How many words the index has: the frame's lights, at most kLightMapIndexCapacity.
inline constexpr uint32_t kLightMapTablePending = 3;        ///< Pixels whose light points were still pending as a light gave back its map, for the log.
inline constexpr uint32_t kLightMapTableHeaderWords = 4;
/// Lights the index has a word for; a light past them has no map.
inline constexpr uint32_t kLightMapIndexCapacity = 4096;
/// A light's word in the index: its map's place in the table in the low 8 bits, how it moves above,
/// or kCullNoSlot for no map.
inline constexpr uint32_t kLightMapMoving = 1u << 8;        ///< It moves: its shadows are its map's.
inline constexpr uint32_t kLightMapHandingBack = 2u << 8;   ///< It stopped: its map stands in where its points are still pending.
inline constexpr uint32_t kLightMapReleasing = 3u << 8;     ///< Its last frame handing back.
inline constexpr uint32_t kLightMapStateMask = 3u << 8;
/// The light header's word naming the table, after the light grid's (word 18).
inline constexpr uint32_t kLightHeaderMapTable = 19;
/// A light of the table.
inline constexpr uint32_t kLightMapEntryLight = 0;          ///< Its index in the frame's lights.
inline constexpr uint32_t kLightMapEntryKind = 1;           ///< LightType: 0 directional, 1 point, 2 spot.
inline constexpr uint32_t kLightMapEntryPosition = 2;       ///< Where it is, three floats, in the world.
inline constexpr uint32_t kLightMapEntryRange = 5;          ///< Its range, a float; 0 for none.
inline constexpr uint32_t kLightMapEntryDirection = 6;      ///< Which way a spot or directional light shines, three floats.
inline constexpr uint32_t kLightMapEntryCosOuter = 9;       ///< A spot's cone, the cosine of its outer angle.
inline constexpr uint32_t kLightMapEntryCasters = 10;       ///< The word of its caster list.
/// A directional light's cascades, kLightMapFaces of them, the nearest first, each the box its
/// face's map covers (light_map_face.glsl's velk_light_map_sun_clip): its middle in the world,
/// three floats, half its width across the light and half its depth along it.
inline constexpr uint32_t kLightMapEntryCascades = 12;
inline constexpr uint32_t kLightMapCascadeWords = 5;
inline constexpr uint32_t kLightMapEntryWords = kLightMapEntryCascades + 6 * kLightMapCascadeWords;
/// A directional light's cascade splits along the view: this much of steps alike in ratio, the
/// rest of steps alike in length.
inline constexpr float kLightMapCascadeSplit = 0.6f;

/// A light's caster list (kLightCasters): a header, then each face's draw commands
/// (kLightCasterCommandWords each, as VkDrawIndirectCommand, kLightCasterCapacity a face, kLightMapFaces
/// faces), then what each listed record draws (kLightCasterRecordWords, kLightCasterCapacity of
/// them), which a face's commands name by place.
inline constexpr uint32_t kLightCastersCount = 0;           ///< Records listed.
inline constexpr uint32_t kLightCastersOverflow = 1;        ///< 1 when some did not fit.
inline constexpr uint32_t kLightCastersTriangles = 2;       ///< Triangles the listed records draw.
inline constexpr uint32_t kLightCastersClusters = 3;        ///< Of the records rays trace in its reach: clusters,
inline constexpr uint32_t kLightCastersQuads = 4;           ///< quads,
inline constexpr uint32_t kLightCastersPatches = 5;         ///< patches of small members, which no map draws,
inline constexpr uint32_t kLightCastersMeshes = 6;          ///< whole meshes and
inline constexpr uint32_t kLightCastersShapes = 7;          ///< analytic shapes, neither drawn yet.
inline constexpr uint32_t kLightCastersFaceCounts = 8;      ///< Each face's commands, kLightMapFaces words.
inline constexpr uint32_t kLightCastersSubmitted = 14;      ///< Triangles the faces' commands draw, for the log.
inline constexpr uint32_t kLightCastersHeaderWords = 16;
inline constexpr uint32_t kLightCasterCommandWords = 4;
/// Faces a light's map has at most: a cube's.
inline constexpr uint32_t kLightMapFaces = 6;
/// What a listed record draws: a cluster's triangles, a quad's two, or a patch's disk.
inline constexpr uint32_t kLightCasterInstance = 0;         ///< Its instance; a quad's or patch's node word.
/// Its cluster's word; kCullNoSlot for a quad, kLightCasterPatch for a patch of small members.
inline constexpr uint32_t kLightCasterCluster = 1;
inline constexpr uint32_t kLightCasterPatch = 0xFFFFFFFEu;
inline constexpr uint32_t kLightCasterRecordWords = 2;
/// Where the table's index starts.
inline constexpr uint32_t kLightMapTableIndex = kLightMapTableHeaderWords + kLightMapLights * kLightMapEntryWords;
/// Words of the table.
inline constexpr uint32_t kLightMapTableWords = kLightMapTableIndex + kLightMapIndexCapacity;
/// Words of a caster list.
inline constexpr uint32_t kLightCastersWords
    = kLightCastersHeaderWords + kLightCasterCapacity * (kLightMapFaces * kLightCasterCommandWords + kLightCasterRecordWords);
/// Where face @p face's commands start in a caster list, and where its records do.
inline constexpr uint32_t light_caster_commands(uint32_t face)
{
    return kLightCastersHeaderWords + face * kLightCasterCapacity * kLightCasterCommandWords;
}
inline constexpr uint32_t kLightCasterRecords = kLightCastersHeaderWords + kLightMapFaces * kLightCasterCapacity * kLightCasterCommandWords;

} // namespace velk

#endif // VELK_RENDER_FRAME_LIGHT_MAP_LAYOUT_H
