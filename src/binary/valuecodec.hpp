#pragma once
#include <rbxl/result.hpp>
#include <rbxl/bitutil.hpp>
#include <rbxl/types.hpp>
#include <rbxl/variant.hpp>
#include <cstdint>
#include <cstddef>
#include <limits>
#include <string>
#include <utility>
#include <variant>
#include <vector>

// Column-oriented property array codecs. A PROP chunk holds one property for
// every instance of a class, and the values are transformed and interleaved
// as a batch rather than stored one after another. See Appendix A.1 in
// PLAN.md for the normative id/encoding table.
//
// This header carries the complete type id space (including the composite
// ids a later task implements) so both halves of the codec share one
// dispatch surface. `valuecodec_scalar.cpp` implements the scalar and
// byte-array types; ids outside that set report ErrorCode::UnsupportedType
// until the composite codec fills them in.
namespace rbxl {
namespace binary {

enum class TypeId : uint8_t {
    String = 0x01,
    Bool = 0x02,
    Int32 = 0x03,
    Float32 = 0x04,
    Float64 = 0x05,
    UDim = 0x06,
    UDim2 = 0x07,
    Ray = 0x08,
    Faces = 0x09,
    Axes = 0x0a,
    BrickColor = 0x0b,
    Color3 = 0x0c,
    Vector2 = 0x0d,
    Vector3 = 0x0e,
    CFrame = 0x10,
    Enum = 0x12,
    Referent = 0x13,
    Vector3int16 = 0x14,
    NumberSequence = 0x15,
    ColorSequence = 0x16,
    NumberRange = 0x17,
    Rect = 0x18,
    PhysicalProperties = 0x19,
    Color3uint8 = 0x1a,
    Int64 = 0x1b,
    SharedString = 0x1c,
    Bytecode = 0x1d,
    OptionalCFrame = 0x1e,
    UniqueId = 0x1f,
    Font = 0x20,
    SecurityCapabilities = 0x21,
    Content = 0x22,
};

// Everything a codec needs beyond the raw bytes. `sharedStrings` is the
// file's SSTR table, in file order, for resolving SharedString indices.
struct CodecContext {
    const std::vector<SharedString>* sharedStrings = nullptr;
};

// Bounds-checked cursor over one property array's bytes. Every read returns
// a Result rather than trusting the caller to have checked the size first;
// nothing in this codec should index a raw pointer without going through it.
class Cursor {
public:
    Cursor(const uint8_t* data, size_t size) : data_(data), size_(size) {}

    size_t remaining() const { return size_ - pos_; }
    size_t position() const { return pos_; }

    // Returns a pointer to the next `n` bytes and advances past them, or
    // ErrorCode::Truncated if fewer than `n` bytes remain.
    Result<const uint8_t*> take(size_t n) {
        if (n > remaining()) {
            return makeError(ErrorCode::Truncated, "value array read past end of buffer", pos_);
        }
        const uint8_t* p = data_ + pos_;
        pos_ += n;
        return p;
    }

private:
    const uint8_t* data_;
    size_t size_;
    size_t pos_ = 0;
};

// Reads `count` values of `width` bytes each in interleaved (column-major)
// form and undoes the interleaving, returning a flat buffer of count*width
// bytes in normal row-major order. Shared by every interleaved type so the
// deinterleave step is written once.
inline Result<std::vector<uint8_t>> readInterleaved(Cursor& c, size_t count, size_t width) {
    // Guarded before the multiplication: count comes straight from a file
    // field, and an unguarded count * width can wrap size_t (reachable
    // wherever size_t is 32 bits, which the MSVC 2019+ target is). A wrapped
    // product would let take() succeed against a small size while
    // deinterleave() below still walks the un-multiplied count/width and
    // writes past the buffer it was just handed.
    if (width != 0 && count > (std::numeric_limits<std::size_t>::max)() / width) {
        return makeError(ErrorCode::Malformed, "interleaved array size overflows size_t");
    }
    RBXL_TRY(woven, c.take(count * width));
    std::vector<uint8_t> flat(count * width);
    bit::deinterleave(woven, flat.data(), count, width);
    return flat;
}

// Appends `flat` (count*width bytes, row-major) to `out` in interleaved
// (column-major) form.
inline void writeInterleaved(const std::vector<uint8_t>& flat, size_t count, size_t width,
                              std::vector<uint8_t>& out) {
    const size_t base = out.size();
    out.resize(base + flat.size());
    bit::interleave(flat.data(), out.data() + base, count, width);
}

// Reads `count` referent values: Int32 encoding (zigzag, big-endian,
// interleaved width 4), then accumulated into running totals. Shared by
// plain Referent (0x13) and Content's object/external-object referent
// sections, since both use this exact encoding.
inline Result<std::vector<uint32_t>> readReferentDeltaArray(Cursor& c, size_t count) {
    RBXL_TRY(flat, readInterleaved(c, count, 4));
    // Accumulated in uint32_t: a crafted file can put adjacent deltas near
    // INT32_MIN/INT32_MAX, and signed += there is undefined behaviour.
    // Unsigned wraparound is well-defined and yields the identical bit
    // pattern on every two's-complement target, so a signed cast taken only
    // at the point each value is used changes nothing observable.
    std::vector<uint32_t> raw(count);
    for (size_t i = 0; i < count; ++i) {
        raw[i] = static_cast<uint32_t>(bit::zigzagDecode32(bit::readU32BE(flat.data() + i * 4)));
        if (i > 0) raw[i] += raw[i - 1];
    }
    return raw;
}

// Appends `raw` as an Int32-encoded interleaved array of successive
// differences, reversing readReferentDeltaArray's accumulation.
inline void writeReferentDeltaArray(std::vector<uint32_t> raw, std::vector<uint8_t>& out) {
    // Differenced in uint32_t for the same reason decode accumulates in
    // uint32_t: signed subtraction near INT32_MIN/INT32_MAX is undefined
    // behaviour, while unsigned wraparound is well-defined and produces the
    // identical bit pattern on any two's-complement target. kNoInstance's
    // bit pattern (0xFFFFFFFF) already equals raw referent -1, so no branch
    // is needed to fold the null case into `raw` before this runs.
    for (size_t i = raw.size(); i-- > 1;) {
        raw[i] -= raw[i - 1];
    }
    std::vector<uint8_t> flat(raw.size() * 4);
    for (size_t i = 0; i < raw.size(); ++i) {
        bit::writeU32BE(flat.data() + i * 4, bit::zigzagEncode32(static_cast<int32_t>(raw[i])));
    }
    writeInterleaved(flat, raw.size(), 4, out);
}

// One instance's place in the file's shared string table. Kept instead of the
// string while a file is read, because thousands of instances may name the
// same long one.
struct SharedStringIndex { uint32_t index = 0; };

// One property's values for every instance of a class, as an array of the
// type the file says. This is far smaller than one Variant per value, whose
// size is that of the largest alternative.
using Column = std::variant<
    std::vector<std::string>, std::vector<bool>, std::vector<int32_t>, std::vector<float>,
    std::vector<double>, std::vector<UDim>, std::vector<UDim2>, std::vector<Ray>,
    std::vector<Faces>, std::vector<Axes>, std::vector<BrickColor>, std::vector<Color3>,
    std::vector<Vector2>, std::vector<Vector3>, std::vector<CFrame>, std::vector<EnumValue>,
    std::vector<Ref>, std::vector<Vector3int16>, std::vector<NumberSequence>,
    std::vector<ColorSequence>, std::vector<NumberRange>, std::vector<Rect>,
    std::vector<PhysicalProperties>, std::vector<Color3uint8>, std::vector<int64_t>,
    std::vector<SharedStringIndex>, std::vector<Bytecode>, std::vector<OptionalCFrame>,
    std::vector<UniqueId>, std::vector<Font>, std::vector<SecurityCapabilities>,
    std::vector<Content>>;

template <typename T>
Result<Column> toColumn(Result<std::vector<T>> values) {
    if (!values) return values.error();
    return Column(std::move(values.value()));
}

// Decodes one property's array of `count` values, stored as `size` bytes of
// `data` in `type`'s on-disk encoding. `Ref` and `Content` object values carry
// the raw file referent, as with decodeValueArray.
Result<Column> decodeColumn(TypeId type, const uint8_t* data, size_t size, size_t count,
                            const CodecContext& ctx);

size_t columnSize(const Column& column);

// Moves value `index` out of `column` into `out`; a shared string is copied out
// of `sharedStrings`. Different indices may be taken from different threads.
void takeValue(Column& column, size_t index, const std::vector<SharedString>& sharedStrings,
               Variant& out);

// Decodes one property's array of `count` values, stored as `size` bytes of
// `data` in `type`'s on-disk encoding. `Ref` values carry the raw file
// referent in `Ref::target`, not yet mapped to an InstanceId; a later stage
// performs that mapping once every INST chunk has been read.
Result<std::vector<Variant>> decodeValueArray(TypeId type, const uint8_t* data, size_t size,
                                               size_t count, const CodecContext& ctx);

// Encodes `values` into `out` in `type`'s on-disk array form, appending to
// whatever `out` already holds.
Status encodeValueArray(TypeId type, const std::vector<Variant>& values,
                         std::vector<uint8_t>& out, const CodecContext& ctx);

// True for every type id Roblox's binary format defines, whether or not this
// codec implements it yet. Distinguishes "unknown to Roblox" (a malformed
// file) from "known but not yet handled" (ErrorCode::UnsupportedType).
bool isKnownTypeId(uint8_t id);

// Implemented in valuecodec_struct.cpp: the composite/struct type ids
// (UDim, UDim2, Ray, Color3, Vector2, Vector3, CFrame, NumberSequence,
// ColorSequence, NumberRange, Rect, PhysicalProperties, OptionalCFrame,
// UniqueId, Font, Content). valuecodec_scalar.cpp's dispatch falls through
// to these for every id its own switch does not handle.
namespace detail {
Result<Column> decodeStructColumn(TypeId type, const uint8_t* data, size_t size, size_t count);
Status encodeStructValueArray(TypeId type, const std::vector<Variant>& values,
                               std::vector<uint8_t>& out, const CodecContext& ctx);
}  // namespace detail

}  // namespace binary
}  // namespace rbxl
