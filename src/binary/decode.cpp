#include "binary/decode.hpp"
#include "binary/chunk.hpp"
#include "binary/columns.hpp"
#include "binary/valuecodec.hpp"
#include "progress.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>

// Reads a binary place/model's chunk stream in one forward pass, a batch of
// chunks at a time. In each batch the bodies are decompressed side by side, the
// chunks that build on each other are applied in file order, and the PROP value
// arrays, which only need their class's instance count, are decoded side by
// side. The outcome never depends on how the work was split: of several faults
// the one reported is the first a serial reader would meet.
namespace rbxl {
namespace binary {

namespace {

// Decompressed bytes read before the next batch starts, which bounds what is
// held besides the decoded values. One chunk may exceed it, up to kMaxChunkSize.
constexpr size_t kBatchBytes = 64u * 1024u * 1024u;
constexpr size_t kBatchChunks = 4096;

// Maps the file's referents to instances. Studio numbers referents from zero
// without gaps, so nearly all of them index an array; the ones too large for
// the number of instances go to a hash map, so a file cannot choose the
// array's size.
class ReferentMap {
public:
    void reserve(size_t instanceCount) { dense_.reserve(instanceCount); }

    // `instanceCount` is how many instances exist so far. It only grows, so a
    // referent once in the array is never looked for in the map.
    void set(uint32_t referent, InstanceId id, size_t instanceCount) {
        if (referent < instanceCount * 4) {
            if (referent >= dense_.size()) dense_.resize(size_t{referent} + 1, kNoInstance);
            dense_[referent] = id;
        } else {
            sparse_[referent] = id;
        }
    }

    // kNoInstance when no instance has this referent.
    InstanceId find(uint32_t referent) const {
        if (referent < dense_.size() && dense_[referent] != kNoInstance) return dense_[referent];
        if (sparse_.empty()) return kNoInstance;
        const auto it = sparse_.find(referent);
        return it == sparse_.end() ? kNoInstance : it->second;
    }

private:
    std::vector<InstanceId> dense_;
    std::unordered_map<uint32_t, InstanceId> sparse_;
};

// A PROP chunk whose value array still has to be decoded into its column.
struct PendingColumn {
    size_t item = 0;   // the chunk's place in its batch
    size_t group = 0;
    size_t column = 0;
    TypeId type = TypeId::String;
    size_t offset = 0;   // of the value array in the chunk
};

// Everything one read builds up.
struct ReadState {
    Dom dom;
    std::unique_ptr<ColumnStore> store = std::make_unique<ColumnStore>();
    // Class id to the newest group of that class: PROP chunks address the
    // instances of the INST chunk before them.
    std::unordered_map<uint32_t, size_t> groupOfClass;
    ReferentMap referents;
    std::vector<PendingColumn> pending;
    bool sawPrnt = false;
};

Result<std::string> readString(Cursor& c) {
    RBXL_TRY(lenBytes, c.take(4));
    const uint32_t length = bit::readU32LE(lenBytes);
    RBXL_TRY(bytes, c.take(length));
    return std::string(reinterpret_cast<const char*>(bytes), length);
}

// META: u32 count, then that many (key, value) length-prefixed string pairs.
Status decodeMeta(const std::vector<uint8_t>& data, Dom& dom) {
    Cursor c(data.data(), data.size());
    RBXL_TRY(countBytes, c.take(4));
    const uint32_t count = bit::readU32LE(countBytes);
    // Bounded by what the bytes left can hold: the count is the file's word.
    dom.metadata().reserve(dom.metadata().size() + (std::min)(size_t{count}, c.remaining() / 8));
    for (uint32_t i = 0; i < count; ++i) {
        RBXL_TRY(key, readString(c));
        RBXL_TRY(value, readString(c));
        dom.metadata().emplace_back(std::move(key), std::move(value));
    }
    return Status();
}

// SSTR: u32 version (must be 0), u32 count, then that many records of a
// 16-byte raw key plus a length-prefixed value string.
Status decodeSstr(const std::vector<uint8_t>& data, std::vector<SharedString>& table) {
    Cursor c(data.data(), data.size());
    RBXL_TRY(versionBytes, c.take(4));
    const uint32_t version = bit::readU32LE(versionBytes);
    if (version != 0) {
        return makeError(ErrorCode::Malformed, "unsupported SSTR version", c.position());
    }
    RBXL_TRY(countBytes, c.take(4));
    const uint32_t count = bit::readU32LE(countBytes);
    table.reserve(table.size() + (std::min)(size_t{count}, c.remaining() / 20));
    for (uint32_t i = 0; i < count; ++i) {
        RBXL_TRY(keyBytes, c.take(16));
        std::string key(reinterpret_cast<const char*>(keyBytes), 16);
        RBXL_TRY(value, readString(c));
        table.push_back(SharedString{std::move(key), std::move(value)});
    }
    return Status();
}

// INST: classId, className, objectFormat, instanceCount, the accumulated
// referent array, and (objectFormat == 1) one service-marker byte per
// instance. Creates the instances and their group, and records which instance
// each file referent names.
Status decodeInst(const std::vector<uint8_t>& data, ReadState& state) {
    Cursor c(data.data(), data.size());
    RBXL_TRY(classIdBytes, c.take(4));
    const uint32_t classId = bit::readU32LE(classIdBytes);
    RBXL_TRY(className, readString(c));
    RBXL_TRY(formatBytes, c.take(1));
    const uint8_t objectFormat = formatBytes[0];
    RBXL_TRY(countBytes, c.take(4));
    const uint32_t instanceCount = bit::readU32LE(countBytes);

    RBXL_TRY(rawRefs, readReferentDeltaArray(c, instanceCount));

    const uint8_t* markers = nullptr;
    if (objectFormat == 1) {
        RBXL_TRY(markerBytes, c.take(instanceCount));
        markers = markerBytes;
    }

    Dom& dom = state.dom;
    ColumnGroup group;
    group.className = className;
    group.first = static_cast<InstanceId>(dom.instanceCount());
    group.count = instanceCount;
    const size_t total = dom.instanceCount() + instanceCount;
    for (uint32_t i = 0; i < instanceCount; ++i) {
        const InstanceId id = dom.create(className);
        if (markers != nullptr) {
            dom.at(id).isService = markers[i] != 0;
        }
        state.referents.set(rawRefs[i], id, total);
    }
    state.groupOfClass[classId] = state.store->groups.size();
    state.store->groups.push_back(std::move(group));
    return Status();
}

// PROP: classId, propertyName, typeId, then instanceCount values assigned
// positionally to that class's instances (in the order INST created them).
// Reads up to the values and leaves those to decodePending. An unrecognised
// typeId preserves the whole chunk instead.
Status decodeProp(const std::vector<uint8_t>& data, size_t item, ReadState& state) {
    Cursor c(data.data(), data.size());
    RBXL_TRY(classIdBytes, c.take(4));
    const uint32_t classId = bit::readU32LE(classIdBytes);
    RBXL_TRY(propertyName, readString(c));

    const auto found = state.groupOfClass.find(classId);
    if (found == state.groupOfClass.end()) {
        return makeError(ErrorCode::Malformed, "PROP names a class id with no preceding INST chunk",
                          c.position());
    }
    ColumnGroup& group = state.store->groups[found->second];

    // Recent Studio builds write some PROP chunks (seen: WorldPivotInternal)
    // as a name with no type byte and no values. They are preserved like an
    // unknown type rather than refusing the whole file.
    const bool nameOnly = c.remaining() == 0;
    uint8_t typeId = 0;
    if (!nameOnly) {
        RBXL_TRY(typeIdBytes, c.take(1));
        typeId = typeIdBytes[0];
    }

    if (nameOnly || !isKnownTypeId(typeId)) {
        RawChunk raw;
        std::memcpy(raw.name, "PROP", 4);
        raw.className = group.className;
        raw.data = data;
        raw.instanceCount = group.count;
        state.dom.unknownChunks().push_back(std::move(raw));
        return Status();
    }

    PendingColumn pending;
    pending.item = item;
    pending.group = found->second;
    pending.column = group.columns.size();
    pending.type = static_cast<TypeId>(typeId);
    pending.offset = c.position();
    state.pending.push_back(pending);
    group.columns.emplace_back(state.dom.names().intern(propertyName), Column());
    return Status();
}

// Disjoint-set over every instance a PRNT chunk can name, used to detect a
// parent cycle in near-O(1) amortised time per entry. Each instance appears
// as a child at most once across the whole chunk, so the edges PRNT adds
// build a forest; "this edge would join two nodes already in the same
// component" is exactly the definition of a cycle here. This replaces an
// earlier approach that walked each entry's proposed ancestor chain by hand:
// correct, but unbounded, since an acyclic straight-line chain never
// short-circuits that walk and a chunk near the 512MB chunk cap can make it
// quadratic in entry count.
class DisjointSet {
public:
    explicit DisjointSet(std::size_t n) : parent_(n), rank_(n, 0) {
        for (std::size_t i = 0; i < n; ++i) {
            parent_[i] = static_cast<InstanceId>(i);
        }
    }

    InstanceId find(InstanceId x) {
        while (parent_[x] != x) {
            parent_[x] = parent_[parent_[x]];   // path halving
            x = parent_[x];
        }
        return x;
    }

    // Merges the sets containing `a` and `b`. Only ever called after the
    // caller has confirmed find(a) != find(b); a cycle-forming edge is
    // rejected before reaching here, not merged.
    void unite(InstanceId a, InstanceId b) {
        InstanceId ra = find(a);
        InstanceId rb = find(b);
        if (rank_[ra] < rank_[rb]) std::swap(ra, rb);
        parent_[rb] = ra;
        if (rank_[ra] == rank_[rb]) ++rank_[ra];
    }

private:
    std::vector<InstanceId> parent_;
    std::vector<uint8_t> rank_;
};

// PRNT: u8 version (must be 0), u32 count, then the child and parent
// referent arrays, applied to `dom` in file order. A parent referent of -1
// means root; any referent absent from `referents` is malformed.
//
// Cycle guard: `Dom::setParent` has no cycle protection of its own -- parenting
// an instance under its own descendant would silently drop the whole subtree
// from `roots_`, unreachable from any root, with no error (see Dom's
// contract). Before applying entry (child, parent), this checks whether
// `child` and `parent` are already in the same component of the forest built
// from earlier entries in this same PRNT chunk (see DisjointSet above); if
// so, adding this edge would close a cycle, and the entry is rejected as
// Malformed instead. A self-parent (`parent == child`) is caught by the same
// check with no special case: find(child) == find(child) is trivially true.
Status decodePrnt(const std::vector<uint8_t>& data, ReadState& state, LoadControl& control,
                   double doneBefore) {
    Dom& dom = state.dom;
    const ReferentMap& referents = state.referents;
    Cursor c(data.data(), data.size());
    RBXL_TRY(versionBytes, c.take(1));
    if (versionBytes[0] != 0) {
        return makeError(ErrorCode::Malformed, "unsupported PRNT version", c.position());
    }
    RBXL_TRY(countBytes, c.take(4));
    const uint32_t count = bit::readU32LE(countBytes);

    RBXL_TRY(childRaw, readReferentDeltaArray(c, count));
    RBXL_TRY(parentRaw, readReferentDeltaArray(c, count));

    DisjointSet forest(dom.instanceCount());

    for (uint32_t i = 0; i < count; ++i) {
        if (i % 8192 == 0 && !control.step(doneBefore)) return LoadControl::stoppedError();
        const InstanceId child = referents.find(childRaw[i]);
        if (child == kNoInstance) {
            return makeError(ErrorCode::Malformed, "PRNT child referent not in referent map",
                              c.position());
        }

        InstanceId parent = kNoInstance;
        if (parentRaw[i] != static_cast<uint32_t>(-1)) {
            parent = referents.find(parentRaw[i]);
            if (parent == kNoInstance) {
                return makeError(ErrorCode::Malformed, "PRNT parent referent not in referent map",
                                  c.position());
            }

            if (forest.find(child) == forest.find(parent)) {
                return makeError(ErrorCode::Malformed, "PRNT chunk contains a parent cycle",
                                  c.position());
            }
            forest.unite(child, parent);
        }

        dom.setParent(child, parent);
    }
    return Status();
}

// Sorts each group's columns by name, keeping the last of those written twice.
void sortColumns(ColumnStore& store) {
    for (ColumnGroup& group : store.groups) {
        auto& columns = group.columns;
        std::stable_sort(columns.begin(), columns.end(),
            [](const auto& left, const auto& right) { return left.first < right.first; });
        size_t write = 0;
        for (size_t read = 0; read < columns.size(); ++read) {
            if (read + 1 < columns.size() && columns[read + 1].first == columns[read].first) {
                continue;
            }
            if (write != read) columns[write] = std::move(columns[read]);
            ++write;
        }
        columns.resize(write);
    }
}

// Where the value of the first unknown referent in one column is.
struct RemapFault {
    size_t index = static_cast<size_t>(-1);
    bool isContent = false;
};

// Rewrites one column's referents to InstanceIds, up to the first unknown one.
RemapFault remapColumn(Column& column, const ReferentMap& referents) {
    RemapFault fault;
    if (auto* refs = std::get_if<std::vector<Ref>>(&column)) {
        for (size_t i = 0; i < refs->size(); ++i) {
            InstanceId& target = (*refs)[i].target;
            if (target == kNoInstance) continue;
            target = referents.find(target);
            if (target == kNoInstance) {
                fault.index = i;
                return fault;
            }
        }
    } else if (auto* contents = std::get_if<std::vector<Content>>(&column)) {
        for (size_t i = 0; i < contents->size(); ++i) {
            Content& content = (*contents)[i];
            if (content.sourceType != Content::SourceType::Object) continue;
            if (content.object == kNoInstance) continue;
            content.object = referents.find(content.object);
            if (content.object == kNoInstance) {
                fault.index = i;
                fault.isContent = true;
                return fault;
            }
        }
    }
    return fault;
}

// Final pass: rewrite every Ref and Content-object value from the raw file
// referent to a real InstanceId, now that every INST chunk has been read and
// every referent is known. A Ref may point forward at an instance whose INST
// chunk had not yet been seen when the PROP chunk referencing it was decoded,
// so this cannot happen inline. An error names the first instance with an
// unknown referent, and its first such property in name order.
Status remapReferents(ReadState& state, LoadControl& control) {
    std::vector<std::pair<size_t, size_t>> work;   // group, column
    auto& groups = state.store->groups;
    for (size_t g = 0; g < groups.size(); ++g) {
        for (size_t c = 0; c < groups[g].columns.size(); ++c) {
            const Column& column = groups[g].columns[c].second;
            if (std::holds_alternative<std::vector<Ref>>(column) ||
                std::holds_alternative<std::vector<Content>>(column)) {
                work.emplace_back(g, c);
            }
        }
    }
    std::vector<RemapFault> faults(work.size());
    std::atomic<size_t> done{0};
    control.forEach(work.size(), [&](size_t w) {
        faults[w] = remapColumn(groups[work[w].first].columns[work[w].second].second,
                                state.referents);
        control.step(static_cast<double>(++done) / static_cast<double>(work.size()));
    });
    if (control.stopped()) return LoadControl::stoppedError();

    // Work is in group then name order, and ids ascend with the groups, so the
    // first group with a fault holds the lowest id.
    const RemapFault none;
    size_t first = work.size();
    for (size_t w = 0; w < work.size(); ++w) {
        if (faults[w].index == none.index) continue;
        if (first != work.size() && work[w].first != work[first].first) break;
        if (first == work.size() || faults[w].index < faults[first].index) first = w;
    }
    if (first == work.size()) return Status();
    // This pass runs once, after the whole file has been read, so a byte
    // offset into the source no longer means anything here; the instance id
    // and property name identify the failing value instead.
    const ColumnGroup& group = groups[work[first].first];
    return makeError(ErrorCode::Malformed,
                      std::string(faults[first].isContent ? "Content object" : "Ref") +
                          " value names an unknown referent (instance " +
                          std::to_string(group.first + faults[first].index) + ", property \"" +
                          state.dom.names().name(group.columns[work[first].second].first) + "\")",
                      0);
}

// One chunk of a batch.
struct BatchItem {
    ChunkFrame frame;
    std::vector<uint8_t> data;   // decompressed payload
    std::optional<Error> error;

    bool is(const char name[4]) const { return std::memcmp(frame.name, name, 4) == 0; }
};

// Decompresses every chunk of the batch, or fails with the first fault in file
// order. With `keep` false the payloads are only checked.
Status readBodies(const uint8_t* data, std::vector<BatchItem>& batch, bool keep,
                  LoadControl& control, const std::function<bool(size_t)>& step) {
    control.forEach(batch.size(), [&](size_t i) {
        auto body = readChunkBody(data, batch[i].frame);
        if (!body) {
            batch[i].error = body.error();
        } else if (keep) {
            batch[i].data = std::move(body.value());
        }
        step(batch[i].frame.uncompressedLength);
    });
    if (control.stopped()) return LoadControl::stoppedError();
    for (const BatchItem& item : batch) {
        if (item.error) return *item.error;
    }
    return Status();
}

// Decodes the value arrays decodeProp left. Every pending chunk is earlier in
// the file than whatever comes next, so its fault is the one to report.
Status decodePending(std::vector<BatchItem>& batch, ReadState& state, LoadControl& control,
                     const std::function<bool(size_t)>& step) {
    CodecContext ctx;
    ctx.sharedStrings = &state.store->sharedStrings;
    control.forEach(state.pending.size(), [&](size_t p) {
        const PendingColumn& pending = state.pending[p];
        BatchItem& item = batch[pending.item];
        ColumnGroup& group = state.store->groups[pending.group];
        const size_t bytes = item.data.size();
        auto column = decodeColumn(pending.type, item.data.data() + pending.offset,
                                   bytes - pending.offset, group.count, ctx);
        if (!column) {
            item.error = column.error();
        } else if (columnSize(column.value()) != group.count) {
            item.error = makeError(ErrorCode::Malformed,
                                    "PROP value count does not match instance count", pending.offset);
        } else {
            group.columns[pending.column].second = std::move(column.value());
        }
        std::vector<uint8_t>().swap(item.data);
        step(bytes);
    });
    const std::vector<PendingColumn> decoded = std::exchange(state.pending, {});
    if (control.stopped()) return LoadControl::stoppedError();
    for (const PendingColumn& pending : decoded) {
        if (batch[pending.item].error) return *batch[pending.item].error;
    }
    return Status();
}

// Applies a batch whose bodies are read, in file order.
Status applyBatch(std::vector<BatchItem>& batch, ReadState& state, LoadControl& control,
                  const std::function<bool(size_t)>& step, const std::function<double()>& done) {
    const auto applyOne = [&](size_t i) -> Status {
        BatchItem& item = batch[i];
        if (item.is("PROP")) return decodeProp(item.data, i, state);
        if (item.is("INST")) return decodeInst(item.data, state);
        if (item.is("META")) return decodeMeta(item.data, state.dom);
        if (item.is("SSTR")) {
            // The arrays before it may only name strings of the table so far.
            RBXL_TRY_VOID(decodePending(batch, state, control, step));
            return decodeSstr(item.data, state.store->sharedStrings);
        }
        if (item.is("PRNT")) {
            if (state.sawPrnt) {
                return makeError(ErrorCode::Malformed, "a second PRNT chunk is not allowed",
                                  item.frame.end());
            }
            state.sawPrnt = true;
            return decodePrnt(item.data, state, control, done());
        }
        if (item.is("END\0")) return Status();
        RawChunk raw;
        std::memcpy(raw.name, item.frame.name, 4);
        raw.data = std::move(item.data);
        state.dom.unknownChunks().push_back(std::move(raw));
        return Status();
    };

    Status status;
    for (size_t i = 0; i < batch.size() && status; ++i) {
        const size_t bytes = batch[i].data.size();
        status = applyOne(i);
        if (!batch[i].is("PROP") && !step(bytes) && status) return LoadControl::stoppedError();
    }
    // Also after a fault: a value array before it may hold an earlier one.
    RBXL_TRY_VOID(decodePending(batch, state, control, step));
    return status;
}

// Reads the chunk stream into `state`, leaving values in columns.
Status readChunks(const uint8_t* data, size_t size, ReadState& state, LoadControl& control) {
    // What a serial reader would meet first is a broken chunk anywhere in the
    // file, so after a fault in a chunk's content the rest is still checked.
    std::optional<Error> contentFault;
    std::optional<Error> frameFault;
    bool sawEnd = false;

    // Every payload counts twice, once decompressed and once decoded.
    size_t totalBytes = 0;
    for (size_t at = kFileHeaderSize; at < size;) {
        const auto frame = readChunkFrame(data, size, at);
        if (!frame) break;
        totalBytes += frame.value().uncompressedLength;
        at = frame.value().end();
        if (std::memcmp(frame.value().name, "END\0", 4) == 0) break;
    }
    std::atomic<size_t> doneBytes{0};
    const std::function<double()> done = [&] {
        return totalBytes == 0 ? 0.0
                               : static_cast<double>(doneBytes.load(std::memory_order_relaxed)) /
                                     (2.0 * static_cast<double>(totalBytes));
    };
    const std::function<bool(size_t)> step = [&](size_t bytes) {
        doneBytes.fetch_add(bytes, std::memory_order_relaxed);
        return control.step(done());
    };

    std::vector<BatchItem> batch;
    for (size_t cursor = kFileHeaderSize; cursor < size && !sawEnd && !frameFault;) {
        batch.clear();
        size_t batchBytes = 0;
        while (cursor < size && !sawEnd && batch.size() < kBatchChunks) {
            auto frame = readChunkFrame(data, size, cursor);
            if (!frame) {
                frameFault = frame.error();
                break;
            }
            const size_t bytes = frame.value().uncompressedLength;
            if (!batch.empty() && batchBytes + bytes > kBatchBytes) break;
            batchBytes += bytes;
            cursor = frame.value().end();
            batch.emplace_back();
            batch.back().frame = frame.value();
            sawEnd = batch.back().is("END\0");
        }

        RBXL_TRY_VOID(readBodies(data, batch, !contentFault, control, step));
        if (contentFault || frameFault) continue;
        const Status applied = applyBatch(batch, state, control, step, done);
        if (control.stopped()) return LoadControl::stoppedError();
        if (!applied) contentFault = applied.error();
    }
    if (frameFault) return *frameFault;
    if (contentFault) return *contentFault;
    return Status();
}

Result<ReadState> read(const uint8_t* data, size_t size, LoadControl& control) {
    RBXL_TRY(header, readFileHeader(data, size));

    // The header's counts are untrusted: a corrupt or hostile file could
    // declare billions of instances in a handful of bytes. They are only
    // ever used below as a reservation hint, and a well-formed file cannot
    // hold more instances than it has bytes (each one needs at least a few
    // bytes of referent data), so clamping the hint to the file size turns
    // a would-be multi-gigabyte allocation attempt into, at worst, one
    // reservation no larger than the input itself.
    const size_t reserveHint = (std::min)(static_cast<size_t>(header.instanceCount), size);

    ReadState state;
    state.dom.reserve(reserveHint);
    state.referents.reserve(reserveHint);
    RBXL_TRY_VOID(readChunks(data, size, state, control));
    sortColumns(*state.store);
    return state;
}

}  // namespace

Result<ColumnDom> decodeColumns(const uint8_t* data, size_t size, const LoadOptions& options) {
    LoadControl control(options);
    control.setRange(0.0f, 0.95f);
    RBXL_TRY(state, read(data, size, control));
    control.setRange(0.95f, 1.0f);
    RBXL_TRY_VOID(remapReferents(state, control));
    return ColumnDom(std::move(state.dom), std::move(state.store));
}

Result<Dom> decode(const uint8_t* data, size_t size, const LoadOptions& options) {
    LoadControl control(options);
    control.setRange(0.0f, 0.6f);
    RBXL_TRY(state, read(data, size, control));
    control.setRange(0.6f, 0.65f);
    RBXL_TRY_VOID(remapReferents(state, control));
    control.setRange(0.65f, 1.0f);

    // Rows of one block stay in cache while its columns are walked.
    constexpr size_t kBlock = 256;
    struct Block { ColumnGroup* group; size_t begin; };
    std::vector<Block> blocks;
    for (ColumnGroup& group : state.store->groups) {
        for (size_t begin = 0; begin < group.count; begin += kBlock) {
            blocks.push_back(Block{&group, begin});
        }
    }
    std::atomic<size_t> done{0};
    control.forEach(blocks.size(), [&](size_t b) {
        ColumnGroup& group = *blocks[b].group;
        const size_t end = (std::min)(blocks[b].begin + kBlock, group.count);
        for (size_t i = blocks[b].begin; i < end; ++i) {
            const InstanceId id = group.first + static_cast<InstanceId>(i);
            state.store->takeRow(group, i, state.dom.at(id).properties);
        }
        control.step(static_cast<double>(++done) / static_cast<double>(blocks.size()));
    });
    if (control.stopped()) return LoadControl::stoppedError();
    return std::move(state.dom);
}

}  // namespace binary
}  // namespace rbxl
