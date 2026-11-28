#include "dai/interpretation/Value.h"

#include <charconv>
#include <cstdio>

namespace dai::interpretation {

Value Value::fromStruct(StructValue value) {
    return Value{Storage{std::in_place_index<7>, std::make_shared<const StructValue>(std::move(value))}};
}

std::optional<std::int64_t> Value::asSigned() const {
    if (const auto* value = std::get_if<0>(&storage_)) {
        return *value;
    }
    return std::nullopt;
}

std::optional<std::uint64_t> Value::asUnsigned() const {
    if (const auto* value = std::get_if<1>(&storage_)) {
        return *value;
    }
    return std::nullopt;
}

std::optional<double> Value::asFloat() const {
    if (const auto* value = std::get_if<2>(&storage_)) {
        return *value;
    }
    return std::nullopt;
}

std::optional<bool> Value::asBool() const {
    if (const auto* value = std::get_if<3>(&storage_)) {
        return *value;
    }
    return std::nullopt;
}

const std::string* Value::asString() const {
    return std::get_if<4>(&storage_);
}

const Value::BytesType* Value::asBytes() const {
    return std::get_if<5>(&storage_);
}

const Value::ArrayType* Value::asArray() const {
    return std::get_if<6>(&storage_);
}

const StructValue* Value::asStruct() const {
    const auto* pointer = std::get_if<7>(&storage_);
    return pointer != nullptr ? pointer->get() : nullptr;
}

const Value* StructValue::find(std::string_view name) const {
    for (const NamedValue& field : fields) {
        if (field.name == name) {
            return &field.value;
        }
    }
    return nullptr;
}

const Value* StructValue::findPath(std::string_view path) const {
    const StructValue* current = this;
    const Value* value = nullptr;
    std::size_t position = 0;

    while (position < path.size()) {
        // A name segment is required after the start or a '.'.
        if (current == nullptr) {
            return nullptr;
        }
        const std::size_t end = path.find_first_of(".[", position);
        const std::string_view name = path.substr(position, end == std::string_view::npos ? path.npos : end - position);
        if (name.empty()) {
            return nullptr;
        }
        value = current->find(name);
        if (value == nullptr) {
            return nullptr;
        }
        position = end == std::string_view::npos ? path.size() : end;

        // Any number of [index] suffixes.
        while (position < path.size() && path[position] == '[') {
            const std::size_t close = path.find(']', position);
            if (close == std::string_view::npos) {
                return nullptr;
            }
            std::size_t index = 0;
            const char* first = path.data() + position + 1;
            const char* last = path.data() + close;
            const auto parsed = std::from_chars(first, last, index);
            if (parsed.ec != std::errc{} || parsed.ptr != last || first == last) {
                return nullptr;
            }
            const Value::ArrayType* elements = value->asArray();
            if (elements == nullptr || index >= elements->size()) {
                return nullptr;
            }
            value = &(*elements)[index];
            position = close + 1;
        }

        if (position < path.size()) {
            if (path[position] != '.') {
                return nullptr;
            }
            ++position;
            if (position == path.size()) {
                return nullptr; // Trailing '.'.
            }
            current = value->asStruct();
        }
    }
    return value;
}

bool operator==(const Value& left, const Value& right) {
    if (left.kind() != right.kind()) {
        return false;
    }
    switch (left.kind()) {
    case Value::Kind::Signed: return *left.asSigned() == *right.asSigned();
    case Value::Kind::Unsigned: return *left.asUnsigned() == *right.asUnsigned();
    case Value::Kind::Float: return *left.asFloat() == *right.asFloat();
    case Value::Kind::Boolean: return *left.asBool() == *right.asBool();
    case Value::Kind::String: return *left.asString() == *right.asString();
    case Value::Kind::Bytes: return *left.asBytes() == *right.asBytes();
    case Value::Kind::Array: return *left.asArray() == *right.asArray();
    case Value::Kind::Struct: return *left.asStruct() == *right.asStruct();
    }
    return false;
}

bool operator==(const NamedValue& left, const NamedValue& right) {
    return left.name == right.name && left.value == right.value;
}

bool operator==(const StructValue& left, const StructValue& right) {
    return left.layoutName == right.layoutName && left.fields == right.fields;
}

std::string toString(const StructValue& value) {
    std::string text = value.layoutName + "{";
    for (std::size_t i = 0; i < value.fields.size(); ++i) {
        if (i != 0) {
            text += ", ";
        }
        text += value.fields[i].name + "=" + toString(value.fields[i].value);
    }
    return text + "}";
}

std::string toString(const Value& value) {
    switch (value.kind()) {
    case Value::Kind::Signed: return std::to_string(*value.asSigned());
    case Value::Kind::Unsigned: return std::to_string(*value.asUnsigned());
    case Value::Kind::Float: {
        char text[64];
        std::snprintf(text, sizeof(text), "%.17g", *value.asFloat());
        return text;
    }
    case Value::Kind::Boolean: return *value.asBool() ? "true" : "false";
    case Value::Kind::String: return "\"" + *value.asString() + "\"";
    case Value::Kind::Bytes: {
        std::string text = "<";
        char hexByte[4];
        for (std::uint8_t byte : *value.asBytes()) {
            std::snprintf(hexByte, sizeof(hexByte), "%02X", byte);
            text += hexByte;
        }
        return text + ">";
    }
    case Value::Kind::Array: {
        std::string text = "[";
        const Value::ArrayType& elements = *value.asArray();
        for (std::size_t i = 0; i < elements.size(); ++i) {
            if (i != 0) {
                text += ", ";
            }
            text += toString(elements[i]);
        }
        return text + "]";
    }
    case Value::Kind::Struct: return toString(*value.asStruct());
    }
    return "?";
}

} // namespace dai::interpretation
