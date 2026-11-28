// TestLayouts.h - Module D layouts for the documented structures in
// TestStructures.h. Shared by the Module D unit tests and the pipeline
// integration tests so both interpret the same descriptions.
//
// Requires dai_interpretation; include only from targets that link it.
#pragma once

#include "dai/interpretation/StructLayout.h"
#include "dai/testing/TestStructures.h"

#include <cstddef>
#include <memory>
#include <vector>

namespace dai::testing::layouts {

namespace di = dai::interpretation;
namespace ts = dai::testing::structures;

inline std::shared_ptr<const di::StructLayout> vec3(di::LayoutOptions options = {}) {
    auto layout = di::StructLayout::create("Vec3", 12, 4,
                                           {di::scalarField("x", di::PrimitiveType::Float32, 0).finite(),
                                            di::scalarField("y", di::PrimitiveType::Float32, 4).finite(),
                                            di::scalarField("z", di::PrimitiveType::Float32, 8).finite()},
                                           options);
    return layout ? std::make_shared<const di::StructLayout>(std::move(layout).value()) : nullptr;
}

inline std::vector<di::FieldDescriptor> playerFields() {
    using di::PrimitiveType;
    return {
        di::scalarField("magic", PrimitiveType::UInt32, offsetof(ts::PlayerRecord, magic)).oneOf({ts::kPlayerMagic}),
        di::scalarField("version", PrimitiveType::UInt16, offsetof(ts::PlayerRecord, version)).range(1, 3),
        di::scalarField("flags", PrimitiveType::UInt8, offsetof(ts::PlayerRecord, flags)),
        di::scalarField("active", PrimitiveType::Bool8, offsetof(ts::PlayerRecord, active)),
        di::scalarField("score", PrimitiveType::Int64, offsetof(ts::PlayerRecord, score)),
        di::structField("position", vec3(), offsetof(ts::PlayerRecord, position)),
        di::scalarField("health", PrimitiveType::Float64, offsetof(ts::PlayerRecord, health)).range(0, 100).finite(),
        di::arrayField("inventory", PrimitiveType::Int32, offsetof(ts::PlayerRecord, inventory), 4).range(0, 100000),
        di::stringField("name", offsetof(ts::PlayerRecord, name), 16),
        di::scalarField("state", PrimitiveType::UInt8, offsetof(ts::PlayerRecord, state)).oneOf({0, 1, 2}),
    };
}

inline Result<di::StructLayout> player(di::LayoutOptions options = {}) {
    return di::StructLayout::create("PlayerRecord", sizeof(ts::PlayerRecord), alignof(ts::PlayerRecord),
                                    playerFields(), options);
}

inline di::LayoutOptions bigEndianPacked() {
    di::LayoutOptions options;
    options.byteOrder = di::ByteOrder::Big;
    options.alignment = di::AlignmentPolicy::AllowUnaligned;
    return options;
}

inline Result<di::StructLayout> wireHeader(di::LayoutOptions options = bigEndianPacked()) {
    using di::PrimitiveType;
    return di::StructLayout::create("WireHeader", sizeof(ts::WireHeader), 1,
                                    {di::scalarField("type", PrimitiveType::UInt16, 0).oneOf({1, 2, 7}),
                                     di::scalarField("length", PrimitiveType::UInt32, 2).range(0, 65535),
                                     di::scalarField("ttl", PrimitiveType::UInt8, 6),
                                     di::scalarField("id", PrimitiveType::UInt64, 7)},
                                    options);
}

// Telemetry fields. Consistency (sequence lock + checksum) is a cross-field
// rule, checked by the caller with structures::isConsistent semantics.
inline Result<di::StructLayout> telemetry() {
    using di::PrimitiveType;
    return di::StructLayout::create("Telemetry", sizeof(ts::Telemetry), alignof(ts::Telemetry),
                                    {di::scalarField("sequence", PrimitiveType::UInt64, offsetof(ts::Telemetry, sequence)),
                                     di::scalarField("tick", PrimitiveType::UInt64, offsetof(ts::Telemetry, tick)),
                                     di::scalarField("value", PrimitiveType::Float64, offsetof(ts::Telemetry, value)).finite(),
                                     di::scalarField("checksum", PrimitiveType::UInt64, offsetof(ts::Telemetry, checksum)),
                                     di::scalarField("sequenceEnd", PrimitiveType::UInt64, offsetof(ts::Telemetry, sequenceEnd))});
}

} // namespace dai::testing::layouts
