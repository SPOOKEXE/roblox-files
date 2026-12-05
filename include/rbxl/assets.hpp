#pragma once
// Asset references inside a decoded place.
//
// A union (UnionOperation, NegateOperation, IntersectOperation) saved by
// Roblox Studio usually keeps its baked mesh on Roblox's servers and only an
// `AssetId` in the file. These helpers find those ids so a tool can fetch
// them; they do no network access themselves.
#include <rbxl/dom.hpp>

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace rbxl {

// The numeric asset id in a content string: `rbxassetid://123`,
// `https://www.roblox.com/asset/?id=123`, `...&id=123`, or a bare `123`.
// Returns nullopt for anything else, including `rbxasset://` file paths.
std::optional<uint64_t> assetIdFromContent(std::string_view content);

// Every union's asset id in `dom`, sorted and without repeats, and how many
// unions had no usable id (their mesh is either embedded in MeshData or not
// in the file at all).
struct UnionAssetIds {
    std::vector<uint64_t> ids;
    std::size_t unionsWithoutId = 0;
};
UnionAssetIds unionAssetIds(const Dom& dom);

}  // namespace rbxl
