// StructLayout.h - Configurable, validated descriptions of fixed-layout structures.
//
// A StructLayout is created once from field descriptors and validated up front
// (bounds, overlaps, alignment, constraint applicability). Interpretation can
// then assume a consistent layout and only has to validate data.
#pragma once

#include "dai/common/Result.h"
#include "dai/interpretation/InterpretationTypes.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace dai::interpretation {

class StructLayout;

enum class FieldKind {
    Primitive, // `count` elements of `primitive` (count 1 = scalar).
    String,    // `count` bytes of NUL-terminated printable ASCII.
    Bytes,     // `count` opaque bytes.
    Struct,    // `count` elements of `nested`, `stride` bytes apart.
};

// Data checks applied during interpretation; violations are MalformedData.
struct FieldConstraint {
    // Numeric fields: inclusive range. Compared as double, so integers beyond
    // 2^53 lose precision in the comparison.
    std::optional<double> minimum;
    std::optional<double> maximum;
    // Floating-point fields: reject NaN and infinity.
    bool finiteOnly = false;
    // Integer fields: the value must be one of these (enums, magic numbers).
    // Unsigned values above INT64_MAX can never match.
    std::vector<std::int64_t> allowedValues;
    // String fields: accept a field with no NUL terminator (all bytes used).
    bool allowUnterminated = false;
};

struct FieldDescriptor {
    std::string name;
    FieldKind kind = FieldKind::Primitive;
    PrimitiveType primitive = PrimitiveType::UInt8;
    std::size_t offset = 0;
    std::size_t count = 1;
    std::optional<ByteOrder> byteOrder;           // Primitive fields: overrides the layout default.
    std::shared_ptr<const StructLayout> nested;   // Struct fields.
    std::size_t stride = 0;                       // Struct arrays: 0 = nested size.
    FieldConstraint constraint;

    // Chainable configuration, e.g. scalarField("hp", PrimitiveType::Float64, 32).range(0, 100).finite().
    FieldDescriptor& range(double minimumValue, double maximumValue);
    FieldDescriptor& finite();
    FieldDescriptor& oneOf(std::vector<std::int64_t> values);
    FieldDescriptor& order(ByteOrder value);
    FieldDescriptor& unterminated();
};

FieldDescriptor scalarField(std::string name, PrimitiveType type, std::size_t offset);
FieldDescriptor arrayField(std::string name, PrimitiveType type, std::size_t offset, std::size_t count);
FieldDescriptor stringField(std::string name, std::size_t offset, std::size_t length);
FieldDescriptor bytesField(std::string name, std::size_t offset, std::size_t length);
FieldDescriptor structField(std::string name, std::shared_ptr<const StructLayout> layout, std::size_t offset,
                          std::size_t count = 1, std::size_t stride = 0);

enum class AlignmentPolicy {
    // Every field must be at its natural alignment and the structure alignment
    // must cover every field (the normal C/C++ ABI rules).
    RequireNatural,
    // Packed layouts (#pragma pack(1), wire formats): any offset is accepted.
    AllowUnaligned,
};

struct LayoutOptions {
    ByteOrder byteOrder = ByteOrder::Little;
    AlignmentPolicy alignment = AlignmentPolicy::RequireNatural;
    // When true, every padding byte must be zero (MalformedData otherwise).
    bool requireZeroPadding = false;
};

class StructLayout {
public:
    // Validates and builds a layout. Every problem is InvalidLayout, naming the
    // layout and field:
    //   - empty layout or field name, duplicate field names, size 0,
    //   - alignment not a power of two, size not a multiple of alignment,
    //   - unknown field kind or primitive, count 0, missing nested layout,
    //     struct-array stride smaller than the element,
    //   - field extending past `size` (including arithmetic overflow),
    //   - overlapping fields,
    //   - RequireNatural only: misaligned field or stride, structure alignment
    //     smaller than a field's alignment,
    //   - constraints that do not apply to the field type, minimum > maximum.
    static Result<StructLayout> create(std::string name, std::size_t size, std::size_t alignment,
                                       std::vector<FieldDescriptor> fields, LayoutOptions options = {});

    const std::string& name() const noexcept { return name_; }
    std::size_t size() const noexcept { return size_; }
    std::size_t alignment() const noexcept { return alignment_; }
    const std::vector<FieldDescriptor>& fields() const noexcept { return fields_; }
    const LayoutOptions& options() const noexcept { return options_; }
    // Bytes not covered by any field, ascending. Includes tail padding.
    const std::vector<ByteSpan>& padding() const noexcept { return padding_; }

private:
    StructLayout() = default;

    std::string name_;
    std::size_t size_ = 0;
    std::size_t alignment_ = 1;
    std::vector<FieldDescriptor> fields_;
    LayoutOptions options_;
    std::vector<ByteSpan> padding_;
};

// Bytes a field occupies (all array elements). Assumes a validated descriptor.
std::size_t fieldExtent(const FieldDescriptor& field) noexcept;

} // namespace dai::interpretation
