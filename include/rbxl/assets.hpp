#pragma once
// Asset references inside a decoded place.
//
// A place keeps only asset ids for the meshes its parts draw: a MeshPart's
// MeshId, and a union's baked mesh behind its `AssetId`. These helpers find
// those ids so a tool can fetch them; they do no network access themselves.
#include <rbxl/dom.hpp>

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rbxl {

// The numeric asset id in a content string: `rbxassetid://123`,
// `https://www.roblox.com/asset/?id=123`, `...&id=123`, or a bare `123`.
// Surrounding whitespace is ignored. Returns nullopt for anything else,
// including `rbxasset://` file paths and `rbxthumb://` generated thumbnails.
std::optional<uint64_t> assetIdFromContent(std::string_view content);

// Every union's asset id in `dom`, from its `AssetId` or, as Roblox writes it
// since release 645, its `Content`, sorted and without repeats, and how many
// unions had no usable id (their mesh is either embedded in MeshData or not
// in the file at all).
//
// `physics` holds, for each id, the first non-empty PhysicalConfigData (the
// union's CSGPHS collision data) seen on a union with that id. Roblox keeps
// those bytes in a place even when a union's AssetId is gone, so they let a
// caller recognise the same union in another place.
struct UnionAssetIds {
    std::vector<uint64_t> ids;
    std::size_t unionsWithoutId = 0;
    std::map<uint64_t, std::string> physics;
};
UnionAssetIds unionAssetIds(const Dom& dom);

// The mesh asset ids a place's parts draw, sorted and without repeats: each
// MeshPart's, SpecialMesh's or FileMesh's MeshId or MeshContent (the latter
// is what Roblox writes since release 645). Ids are Roblox `.mesh` assets;
// unions are not included, see unionAssetIds.
std::vector<uint64_t> meshAssetIds(const Dom& dom);

// The image asset ids a place's surfaces draw, sorted and without repeats:
// a MeshPart's TextureID (or TextureContent), every map of a SurfaceAppearance
// (ColorMap, NormalMap, RoughnessMap, MetalnessMap, each also in its
// `...Content` spelling), a SpecialMesh's TextureId, a Decal's or Texture's
// Texture (or ColorMapContent), a ParticleEmitter's, Beam's or Trail's
// Texture, and an ImageLabel's or ImageButton's Image (or ImageContent).
std::vector<uint64_t> textureAssetIds(const Dom& dom);

}  // namespace rbxl
