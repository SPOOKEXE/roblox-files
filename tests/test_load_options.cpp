#include <doctest.h>
#include <rbxl/rbxl.hpp>
#include "binary/chunk.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

using namespace rbxl;

// Three threads that each claim one index at a time.
static void onThreads(std::size_t count,
                      const std::function<void(std::size_t, std::size_t)>& body) {
    std::atomic<std::size_t> next{0};
    const auto drain = [&] {
        for (std::size_t i = next++; i < count; i = next++) body(i, i + 1);
    };
    std::thread first(drain), second(drain);
    drain();
    first.join();
    second.join();
}

// Several classes, long and short strings, shared strings, forward references
// and a property the older instances of a class lack.
static Dom sampleDom() {
    Dom dom;
    const char* classes[] = {"Part", "Folder", "SurfaceAppearance"};
    for (uint32_t i = 0; i < 900; ++i) {
        const InstanceId id = dom.create(classes[i % 3]);
        if (i >= 3) dom.setParent(id, i / 3);
        dom.setProperty(id, "Name", std::string(i % 40, 'n') + std::to_string(i));
        dom.setProperty(id, "Anchored", i % 2 == 0);
        dom.setProperty(id, "Position", Vector3{float(i), -1.5f, 0.0f});
        dom.setProperty(id, "Next", Ref{i + 1 < 900 ? i + 1 : kNoInstance});
        dom.setProperty(id, "Blob", SharedString{std::string(16, char('a' + i % 5)),
                                                 std::string(300, char('a' + i % 5))});
        dom.setProperty(id, "Link", Content{Content::SourceType::Uri, "rbxassetid://" + std::to_string(i), kNoInstance});
    }
    return dom;
}

static void checkSameDom(const Dom& a, const Dom& b) {
    REQUIRE(a.instanceCount() == b.instanceCount());
    REQUIRE(a.roots() == b.roots());
    REQUIRE(a.names().size() == b.names().size());
    bool same = true;
    for (InstanceId id = 0; id < a.instanceCount(); ++id) {
        const Instance& left = a.at(id);
        const Instance& right = b.at(id);
        same = same && left.className == right.className && left.parent == right.parent &&
               left.children == right.children && left.properties.size() == right.properties.size();
        for (std::size_t p = 0; same && p < left.properties.size(); ++p) {
            same = left.properties[p].first == right.properties[p].first &&
                   variantEqual(left.properties[p].second, right.properties[p].second);
        }
        if (!same) break;
    }
    CHECK(same);
}

TEST_CASE("threads and columns give the same Dom as a plain load") {
    auto file = saveBuffer(sampleDom(), {});
    REQUIRE(file);
    const auto& bytes = file.value();
    auto plain = loadBuffer(bytes.data(), bytes.size());
    REQUIRE(plain);

    LoadOptions options;
    options.parallelFor = onThreads;
    auto threaded = loadBuffer(bytes.data(), bytes.size(), options);
    REQUIRE(threaded);
    checkSameDom(plain.value(), threaded.value());

    auto columns = loadBufferColumns(bytes.data(), bytes.size(), options);
    REQUIRE(columns);
    Dom& dom = columns.value().dom();
    CHECK(dom.at(0).properties.empty());
    onThreads(dom.instanceCount(), [&](std::size_t begin, std::size_t) {
        columns.value().takeProperties(static_cast<InstanceId>(begin), dom.at(static_cast<InstanceId>(begin)).properties);
    });
    checkSameDom(plain.value(), dom);

    // XML has no columns, and gives its rows the same way.
    SaveOptions xml;
    xml.format = Format::Xml;
    auto document = saveBuffer(sampleDom(), xml);
    REQUIRE(document);
    auto fromXml = loadBufferColumns(document.value().data(), document.value().size(), options);
    REQUIRE(fromXml);
    std::vector<std::pair<NameId, Variant>> row;
    fromXml.value().takeProperties(4, row);
    CHECK(row.size() == 6);
    CHECK(fromXml.value().dom().at(4).properties.empty());
}

TEST_CASE("progress climbs to the end on the calling thread and can stop the load") {
    for (const Format format : {Format::Binary, Format::Xml}) {
        SaveOptions save;
        save.format = format;
        auto file = saveBuffer(sampleDom(), save);
        REQUIRE(file);
        const auto& bytes = file.value();

        std::vector<float> heard;
        std::atomic<bool> elsewhere{false};
        const auto caller = std::this_thread::get_id();
        LoadOptions options;
        options.parallelFor = onThreads;
        options.progress = [&](float fraction) {
            if (std::this_thread::get_id() != caller) elsewhere = true;
            heard.push_back(fraction);
            return true;
        };
        REQUIRE(loadBuffer(bytes.data(), bytes.size(), options));
        CHECK_FALSE(elsewhere);
        REQUIRE(heard.size() > 1);
        CHECK(std::is_sorted(heard.begin(), heard.end()));
        CHECK(heard.front() >= 0.0f);
        CHECK(heard.back() <= 1.0f);

        // Stopped at every report a serial load makes, in turn.
        options.parallelFor = nullptr;
        heard.clear();
        REQUIRE(loadBufferColumns(bytes.data(), bytes.size(), options));
        const std::size_t reports = heard.size();
        for (std::size_t stop = 0; stop < reports; ++stop) {
            std::size_t calls = 0;
            options.progress = [&](float) { return calls++ != stop; };
            auto stopped = loadBufferColumns(bytes.data(), bytes.size(), options);
            REQUIRE_FALSE(stopped);
            CHECK(stopped.error().code == ErrorCode::Stopped);
            CHECK(calls == stop + 1);
        }
    }
    CHECK(makeError(ErrorCode::Stopped, "x").toString() == "Stopped: x");
}

TEST_CASE("the first broken chunk is reported whatever else is wrong") {
    std::vector<uint8_t> good;
    binary::FileHeader header;
    binary::writeFileHeader(good, header);
    const std::vector<uint8_t> strayProp{9, 0, 0, 0, 1, 0, 0, 0, 'A', 2, 1};
    REQUIRE(binary::writeChunk(good, "PROP", strayProp, Compression::None, 0));

    for (const bool threads : {false, true}) {
        LoadOptions options;
        if (threads) options.parallelFor = onThreads;
        auto stray = loadBuffer(good.data(), good.size(), options);
        REQUIRE_FALSE(stray);
        CHECK(stray.error().code == ErrorCode::Malformed);

        // A chunk that does not decompress, after the one with a bad content.
        auto broken = good;
        const std::size_t body = broken.size() + binary::kChunkHeaderSize;
        const uint8_t rest[] = {'I', 'N', 'S', 'T', 2, 0, 0, 0, 200, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
        broken.insert(broken.end(), rest, rest + sizeof(rest));
        auto first = loadBuffer(broken.data(), broken.size(), options);
        REQUIRE_FALSE(first);
        CHECK(first.error().code == ErrorCode::Compression);
        CHECK(first.error().offset == body);

        // And before a header that runs past the end.
        broken.push_back('X');
        auto still = loadBuffer(broken.data(), broken.size(), options);
        REQUIRE_FALSE(still);
        CHECK(still.error().code == ErrorCode::Compression);
    }
}

TEST_CASE("a table count larger than its chunk is refused without reserving for it") {
    for (const char* name : {"META", "SSTR"}) {
        std::vector<uint8_t> file;
        binary::writeFileHeader(file, binary::FileHeader{});
        std::vector<uint8_t> payload;
        if (std::strcmp(name, "SSTR") == 0) payload.insert(payload.end(), 4, 0);
        payload.insert(payload.end(), 4, 0xff);
        REQUIRE(binary::writeChunk(file, name, payload, Compression::None, 0));
        auto result = loadBuffer(file.data(), file.size());
        REQUIRE_FALSE(result);
        CHECK(result.error().code == ErrorCode::Truncated);
    }
}

TEST_CASE("an unknown referent names the first instance, then the first property") {
    std::vector<uint8_t> file;
    binary::writeFileHeader(file, binary::FileHeader{});
    const auto u32 = [](std::vector<uint8_t>& v, uint32_t x) {
        v.resize(v.size() + 4);
        bit::writeU32LE(v.data() + v.size() - 4, x);
    };
    // Two instances with referents 0 and 1.
    std::vector<uint8_t> inst;
    u32(inst, 0); u32(inst, 1); inst.push_back('F'); inst.push_back(0); u32(inst, 2);
    inst.insert(inst.end(), {0, 0, 0, 0, 0, 0, 0, 2});
    REQUIRE(binary::writeChunk(file, "INST", inst, Compression::None, 0));
    // A: bad on the second instance. B and C: bad on the first.
    const auto refs = [&](char name, uint8_t first, uint8_t second) {
        std::vector<uint8_t> prop;
        u32(prop, 0); u32(prop, 1); prop.push_back(uint8_t(name)); prop.push_back(0x13);
        prop.insert(prop.end(), {0, 0, 0, 0, 0, 0, first, second});
        REQUIRE(binary::writeChunk(file, "PROP", prop, Compression::None, 0));
    };
    refs('A', 0, 100);
    refs('B', 100, 0);
    refs('C', 100, 0);
    for (const bool threads : {false, true}) {
        LoadOptions options;
        if (threads) options.parallelFor = onThreads;
        auto result = loadBuffer(file.data(), file.size(), options);
        REQUIRE_FALSE(result);
        CHECK(result.error().message ==
              "Ref value names an unknown referent (instance 0, property \"B\")");
    }
}
