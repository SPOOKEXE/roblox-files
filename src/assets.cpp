#include <rbxl/assets.hpp>
#include <rbxl/variant.hpp>

#include <algorithm>
#include <cctype>
#include <string>

namespace rbxl {

namespace {

// Digits at the start of `s` as a number; nullopt when there are none or they
// overflow.
std::optional<uint64_t> leadingNumber(std::string_view s) {
    uint64_t value = 0;
    std::size_t n = 0;
    while (n < s.size() && s[n] >= '0' && s[n] <= '9') {
        const uint64_t digit = static_cast<uint64_t>(s[n] - '0');
        if (value > (UINT64_MAX - digit) / 10) return std::nullopt;
        value = value * 10 + digit;
        ++n;
    }
    if (n == 0) return std::nullopt;
    return value;
}

// The content string a property holds, for the types Roblox has used for
// `AssetId` over time.
std::string_view contentOf(const Variant& value) {
    if (const auto* s = std::get_if<std::string>(&value)) return *s;
    if (const auto* c = std::get_if<ContentId>(&value)) return c->url;
    if (const auto* c = std::get_if<Content>(&value)) {
        if (c->sourceType == Content::SourceType::Uri) return c->uri;
    }
    return {};
}

bool isUnionClass(const std::string& className) {
    return className == "UnionOperation" || className == "NegateOperation" ||
           className == "IntersectOperation" || className == "PartOperation";
}

}  // namespace

std::optional<uint64_t> assetIdFromContent(std::string_view content) {
    // Roblox Studio keeps whitespace typed around an id; it means nothing.
    while (!content.empty() && std::isspace(static_cast<unsigned char>(content.front()))) content.remove_prefix(1);
    while (!content.empty() && std::isspace(static_cast<unsigned char>(content.back()))) content.remove_suffix(1);
    // A generated thumbnail (an avatar headshot, say) names a user or place,
    // not an asset.
    if (content.substr(0, 11) == "rbxthumb://") return std::nullopt;
    constexpr std::string_view kScheme = "rbxassetid://";
    if (content.substr(0, kScheme.size()) == kScheme) {
        const auto rest = content.substr(kScheme.size());
        const auto id = leadingNumber(rest);
        // The whole remainder must be the id.
        if (id && std::to_string(*id).size() == rest.size()) return id;
        return std::nullopt;
    }
    // `?id=` or `&id=` in a URL.
    for (std::string_view key : {std::string_view("?id="), std::string_view("&id=")}) {
        const auto at = content.find(key);
        if (at != std::string_view::npos) return leadingNumber(content.substr(at + key.size()));
    }
    // A bare number.
    const auto id = leadingNumber(content);
    if (id && std::to_string(*id).size() == content.size()) return id;
    return std::nullopt;
}

UnionAssetIds unionAssetIds(const Dom& dom) {
    UnionAssetIds out;
    for (InstanceId id = 0; dom.valid(id); ++id) {
        if (!isUnionClass(dom.at(id).className)) continue;
        std::optional<uint64_t> asset;
        // `Content` is the spelling Roblox writes since release 645.
        for (const char* property : {"AssetId", "Content"}) {
            if (asset) break;
            if (const Variant* value = dom.getProperty(id, property))
                asset = assetIdFromContent(contentOf(*value));
        }
        if (!asset) { ++out.unionsWithoutId; continue; }
        out.ids.push_back(*asset);
        if (const Variant* value = dom.getProperty(id, "PhysicalConfigData")) {
            const auto* shared = std::get_if<SharedString>(value);
            if (shared && !shared->value.empty()) out.physics.emplace(*asset, shared->value);
        }
    }
    std::sort(out.ids.begin(), out.ids.end());
    out.ids.erase(std::unique(out.ids.begin(), out.ids.end()), out.ids.end());
    return out;
}

std::vector<uint64_t> textureAssetIds(const Dom& dom) {
    struct Slots {
        const char* className;
        std::vector<const char*> properties;
    };
    static const std::vector<Slots> slots = {
        {"MeshPart", {"TextureID", "TextureContent"}},
        {"SurfaceAppearance",
         {"ColorMap", "ColorMapContent", "NormalMap", "NormalMapContent", "RoughnessMap",
          "RoughnessMapContent", "MetalnessMap", "MetalnessMapContent"}},
        {"SpecialMesh", {"TextureId", "TextureContent"}},
        {"FileMesh", {"TextureId", "TextureContent"}},
        {"Decal", {"Texture", "TextureContent", "ColorMapContent"}},
        {"Texture", {"Texture", "TextureContent", "ColorMapContent"}},
        {"ParticleEmitter", {"Texture", "TextureContent"}},
        {"Beam", {"Texture", "TextureContent"}},
        {"Trail", {"Texture", "TextureContent"}},
        {"ImageLabel", {"Image", "ImageContent"}},
        {"ImageButton", {"Image", "ImageContent"}},
    };
    std::vector<uint64_t> ids;
    for (InstanceId id = 0; dom.valid(id); ++id) {
        const std::string& className = dom.at(id).className;
        for (const Slots& slot : slots) {
            if (className != slot.className) continue;
            for (const char* property : slot.properties) {
                if (const Variant* value = dom.getProperty(id, property)) {
                    if (const auto asset = assetIdFromContent(contentOf(*value))) ids.push_back(*asset);
                }
            }
        }
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids;
}

std::vector<uint64_t> meshAssetIds(const Dom& dom) {
    std::vector<uint64_t> ids;
    for (InstanceId id = 0; dom.valid(id); ++id) {
        const std::string& className = dom.at(id).className;
        if (className != "MeshPart" && className != "SpecialMesh" && className != "FileMesh") continue;
        for (const char* property : {"MeshId", "MeshContent"}) {
            if (const Variant* value = dom.getProperty(id, property)) {
                if (const auto asset = assetIdFromContent(contentOf(*value))) ids.push_back(*asset);
            }
        }
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids;
}

}  // namespace rbxl
