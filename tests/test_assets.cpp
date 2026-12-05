#include <doctest.h>
#include <rbxl/assets.hpp>
#include <rbxl/variant.hpp>

using namespace rbxl;

TEST_CASE("assetIdFromContent reads every spelling Roblox writes") {
    CHECK(assetIdFromContent("rbxassetid://5008593707") == 5008593707ull);
    CHECK(assetIdFromContent("https://www.roblox.com//asset/?id=5008593707") == 5008593707ull);
    CHECK(assetIdFromContent("http://www.roblox.com/asset/?version=1&id=42") == 42ull);
    CHECK(assetIdFromContent("123") == 123ull);
}

TEST_CASE("assetIdFromContent refuses what is not an asset id") {
    CHECK_FALSE(assetIdFromContent(""));
    CHECK_FALSE(assetIdFromContent("rbxasset://fonts/union.mesh"));
    CHECK_FALSE(assetIdFromContent("rbxassetid://"));
    CHECK_FALSE(assetIdFromContent("rbxassetid://12abc"));
    CHECK_FALSE(assetIdFromContent("12abc"));
    CHECK_FALSE(assetIdFromContent("99999999999999999999999"));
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
    dom.create("UnionOperation");  // no AssetId: its mesh is not referenced
    const auto part = dom.create("Part");
    dom.setProperty(part, "AssetId", Variant(std::string("rbxassetid://99")));

    const UnionAssetIds found = unionAssetIds(dom);
    CHECK(found.ids == std::vector<uint64_t>{3, 7});
    CHECK(found.unionsWithoutId == 1);
    CHECK(found.physics.size() == 1);
    CHECK(found.physics.at(7) == "CSGPHS-seven");
}
