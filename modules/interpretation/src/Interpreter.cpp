#include "dai/interpretation/Interpreter.h"

#include "dai/interpretation/Primitive.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>

namespace dai::interpretation {

namespace {

std::string hexByte(std::uint8_t value) {
    char text[8];
    std::snprintf(text, sizeof(text), "0x%02X", value);
    return text;
}

std::string hexAddress(std::uint64_t value) {
    char text[24];
    std::snprintf(text, sizeof(text), "0x%llX", static_cast<unsigned long long>(value));
    return text;
}

Error malformed(const std::string& path, const std::string& problem) {
    return makeError(ErrorCode::MalformedData, path + ": " + problem);
}

// Decodes one primitive element (bounds were checked by the caller).
Result<Value> decodePrimitive(ByteView data, std::size_t offset, PrimitiveType type, ByteOrder order,
                              const std::string& path) {
    auto bits = detail::loadBits(data, offset, sizeOf(type), order);
    if (!bits) {
        return bits.error();
    }
    const std::uint64_t raw = bits.value();
    switch (type) {
    case PrimitiveType::Int8: return Value::fromSigned(static_cast<std::int8_t>(static_cast<std::uint8_t>(raw)));
    case PrimitiveType::Int16: return Value::fromSigned(static_cast<std::int16_t>(static_cast<std::uint16_t>(raw)));
    case PrimitiveType::Int32: return Value::fromSigned(static_cast<std::int32_t>(static_cast<std::uint32_t>(raw)));
    case PrimitiveType::Int64: return Value::fromSigned(static_cast<std::int64_t>(raw));
    case PrimitiveType::UInt8:
    case PrimitiveType::UInt16:
    case PrimitiveType::UInt32:
    case PrimitiveType::UInt64: return Value::fromUnsigned(raw);
    case PrimitiveType::Float32: {
        const auto narrowed = static_cast<std::uint32_t>(raw);
        float value;
        std::memcpy(&value, &narrowed, sizeof(value));
        return Value::fromFloat(value);
    }
    case PrimitiveType::Float64: {
        double value;
        std::memcpy(&value, &raw, sizeof(value));
        return Value::fromFloat(value);
    }
    case PrimitiveType::Bool8:
        if (raw > 1) {
            return malformed(path, "Bool8 byte is " + hexByte(static_cast<std::uint8_t>(raw)) + ", expected 0 or 1");
        }
        return Value::fromBool(raw == 1);
    }
    return makeError(ErrorCode::InvalidLayout, path + ": unknown primitive type");
}

Result<void> checkConstraint(const FieldConstraint& constraint, const Value& value, const std::string& path) {
    double numeric = 0;
    bool isNumeric = true;
    switch (value.kind()) {
    case Value::Kind::Signed: numeric = static_cast<double>(*value.asSigned()); break;
    case Value::Kind::Unsigned: numeric = static_cast<double>(*value.asUnsigned()); break;
    case Value::Kind::Float: numeric = *value.asFloat(); break;
    default: isNumeric = false; break;
    }
    if (!isNumeric) {
        return {};
    }
    const std::string shown = toString(value);

    if (constraint.finiteOnly && !std::isfinite(numeric)) {
        return malformed(path, "value " + shown + " is not finite");
    }
    if (constraint.minimum && !(numeric >= *constraint.minimum)) {
        return malformed(path, "value " + shown + " is below minimum " + toString(Value::fromFloat(*constraint.minimum)));
    }
    if (constraint.maximum && !(numeric <= *constraint.maximum)) {
        return malformed(path, "value " + shown + " is above maximum " + toString(Value::fromFloat(*constraint.maximum)));
    }
    if (!constraint.allowedValues.empty()) {
        bool allowed = false;
        if (auto signedValue = value.asSigned()) {
            allowed = std::find(constraint.allowedValues.begin(), constraint.allowedValues.end(), *signedValue) !=
                      constraint.allowedValues.end();
        } else if (auto unsignedValue = value.asUnsigned()) {
            allowed = *unsignedValue <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) &&
                      std::find(constraint.allowedValues.begin(), constraint.allowedValues.end(),
                                static_cast<std::int64_t>(*unsignedValue)) != constraint.allowedValues.end();
        }
        if (!allowed) {
            return malformed(path, "value " + shown + " is not one of the allowed values");
        }
    }
    return {};
}

Result<Value> decodeString(ByteView data, std::size_t offset, const FieldDescriptor& field, const std::string& path) {
    const std::uint8_t* first = data.data + offset;
    const std::uint8_t* last = first + field.count;
    const std::uint8_t* terminator = std::find(first, last, std::uint8_t{0});
    if (terminator == last && !field.constraint.allowUnterminated) {
        return malformed(path, "string of " + std::to_string(field.count) + " bytes has no NUL terminator");
    }
    for (const std::uint8_t* c = first; c != terminator; ++c) {
        if (*c < 0x20 || *c > 0x7E) {
            return malformed(path, "string byte " + std::to_string(c - first) + " is " + hexByte(*c) +
                                       ", not printable ASCII");
        }
    }
    return Value::fromString(std::string(reinterpret_cast<const char*>(first), static_cast<std::size_t>(terminator - first)));
}

Result<StructValue> interpretAt(const StructLayout& layout, ByteView data, std::size_t base, const std::string& path);

Result<Value> decodeField(const StructLayout& layout, const FieldDescriptor& field, ByteView data, std::size_t base,
                          const std::string& path) {
    const std::size_t offset = base + field.offset;
    switch (field.kind) {
    case FieldKind::Primitive: {
        const ByteOrder order = field.byteOrder.value_or(layout.options().byteOrder);
        const std::size_t element = sizeOf(field.primitive);
        Value::ArrayType elements;
        for (std::size_t i = 0; i < field.count; ++i) {
            const std::string elementPath = field.count == 1 ? path : path + "[" + std::to_string(i) + "]";
            auto value = decodePrimitive(data, offset + i * element, field.primitive, order, elementPath);
            if (!value) {
                return value.error();
            }
            if (auto check = checkConstraint(field.constraint, value.value(), elementPath); !check) {
                return check.error();
            }
            if (field.count == 1) {
                return value;
            }
            elements.push_back(std::move(value).value());
        }
        return Value::fromArray(std::move(elements));
    }
    case FieldKind::String: return decodeString(data, offset, field, path);
    case FieldKind::Bytes:
        return Value::fromBytes(Value::BytesType(data.data + offset, data.data + offset + field.count));
    case FieldKind::Struct: {
        const std::size_t stride = field.stride != 0 ? field.stride : field.nested->size();
        Value::ArrayType elements;
        for (std::size_t i = 0; i < field.count; ++i) {
            const std::string elementPath = field.count == 1 ? path : path + "[" + std::to_string(i) + "]";
            auto nested = interpretAt(*field.nested, data, offset + i * stride, elementPath);
            if (!nested) {
                return nested.error();
            }
            if (field.count == 1) {
                return Value::fromStruct(std::move(nested).value());
            }
            elements.push_back(Value::fromStruct(std::move(nested).value()));
        }
        return Value::fromArray(std::move(elements));
    }
    }
    return makeError(ErrorCode::InvalidLayout, path + ": unknown field kind");
}

// Interprets `layout` at data[base, base + size). The caller guarantees bounds.
Result<StructValue> interpretAt(const StructLayout& layout, ByteView data, std::size_t base, const std::string& path) {
    if (layout.options().requireZeroPadding) {
        for (const ByteSpan& span : layout.padding()) {
            for (std::size_t i = 0; i < span.size; ++i) {
                const std::uint8_t byte = data.data[base + span.offset + i];
                if (byte != 0) {
                    return malformed(path, "padding byte at offset " + std::to_string(span.offset + i) + " is " +
                                               hexByte(byte) + ", expected 0");
                }
            }
        }
    }

    StructValue result;
    result.layoutName = layout.name();
    result.fields.reserve(layout.fields().size());
    for (const FieldDescriptor& field : layout.fields()) {
        auto value = decodeField(layout, field, data, base, path + "." + field.name);
        if (!value) {
            return value.error();
        }
        result.fields.push_back(NamedValue{field.name, std::move(value).value()});
    }
    return result;
}

Result<void> checkSource(const StructLayout& layout, const InterpretOptions& options, std::uint64_t elementOffset,
                         const std::string& path) {
    if (!options.sourceAddress || layout.options().alignment != AlignmentPolicy::RequireNatural) {
        return {};
    }
    const std::uint64_t address = *options.sourceAddress + elementOffset;
    if (address % layout.alignment() != 0) {
        return malformed(path, "source address " + hexAddress(address) + " is not aligned to " +
                                   std::to_string(layout.alignment()) + " (wrong address?)");
    }
    return {};
}

} // namespace

Result<StructValue> interpretStruct(const StructLayout& layout, ByteView data, const InterpretOptions& options) {
    if (data.data == nullptr) {
        return makeError(ErrorCode::InvalidArgument, layout.name() + ": data is null");
    }
    if (data.size < layout.size()) {
        return makeError(ErrorCode::OutOfBounds, layout.name() + ": needs " + std::to_string(layout.size()) +
                                                     " bytes, buffer has " + std::to_string(data.size));
    }
    if (auto source = checkSource(layout, options, 0, layout.name()); !source) {
        return source.error();
    }
    return interpretAt(layout, data, 0, layout.name());
}

Result<std::vector<StructValue>> interpretArray(const StructLayout& layout, ByteView data, std::size_t count,
                                                std::size_t stride, const InterpretOptions& options) {
    if (data.data == nullptr) {
        return makeError(ErrorCode::InvalidArgument, layout.name() + "[]: data is null");
    }
    if (count == 0) {
        return makeError(ErrorCode::InvalidArgument, layout.name() + "[]: count is 0");
    }
    const std::size_t step = stride != 0 ? stride : layout.size();
    if (step < layout.size()) {
        return makeError(ErrorCode::InvalidArgument, layout.name() + "[]: stride " + std::to_string(step) +
                                                         " is smaller than the structure size " +
                                                         std::to_string(layout.size()));
    }
    const bool overflow = count - 1 > (std::numeric_limits<std::size_t>::max() - layout.size()) / step;
    if (overflow || (count - 1) * step + layout.size() > data.size) {
        return makeError(ErrorCode::OutOfBounds, layout.name() + "[]: " + std::to_string(count) + " elements of " +
                                                     std::to_string(layout.size()) + " bytes, stride " +
                                                     std::to_string(step) + ", exceed buffer of " +
                                                     std::to_string(data.size) + " bytes");
    }

    std::vector<StructValue> elements;
    elements.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        const std::string path = layout.name() + "[" + std::to_string(i) + "]";
        if (auto source = checkSource(layout, options, static_cast<std::uint64_t>(i) * step, path); !source) {
            return source.error();
        }
        auto element = interpretAt(layout, data, i * step, path);
        if (!element) {
            return element.error();
        }
        elements.push_back(std::move(element).value());
    }
    return elements;
}

} // namespace dai::interpretation
