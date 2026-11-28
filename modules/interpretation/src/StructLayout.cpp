#include "dai/interpretation/StructLayout.h"

#include <algorithm>
#include <limits>
#include <set>
#include <string>

namespace dai::interpretation {

// ------------------------------------------------------------------ descriptors

FieldDescriptor& FieldDescriptor::range(double minimumValue, double maximumValue) {
    constraint.minimum = minimumValue;
    constraint.maximum = maximumValue;
    return *this;
}

FieldDescriptor& FieldDescriptor::finite() {
    constraint.finiteOnly = true;
    return *this;
}

FieldDescriptor& FieldDescriptor::oneOf(std::vector<std::int64_t> values) {
    constraint.allowedValues = std::move(values);
    return *this;
}

FieldDescriptor& FieldDescriptor::order(ByteOrder value) {
    byteOrder = value;
    return *this;
}

FieldDescriptor& FieldDescriptor::unterminated() {
    constraint.allowUnterminated = true;
    return *this;
}

FieldDescriptor scalarField(std::string name, PrimitiveType type, std::size_t offset) {
    return arrayField(std::move(name), type, offset, 1);
}

FieldDescriptor arrayField(std::string name, PrimitiveType type, std::size_t offset, std::size_t count) {
    FieldDescriptor field;
    field.name = std::move(name);
    field.kind = FieldKind::Primitive;
    field.primitive = type;
    field.offset = offset;
    field.count = count;
    return field;
}

FieldDescriptor stringField(std::string name, std::size_t offset, std::size_t length) {
    FieldDescriptor field;
    field.name = std::move(name);
    field.kind = FieldKind::String;
    field.offset = offset;
    field.count = length;
    return field;
}

FieldDescriptor bytesField(std::string name, std::size_t offset, std::size_t length) {
    FieldDescriptor field;
    field.name = std::move(name);
    field.kind = FieldKind::Bytes;
    field.offset = offset;
    field.count = length;
    return field;
}

FieldDescriptor structField(std::string name, std::shared_ptr<const StructLayout> layout, std::size_t offset,
                            std::size_t count, std::size_t stride) {
    FieldDescriptor field;
    field.name = std::move(name);
    field.kind = FieldKind::Struct;
    field.nested = std::move(layout);
    field.offset = offset;
    field.count = count;
    field.stride = stride;
    return field;
}

std::size_t fieldExtent(const FieldDescriptor& field) noexcept {
    switch (field.kind) {
    case FieldKind::Primitive: return field.count * sizeOf(field.primitive);
    case FieldKind::String:
    case FieldKind::Bytes: return field.count;
    case FieldKind::Struct: {
        const std::size_t stride = field.stride != 0 ? field.stride : field.nested->size();
        return (field.count - 1) * stride + field.nested->size();
    }
    }
    return 0;
}

// ------------------------------------------------------------------ validation

namespace {

bool isPowerOfTwo(std::size_t value) noexcept {
    return value != 0 && (value & (value - 1)) == 0;
}

bool isKnownPrimitive(PrimitiveType type) noexcept {
    return sizeOf(type) != 0;
}

bool isKnownKind(FieldKind kind) noexcept {
    return kind == FieldKind::Primitive || kind == FieldKind::String || kind == FieldKind::Bytes ||
           kind == FieldKind::Struct;
}

// Extent with overflow detection; nullopt on overflow.
std::optional<std::size_t> checkedExtent(const FieldDescriptor& field) noexcept {
    constexpr std::size_t kMax = std::numeric_limits<std::size_t>::max();
    switch (field.kind) {
    case FieldKind::Primitive: {
        const std::size_t element = sizeOf(field.primitive);
        if (field.count > kMax / element) {
            return std::nullopt;
        }
        return field.count * element;
    }
    case FieldKind::String:
    case FieldKind::Bytes: return field.count;
    case FieldKind::Struct: {
        const std::size_t stride = field.stride != 0 ? field.stride : field.nested->size();
        if (field.count - 1 > (kMax - field.nested->size()) / stride) {
            return std::nullopt;
        }
        return (field.count - 1) * stride + field.nested->size();
    }
    }
    return std::nullopt;
}

std::size_t fieldAlignment(const FieldDescriptor& field) noexcept {
    switch (field.kind) {
    case FieldKind::Primitive: return naturalAlignment(field.primitive);
    case FieldKind::Struct: return field.nested->alignment();
    case FieldKind::String:
    case FieldKind::Bytes: return 1;
    }
    return 1;
}

Error layoutError(const std::string& layout, const std::string& field, const std::string& problem) {
    std::string context = "layout '" + layout + "'";
    if (!field.empty()) {
        context += ", field '" + field + "'";
    }
    return makeError(ErrorCode::InvalidLayout, context + ": " + problem);
}

Result<void> validateConstraint(const std::string& layout, const FieldDescriptor& field) {
    const FieldConstraint& c = field.constraint;
    const bool numeric = field.kind == FieldKind::Primitive && field.primitive != PrimitiveType::Bool8;
    const bool integer = field.kind == FieldKind::Primitive &&
                         (isSignedInteger(field.primitive) || isUnsignedInteger(field.primitive));
    const bool floating = field.kind == FieldKind::Primitive && isFloatingPoint(field.primitive);

    if ((c.minimum || c.maximum) && !numeric) {
        return layoutError(layout, field.name, "range constraint on a non-numeric field");
    }
    if (c.minimum && c.maximum && *c.minimum > *c.maximum) {
        return layoutError(layout, field.name, "range minimum is greater than maximum");
    }
    if (c.finiteOnly && !floating) {
        return layoutError(layout, field.name, "finite() on a non-floating-point field");
    }
    if (!c.allowedValues.empty() && !integer) {
        return layoutError(layout, field.name, "oneOf() on a non-integer field");
    }
    if (c.allowUnterminated && field.kind != FieldKind::String) {
        return layoutError(layout, field.name, "unterminated() on a non-string field");
    }
    if (field.byteOrder && field.kind != FieldKind::Primitive) {
        return layoutError(layout, field.name, "byte-order override on a non-primitive field");
    }
    return {};
}

} // namespace

Result<StructLayout> StructLayout::create(std::string name, std::size_t size, std::size_t alignment,
                                          std::vector<FieldDescriptor> fields, LayoutOptions options) {
    if (name.empty()) {
        return layoutError("<unnamed>", "", "layout name is empty");
    }
    if (size == 0) {
        return layoutError(name, "", "size is 0");
    }
    if (!isPowerOfTwo(alignment)) {
        return layoutError(name, "", "alignment " + std::to_string(alignment) + " is not a power of two");
    }
    if (size % alignment != 0) {
        return layoutError(name, "", "size " + std::to_string(size) + " is not a multiple of alignment " +
                                         std::to_string(alignment));
    }
    if (options.alignment != AlignmentPolicy::RequireNatural && options.alignment != AlignmentPolicy::AllowUnaligned) {
        return layoutError(name, "", "unknown alignment policy");
    }
    const bool natural = options.alignment == AlignmentPolicy::RequireNatural;

    std::set<std::string> names;
    struct Span {
        std::size_t begin;
        std::size_t end;
        const std::string* field;
    };
    std::vector<Span> spans;

    for (const FieldDescriptor& field : fields) {
        if (field.name.empty()) {
            return layoutError(name, "", "a field has an empty name");
        }
        if (!names.insert(field.name).second) {
            return layoutError(name, field.name, "duplicate field name");
        }
        if (!isKnownKind(field.kind)) {
            return layoutError(name, field.name, "unknown field kind");
        }
        if (field.kind == FieldKind::Primitive && !isKnownPrimitive(field.primitive)) {
            return layoutError(name, field.name, "unknown primitive type");
        }
        if (field.count == 0) {
            return layoutError(name, field.name, "count/length is 0");
        }
        if (field.kind == FieldKind::Struct) {
            if (!field.nested) {
                return layoutError(name, field.name, "struct field has no nested layout");
            }
            if (field.stride != 0 && field.stride < field.nested->size()) {
                return layoutError(name, field.name, "stride " + std::to_string(field.stride) +
                                                         " is smaller than element size " +
                                                         std::to_string(field.nested->size()));
            }
            if (natural && field.stride != 0 && field.stride % field.nested->alignment() != 0) {
                return layoutError(name, field.name, "stride " + std::to_string(field.stride) +
                                                         " is not a multiple of element alignment " +
                                                         std::to_string(field.nested->alignment()));
            }
        } else if (field.stride != 0) {
            return layoutError(name, field.name, "stride is only valid for struct fields");
        }

        const std::optional<std::size_t> extent = checkedExtent(field);
        if (!extent || field.offset > size || *extent > size - field.offset) {
            return layoutError(name, field.name,
                               "occupies [" + std::to_string(field.offset) + ", " +
                                   (extent ? std::to_string(field.offset + *extent) : std::string("overflow")) +
                                   ") which exceeds structure size " + std::to_string(size));
        }

        const std::size_t required = fieldAlignment(field);
        if (natural) {
            if (field.offset % required != 0) {
                return layoutError(name, field.name, "offset " + std::to_string(field.offset) +
                                                         " is not aligned to " + std::to_string(required));
            }
            if (alignment < required) {
                return layoutError(name, field.name, "requires alignment " + std::to_string(required) +
                                                         " but the structure alignment is " +
                                                         std::to_string(alignment));
            }
        }

        if (auto constraint = validateConstraint(name, field); !constraint) {
            return constraint.error();
        }
        spans.push_back(Span{field.offset, field.offset + *extent, &field.name});
    }

    std::sort(spans.begin(), spans.end(), [](const Span& a, const Span& b) { return a.begin < b.begin; });
    std::vector<ByteSpan> padding;
    std::size_t cursor = 0;
    for (std::size_t i = 0; i < spans.size(); ++i) {
        if (i > 0 && spans[i].begin < spans[i - 1].end) {
            return layoutError(name, *spans[i].field, "overlaps field '" + *spans[i - 1].field + "'");
        }
        if (spans[i].begin > cursor) {
            padding.push_back(ByteSpan{cursor, spans[i].begin - cursor});
        }
        cursor = spans[i].end;
    }
    if (cursor < size) {
        padding.push_back(ByteSpan{cursor, size - cursor});
    }

    StructLayout layout;
    layout.name_ = std::move(name);
    layout.size_ = size;
    layout.alignment_ = alignment;
    layout.fields_ = std::move(fields);
    layout.options_ = options;
    layout.padding_ = std::move(padding);
    return layout;
}

} // namespace dai::interpretation
