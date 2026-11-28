// Value.h - Application-independent interpreted values.
//
// A Value is a self-contained copy: it never points into the raw byte buffer it
// was decoded from, so raw acquisition results and interpreted values can be
// kept, logged and compared separately.
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace dai::interpretation {

struct StructValue;

class Value {
public:
    enum class Kind { Signed, Unsigned, Float, Boolean, String, Bytes, Array, Struct };
    using ArrayType = std::vector<Value>;
    using BytesType = std::vector<std::uint8_t>;

    Value() = default; // Signed 0.

    static Value fromSigned(std::int64_t value) { return Value{Storage{std::in_place_index<0>, value}}; }
    static Value fromUnsigned(std::uint64_t value) { return Value{Storage{std::in_place_index<1>, value}}; }
    static Value fromFloat(double value) { return Value{Storage{std::in_place_index<2>, value}}; }
    static Value fromBool(bool value) { return Value{Storage{std::in_place_index<3>, value}}; }
    static Value fromString(std::string value) { return Value{Storage{std::in_place_index<4>, std::move(value)}}; }
    static Value fromBytes(BytesType value) { return Value{Storage{std::in_place_index<5>, std::move(value)}}; }
    static Value fromArray(ArrayType value) { return Value{Storage{std::in_place_index<6>, std::move(value)}}; }
    static Value fromStruct(StructValue value);

    Kind kind() const noexcept { return static_cast<Kind>(storage_.index()); }

    // Each accessor returns nothing when the kind does not match; no conversions.
    std::optional<std::int64_t> asSigned() const;
    std::optional<std::uint64_t> asUnsigned() const;
    std::optional<double> asFloat() const;
    std::optional<bool> asBool() const;
    const std::string* asString() const;
    const BytesType* asBytes() const;
    const ArrayType* asArray() const;
    const StructValue* asStruct() const;

private:
    using Storage = std::variant<std::int64_t, std::uint64_t, double, bool, std::string, BytesType, ArrayType,
                                 std::shared_ptr<const StructValue>>;
    explicit Value(Storage storage) : storage_(std::move(storage)) {}

    Storage storage_;
};

struct NamedValue {
    std::string name;
    Value value;
};

struct StructValue {
    std::string layoutName;
    std::vector<NamedValue> fields; // Layout declaration order.

    // Direct field by name; nullptr when absent.
    const Value* find(std::string_view name) const;

    // Path lookup such as "position.x", "inventory[2]" or "items[1].id";
    // nullptr when any step is missing, out of range, or of the wrong kind.
    const Value* findPath(std::string_view path) const;
};

constexpr const char* toString(Value::Kind kind) noexcept {
    switch (kind) {
    case Value::Kind::Signed: return "Signed";
    case Value::Kind::Unsigned: return "Unsigned";
    case Value::Kind::Float: return "Float";
    case Value::Kind::Boolean: return "Boolean";
    case Value::Kind::String: return "String";
    case Value::Kind::Bytes: return "Bytes";
    case Value::Kind::Array: return "Array";
    case Value::Kind::Struct: return "Struct";
    }
    return "Unknown";
}

// Deep equality: same kind and same content (nested structures and arrays
// compared element by element). No conversions: Signed 1 != Unsigned 1.
// Floats compare with ==, so NaN never equals itself (a NaN value always
// counts as changed) and -0.0 == +0.0.
bool operator==(const Value& left, const Value& right);
inline bool operator!=(const Value& left, const Value& right) { return !(left == right); }
bool operator==(const NamedValue& left, const NamedValue& right);
inline bool operator!=(const NamedValue& left, const NamedValue& right) { return !(left == right); }
bool operator==(const StructValue& left, const StructValue& right);
inline bool operator!=(const StructValue& left, const StructValue& right) { return !(left == right); }

// Compact single-line text for logs and debugging, e.g.
// "PlayerRecord{magic=1145130289, position=Vec3{x=1.5, ...}, name=\"alpha\"}".
std::string toString(const Value& value);
std::string toString(const StructValue& value);

} // namespace dai::interpretation
