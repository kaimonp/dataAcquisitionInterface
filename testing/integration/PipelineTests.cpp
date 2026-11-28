// PipelineTests.cpp - End-to-end tests: Modules A -> B -> C -> D -> E -> F against a live TestTarget.
//
// The module tests validate each stage on its own; this suite validates the
// complete acquisition-to-interpretation pipeline on a real process:
//   A  find and connect to the target (ProcessAccess::Inspect)
//   B  locate and classify the memory region
//   C  read the raw bytes
//   D  interpret them with the documented layouts
//   E  run the acquisition on a schedule (worker threads, intervals, exclusion)
//   F  publish immutable snapshots to concurrent consumers
// Raw bytes are kept and checked separately from interpreted values, and every
// failure is attributed to the stage that produced it.
//
// Modules stay independent libraries; only this test executable links them all.
//
// Usage: PipelineTests.exe [--target <TestTarget.exe>] [--filter <substring>]

#include "dai/acquisition/MemoryReader.h"
#include "dai/interpretation/Interpreter.h"
#include "dai/memory/RegionInspector.h"
#include "dai/process/ProcessConnection.h"
#include "dai/process/ProcessEnumerator.h"
#include "dai/scheduling/ExclusionGroup.h"
#include "dai/scheduling/PeriodicTask.h"
#include "dai/testing/TestHarness.h"
#include "dai/testing/TestLayouts.h"
#include "dai/testing/TestStructures.h"
#include "dai/testing/TestTargetLayout.h"
#include "dai/transport/SnapshotChannel.h"

#include <windows.h>

#include <chrono>
#include <cstdint>
#include <cstring>
#include <atomic>
#include <iterator>
#include <thread>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

using namespace dai;
using namespace dai::testing;
namespace dp = dai::process;
namespace dm = dai::memory;
namespace da = dai::acquisition;
namespace di = dai::interpretation;
namespace de = dai::scheduling;
namespace df = dai::transport;
namespace ts = dai::testing::structures;

namespace {

// ---------------------------------------------------------------- pipeline helper

enum class Stage { None, Read, Interpret };

const char* toString(Stage stage) {
    switch (stage) {
    case Stage::None: return "none";
    case Stage::Read: return "read";
    case Stage::Interpret: return "interpret";
    }
    return "?";
}

// Raw acquisition result and interpreted values, kept side by side.
struct PipelineResult {
    std::vector<std::uint8_t> raw;             // Exactly what Module C returned (empty if the read failed).
    std::vector<di::StructValue> values;       // Module D output (empty if anything failed).
    Stage failedStage = Stage::None;
    std::optional<Error> error;

    bool ok() const { return failedStage == Stage::None; }
    std::string describe() const {
        return ok() ? "ok" : std::string(toString(failedStage)) + " stage: " + error->describe();
    }
};

PipelineResult acquire(da::MemoryReader& reader, const di::StructLayout& layout, std::uint64_t address,
                       std::size_t count, std::size_t stride) {
    PipelineResult result;
    auto raw = reader.readBytes(address, (count - 1) * stride + layout.size());
    if (!raw) {
        result.failedStage = Stage::Read;
        result.error = raw.error();
        return result;
    }
    result.raw = std::move(raw).value();
    auto values = di::interpretArray(layout, result.raw, count, stride, di::InterpretOptions{address});
    if (!values) {
        result.failedStage = Stage::Interpret;
        result.error = values.error();
        return result;
    }
    result.values = std::move(values).value();
    return result;
}

void checkPlayer(TestContext& ctx, const di::StructValue& value, int index) {
    const ts::PlayerRecord expected = ts::makePlayer(index);
    const auto u = [&](const char* path) { const di::Value* v = value.findPath(path); return v ? v->asUnsigned() : std::nullopt; };
    const auto s = [&](const char* path) { const di::Value* v = value.findPath(path); return v ? v->asSigned() : std::nullopt; };
    const auto f = [&](const char* path) { const di::Value* v = value.findPath(path); return v ? v->asFloat() : std::nullopt; };
    const di::Value* name = value.findPath("name");
    const bool ok = u("magic") == expected.magic && u("version") == expected.version && u("flags") == expected.flags &&
                    value.findPath("active")->asBool() == expected.active && s("score") == expected.score &&
                    f("position.x") == static_cast<double>(expected.position.x) &&
                    f("position.y") == static_cast<double>(expected.position.y) &&
                    f("position.z") == static_cast<double>(expected.position.z) && f("health") == expected.health &&
                    s("inventory[0]") == expected.inventory[0] && s("inventory[3]") == expected.inventory[3] &&
                    name && name->asString() && *name->asString() == expected.name &&
                    u("state") == static_cast<std::uint64_t>(expected.state);
    if (!ok) {
        ctx.fail("player " + std::to_string(index) + " mismatch: " + di::toString(value));
    }
}

// Starts a target and connects to it through Module A (the pipeline's real entry point).
#define START_PIPELINE(ctx, env, session, connection)                                          \
    REQUIRE(ctx, (env).targetAvailable);                                                       \
    std::string launchError_;                                                                  \
    auto session = TargetSession::launch((env).targetPath, launchError_);                      \
    if (!session) {                                                                            \
        (ctx).fail("could not start TestTarget: " + launchError_);                             \
        return;                                                                                \
    }                                                                                          \
    dp::ProcessConnection connection{dp::ProcessConnectionConfig{dp::ProcessAccess::Inspect, true}}; \
    {                                                                                          \
        auto connected_ = connection.connect(session->pid());                                  \
        REQUIRE_OK(ctx, connected_);                                                           \
    }

// ---------------------------------------------------------------- tests

void testDiscoverConnectInspect(TestContext& ctx, const TestEnvironment& env) {
    START_PIPELINE(ctx, env, session, connection);

    // A: discovery by name finds this exact target.
    auto matches = dp::findProcessesByName(L"TestTarget.exe");
    REQUIRE_OK(ctx, matches);
    bool found = false;
    for (const dp::ProcessEntry& entry : matches.value()) {
        found = found || entry.pid == session->pid();
    }
    CHECK(ctx, found);
    REQUIRE(ctx, connection.metadata().has_value());
    CHECK(ctx, connection.metadata()->architecture == dp::ProcessArchitecture::X64);

    // B: the documented structures sit in a committed, readable private region.
    const TargetStruct players = session->structure("PlayerRecord");
    auto region = dm::queryRegion(connection.nativeHandle(), players.address);
    REQUIRE_OK(ctx, region);
    CHECK(ctx, region->isReadable());
    CHECK(ctx, region->allocationBase == session->block("structs").base);
    CHECK(ctx, region->type == dm::RegionType::Private);
    CHECK(ctx, region->contains(players.address + players.count * players.stride - 1));

    auto live = dm::enumerateAllocation(connection.nativeHandle(), session->structure("Telemetry").address);
    REQUIRE_OK(ctx, live);
    CHECK(ctx, live->size() == 1u && live->front().isReadable());
}

void testPlayersEndToEnd(TestContext& ctx, const TestEnvironment& env) {
    START_PIPELINE(ctx, env, session, connection);
    auto layout = layouts::player();
    REQUIRE_OK(ctx, layout);
    const TargetStruct players = session->structure("PlayerRecord");

    da::MemoryReader reader{connection.nativeHandle()};
    const PipelineResult result = acquire(reader, layout.value(), players.address, players.count, players.stride);
    if (!result.ok()) {
        ctx.fail(result.describe());
        return;
    }
    // Acquisition verified on its own: raw bytes equal the documented image.
    CHECK(ctx, result.raw == ts::playerArrayBytes(static_cast<int>(players.count)));
    // Interpretation verified on its own: every field of every record.
    REQUIRE(ctx, result.values.size() == players.count);
    for (std::uint32_t i = 0; i < players.count; ++i) {
        checkPlayer(ctx, result.values[i], static_cast<int>(i));
    }
    ctx.note(di::toString(result.values[7]));
}

void testWireHeaderEndToEnd(TestContext& ctx, const TestEnvironment& env) {
    START_PIPELINE(ctx, env, session, connection);
    auto layout = layouts::wireHeader();
    REQUIRE_OK(ctx, layout);
    const TargetStruct wire = session->structure("WireHeader");

    da::MemoryReader reader{connection.nativeHandle()};
    const PipelineResult result = acquire(reader, layout.value(), wire.address, 1, wire.stride);
    if (!result.ok()) {
        ctx.fail(result.describe());
        return;
    }
    CHECK(ctx, result.raw == ts::wireHeaderBytes());
    const di::StructValue& header = result.values.front();
    CHECK(ctx, header.find("type")->asUnsigned() == ts::kWireType);
    CHECK(ctx, header.find("length")->asUnsigned() == ts::kWireLength);
    CHECK(ctx, header.find("ttl")->asUnsigned() == ts::kWireTtl);
    CHECK(ctx, header.find("id")->asUnsigned() == ts::kWireId);
}

void testStageAttribution(TestContext& ctx, const TestEnvironment& env) {
    START_PIPELINE(ctx, env, session, connection);
    auto layout = layouts::player();
    REQUIRE_OK(ctx, layout);
    const TargetStruct players = session->structure("PlayerRecord");
    const std::uint64_t page = session->pageSize();
    da::MemoryReader reader{connection.nativeHandle()};

    // 1. Read stage: a record straddling the end of the "structs" page.
    const std::uint64_t straddling = session->block("structs").base + page - 40;
    const PipelineResult readFailure = acquire(reader, layout.value(), straddling, 1, 80);
    CHECK(ctx, readFailure.failedStage == Stage::Read);
    CHECK(ctx, readFailure.error && readFailure.error->code == ErrorCode::PartialRead);
    CHECK(ctx, readFailure.raw.empty() && readFailure.values.empty()); // Interpretation never attempted.
    auto nextPage = dm::queryRegion(connection.nativeHandle(), straddling + 40);
    REQUIRE_OK(ctx, nextPage);
    CHECK(ctx, nextPage->state == dm::RegionState::Free); // B explains why C failed.
    ctx.note("read-stage failure: " + readFailure.describe());

    // 2. Interpret stage: the target corrupts player 3's bool; the read succeeds.
    const std::uint64_t activeOffset = 3 * sizeof(ts::PlayerRecord) + offsetof(ts::PlayerRecord, active);
    TARGET_COMMAND(ctx, session, "write structs " + std::to_string(activeOffset) + " 05", corrupted);
    const PipelineResult interpretFailure =
        acquire(reader, layout.value(), players.address, players.count, players.stride);
    CHECK(ctx, interpretFailure.failedStage == Stage::Interpret);
    REQUIRE(ctx, interpretFailure.error.has_value());
    CHECK(ctx, interpretFailure.error->code == ErrorCode::MalformedData);
    CHECK(ctx, interpretFailure.error->context.find("PlayerRecord[3].active") != std::string::npos);
    REQUIRE(ctx, interpretFailure.raw.size() == players.count * players.stride);
    CHECK(ctx, interpretFailure.raw[activeOffset] == 0x05); // The raw bytes show exactly what was read.
    ctx.note("interpret-stage failure: " + interpretFailure.describe());

    // 3. Interpret stage: a wrong (misaligned) address reads fine but is caught by Module D.
    TARGET_COMMAND(ctx, session, "write structs " + std::to_string(activeOffset) + " 01", restored);
    const PipelineResult misaligned = acquire(reader, layout.value(), players.address + 4, 1, 80);
    CHECK(ctx, misaligned.failedStage == Stage::Interpret);
    CHECK(ctx, misaligned.error && misaligned.error->code == ErrorCode::MalformedData);
    CHECK(ctx, !misaligned.raw.empty());

    // And the pipeline is healthy again.
    const PipelineResult healthy = acquire(reader, layout.value(), players.address, players.count, players.stride);
    CHECK(ctx, healthy.ok());
}

void testProtectionChangeAcrossModules(TestContext& ctx, const TestEnvironment& env) {
    START_PIPELINE(ctx, env, session, connection);
    auto layout = layouts::player();
    REQUIRE_OK(ctx, layout);
    const TargetStruct players = session->structure("PlayerRecord");
    da::MemoryReader reader{connection.nativeHandle()};

    TARGET_COMMAND(ctx, session, "protect structs 0 1 1", toNoAccess);
    auto region = dm::queryRegion(connection.nativeHandle(), players.address);
    REQUIRE_OK(ctx, region);
    CHECK(ctx, region->accessibility() == dm::RegionAccessibility::Inaccessible);
    const PipelineResult blocked = acquire(reader, layout.value(), players.address, players.count, players.stride);
    CHECK(ctx, blocked.failedStage == Stage::Read);
    CHECK(ctx, blocked.error && blocked.error->code == ErrorCode::MemoryInaccessible);

    TARGET_COMMAND(ctx, session, "protect structs 0 1 4", toReadWrite);
    auto restored = dm::queryRegion(connection.nativeHandle(), players.address);
    REQUIRE_OK(ctx, restored);
    CHECK(ctx, restored->isReadable());
    const PipelineResult after = acquire(reader, layout.value(), players.address, players.count, players.stride);
    CHECK(ctx, after.ok());
    if (after.ok()) {
        checkPlayer(ctx, after.values[5], 5);
    }
}

// Interprets one Telemetry snapshot and cross-checks the raw and interpreted views.
struct TelemetrySample {
    bool consistent = false;
    std::uint64_t tick = 0;
};

std::optional<TelemetrySample> sampleTelemetry(TestContext& ctx, da::MemoryReader& reader,
                                               const di::StructLayout& layout, std::uint64_t address) {
    const PipelineResult result = acquire(reader, layout, address, 1, sizeof(ts::Telemetry));
    if (!result.ok()) {
        ctx.fail("telemetry: " + result.describe());
        return std::nullopt;
    }
    ts::Telemetry raw{};
    std::memcpy(&raw, result.raw.data(), sizeof(raw));
    const di::StructValue& value = result.values.front();
    const bool fieldsAgree = value.find("tick")->asUnsigned() == raw.tick &&
                             value.find("sequence")->asUnsigned() == raw.sequence &&
                             value.find("value")->asFloat() == raw.value &&
                             value.find("checksum")->asUnsigned() == raw.checksum;
    if (!fieldsAgree) {
        ctx.fail("interpreted telemetry disagrees with its raw bytes: " + di::toString(value));
        return std::nullopt;
    }
    return TelemetrySample{ts::isConsistent(raw), raw.tick};
}

void testLiveTelemetryDeterministic(TestContext& ctx, const TestEnvironment& env) {
    START_PIPELINE(ctx, env, session, connection);
    auto layout = layouts::telemetry();
    REQUIRE_OK(ctx, layout);
    const std::uint64_t address = session->structure("Telemetry").address;
    da::MemoryReader reader{connection.nativeHandle()};

    for (std::uint64_t expected : {0ull, 42ull, 43ull, 1043ull}) {
        if (expected != 0) {
            auto current = sampleTelemetry(ctx, reader, layout.value(), address);
            REQUIRE(ctx, current.has_value());
            TARGET_COMMAND(ctx, session, "live step " + std::to_string(expected - current->tick), stepped);
        }
        auto sample = sampleTelemetry(ctx, reader, layout.value(), address);
        REQUIRE(ctx, sample.has_value());
        CHECK(ctx, sample->consistent);
        CHECK(ctx, sample->tick == expected);
    }
}

void testLiveTelemetryUnderUpdates(TestContext& ctx, const TestEnvironment& env) {
    START_PIPELINE(ctx, env, session, connection);
    auto layout = layouts::telemetry();
    REQUIRE_OK(ctx, layout);
    const std::uint64_t address = session->structure("Telemetry").address;
    da::MemoryReader reader{connection.nativeHandle()};

    TARGET_COMMAND(ctx, session, "live start 1", started);
    int consistent = 0;
    int torn = 0;
    int regressions = 0;
    std::uint64_t lastTick = 0;
    for (int i = 0; i < 500; ++i) {
        auto sample = sampleTelemetry(ctx, reader, layout.value(), address);
        REQUIRE(ctx, sample.has_value());
        if (sample->consistent) {
            ++consistent;
            regressions += sample->tick < lastTick ? 1 : 0;
            lastTick = sample->tick;
        } else {
            ++torn;
        }
        if (i % 50 == 0) {
            ::Sleep(2);
        }
    }
    TARGET_COMMAND(ctx, session, "live stop", stopped);
    const std::uint64_t finalTick = std::stoull(stopped.substr(stopped.find("tick=") + 5));
    ctx.note(std::to_string(consistent) + " consistent, " + std::to_string(torn) +
             " torn (detected) acquisitions; final tick " + std::to_string(finalTick));

    CHECK(ctx, consistent > 0);
    CHECK(ctx, regressions == 0);
    CHECK(ctx, lastTick > 0u);
    CHECK(ctx, lastTick <= finalTick);
    auto frozen = sampleTelemetry(ctx, reader, layout.value(), address);
    REQUIRE(ctx, frozen.has_value());
    CHECK(ctx, frozen->consistent && frozen->tick == finalTick);
}

void testTerminationAcrossModules(TestContext& ctx, const TestEnvironment& env) {
    START_PIPELINE(ctx, env, session, connection);
    auto layout = layouts::player();
    REQUIRE_OK(ctx, layout);
    const TargetStruct players = session->structure("PlayerRecord");
    da::MemoryReader reader{connection.nativeHandle()};
    REQUIRE(ctx, acquire(reader, layout.value(), players.address, 1, 80).ok());

    TARGET_COMMAND(ctx, session, "kill 3", killed);
    REQUIRE(ctx, session->waitForExit(5000));

    auto waited = connection.waitForExit(std::chrono::milliseconds(5000));
    REQUIRE_OK(ctx, waited);
    CHECK(ctx, connection.status().state == dp::ConnectionState::Terminated);
    CHECK(ctx, connection.status().exitCode == 3u);

    auto region = dm::queryRegion(connection.nativeHandle(), players.address);
    REQUIRE_ERROR(ctx, region, ErrorCode::ProcessTerminated);
    const PipelineResult afterExit = acquire(reader, layout.value(), players.address, 1, 80);
    CHECK(ctx, afterExit.failedStage == Stage::Read);
    CHECK(ctx, afterExit.error && afterExit.error->code == ErrorCode::ProcessTerminated);
}

void testRepeatedAcquisitionStable(TestContext& ctx, const TestEnvironment& env) {
    START_PIPELINE(ctx, env, session, connection);
    auto layout = layouts::player();
    REQUIRE_OK(ctx, layout);
    const TargetStruct players = session->structure("PlayerRecord");
    da::MemoryReader reader{connection.nativeHandle()};

    const PipelineResult reference = acquire(reader, layout.value(), players.address, players.count, players.stride);
    REQUIRE(ctx, reference.ok());
    std::string referenceText;
    for (const di::StructValue& value : reference.values) {
        referenceText += di::toString(value);
    }
    reader.resetStatistics();
    const DWORD handlesBefore = currentHandleCount();

    constexpr int kCycles = 200;
    int differences = 0;
    for (int i = 0; i < kCycles; ++i) {
        const PipelineResult result = acquire(reader, layout.value(), players.address, players.count, players.stride);
        std::string text;
        for (const di::StructValue& value : result.values) {
            text += di::toString(value);
        }
        differences += (result.ok() && result.raw == reference.raw && text == referenceText) ? 0 : 1;
    }
    CHECK(ctx, differences == 0);
    CHECK(ctx, reader.statistics().readsComplete == static_cast<std::uint64_t>(kCycles));
    CHECK(ctx, reader.statistics().readsFailed == 0u);
    CHECK(ctx, currentHandleCount() == handlesBefore);
    ctx.note(std::to_string(kCycles) + " end-to-end acquisitions of 8 records in " +
             std::to_string(reader.statistics().totalReadTime.count() / 1000) + " us of read time");
}

// ---------------------------------------------------------------- scheduled acquisition (Module E)

de::TaskConfig scheduled(const char* name, std::chrono::milliseconds interval) {
    de::TaskConfig config;
    config.name = name;
    config.interval = interval;
    config.highResolutionTimer = true;
    return config;
}

struct ScheduledSample {
    std::uint64_t sequence = 0;
    de::Clock::time_point start;
    bool consistent = false;
    std::uint64_t tick = 0;
};

void testScheduledTelemetryAcquisition(TestContext& ctx, const TestEnvironment& env) {
    START_PIPELINE(ctx, env, session, connection);
    auto layout = layouts::telemetry();
    REQUIRE_OK(ctx, layout);
    const std::uint64_t address = session->structure("Telemetry").address;
    TARGET_COMMAND(ctx, session, "live start 1", started);

    da::MemoryReader reader{connection.nativeHandle()}; // Used only by the task's worker thread.
    std::mutex samplesMutex;
    std::vector<ScheduledSample> samples;
    std::atomic<int> active{0};
    std::atomic<int> maxActive{0};

    de::PeriodicTask task{[&](const de::TaskContext& context) -> Result<void> {
        maxActive = std::max(maxActive.load(), ++active);
        const PipelineResult result = acquire(reader, layout.value(), address, 1, sizeof(ts::Telemetry));
        --active;
        if (!result.ok()) {
            return *result.error; // Reported to the scheduler with its stage-specific code.
        }
        ts::Telemetry raw{};
        std::memcpy(&raw, result.raw.data(), sizeof(raw));
        std::lock_guard<std::mutex> lock(samplesMutex);
        samples.push_back(ScheduledSample{context.sequence, context.startTime, ts::isConsistent(raw), raw.tick});
        return {};
    }};
    de::TaskConfig config = scheduled("telemetry", std::chrono::milliseconds(5));
    config.maxRuns = 60;
    REQUIRE_OK(ctx, task.configure(config));
    REQUIRE_OK(ctx, task.start());
    REQUIRE_OK(ctx, task.waitForRuns(60, std::chrono::milliseconds(5000)));
    TARGET_COMMAND(ctx, session, "live stop", stopped);

    const de::TaskStatus status = task.status();
    CHECK(ctx, status.state == de::TaskState::Completed);
    CHECK(ctx, status.successes == 60u && status.failures == 0u);
    CHECK(ctx, maxActive == 1);
    CHECK(ctx, reader.statistics().readsComplete == 60u);

    REQUIRE(ctx, samples.size() == 60u);
    int consistent = 0;
    int regressions = 0;
    std::uint64_t lastTick = 0;
    for (const ScheduledSample& sample : samples) {
        if (sample.consistent) {
            ++consistent;
            regressions += sample.tick < lastTick ? 1 : 0;
            lastTick = sample.tick;
        }
    }
    const double period = std::chrono::duration<double, std::milli>(samples.back().start - samples.front().start).count() / 59.0;
    ctx.note(std::to_string(consistent) + "/60 consistent samples, ticks " + std::to_string(samples.front().tick) +
             " -> " + std::to_string(lastTick) + ", mean period " + std::to_string(period) + " ms");
    CHECK(ctx, consistent >= 50);
    CHECK(ctx, regressions == 0);
    CHECK(ctx, lastTick > samples.front().tick); // The schedule observed the target advancing.
    CHECK(ctx, period > 5.0 - withinValue(1.0) && period < 5.0 + withinValue(1.5));
}

void testScheduledAcquisitionTargetExit(TestContext& ctx, const TestEnvironment& env) {
    START_PIPELINE(ctx, env, session, connection);
    const std::uint64_t values = session->block("values").base;
    da::MemoryReader reader{connection.nativeHandle()};

    de::PeriodicTask task{[&](const de::TaskContext&) -> Result<void> {
        auto value = reader.read<std::uint32_t>(values + layout::values::kU32Offset);
        if (!value) {
            return value.error();
        }
        return value.value() == layout::values::kU32 ? Result<void>{}
                                                     : Result<void>{makeError(ErrorCode::ValidationFailed, "wrong value")};
    }};
    REQUIRE_OK(ctx, task.configure(scheduled("values", std::chrono::milliseconds(5))));
    REQUIRE_OK(ctx, task.start());
    REQUIRE_OK(ctx, task.waitForRuns(10, std::chrono::milliseconds(5000)));
    CHECK(ctx, task.status().failures == 0u);

    TARGET_COMMAND(ctx, session, "kill 4", killed);
    REQUIRE(ctx, session->waitForExit(5000));
    const std::uint64_t runsAtExit = task.status().runs;
    REQUIRE_OK(ctx, task.waitForRuns(runsAtExit + 5, std::chrono::milliseconds(5000))); // The schedule keeps going.
    REQUIRE_OK(ctx, task.stop(std::chrono::milliseconds(1000)));

    const de::TaskStatus status = task.status();
    ctx.note(std::to_string(status.successes) + " successful runs, then " + std::to_string(status.failures) +
             " failed runs after the target was killed");
    CHECK(ctx, status.failures >= 5u);
    REQUIRE(ctx, status.lastError.has_value());
    CHECK(ctx, status.lastError->code == ErrorCode::ProcessTerminated);
    CHECK(ctx, status.state == de::TaskState::Stopped);

    // Module A agrees about why.
    REQUIRE_OK(ctx, connection.waitForExit(std::chrono::milliseconds(1000)));
    CHECK(ctx, connection.status().exitCode == 4u);
}

void testSharedReaderWithExclusion(TestContext& ctx, const TestEnvironment& env) {
    START_PIPELINE(ctx, env, session, connection);
    auto playerLayout = layouts::player();
    auto telemetryLayout = layouts::telemetry();
    REQUIRE_OK(ctx, playerLayout);
    REQUIRE_OK(ctx, telemetryLayout);
    const TargetStruct players = session->structure("PlayerRecord");
    const std::uint64_t telemetry = session->structure("Telemetry").address;
    TARGET_COMMAND(ctx, session, "live start 1", started);

    // One MemoryReader (not thread-safe) shared by two tasks on two worker
    // threads; the exclusion group serializes them.
    da::MemoryReader reader{connection.nativeHandle()};
    auto group = std::make_shared<de::ExclusionGroup>("shared reader");
    std::atomic<int> inReader{0};
    std::atomic<int> overlaps{0};
    const auto guarded = [&](auto&& body) -> Result<void> {
        overlaps += ++inReader > 1 ? 1 : 0;
        Result<void> result = body();
        --inReader;
        return result;
    };

    de::PeriodicTask playerTask{[&](const de::TaskContext&) {
        return guarded([&]() -> Result<void> {
            const PipelineResult r = acquire(reader, playerLayout.value(), players.address, players.count, players.stride);
            return r.ok() ? Result<void>{} : Result<void>{*r.error};
        });
    }};
    de::PeriodicTask telemetryTask{[&](const de::TaskContext&) {
        return guarded([&]() -> Result<void> {
            const PipelineResult r = acquire(reader, telemetryLayout.value(), telemetry, 1, sizeof(ts::Telemetry));
            return r.ok() ? Result<void>{} : Result<void>{*r.error};
        });
    }};
    de::TaskConfig playerConfig = scheduled("players", std::chrono::milliseconds(3));
    de::TaskConfig telemetryConfig = scheduled("telemetry", std::chrono::milliseconds(2));
    playerConfig.exclusion = group;
    telemetryConfig.exclusion = group;
    REQUIRE_OK(ctx, playerTask.configure(playerConfig));
    REQUIRE_OK(ctx, telemetryTask.configure(telemetryConfig));
    REQUIRE_OK(ctx, playerTask.start());
    REQUIRE_OK(ctx, telemetryTask.start());
    REQUIRE_OK(ctx, playerTask.waitForRuns(50, std::chrono::milliseconds(5000)));
    REQUIRE_OK(ctx, telemetryTask.waitForRuns(50, std::chrono::milliseconds(5000)));
    REQUIRE_OK(ctx, playerTask.stop(std::chrono::milliseconds(1000)));
    REQUIRE_OK(ctx, telemetryTask.stop(std::chrono::milliseconds(1000)));
    TARGET_COMMAND(ctx, session, "live stop", stopped);

    const de::TaskStatus p = playerTask.status();
    const de::TaskStatus t = telemetryTask.status();
    CHECK(ctx, overlaps == 0);
    CHECK(ctx, p.failures == 0u && t.failures == 0u);
    // The shared reader's counters are exact: no lost updates from concurrent use.
    CHECK(ctx, reader.statistics().readsAttempted == p.runs + t.runs);
    CHECK(ctx, reader.statistics().readsComplete == p.runs + t.runs);
    CHECK(ctx, reader.statistics().bytesRead ==
                   p.runs * players.count * players.stride + t.runs * sizeof(ts::Telemetry));
    ctx.note(std::to_string(p.runs) + " player and " + std::to_string(t.runs) + " telemetry acquisitions through one reader");
}

// ---------------------------------------------------------------- full pipeline (Module F)

// Cross-field consistency of an interpreted Telemetry value (sequence lock + checksum).
bool consistentTelemetry(const di::StructValue& value) {
    const auto sequence = value.find("sequence")->asUnsigned();
    const auto sequenceEnd = value.find("sequenceEnd")->asUnsigned();
    const auto tick = value.find("tick")->asUnsigned();
    const auto reading = value.find("value")->asFloat();
    const auto checksum = value.find("checksum")->asUnsigned();
    return *sequence % 2 == 0 && *sequence == *sequenceEnd && *reading == ts::telemetryValue(*tick) &&
           *checksum == ts::telemetryChecksum(*tick, *reading);
}

using TelemetryChannel = df::SnapshotChannel<di::StructValue>;

// Producer run: acquire (C), interpret (D), reject torn samples, publish (F).
// Returns the run's outcome to the scheduler (E).
Result<void> produceTelemetry(da::MemoryReader& reader, const di::StructLayout& layout, std::uint64_t address,
                              TelemetryChannel& channel, const de::TaskContext& context, std::atomic<int>& tornRetries) {
    for (int attempt = 0; attempt < 3; ++attempt) {
        const PipelineResult result = acquire(reader, layout, address, 1, sizeof(ts::Telemetry));
        if (!result.ok()) {
            (void)channel.publishFailure(*result.error, context.startTime);
            return *result.error;
        }
        if (consistentTelemetry(result.values.front())) {
            auto published = channel.publish(result.values.front(), context.startTime);
            return published ? Result<void>{} : Result<void>{published.error()};
        }
        ++tornRetries; // Caught a write in progress; read again.
    }
    const Error torn = makeError(ErrorCode::ValidationFailed, "telemetry torn on 3 consecutive reads");
    (void)channel.publishFailure(torn, context.startTime);
    return torn;
}

struct ConsumerReport {
    std::uint64_t received = 0;
    std::uint64_t lastSequence = 0;
    int violations = 0;
    bool sawClose = false;
};

// Consumer thread: waits for each newer snapshot and checks every guarantee.
void consumeTelemetry(const TelemetryChannel& channel, ConsumerReport& report) {
    std::uint64_t lastTick = 0;
    df::Clock::time_point lastAcquired{};
    for (;;) {
        auto next = channel.waitForNewer(report.lastSequence, std::chrono::milliseconds(3000));
        if (!next) {
            report.sawClose = next.error().code == ErrorCode::ChannelClosed;
            report.violations += report.sawClose ? 0 : 1;
            return;
        }
        const df::Snapshot<di::StructValue>& snapshot = next.value();
        bool ok = snapshot.sequence() > report.lastSequence && snapshot.acquisitionTime() >= lastAcquired &&
                  snapshot.acquisitionTime() <= snapshot.publishTime();
        if (snapshot.isValid()) {
            const di::StructValue& value = *snapshot.value();
            const std::uint64_t tick = *value.find("tick")->asUnsigned();
            ok = ok && consistentTelemetry(value) && tick >= lastTick; // Never torn, never backwards.
            lastTick = tick;
        }
        report.violations += ok ? 0 : 1;
        report.lastSequence = snapshot.sequence();
        lastAcquired = snapshot.acquisitionTime();
        ++report.received;
    }
}

void testFullPipelineToConsumers(TestContext& ctx, const TestEnvironment& env) {
    START_PIPELINE(ctx, env, session, connection);
    auto layout = layouts::telemetry();
    REQUIRE_OK(ctx, layout);
    const std::uint64_t address = session->structure("Telemetry").address;
    df::ChannelConfig channelConfig;
    channelConfig.name = "telemetry";
    channelConfig.staleAfter = std::chrono::milliseconds(100);
    auto created = TelemetryChannel::create(channelConfig);
    REQUIRE_OK(ctx, created);
    TelemetryChannel& channel = *created.value();
    TARGET_COMMAND(ctx, session, "live start 1", started);

    std::vector<ConsumerReport> reports(4);
    std::vector<std::thread> consumers;
    for (ConsumerReport& report : reports) {
        consumers.emplace_back([&channel, &report] { consumeTelemetry(channel, report); });
    }

    da::MemoryReader reader{connection.nativeHandle()};
    std::atomic<int> tornRetries{0};
    de::PeriodicTask producer{[&](const de::TaskContext& context) {
        return produceTelemetry(reader, layout.value(), address, channel, context, tornRetries);
    }};
    de::TaskConfig taskConfig = scheduled("producer", std::chrono::milliseconds(2));
    taskConfig.maxRuns = 200;
    REQUIRE_OK(ctx, producer.configure(taskConfig));
    REQUIRE_OK(ctx, producer.start());
    REQUIRE_OK(ctx, producer.waitForRuns(200, std::chrono::milliseconds(10000)));
    channel.close();
    for (std::thread& consumer : consumers) {
        consumer.join();
    }
    TARGET_COMMAND(ctx, session, "live stop", stopped);

    const de::TaskStatus task = producer.status();
    const df::ChannelStatus published = channel.status();
    ctx.note(std::to_string(published.valuesPublished) + " snapshots published, " +
             std::to_string(tornRetries.load()) + " torn reads retried before publishing");
    for (std::size_t i = 0; i < reports.size(); ++i) {
        ctx.note("consumer " + std::to_string(i) + ": " + std::to_string(reports[i].received) + " snapshots, last " +
                 std::to_string(reports[i].lastSequence));
        CHECK(ctx, reports[i].violations == 0);
        CHECK(ctx, reports[i].sawClose);
        CHECK(ctx, reports[i].lastSequence == published.latestSequence); // Every consumer reaches the end.
        CHECK(ctx, reports[i].received >= 10u);
    }
    // Correctness, not speed: a run may only fail by refusing a torn sample
    // (3 reads in a row caught the writer mid-update - more likely on a busy
    // machine), rarely; every run is accounted for.
    CHECK(ctx, task.successes + task.failures == 200u);
    CHECK(ctx, task.failures <= 4u);
    CHECK(ctx, task.failures == 0u || (task.lastError && task.lastError->code == ErrorCode::ValidationFailed));
    CHECK(ctx, published.valuesPublished == task.successes);
    CHECK(ctx, published.failuresPublished <= task.failures);
    const df::Snapshot<di::StructValue> last = channel.latest();
    REQUIRE(ctx, last.isValid());
    CHECK(ctx, consistentTelemetry(*last.value()));
    CHECK(ctx, *last.value()->find("tick")->asUnsigned() > 0u);
}

void testConsumersWhenTargetStops(TestContext& ctx, const TestEnvironment& env) {
    START_PIPELINE(ctx, env, session, connection);
    auto layout = layouts::telemetry();
    REQUIRE_OK(ctx, layout);
    const std::uint64_t address = session->structure("Telemetry").address;
    df::ChannelConfig channelConfig;
    channelConfig.name = "telemetry";
    channelConfig.staleAfter = std::chrono::milliseconds(50);
    auto created = TelemetryChannel::create(channelConfig);
    REQUIRE_OK(ctx, created);
    TelemetryChannel& channel = *created.value();
    TARGET_COMMAND(ctx, session, "live start 1", started);

    ConsumerReport report;
    std::thread consumer([&] { consumeTelemetry(channel, report); });

    da::MemoryReader reader{connection.nativeHandle()};
    std::atomic<int> tornRetries{0};
    de::PeriodicTask* self = nullptr;
    de::PeriodicTask producer{[&](const de::TaskContext& context) -> Result<void> {
        Result<void> outcome = produceTelemetry(reader, layout.value(), address, channel, context, tornRetries);
        // Producer policy: after 10 consecutive failures, close the channel and stop.
        if (channel.status().consecutiveFailures >= 10) {
            channel.close(*channel.latest().error());
            self->requestStop();
        }
        return outcome;
    }};
    self = &producer;
    REQUIRE_OK(ctx, producer.configure(scheduled("producer", std::chrono::milliseconds(2))));
    REQUIRE_OK(ctx, producer.start());
    REQUIRE_OK(ctx, producer.waitForRuns(30, std::chrono::milliseconds(5000)));

    TARGET_COMMAND(ctx, session, "kill 6", killed);
    REQUIRE(ctx, session->waitForExit(5000));
    consumer.join(); // Returns once the producer closes the channel.
    REQUIRE_OK(ctx, producer.stop(std::chrono::milliseconds(2000)));

    const df::ChannelStatus status = channel.status();
    ctx.note(std::to_string(status.valuesPublished) + " values, then " + std::to_string(status.failuresPublished) +
             " failure snapshot(s) and " + std::to_string(status.failuresSuppressed) + " suppressed repeats");
    // Consumers were told once, not once per failed run.
    CHECK(ctx, status.failuresPublished == 1u);
    CHECK(ctx, status.failuresSuppressed >= 9u);
    CHECK(ctx, status.closed);
    REQUIRE(ctx, status.closeReason.has_value());
    CHECK(ctx, status.closeReason->code == ErrorCode::ProcessTerminated);

    CHECK(ctx, report.violations == 0);
    CHECK(ctx, report.sawClose);
    CHECK(ctx, report.lastSequence == status.latestSequence); // It saw the failure snapshot before the close.

    // The last good reading stays available and is reported as stale.
    const df::Snapshot<di::StructValue> lastGood = channel.latestValid();
    REQUIRE(ctx, lastGood.isValid());
    CHECK(ctx, consistentTelemetry(*lastGood.value()));
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    CHECK(ctx, channel.freshness(lastGood) == df::Freshness::Stale);
    CHECK(ctx, channel.freshness(channel.latest()) == df::Freshness::Failed);
    CHECK(ctx, channel.latest().error()->code == ErrorCode::ProcessTerminated);
}

const TestCase kTests[] = {
    {"Pipeline.DiscoverConnectInspect", testDiscoverConnectInspect},
    {"Pipeline.PlayersEndToEnd", testPlayersEndToEnd},
    {"Pipeline.WireHeaderEndToEnd", testWireHeaderEndToEnd},
    {"Pipeline.StageAttribution", testStageAttribution},
    {"Pipeline.ProtectionChangeAcrossModules", testProtectionChangeAcrossModules},
    {"Pipeline.LiveTelemetryDeterministic", testLiveTelemetryDeterministic},
    {"Pipeline.LiveTelemetryUnderUpdates", testLiveTelemetryUnderUpdates},
    {"Pipeline.TerminationAcrossModules", testTerminationAcrossModules},
    {"Pipeline.RepeatedAcquisitionStable", testRepeatedAcquisitionStable},
    {"Scheduled.TelemetryAcquisition", testScheduledTelemetryAcquisition},
    {"Scheduled.TargetExitDuringSchedule", testScheduledAcquisitionTargetExit},
    {"Scheduled.SharedReaderWithExclusion", testSharedReaderWithExclusion},
    {"Transport.FullPipelineToConsumers", testFullPipelineToConsumers},
    {"Transport.ConsumersWhenTargetStops", testConsumersWhenTargetStops},
};

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    return runTests("DAI pipeline integration tests (A -> B -> C -> D -> E -> F)", std::begin(kTests), std::end(kTests), argc,
                    argv);
}
