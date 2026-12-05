#include <doctest.h>
#include <rbxl/assets.hpp>
#include <rbxl/variant.hpp>

using namespace rbxl;

TEST_CASE("assetIdFromContent reads every spelling Roblox writes") {
    CHECK(assetIdFromContent("rbxassetid://5008593707") == 5008593707ull);
    CHECK(assetIdFromContent("https://www.roblox.com//asset/?id=5008593707") == 5008593707ull);
    CHECK(assetIdFromContent("http://www.roblox.com/asset/?version=1&id=42") == 42ull);
    CHECK(assetIdFromContent("123") == 123ull);
    CHECK(assetIdFromContent("rbxassetid://168892432 ") == 168892432ull);
}

TEST_CASE("assetIdFromContent refuses what is not an asset id") {
    CHECK_FALSE(assetIdFromContent(""));
    CHECK_FALSE(assetIdFromContent("rbxasset://fonts/union.mesh"));
    CHECK_FALSE(assetIdFromContent("rbxthumb://type=AvatarHeadShot&id=1041213550&w=150&h=150"));
    CHECK_FALSE(assetIdFromContent("rbxassetid://"));
    CHECK_FALSE(assetIdFromContent("rbxassetid://12abc"));
    CHECK_FALSE(assetIdFromContent("12abc"));
    CHECK_FALSE(assetIdFromContent("99999999999999999999999"));
}

TEST_CASE("meshAssetIds reads MeshId, MeshContent and special meshes once each") {
    Dom dom;
    const auto legacy = dom.create("MeshPart");
    dom.setProperty(legacy, "MeshId", Variant(ContentId{"rbxassetid://5"}));
    const auto modern = dom.create("MeshPart");
    Content content;
    content.sourceType = Content::SourceType::Uri;
    content.uri = "rbxassetid://9";
    dom.setProperty(modern, "MeshContent", Variant(content));
    const auto special = dom.create("SpecialMesh");
    dom.setProperty(special, "MeshId", Variant(ContentId{"http://www.roblox.com/asset/?id=5"}));
    const auto modernSpecial = dom.create("SpecialMesh");
    dom.setProperty(modernSpecial, "MeshContent", Variant(content));
    const auto decal = dom.create("Decal");
    dom.setProperty(decal, "MeshId", Variant(ContentId{"rbxassetid://77"}));
    const auto union_ = dom.create("UnionOperation");
    dom.setProperty(union_, "AssetId", Variant(ContentId{"rbxassetid://88"}));

    CHECK(meshAssetIds(dom) == std::vector<uint64_t>{5, 9});
}

TEST_CASE("textureAssetIds reads every surface slot once each") {
    Dom dom;
    const auto part = dom.create("MeshPart");
    dom.setProperty(part, "TextureID", Variant(ContentId{"rbxassetid://1"}));
    const auto surface = dom.create("SurfaceAppearance");
    Content colour;
    colour.sourceType = Content::SourceType::Uri;
    colour.uri = "rbxassetid://2";
    dom.setProperty(surface, "ColorMapContent", Variant(colour));
    dom.setProperty(surface, "NormalMap", Variant(ContentId{"rbxassetid://3"}));
    const auto decal = dom.create("Decal");
    dom.setProperty(decal, "Texture", Variant(ContentId{"rbxassetid://1"}));
    const auto particles = dom.create("ParticleEmitter");
    dom.setProperty(particles, "Texture", Variant(ContentId{"rbxassetid://4"}));
    const auto label = dom.create("ImageLabel");
    Content image;
    image.sourceType = Content::SourceType::Uri;
    image.uri = "rbxassetid://5";
    dom.setProperty(label, "ImageContent", Variant(image));
    const auto sound = dom.create("Sound");
    dom.setProperty(sound, "Texture", Variant(ContentId{"rbxassetid://9"}));

    CHECK(textureAssetIds(dom) == std::vector<uint64_t>{1, 2, 3, 4, 5});
}

TEST_CASE("unionAssetIds collects each union's id once and counts unions without one") {
    Dom dom;
    const auto a = dom.create("UnionOperation");
    dom.setProperty(a, "AssetId", Variant(std::string("https://www.roblox.com//asset/?id=7")));
    dom.setProperty(a, "PhysicalConfigData", Variant(SharedString{"", "CSGPHS-seven"}));
    const auto b = dom.create("UnionOperation");
    dom.setProperty(b, "AssetId", Variant(ContentId{"rbxassetid://7"}));
    const auto c = dom.create("NegateOperation");
    Content modern;
    modern.sourceType = Content::SourceType::Uri;
    modern.uri = "rbxassetid://3";
    dom.setProperty(c, "AssetId", Variant(modern));
    const auto current = dom.create("UnionOperation");
    Content union5;
    union5.sourceType = Content::SourceType::Uri;
    union5.uri = "https://www.roblox.com//asset/?id=5";
    dom.setProperty(current, "Content", Variant(union5));
    dom.create("UnionOperation");  // no AssetId: its mesh is not referenced
    const auto part = dom.create("Part");
    dom.setProperty(part, "AssetId", Variant(std::string("rbxassetid://99")));

    const UnionAssetIds found = unionAssetIds(dom);
    CHECK(found.ids == std::vector<uint64_t>{3, 5, 7});
    CHECK(found.unionsWithoutId == 1);
    CHECK(found.physics.size() == 1);
    CHECK(found.physics.at(7) == "CSGPHS-seven");
}
