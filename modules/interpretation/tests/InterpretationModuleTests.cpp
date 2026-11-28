// InterpretationModuleTests.cpp - Unit tests for Module D (Data Interpretation).
//
// Module D is pure computation, so these tests need no target process. Inputs
// are byte images of the documented structures in TestStructures.h, whose
// layouts are pinned by static_assert against the compiler's own layout.
//
// Usage: InterpretationModuleTests.exe [--filter <substring>]

#include "dai/interpretation/InterpretationTypes.h"
#include "dai/interpretation/Interpreter.h"
#include "dai/interpretation/Primitive.h"
#include "dai/interpretation/StructLayout.h"
#include "dai/interpretation/Value.h"
#include "dai/testing/TestHarness.h"
#include "dai/testing/TestLayouts.h"
#include "dai/testing/TestStructures.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <limits>
#include <memory>
#include <string>
#include <vector>

using namespace dai;
using namespace dai::interpretation;
using namespace dai::testing;
namespace ts = dai::testing::structures;

namespace {

// ---------------------------------------------------------------- documented layouts
// Shared with the pipeline integration tests (testing/harness TestLayouts.h).

std::shared_ptr<const StructLayout> vec3Layout(LayoutOptions options = {}) { return layouts::vec3(options); }
Result<StructLayout> playerLayout(LayoutOptions options = {}) { return layouts::player(options); }
LayoutOptions bigEndianPacked() { return layouts::bigEndianPacked(); }
Result<StructLayout> wireLayout(LayoutOptions options = bigEndianPacked()) { return layouts::wireHeader(options); }

// Checks every field of an interpreted PlayerRecord against makePlayer(index).
void checkPlayer(TestContext& ctx, const StructValue& value, int index) {
    const ts::PlayerRecord expected = ts::makePlayer(index);
    const std::string label = "player " + std::to_string(index) + ": ";
    const auto u = [&](const char* path) { const Value* v = value.findPath(path); return v ? v->asUnsigned() : std::nullopt; };
    const auto s = [&](const char* path) { const Value* v = value.findPath(path); return v ? v->asSigned() : std::nullopt; };
    const auto f = [&](const char* path) { const Value* v = value.findPath(path); return v ? v->asFloat() : std::nullopt; };

    const bool ok = value.layoutName == "PlayerRecord" && u("magic") == expected.magic &&
                    u("version") == expected.version && u("flags") == expected.flags &&
                    value.findPath("active") && value.findPath("active")->asBool() == expected.active &&
                    s("score") == expected.score && f("position.x") == static_cast<double>(expected.position.x) &&
                    f("position.y") == static_cast<double>(expected.position.y) &&
                    f("position.z") == static_cast<double>(expected.position.z) && f("health") == expected.health &&
                    s("inventory[0]") == expected.inventory[0] && s("inventory[3]") == expected.inventory[3] &&
                    value.findPath("name") && value.findPath("name")->asString() &&
                    *value.findPath("name")->asString() == expected.name &&
                    u("state") == static_cast<std::uint64_t>(expected.state);
    if (!ok) {
        ctx.fail(label + "mismatch: " + toString(value));
    }
}

// ---------------------------------------------------------------- 1. primitives

void testPrimitiveLittleEndian(TestContext& ctx, const TestEnvironment&) {
    std::vector<std::uint8_t> buffer(64, 0);
    const std::int8_t i8 = -100;
    const std::uint16_t u16 = 0xBEEF;
    const std::int32_t i32 = -123456789;
    const std::uint64_t u64 = 0x0123456789ABCDEFull;
    const float f32 = 3.5f;
    const double f64 = -2.25e10;
    std::memcpy(&buffer[0], &i8, 1);
    std::memcpy(&buffer[1], &u16, 2); // Deliberately unaligned.
    std::memcpy(&buffer[3], &i32, 4);
    std::memcpy(&buffer[7], &u64, 8);
    std::memcpy(&buffer[15], &f32, 4);
    std::memcpy(&buffer[19], &f64, 8);

    auto a = decode<std::int8_t>(buffer, 0);
    auto b = decode<std::uint16_t>(buffer, 1);
    auto c = decode<std::int32_t>(buffer, 3);
    auto d = decode<std::uint64_t>(buffer, 7);
    auto e = decode<float>(buffer, 15);
    auto f = decode<double>(buffer, 19);
    REQUIRE_OK(ctx, a);
    REQUIRE_OK(ctx, b);
    REQUIRE_OK(ctx, c);
    REQUIRE_OK(ctx, d);
    REQUIRE_OK(ctx, e);
    REQUIRE_OK(ctx, f);
    CHECK(ctx, a.value() == i8);
    CHECK(ctx, b.value() == u16);
    CHECK(ctx, c.value() == i32);
    CHECK(ctx, d.value() == u64);
    CHECK(ctx, e.value() == f32);
    CHECK(ctx, f.value() == f64);

    enum class Code : std::uint16_t { Beef = 0xBEEF };
    auto code = decode<Code>(buffer, 1);
    REQUIRE_OK(ctx, code);
    CHECK(ctx, code.value() == Code::Beef);
}

void testPrimitiveBigEndian(TestContext& ctx, const TestEnvironment&) {
    const std::vector<std::uint8_t> bytes = {0x12, 0x34, 0x56, 0x78, 0x3F, 0xC0, 0x00, 0x00,
                                             0xFF, 0xFE, 0xC0, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    auto le16 = decode<std::uint16_t>(bytes, 0, ByteOrder::Little);
    auto be16 = decode<std::uint16_t>(bytes, 0, ByteOrder::Big);
    auto be32 = decode<std::uint32_t>(bytes, 0, ByteOrder::Big);
    auto beFloat = decode<float>(bytes, 4, ByteOrder::Big);   // 0x3FC00000 = 1.5f
    auto beNegative = decode<std::int16_t>(bytes, 8, ByteOrder::Big); // 0xFFFE = -2
    auto beDouble = decode<double>(bytes, 10, ByteOrder::Big); // 0xC004000000000000 = -2.5
    REQUIRE_OK(ctx, le16);
    REQUIRE_OK(ctx, be16);
    REQUIRE_OK(ctx, be32);
    REQUIRE_OK(ctx, beFloat);
    REQUIRE_OK(ctx, beNegative);
    REQUIRE_OK(ctx, beDouble);
    CHECK(ctx, le16.value() == 0x3412);
    CHECK(ctx, be16.value() == 0x1234);
    CHECK(ctx, be32.value() == 0x12345678u);
    CHECK(ctx, beFloat.value() == 1.5f);
    CHECK(ctx, beNegative.value() == -2);
    CHECK(ctx, beDouble.value() == -2.5);
}

void testPrimitiveBounds(TestContext& ctx, const TestEnvironment&) {
    const std::vector<std::uint8_t> bytes(8, 0xAB);

    auto lastFits = decode<std::uint32_t>(bytes, 4);
    REQUIRE_OK(ctx, lastFits);
    CHECK(ctx, lastFits.value() == 0xABABABABu);

    auto oneOver = decode<std::uint32_t>(bytes, 5);
    REQUIRE_ERROR(ctx, oneOver, ErrorCode::OutOfBounds);
    auto atEnd = decode<std::uint8_t>(bytes, 8);
    REQUIRE_ERROR(ctx, atEnd, ErrorCode::OutOfBounds);
    auto overflow = decode<std::uint64_t>(bytes, std::numeric_limits<std::size_t>::max() - 2);
    REQUIRE_ERROR(ctx, overflow, ErrorCode::OutOfBounds);
    auto empty = decode<std::uint8_t>(ByteView{}, 0);
    REQUIRE_ERROR(ctx, empty, ErrorCode::OutOfBounds);
    auto nullData = decode<std::uint8_t>(ByteView{nullptr, 4}, 0);
    REQUIRE_ERROR(ctx, nullData, ErrorCode::InvalidArgument);
}

void testPrimitiveArrays(TestContext& ctx, const TestEnvironment&) {
    const std::vector<std::uint8_t> bytes = {0x00, 0x01, 0x00, 0x02, 0x00, 0x03, 0xFF, 0xFF};
    auto big = decodeArray<std::uint16_t>(bytes, 0, 4, ByteOrder::Big);
    REQUIRE_OK(ctx, big);
    CHECK(ctx, big.value() == (std::vector<std::uint16_t>{1, 2, 3, 0xFFFF}));
    auto little = decodeArray<std::int16_t>(bytes, 0, 4);
    REQUIRE_OK(ctx, little);
    CHECK(ctx, little.value() == (std::vector<std::int16_t>{0x0100, 0x0200, 0x0300, -1}));

    auto zero = decodeArray<std::uint16_t>(bytes, 0, 0);
    REQUIRE_ERROR(ctx, zero, ErrorCode::InvalidArgument);
    auto tooMany = decodeArray<std::uint16_t>(bytes, 2, 4);
    REQUIRE_ERROR(ctx, tooMany, ErrorCode::OutOfBounds);
    auto overflow = decodeArray<std::uint64_t>(bytes, 0, std::numeric_limits<std::size_t>::max() / 4);
    REQUIRE_ERROR(ctx, overflow, ErrorCode::OutOfBounds);
}

// ---------------------------------------------------------------- 2-4. layouts

void testLayoutPlayerRecord(TestContext& ctx, const TestEnvironment&) {
    auto layout = playerLayout();
    REQUIRE_OK(ctx, layout);
    CHECK(ctx, layout->size() == 80u);
    CHECK(ctx, layout->alignment() == 8u);
    CHECK(ctx, layout->fields().size() == 10u);
    const std::vector<ByteSpan> expectedPadding = {{ts::kPlayerPaddingOffset, 4}, {ts::kPlayerTailPaddingOffset, 7}};
    CHECK(ctx, layout->padding() == expectedPadding);

    auto vec = vec3Layout();
    REQUIRE(ctx, vec != nullptr);
    CHECK(ctx, vec->padding().empty());

    auto wire = wireLayout();
    REQUIRE_OK(ctx, wire);
    CHECK(ctx, wire->padding().empty());
}

void testLayoutRejections(TestContext& ctx, const TestEnvironment&) {
    struct Case {
        const char* description;
        Result<StructLayout> result;
        const char* mustMention;
    };
    auto vec = vec3Layout();
    REQUIRE(ctx, vec != nullptr);

    FieldDescriptor unknownPrimitive = scalarField("bad", static_cast<PrimitiveType>(99), 0);
    FieldDescriptor nullNested = structField("inner", nullptr, 0);

    Case cases[] = {
        {"field past the end", StructLayout::create("S", 8, 4, {scalarField("a", PrimitiveType::UInt64, 4)}), "'a'"},
        {"array past the end", StructLayout::create("S", 16, 4, {arrayField("a", PrimitiveType::UInt32, 0, 5)}), "'a'"},
        {"overlap", StructLayout::create("S", 8, 4, {scalarField("a", PrimitiveType::UInt32, 0),
                                                     scalarField("b", PrimitiveType::UInt16, 2)}), "overlaps"},
        {"misaligned", StructLayout::create("S", 8, 4, {scalarField("a", PrimitiveType::UInt32, 2)}), "not aligned"},
        {"structure alignment too small",
         StructLayout::create("S", 8, 4, {scalarField("a", PrimitiveType::UInt64, 0)}), "requires alignment 8"},
        {"duplicate name", StructLayout::create("S", 8, 4, {scalarField("a", PrimitiveType::UInt32, 0),
                                                            scalarField("a", PrimitiveType::UInt32, 4)}), "duplicate"},
        {"empty field name", StructLayout::create("S", 4, 4, {scalarField("", PrimitiveType::UInt32, 0)}), "empty name"},
        {"empty layout name", StructLayout::create("", 4, 4, {}), "name is empty"},
        {"size 0", StructLayout::create("S", 0, 1, {}), "size is 0"},
        {"alignment not power of two", StructLayout::create("S", 12, 3, {}), "power of two"},
        {"size not multiple of alignment", StructLayout::create("S", 10, 4, {}), "multiple of alignment"},
        {"count 0", StructLayout::create("S", 8, 4, {arrayField("a", PrimitiveType::UInt32, 0, 0)}), "count"},
        {"unknown primitive", StructLayout::create("S", 8, 4, {unknownPrimitive}), "unknown primitive"},
        {"missing nested layout", StructLayout::create("S", 16, 4, {nullNested}), "no nested layout"},
        {"stride below element size", StructLayout::create("S", 32, 4, {structField("v", vec, 0, 2, 8)}), "stride 8"},
        {"stride misaligned", StructLayout::create("S", 32, 4, {structField("v", vec, 0, 2, 14)}), "stride 14"},
        {"range on string", StructLayout::create("S", 8, 1, {stringField("s", 0, 8).range(0, 1)}), "non-numeric"},
        {"finite on integer", StructLayout::create("S", 4, 4, {scalarField("a", PrimitiveType::Int32, 0).finite()}), "finite()"},
        {"oneOf on float", StructLayout::create("S", 4, 4, {scalarField("a", PrimitiveType::Float32, 0).oneOf({1})}), "oneOf()"},
        {"minimum above maximum", StructLayout::create("S", 4, 4, {scalarField("a", PrimitiveType::Int32, 0).range(5, 1)}), "minimum"},
        {"byte order on bytes", StructLayout::create("S", 4, 1, {bytesField("b", 0, 4).order(ByteOrder::Big)}), "byte-order"},
        {"offset overflow", StructLayout::create("S", 8, 1, {scalarField("a", PrimitiveType::UInt8, std::numeric_limits<std::size_t>::max())}), "'a'"},
        {"extent overflow", StructLayout::create("S", 8, 1, {arrayField("a", PrimitiveType::UInt64, 0, std::numeric_limits<std::size_t>::max() / 4)}, bigEndianPacked()), "overflow"},
    };
    for (Case& test : cases) {
        if (test.result.hasValue()) {
            ctx.fail(std::string(test.description) + ": layout was accepted");
            continue;
        }
        const Error& error = test.result.error();
        if (error.code != ErrorCode::InvalidLayout || error.context.find(test.mustMention) == std::string::npos) {
            ctx.fail(std::string(test.description) + ": got " + error.describe());
        }
    }
    ctx.note(std::to_string(std::size(cases)) + " invalid layouts rejected");
}

void testLayoutPackedAlignmentPolicy(TestContext& ctx, const TestEnvironment&) {
    // The packed wire format is valid only when unaligned fields are allowed.
    auto packed = wireLayout();
    REQUIRE_OK(ctx, packed);

    LayoutOptions natural;
    natural.byteOrder = ByteOrder::Big;

    // With natural alignment, a 1-byte structure alignment cannot hold the 2-byte "type".
    auto strict = wireLayout(natural);
    REQUIRE_ERROR(ctx, strict, ErrorCode::InvalidLayout);
    ctx.note("expected failure: " + strict.error().describe());
    CHECK(ctx, strict.error().context.find("requires alignment 2") != std::string::npos);

    // Even with a sufficient structure alignment, "length" at offset 2 is misaligned.
    auto padded = StructLayout::create("WireHeader8", 16, 8,
                                       {scalarField("type", PrimitiveType::UInt16, 0),
                                        scalarField("length", PrimitiveType::UInt32, 2),
                                        scalarField("ttl", PrimitiveType::UInt8, 6),
                                        scalarField("id", PrimitiveType::UInt64, 8)},
                                       natural);
    REQUIRE_ERROR(ctx, padded, ErrorCode::InvalidLayout);
    ctx.note("expected failure: " + padded.error().describe());
    CHECK(ctx, padded.error().context.find("'length'") != std::string::npos);
    CHECK(ctx, padded.error().context.find("not aligned to 4") != std::string::npos);
}

// ---------------------------------------------------------------- 2, 5, 6. interpretation

void testInterpretPlayerRecord(TestContext& ctx, const TestEnvironment&) {
    auto layout = playerLayout();
    REQUIRE_OK(ctx, layout);
    for (int index = 0; index < 3; ++index) {
        const std::vector<std::uint8_t> bytes = ts::playerBytes(ts::makePlayer(index));
        auto value = interpretStruct(layout.value(), bytes);
        REQUIRE_OK(ctx, value);
        checkPlayer(ctx, value.value(), index);
    }

    auto first = interpretStruct(layout.value(), ts::playerBytes(ts::makePlayer(0)));
    REQUIRE_OK(ctx, first);
    ctx.note(toString(first.value()));
    const Value* inventory = first->find("inventory");
    REQUIRE(ctx, inventory != nullptr && inventory->asArray() != nullptr);
    CHECK(ctx, inventory->asArray()->size() == 4u);
    const Value* position = first->find("position");
    REQUIRE(ctx, position != nullptr && position->asStruct() != nullptr);
    CHECK(ctx, position->asStruct()->layoutName == "Vec3");
}

void testInterpretBigEndian(TestContext& ctx, const TestEnvironment&) {
    auto layout = wireLayout();
    REQUIRE_OK(ctx, layout);
    auto value = interpretStruct(layout.value(), ts::wireHeaderBytes());
    REQUIRE_OK(ctx, value);
    CHECK(ctx, value->find("type")->asUnsigned() == ts::kWireType);
    CHECK(ctx, value->find("length")->asUnsigned() == ts::kWireLength);
    CHECK(ctx, value->find("ttl")->asUnsigned() == ts::kWireTtl);
    CHECK(ctx, value->find("id")->asUnsigned() == ts::kWireId);

    // The same bytes read as little-endian give the byte-swapped values...
    LayoutOptions little = bigEndianPacked();
    little.byteOrder = ByteOrder::Little;
    auto swappedLayout = StructLayout::create("WireHeaderLE", 15, 1,
                                              {scalarField("type", PrimitiveType::UInt16, 0),
                                               scalarField("id", PrimitiveType::UInt64, 7)},
                                              little);
    REQUIRE_OK(ctx, swappedLayout);
    auto swapped = interpretStruct(swappedLayout.value(), ts::wireHeaderBytes());
    REQUIRE_OK(ctx, swapped);
    CHECK(ctx, swapped->find("type")->asUnsigned() == 0x0700u);
    CHECK(ctx, swapped->find("id")->asUnsigned() == 0x0807060504030201ull);

    // ...and a per-field override mixes orders within one layout.
    auto mixedLayout = StructLayout::create("Mixed", 15, 1,
                                            {scalarField("type", PrimitiveType::UInt16, 0).order(ByteOrder::Big),
                                             scalarField("id", PrimitiveType::UInt64, 7)},
                                            little);
    REQUIRE_OK(ctx, mixedLayout);
    auto mixed = interpretStruct(mixedLayout.value(), ts::wireHeaderBytes());
    REQUIRE_OK(ctx, mixed);
    CHECK(ctx, mixed->find("type")->asUnsigned() == ts::kWireType);
    CHECK(ctx, mixed->find("id")->asUnsigned() == 0x0807060504030201ull);
}

void testInterpretArrays(TestContext& ctx, const TestEnvironment&) {
    auto layout = playerLayout();
    REQUIRE_OK(ctx, layout);

    const std::vector<std::uint8_t> packed = ts::playerArrayBytes(5);
    auto players = interpretArray(layout.value(), packed, 5);
    REQUIRE_OK(ctx, players);
    REQUIRE(ctx, players->size() == 5u);
    for (int i = 0; i < 5; ++i) {
        checkPlayer(ctx, players.value()[static_cast<std::size_t>(i)], i);
    }

    // Stride larger than the structure (e.g. records followed by 16 bytes of other data).
    const std::vector<std::uint8_t> strided = ts::playerArrayBytes(3, 96, 0xEE);
    auto stridedPlayers = interpretArray(layout.value(), strided, 3, 96);
    REQUIRE_OK(ctx, stridedPlayers);
    checkPlayer(ctx, stridedPlayers.value()[2], 2);

    // Array of nested structures inside a layout.
    auto vec = vec3Layout();
    auto path = StructLayout::create("Path", 40, 4,
                                     {scalarField("count", PrimitiveType::UInt32, 0),
                                      structField("points", vec, 4, 3)});
    REQUIRE_OK(ctx, path);
    std::vector<std::uint8_t> pathBytes(40, 0);
    const std::uint32_t count = 3;
    const ts::Vec3 points[3] = {{1, 2, 3}, {4, 5, 6}, {7, 8, 9}};
    std::memcpy(pathBytes.data(), &count, 4);
    std::memcpy(pathBytes.data() + 4, points, sizeof(points));
    auto pathValue = interpretStruct(path.value(), pathBytes);
    REQUIRE_OK(ctx, pathValue);
    CHECK(ctx, pathValue->findPath("points[2].y")->asFloat() == 8.0);
    CHECK(ctx, pathValue->findPath("points[0].x")->asFloat() == 1.0);

    // Deliberately invalid array requests.
    auto zero = interpretArray(layout.value(), packed, 0);
    REQUIRE_ERROR(ctx, zero, ErrorCode::InvalidArgument);
    auto tooMany = interpretArray(layout.value(), packed, 6);
    REQUIRE_ERROR(ctx, tooMany, ErrorCode::OutOfBounds);
    auto badStride = interpretArray(layout.value(), packed, 2, 40);
    REQUIRE_ERROR(ctx, badStride, ErrorCode::InvalidArgument);
    auto stridedTooMany = interpretArray(layout.value(), strided, 4, 96);
    REQUIRE_ERROR(ctx, stridedTooMany, ErrorCode::OutOfBounds);
}

// ---------------------------------------------------------------- 7. bounds

void testStructBounds(TestContext& ctx, const TestEnvironment&) {
    auto layout = playerLayout();
    REQUIRE_OK(ctx, layout);
    std::vector<std::uint8_t> bytes = ts::playerBytes(ts::makePlayer(1));

    std::vector<std::uint8_t> shortBuffer(bytes.begin(), bytes.end() - 1);
    auto truncated = interpretStruct(layout.value(), shortBuffer);
    REQUIRE_ERROR(ctx, truncated, ErrorCode::OutOfBounds);
    ctx.note("expected failure: " + truncated.error().describe());

    auto empty = interpretStruct(layout.value(), ByteView{});
    REQUIRE_ERROR(ctx, empty, ErrorCode::InvalidArgument);

    // Extra trailing bytes are ignored.
    bytes.insert(bytes.end(), 32, 0xFF);
    auto extra = interpretStruct(layout.value(), bytes);
    REQUIRE_OK(ctx, extra);
    checkPlayer(ctx, extra.value(), 1);
}

// ---------------------------------------------------------------- 8. malformed data

// Interprets a PlayerRecord after `mutate` changed its bytes, and requires MalformedData
// whose message mentions `mustMention`.
template <typename Mutate>
void expectMalformed(TestContext& ctx, const char* description, Mutate mutate, const char* mustMention,
                     LayoutOptions options = {}) {
    auto layout = playerLayout(options);
    if (!layout) {
        ctx.fail(std::string(description) + ": layout failed: " + layout.error().describe());
        return;
    }
    std::vector<std::uint8_t> bytes = ts::playerBytes(ts::makePlayer(0));
    mutate(bytes);
    auto result = interpretStruct(layout.value(), bytes);
    if (result.hasValue()) {
        ctx.fail(std::string(description) + ": accepted malformed data");
    } else if (result.error().code != ErrorCode::MalformedData ||
               result.error().context.find(mustMention) == std::string::npos) {
        ctx.fail(std::string(description) + ": got " + result.error().describe());
    }
}

template <typename T>
void put(std::vector<std::uint8_t>& bytes, std::size_t offset, T value) {
    std::memcpy(bytes.data() + offset, &value, sizeof(T));
}

void testMalformedData(TestContext& ctx, const TestEnvironment&) {
    using ts::PlayerRecord;
    expectMalformed(ctx, "bool not 0/1", [](auto& b) { b[offsetof(PlayerRecord, active)] = 2; },
                    "PlayerRecord.active");
    expectMalformed(ctx, "wrong magic", [](auto& b) { put<std::uint32_t>(b, 0, 0x12345678); }, "PlayerRecord.magic");
    expectMalformed(ctx, "version out of range", [](auto& b) { put<std::uint16_t>(b, 4, 9); }, "above maximum");
    expectMalformed(ctx, "enum value not allowed", [](auto& b) { b[offsetof(PlayerRecord, state)] = 7; },
                    "PlayerRecord.state");
    expectMalformed(ctx, "health below range", [](auto& b) { put<double>(b, offsetof(PlayerRecord, health), -5.0); },
                    "below minimum");
    expectMalformed(ctx, "health NaN",
                    [](auto& b) { put<double>(b, offsetof(PlayerRecord, health), std::numeric_limits<double>::quiet_NaN()); },
                    "not finite");
    expectMalformed(ctx, "nested float infinite",
                    [](auto& b) { put<float>(b, offsetof(PlayerRecord, position) + 4, std::numeric_limits<float>::infinity()); },
                    "PlayerRecord.position.y");
    expectMalformed(ctx, "array element out of range",
                    [](auto& b) { put<std::int32_t>(b, offsetof(PlayerRecord, inventory) + 8, -1); },
                    "PlayerRecord.inventory[2]");
    expectMalformed(ctx, "string without terminator",
                    [](auto& b) { std::memset(b.data() + offsetof(PlayerRecord, name), 'A', 16); }, "no NUL terminator");
    expectMalformed(ctx, "string with control character",
                    [](auto& b) { b[offsetof(PlayerRecord, name) + 2] = 0x07; }, "not printable");

    LayoutOptions strictPadding;
    strictPadding.requireZeroPadding = true;
    expectMalformed(ctx, "non-zero padding", [](auto& b) { b[ts::kPlayerPaddingOffset + 1] = 0xCC; },
                    "padding byte at offset 29", strictPadding);
    expectMalformed(ctx, "non-zero tail padding", [](auto& b) { b[79] = 0x01; }, "offset 79", strictPadding);

    // The same non-zero padding is accepted when the layout does not require zero padding.
    auto lenientLayout = playerLayout();
    REQUIRE_OK(ctx, lenientLayout);
    auto lenient = interpretStruct(lenientLayout.value(), ts::playerBytes(ts::makePlayer(0), 0xCC));
    REQUIRE_OK(ctx, lenient);
    checkPlayer(ctx, lenient.value(), 0);

    // Unterminated strings are accepted when configured.
    auto unterminatedLayout = StructLayout::create("Tag", 4, 1, {stringField("tag", 0, 4).unterminated()});
    REQUIRE_OK(ctx, unterminatedLayout);
    const std::vector<std::uint8_t> tag = {'D', 'A', 'I', '1'};
    auto tagValue = interpretStruct(unterminatedLayout.value(), tag);
    REQUIRE_OK(ctx, tagValue);
    CHECK(ctx, *tagValue->find("tag")->asString() == "DAI1");
}

void testMalformedSourceAddress(TestContext& ctx, const TestEnvironment&) {
    auto layout = playerLayout();
    REQUIRE_OK(ctx, layout);
    const std::vector<std::uint8_t> bytes = ts::playerBytes(ts::makePlayer(0));

    auto aligned = interpretStruct(layout.value(), bytes, InterpretOptions{0x7FF000001008ull});
    REQUIRE_OK(ctx, aligned);
    auto misaligned = interpretStruct(layout.value(), bytes, InterpretOptions{0x7FF000001004ull});
    REQUIRE_ERROR(ctx, misaligned, ErrorCode::MalformedData);
    ctx.note("expected failure: " + misaligned.error().describe());

    // Array elements are checked individually: stride 84 misaligns element 1.
    const std::vector<std::uint8_t> strided = ts::playerArrayBytes(2, 84);
    auto array = interpretArray(layout.value(), strided, 2, 84, InterpretOptions{0x10000ull});
    REQUIRE_ERROR(ctx, array, ErrorCode::MalformedData);
    CHECK(ctx, array.error().context.find("PlayerRecord[1]") != std::string::npos);

    // Packed layouts accept any source address.
    auto wire = wireLayout();
    REQUIRE_OK(ctx, wire);
    auto wireValue = interpretStruct(wire.value(), ts::wireHeaderBytes(), InterpretOptions{0x10003ull});
    REQUIRE_OK(ctx, wireValue);
}

// ---------------------------------------------------------------- values and separation

void testValueAccessors(TestContext& ctx, const TestEnvironment&) {
    auto layout = playerLayout();
    REQUIRE_OK(ctx, layout);
    auto value = interpretStruct(layout.value(), ts::playerBytes(ts::makePlayer(2)));
    REQUIRE_OK(ctx, value);

    const Value* magic = value->find("magic");
    REQUIRE(ctx, magic != nullptr);
    CHECK(ctx, magic->kind() == Value::Kind::Unsigned);
    CHECK(ctx, !magic->asSigned().has_value()); // No implicit conversions.
    CHECK(ctx, !magic->asFloat().has_value());
    CHECK(ctx, magic->asString() == nullptr);
    CHECK(ctx, value->find("score")->kind() == Value::Kind::Signed);
    CHECK(ctx, value->find("health")->kind() == Value::Kind::Float);
    CHECK(ctx, value->find("active")->kind() == Value::Kind::Boolean);
    CHECK(ctx, value->find("name")->kind() == Value::Kind::String);
    CHECK(ctx, value->find("inventory")->kind() == Value::Kind::Array);
    CHECK(ctx, value->find("position")->kind() == Value::Kind::Struct);

    for (const char* bad : {"missing", "position.w", "inventory[4]", "inventory[x]", "inventory[", "position.",
                            ".magic", "magic.x", "position[0]", "inventory[1].x", ""}) {
        if (value->findPath(bad) != nullptr) {
            ctx.fail(std::string("findPath(\"") + bad + "\") should be null");
        }
    }

    auto raw = StructLayout::create("Raw", 4, 1, {bytesField("payload", 0, 4)});
    REQUIRE_OK(ctx, raw);
    const std::vector<std::uint8_t> payload = {0xDE, 0xAD, 0xBE, 0xEF};
    auto rawValue = interpretStruct(raw.value(), payload);
    REQUIRE_OK(ctx, rawValue);
    CHECK(ctx, *rawValue->find("payload")->asBytes() == payload);
    CHECK(ctx, toString(*rawValue->find("payload")) == "<DEADBEEF>");
}

void testRawAndInterpretedStaySeparate(TestContext& ctx, const TestEnvironment&) {
    auto layout = playerLayout();
    REQUIRE_OK(ctx, layout);
    std::vector<std::uint8_t> raw = ts::playerBytes(ts::makePlayer(1));
    const std::vector<std::uint8_t> original = raw;

    auto value = interpretStruct(layout.value(), raw);
    REQUIRE_OK(ctx, value);
    CHECK(ctx, raw == original); // Interpretation never modifies the raw bytes.

    // Interpreted values are copies: changing or freeing the raw buffer afterwards has no effect.
    std::fill(raw.begin(), raw.end(), std::uint8_t{0xFF});
    raw.clear();
    raw.shrink_to_fit();
    checkPlayer(ctx, value.value(), 1);

    // Interpretation errors use codes that a memory read never produces, so the
    // failing stage is identifiable from the code alone.
    std::vector<std::uint8_t> bad = original;
    bad[offsetof(ts::PlayerRecord, active)] = 9;
    auto malformed = interpretStruct(layout.value(), bad);
    REQUIRE_ERROR(ctx, malformed, ErrorCode::MalformedData);
    auto truncated = interpretStruct(layout.value(), ByteView{original.data(), 10});
    REQUIRE_ERROR(ctx, truncated, ErrorCode::OutOfBounds);
    for (ErrorCode code : {malformed.error().code, truncated.error().code}) {
        const bool acquisitionCode = code == ErrorCode::MemoryInaccessible || code == ErrorCode::PartialRead ||
                                     code == ErrorCode::ValidationFailed || code == ErrorCode::AccessDenied ||
                                     code == ErrorCode::ProcessTerminated;
        CHECK(ctx, !acquisitionCode);
    }
}

void testRepeatedInterpretationDeterministic(TestContext& ctx, const TestEnvironment&) {
    auto layout = playerLayout();
    REQUIRE_OK(ctx, layout);
    const std::vector<std::uint8_t> bytes = ts::playerArrayBytes(16);
    auto first = interpretArray(layout.value(), bytes, 16);
    REQUIRE_OK(ctx, first);
    std::string reference;
    for (const StructValue& element : first.value()) {
        reference += toString(element);
    }
    for (int iteration = 0; iteration < 200; ++iteration) {
        auto again = interpretArray(layout.value(), bytes, 16);
        REQUIRE_OK(ctx, again);
        std::string text;
        for (const StructValue& element : again.value()) {
            text += toString(element);
        }
        if (text != reference) {
            ctx.fail("iteration " + std::to_string(iteration) + " differs");
            return;
        }
    }
}

void testValueEquality(TestContext& ctx, const TestEnvironment&) {
    auto layout = playerLayout();
    REQUIRE_OK(ctx, layout);
    auto first = interpretStruct(layout.value(), ts::playerBytes(ts::makePlayer(3)));
    auto same = interpretStruct(layout.value(), ts::playerBytes(ts::makePlayer(3)));
    auto other = interpretStruct(layout.value(), ts::playerBytes(ts::makePlayer(4)));
    REQUIRE_OK(ctx, first);
    REQUIRE_OK(ctx, same);
    REQUIRE_OK(ctx, other);
    CHECK(ctx, first.value() == same.value());  // Separate interpretations of equal bytes.
    CHECK(ctx, first.value() != other.value());

    // One nested float differs: not equal.
    std::vector<std::uint8_t> nested = ts::playerBytes(ts::makePlayer(3));
    const float moved = 99.0f;
    std::memcpy(nested.data() + offsetof(ts::PlayerRecord, position) + 8, &moved, sizeof(moved));
    auto changed = interpretStruct(layout.value(), nested);
    REQUIRE_OK(ctx, changed);
    CHECK(ctx, first.value() != changed.value());
    // Padding is not part of the value: different padding, equal values.
    auto padded = interpretStruct(layout.value(), ts::playerBytes(ts::makePlayer(3), 0xCC));
    REQUIRE_OK(ctx, padded);
    CHECK(ctx, first.value() == padded.value());

    CHECK(ctx, Value::fromSigned(1) != Value::fromUnsigned(1)); // Kinds differ: no conversions.
    CHECK(ctx, Value::fromFloat(0.0) == Value::fromFloat(-0.0));
    const double nan = std::numeric_limits<double>::quiet_NaN();
    CHECK(ctx, Value::fromFloat(nan) != Value::fromFloat(nan)); // NaN always counts as changed.
    CHECK(ctx, Value::fromArray({Value::fromSigned(1)}) != Value::fromArray({Value::fromSigned(1), Value::fromSigned(2)}));
    CHECK(ctx, Value::fromBytes({1, 2}) == Value::fromBytes({1, 2}));
    CHECK(ctx, Value::fromString("a") != Value::fromString("b"));
    StructValue renamed = first.value();
    renamed.layoutName = "Other";
    CHECK(ctx, renamed != first.value());
}

const TestCase kTests[] = {
    {"Primitive.LittleEndian", testPrimitiveLittleEndian},
    {"Primitive.BigEndian", testPrimitiveBigEndian},
    {"Primitive.Bounds", testPrimitiveBounds},
    {"Primitive.Arrays", testPrimitiveArrays},
    {"Layout.PlayerRecordAndPadding", testLayoutPlayerRecord},
    {"Layout.Rejections", testLayoutRejections},
    {"Layout.PackedAlignmentPolicy", testLayoutPackedAlignmentPolicy},
    {"Struct.PlayerRecord", testInterpretPlayerRecord},
    {"Struct.ByteOrder", testInterpretBigEndian},
    {"Struct.Arrays", testInterpretArrays},
    {"Struct.Bounds", testStructBounds},
    {"Malformed.FieldsAndPadding", testMalformedData},
    {"Malformed.SourceAddress", testMalformedSourceAddress},
    {"Value.Accessors", testValueAccessors},
    {"Separation.RawAndInterpreted", testRawAndInterpretedStaySeparate},
    {"Reliability.RepeatedInterpretation", testRepeatedInterpretationDeterministic},
    {"Value.Equality", testValueEquality},
};

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    return runTests("DAI Module D (Data Interpretation) tests", std::begin(kTests), std::end(kTests), argc, argv);
}
