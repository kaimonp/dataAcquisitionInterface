// TestStructures.h - Documented test structures with known layouts and values.
//
// Each structure's offsets, size and alignment are pinned by static_assert, so
// the C++ compiler itself confirms the layout descriptions that the Module D
// tests build. Builders produce deterministic instances; byte images are made
// with all padding explicitly zeroed (or filled, where a test needs that).
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace dai::testing::structures {

// ------------------------------------------------------------------ Vec3 (12 bytes, align 4)

struct Vec3 {
    float x;
    float y;
    float z;
};
static_assert(sizeof(Vec3) == 12 && alignof(Vec3) == 4);
static_assert(offsetof(Vec3, x) == 0 && offsetof(Vec3, y) == 4 && offsetof(Vec3, z) == 8);

// ------------------------------------------------------------------ PlayerRecord (80 bytes, align 8)
//
// offset size field
//      0    4 magic       uint32, always kPlayerMagic
//      4    2 version     uint16, 1..3
//      6    1 flags       uint8
//      7    1 active      bool (0 or 1)
//      8    8 score       int64
//     16   12 position    Vec3
//     28    4 (padding)
//     32    8 health      double, 0..100, finite
//     40   16 inventory   int32[4]
//     56   16 name        char[16], NUL-terminated printable ASCII
//     72    1 state       uint8, one of PlayerState
//     73    7 (tail padding)

inline constexpr std::uint32_t kPlayerMagic = 0x44414931; // "1IAD" in memory
enum class PlayerState : std::uint8_t { Idle = 0, Moving = 1, Dead = 2 };

struct PlayerRecord {
    std::uint32_t magic;
    std::uint16_t version;
    std::uint8_t flags;
    bool active;
    std::int64_t score;
    Vec3 position;
    double health;
    std::int32_t inventory[4];
    char name[16];
    PlayerState state;
};
static_assert(sizeof(PlayerRecord) == 80 && alignof(PlayerRecord) == 8);
static_assert(offsetof(PlayerRecord, magic) == 0);
static_assert(offsetof(PlayerRecord, version) == 4);
static_assert(offsetof(PlayerRecord, flags) == 6);
static_assert(offsetof(PlayerRecord, active) == 7);
static_assert(offsetof(PlayerRecord, score) == 8);
static_assert(offsetof(PlayerRecord, position) == 16);
static_assert(offsetof(PlayerRecord, health) == 32);
static_assert(offsetof(PlayerRecord, inventory) == 40);
static_assert(offsetof(PlayerRecord, name) == 56);
static_assert(offsetof(PlayerRecord, state) == 72);

inline constexpr std::size_t kPlayerPaddingOffset = 28; // 4 bytes between position and health
inline constexpr std::size_t kPlayerTailPaddingOffset = 73; // 7 bytes after state

// Deterministic instance number `index` (0-based).
inline PlayerRecord makePlayer(int index) {
    PlayerRecord record;
    std::memset(&record, 0, sizeof(record)); // Zero padding.
    record.magic = kPlayerMagic;
    record.version = static_cast<std::uint16_t>(1 + index % 3);
    record.flags = static_cast<std::uint8_t>(0x10 + index);
    record.active = index % 2 == 0;
    record.score = -1000000000000LL + index * 123456789LL;
    record.position = Vec3{1.5f + static_cast<float>(index), -2.25f * static_cast<float>(index + 1), 1024.0f};
    record.health = 100.0 - 6.25 * (index % 16); // Always inside the documented 0..100 range.
    for (int i = 0; i < 4; ++i) {
        record.inventory[i] = (index + 1) * 100 + i;
    }
    const std::string name = "player-" + std::to_string(index);
    std::memcpy(record.name, name.c_str(), name.size() + 1);
    record.state = static_cast<PlayerState>(index % 3);
    return record;
}

// ------------------------------------------------------------------ WireHeader (15 bytes, packed, big-endian)
//
// offset size field
//      0    2 type     uint16, one of 1, 2, 7
//      2    4 length   uint32, <= 65535
//      6    1 ttl      uint8
//      7    8 id       uint64
// Stored in network (big-endian) byte order with no padding (#pragma pack(1)).

#pragma pack(push, 1)
struct WireHeader {
    std::uint16_t type;
    std::uint32_t length;
    std::uint8_t ttl;
    std::uint64_t id;
};
#pragma pack(pop)
static_assert(sizeof(WireHeader) == 15 && alignof(WireHeader) == 1);
static_assert(offsetof(WireHeader, length) == 2 && offsetof(WireHeader, ttl) == 6 && offsetof(WireHeader, id) == 7);

inline constexpr std::uint16_t kWireType = 7;
inline constexpr std::uint32_t kWireLength = 0x00001234;
inline constexpr std::uint8_t kWireTtl = 64;
inline constexpr std::uint64_t kWireId = 0x0102030405060708ull;

// Big-endian byte image of the documented WireHeader values.
inline std::vector<std::uint8_t> wireHeaderBytes() {
    return {0x00, 0x07,                                     // type
            0x00, 0x00, 0x12, 0x34,                         // length
            0x40,                                           // ttl
            0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08}; // id
}

// ------------------------------------------------------------------ Telemetry (40 bytes, align 8)
//
// A record the target rewrites while it runs ("live" commands). The writer
// follows a sequence-lock protocol, so a reader can tell a consistent snapshot
// from a torn one (read while an update was in progress):
//   1. sequence    = odd value (update in progress)
//   2. tick, value, checksum written
//   3. sequenceEnd = sequence + 1
//   4. sequence    = sequence + 1 (even: stable)
// A snapshot is consistent when sequence is even, sequence == sequenceEnd,
// value == telemetryValue(tick) and checksum == telemetryChecksum(tick, value).
//
// offset size field
//      0    8 sequence     uint64
//      8    8 tick         uint64, number of updates so far
//     16    8 value        double, tick * 0.25
//     24    8 checksum     uint64
//     32    8 sequenceEnd  uint64

struct Telemetry {
    std::uint64_t sequence;
    std::uint64_t tick;
    double value;
    std::uint64_t checksum;
    std::uint64_t sequenceEnd;
};
static_assert(sizeof(Telemetry) == 40 && alignof(Telemetry) == 8);
static_assert(offsetof(Telemetry, tick) == 8 && offsetof(Telemetry, value) == 16 &&
              offsetof(Telemetry, checksum) == 24 && offsetof(Telemetry, sequenceEnd) == 32);

inline double telemetryValue(std::uint64_t tick) {
    return static_cast<double>(tick) * 0.25;
}

inline std::uint64_t telemetryChecksum(std::uint64_t tick, double value) {
    std::uint64_t valueBits = 0;
    std::memcpy(&valueBits, &value, sizeof(valueBits));
    return (tick * 0x9E3779B97F4A7C15ull) ^ valueBits ^ 0xA5A5A5A5A5A5A5A5ull;
}

inline bool isConsistent(const Telemetry& snapshot) {
    return snapshot.sequence % 2 == 0 && snapshot.sequence == snapshot.sequenceEnd &&
           snapshot.value == telemetryValue(snapshot.tick) &&
           snapshot.checksum == telemetryChecksum(snapshot.tick, snapshot.value);
}

inline Telemetry initialTelemetry() {
    Telemetry telemetry{};
    telemetry.checksum = telemetryChecksum(0, 0.0);
    return telemetry;
}

// ------------------------------------------------------------------ byte images

// Field-by-field image of a PlayerRecord. Copying the whole object would also
// copy its padding, whose contents C++ does not guarantee after a copy; here
// padding is exactly `paddingFill`.
inline void writePlayer(std::uint8_t* destination, const PlayerRecord& record, std::uint8_t paddingFill = 0) {
    std::memset(destination, paddingFill, sizeof(PlayerRecord));
    std::memcpy(destination + offsetof(PlayerRecord, magic), &record.magic, sizeof(record.magic));
    std::memcpy(destination + offsetof(PlayerRecord, version), &record.version, sizeof(record.version));
    std::memcpy(destination + offsetof(PlayerRecord, flags), &record.flags, sizeof(record.flags));
    std::memcpy(destination + offsetof(PlayerRecord, active), &record.active, sizeof(record.active));
    std::memcpy(destination + offsetof(PlayerRecord, score), &record.score, sizeof(record.score));
    std::memcpy(destination + offsetof(PlayerRecord, position), &record.position, sizeof(record.position));
    std::memcpy(destination + offsetof(PlayerRecord, health), &record.health, sizeof(record.health));
    std::memcpy(destination + offsetof(PlayerRecord, inventory), record.inventory, sizeof(record.inventory));
    std::memcpy(destination + offsetof(PlayerRecord, name), record.name, sizeof(record.name));
    std::memcpy(destination + offsetof(PlayerRecord, state), &record.state, sizeof(record.state));
}

inline std::vector<std::uint8_t> playerBytes(const PlayerRecord& record, std::uint8_t paddingFill = 0) {
    std::vector<std::uint8_t> bytes(sizeof(PlayerRecord));
    writePlayer(bytes.data(), record, paddingFill);
    return bytes;
}

// `count` players (makePlayer(0..count-1)) placed `stride` bytes apart; bytes
// between elements are `gapFill`.
inline std::vector<std::uint8_t> playerArrayBytes(int count, std::size_t stride = sizeof(PlayerRecord),
                                                  std::uint8_t gapFill = 0) {
    std::vector<std::uint8_t> bytes((static_cast<std::size_t>(count) - 1) * stride + sizeof(PlayerRecord), gapFill);
    for (int i = 0; i < count; ++i) {
        writePlayer(bytes.data() + static_cast<std::size_t>(i) * stride, makePlayer(i));
    }
    return bytes;
}

} // namespace dai::testing::structures
