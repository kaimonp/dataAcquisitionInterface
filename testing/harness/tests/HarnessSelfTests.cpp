// HarnessSelfTests.cpp - Module K self-tests: verifies TestTarget and TargetSession.
//
// Every other test suite trusts the target's documented layout and protocol,
// so this suite checks them directly, using raw ReadProcessMemory rather than
// any DAI module. A failure here means the test foundation is wrong, not a module.
//
// Usage: HarnessSelfTests.exe [--target <TestTarget.exe>] [--filter <substring>]

#include "dai/testing/TestHarness.h"
#include "dai/testing/TestStructures.h"
#include "dai/testing/TestTargetLayout.h"

#include <windows.h>

#include <chrono>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <set>
#include <string>
#include <thread>
#include <vector>

using namespace dai;
using namespace dai::testing;
namespace ts = dai::testing::structures;
namespace v = dai::testing::layout::values;

namespace {

// ---------------------------------------------------------------- raw access (no DAI module)

bool readRemote(HANDLE process, std::uint64_t address, void* destination, std::size_t size) {
    SIZE_T copied = 0;
    return ::ReadProcessMemory(process, reinterpret_cast<LPCVOID>(static_cast<std::uintptr_t>(address)), destination,
                               size, &copied) &&
           copied == size;
}

template <typename T>
bool readRemote(HANDLE process, std::uint64_t address, T& value) {
    return readRemote(process, address, &value, sizeof(T));
}

std::uint64_t parseNumber(const std::string& text, const std::string& key) {
    const auto at = text.find(key + "=");
    return at == std::string::npos ? ~0ull : std::stoull(text.substr(at + key.size() + 1), nullptr, 0);
}

// ---------------------------------------------------------------- manifest and contents

void testManifestMatchesLayout(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    CHECK(ctx, session->protocol() == layout::kProtocolVersion);
    CHECK(ctx, session->pageSize() == 4096u);

    std::set<std::uint64_t> bases;
    for (const layout::SimpleBlock& spec : layout::kSimpleBlocks) {
        const TargetBlock block = session->block(spec.name);
        if (block.base == 0 || block.pages != spec.pages) {
            ctx.fail(std::string("block '") + spec.name + "' missing or wrong size");
            continue;
        }
        CHECK(ctx, block.base % 65536 == 0); // Every block is its own reservation.
        bases.insert(block.base);
    }
    const TargetBlock mixed = session->block(layout::kMixedName);
    CHECK(ctx, mixed.base != 0 && mixed.pages == layout::kMixedPages);
    bases.insert(mixed.base);
    CHECK(ctx, bases.size() == std::size(layout::kSimpleBlocks) + 1); // All distinct.

    const TargetBlock structs = session->block("structs");
    const TargetStruct players = session->structure("PlayerRecord");
    const TargetStruct wire = session->structure("WireHeader");
    const TargetStruct telemetry = session->structure("Telemetry");
    CHECK(ctx, players.address == structs.base + layout::structs::kPlayersOffset);
    CHECK(ctx, players.count == layout::structs::kPlayerCount && players.stride == sizeof(ts::PlayerRecord));
    CHECK(ctx, wire.address == structs.base + layout::structs::kWireOffset);
    CHECK(ctx, wire.count == 1u && wire.stride == sizeof(ts::WireHeader));
    CHECK(ctx, telemetry.address == session->block("live").base + layout::live::kTelemetryOffset);
    CHECK(ctx, telemetry.count == 1u && telemetry.stride == sizeof(ts::Telemetry));
    CHECK(ctx, session->structure("NoSuchType").address == 0u);

    auto info = session->send("info");
    REQUIRE_OK(ctx, info);
    CHECK(ctx, parseNumber(info.value(), "protocol") == layout::kProtocolVersion);
    CHECK(ctx, parseNumber(info.value(), "pid") == session->pid());
}

void testContentsMatchDocumentation(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const std::uint64_t page = session->pageSize();

    // Byte patterns (first and last byte of each filled block).
    std::uint8_t first = 0, last = 0;
    const TargetBlock rw = session->block("rw");
    REQUIRE(ctx, readRemote(handle.get(), rw.base, first) && readRemote(handle.get(), rw.base + rw.pages * page - 1, last));
    CHECK(ctx, first == layout::patternByte(layout::kPatternSeedRw, 0));
    CHECK(ctx, last == layout::patternByte(layout::kPatternSeedRw, rw.pages * page - 1));
    const TargetBlock mixed = session->block(layout::kMixedName);
    REQUIRE(ctx, readRemote(handle.get(), mixed.base + 3 * page + 5, first));
    CHECK(ctx, first == layout::patternByte(layout::kPatternSeedMixed, 3 * page + 5));

    // Typed values.
    const std::uint64_t values = session->block("values").base;
    std::uint32_t u32 = 0, tail = 0;
    double f64 = 0;
    REQUIRE(ctx, readRemote(handle.get(), values + v::kU32Offset, u32));
    REQUIRE(ctx, readRemote(handle.get(), values + v::kF64Offset, f64));
    REQUIRE(ctx, readRemote(handle.get(), values + page - v::kTailBytesFromEnd, tail));
    CHECK(ctx, u32 == v::kU32);
    CHECK(ctx, f64 == v::kF64);
    CHECK(ctx, tail == v::kTailU32);

    // Documented structures, byte for byte.
    const TargetStruct players = session->structure("PlayerRecord");
    std::vector<std::uint8_t> playerBytes(players.count * players.stride);
    REQUIRE(ctx, readRemote(handle.get(), players.address, playerBytes.data(), playerBytes.size()));
    CHECK(ctx, playerBytes == ts::playerArrayBytes(static_cast<int>(players.count)));

    const TargetStruct wire = session->structure("WireHeader");
    std::vector<std::uint8_t> wireBytes(wire.stride);
    REQUIRE(ctx, readRemote(handle.get(), wire.address, wireBytes.data(), wireBytes.size()));
    CHECK(ctx, wireBytes == ts::wireHeaderBytes());

    ts::Telemetry telemetry{};
    REQUIRE(ctx, readRemote(handle.get(), session->structure("Telemetry").address, telemetry));
    CHECK(ctx, ts::isConsistent(telemetry));
    CHECK(ctx, telemetry.tick == 0u);

    // The page after one-page blocks is unmapped (deterministic partial reads rely on it).
    std::uint8_t probe = 0;
    CHECK(ctx, !readRemote(handle.get(), values + page, probe));
    CHECK(ctx, !readRemote(handle.get(), session->block("structs").base + page, probe));
}

// ---------------------------------------------------------------- commands

void testCommandsSucceed(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const std::uint64_t values = session->block("values").base;

    REQUIRE_OK(ctx, session->send("ping"));

    auto write = session->send("write values 8 44332211");
    REQUIRE_OK(ctx, write);
    std::uint32_t written = 0;
    REQUIRE(ctx, readRemote(handle.get(), values + 8, written));
    CHECK(ctx, written == 0x11223344u);

    auto protect = session->send("protect dynamic 1 1 2");
    REQUIRE_OK(ctx, protect);
    CHECK(ctx, protect.value() == "old=0x4");
    auto query = session->send("query dynamic 1");
    REQUIRE_OK(ctx, query);
    CHECK(ctx, query.value() == "state=0x1000 protect=0x2");

    REQUIRE_OK(ctx, session->send("decommit dynamic 2 2"));
    auto decommitted = session->send("query dynamic 2");
    REQUIRE_OK(ctx, decommitted);
    CHECK(ctx, decommitted.value() == "state=0x2000 protect=0x0");

    REQUIRE_OK(ctx, session->send("commit dynamic 2 2 4"));
    auto recommitted = session->send("query dynamic 3");
    REQUIRE_OK(ctx, recommitted);
    CHECK(ctx, recommitted.value() == "state=0x1000 protect=0x4");

    REQUIRE_OK(ctx, session->send("release ro"));
    std::uint8_t probe = 0;
    CHECK(ctx, !readRemote(handle.get(), session->block("ro").base, probe));
    auto afterRelease = session->send("query ro 0");
    REQUIRE(ctx, !afterRelease.hasValue()); // Block is gone from the target's list.

    // The transcript records the exchange.
    const auto& transcript = session->transcript();
    REQUIRE(ctx, transcript.size() >= 2);
    CHECK(ctx, transcript[0] == "> ping");
    CHECK(ctx, transcript[1] == "< OK");
}

void testCommandErrors(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    struct Case {
        const char* command;
        std::uint32_t expectedCode;
    };
    const Case cases[] = {
        {"frobnicate", ERROR_INVALID_PARAMETER},
        {"protect nosuch 0 1 4", ERROR_INVALID_PARAMETER},
        {"protect rw 15 2 4", ERROR_INVALID_PARAMETER},   // Range past the block.
        {"protect rw 0 0 4", ERROR_INVALID_PARAMETER},    // Count 0.
        {"protect rw 0 1", ERROR_INVALID_PARAMETER},      // Missing protection.
        {"protect rw 0 1 FFFF", ERROR_INVALID_PARAMETER}, // VirtualProtect rejects the value.
        {"write values 0 ABC", ERROR_INVALID_PARAMETER},  // Odd-length hex.
        {"write values 0 ZZ", ERROR_INVALID_PARAMETER},   // Not hex.
        {"write values 4095 0102", ERROR_INVALID_PARAMETER}, // Past the block.
        {"write ro 0 01", ERROR_NOACCESS},                // Read-only.
        {"write guard 0 01", ERROR_NOACCESS},             // Guard page.
        {"query rw 16", ERROR_INVALID_PARAMETER},
        {"exit", ERROR_INVALID_PARAMETER},
        {"kill", ERROR_INVALID_PARAMETER},
        {"exit-after 10", ERROR_INVALID_PARAMETER},
        {"live", ERROR_INVALID_PARAMETER},
        {"live step 0", ERROR_INVALID_PARAMETER},
        {"live start 0", ERROR_INVALID_PARAMETER},
        {"live start 20000", ERROR_INVALID_PARAMETER},
    };
    for (const Case& test : cases) {
        auto reply = session->send(test.command);
        if (reply.hasValue()) {
            ctx.fail(std::string("'") + test.command + "' was accepted");
        } else if (reply.error().systemError != test.expectedCode) {
            ctx.fail(std::string("'") + test.command + "': " + reply.error().describe());
        }
    }
    // The target is still responsive and unchanged.
    REQUIRE_OK(ctx, session->send("ping"));
    auto guard = session->send("query guard 0");
    REQUIRE_OK(ctx, guard);
    CHECK(ctx, guard.value() == "state=0x1000 protect=0x104");
    ctx.note(std::to_string(std::size(cases)) + " malformed commands refused with the expected Win32 codes");
}

// ---------------------------------------------------------------- live telemetry

void testLiveStepDeterministic(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const std::uint64_t address = session->structure("Telemetry").address;

    for (const auto& [steps, expectedTick] : {std::pair<int, std::uint64_t>{5, 5}, {1, 6}, {1000, 1006}}) {
        auto reply = session->send("live step " + std::to_string(steps));
        REQUIRE_OK(ctx, reply);
        CHECK(ctx, parseNumber(reply.value(), "tick") == expectedTick);
        ts::Telemetry snapshot{};
        REQUIRE(ctx, readRemote(handle.get(), address, snapshot));
        CHECK(ctx, ts::isConsistent(snapshot));
        CHECK(ctx, snapshot.tick == expectedTick);
        CHECK(ctx, snapshot.value == ts::telemetryValue(expectedTick));
        CHECK(ctx, snapshot.sequence == 2 * expectedTick); // Two sequence increments per update.
    }
    auto status = session->send("live status");
    REQUIRE_OK(ctx, status);
    CHECK(ctx, status.value() == "running=0 tick=1006");
}

void testLiveRunningAdvancesConsistently(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    const std::uint64_t address = session->structure("Telemetry").address;

    REQUIRE_OK(ctx, session->send("live start 1"));
    auto busy = session->send("live step 1");
    REQUIRE(ctx, !busy.hasValue());
    CHECK(ctx, busy.error().systemError == static_cast<std::uint32_t>(ERROR_BUSY));
    auto busyRelease = session->send("release live");
    REQUIRE(ctx, !busyRelease.hasValue());
    CHECK(ctx, busyRelease.error().systemError == static_cast<std::uint32_t>(ERROR_BUSY));

    int consistent = 0;
    int torn = 0;
    int regressions = 0;
    std::uint64_t lastTick = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
    while (std::chrono::steady_clock::now() < deadline) {
        ts::Telemetry snapshot{};
        REQUIRE(ctx, readRemote(handle.get(), address, snapshot));
        if (ts::isConsistent(snapshot)) {
            ++consistent;
            regressions += snapshot.tick < lastTick ? 1 : 0;
            lastTick = snapshot.tick;
        } else {
            ++torn; // A snapshot taken mid-update; detected, never misread.
        }
    }
    auto stopped = session->send("live stop");
    REQUIRE_OK(ctx, stopped);
    const std::uint64_t finalTick = parseNumber(stopped.value(), "tick");
    ctx.note(std::to_string(consistent) + " consistent and " + std::to_string(torn) + " torn snapshots; tick " +
             std::to_string(finalTick) + " after ~300 ms");

    CHECK(ctx, consistent > 0);
    CHECK(ctx, regressions == 0);
    // 1 ms interval with 1 ms timer resolution: ~300 updates in 300 ms. The
    // bound is loose so a loaded machine does not fail the test.
    CHECK(ctx, finalTick >= atLeast(100));
    CHECK(ctx, lastTick <= finalTick);

    // Stopped means frozen.
    ts::Telemetry frozen{};
    REQUIRE(ctx, readRemote(handle.get(), address, frozen));
    CHECK(ctx, ts::isConsistent(frozen) && frozen.tick == finalTick);
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    auto status = session->send("live status");
    REQUIRE_OK(ctx, status);
    CHECK(ctx, status.value() == "running=0 tick=" + std::to_string(finalTick));
}

// ---------------------------------------------------------------- lifecycle

void testLifecycleExitPaths(TestContext& ctx, const TestEnvironment& env) {
    REQUIRE(ctx, env.targetAvailable);
    std::string error;

    auto exitSession = TargetSession::launch(env.targetPath, error);
    REQUIRE(ctx, exitSession != nullptr);
    REQUIRE_OK(ctx, exitSession->send("exit 7"));
    REQUIRE(ctx, exitSession->waitForExit(5000));
    CHECK(ctx, exitSession->exitCode() == 7u);

    auto killSession = TargetSession::launch(env.targetPath, error);
    REQUIRE(ctx, killSession != nullptr);
    REQUIRE_OK(ctx, killSession->send("live start 1")); // Abrupt kill with a running worker thread.
    REQUIRE_OK(ctx, killSession->send("kill 49374"));
    REQUIRE(ctx, killSession->waitForExit(5000));
    CHECK(ctx, killSession->exitCode() == 49374u);
    auto afterKill = killSession->send("ping");
    CHECK(ctx, !afterKill.hasValue());

    auto eofSession = TargetSession::launch(env.targetPath, error);
    REQUIRE(ctx, eofSession != nullptr);
    REQUIRE_OK(ctx, eofSession->send("live start 2"));
    eofSession->closeInput(); // Worker thread must be stopped cleanly on EOF.
    REQUIRE(ctx, eofSession->waitForExit(5000));
    CHECK(ctx, eofSession->exitCode() == 0u);

    auto delayedSession = TargetSession::launch(env.targetPath, error);
    REQUIRE(ctx, delayedSession != nullptr);
    REQUIRE_OK(ctx, delayedSession->send("exit-after 150 9"));
    REQUIRE_OK(ctx, delayedSession->send("ping")); // Still serving until the delay passes.
    CHECK(ctx, !delayedSession->exitCode().has_value());
    REQUIRE(ctx, delayedSession->waitForExit(5000));
    CHECK(ctx, delayedSession->exitCode() == 9u);

    LaunchOptions capped;
    capped.exitAfterMs = 200;
    auto cappedSession = TargetSession::launch(env.targetPath, capped, error);
    REQUIRE(ctx, cappedSession != nullptr);
    REQUIRE(ctx, cappedSession->waitForExit(5000)); // Safety cap ends an idle target by itself.
    CHECK(ctx, cappedSession->exitCode() == 0u);
}

void testLaunchFailure(TestContext& ctx, const TestEnvironment&) {
    std::string error;
    const auto started = std::chrono::steady_clock::now();
    auto session = TargetSession::launch(L"C:\\definitely\\not\\here\\TestTarget.exe", error);
    const auto elapsed = std::chrono::steady_clock::now() - started;
    CHECK(ctx, session == nullptr);
    CHECK(ctx, error.find("CreateProcessW") != std::string::npos);
    CHECK(ctx, elapsed < within(std::chrono::seconds(2))); // Fails fast; never waits for READY.
}

// ---------------------------------------------------------------- isolation and reliability

void testConcurrentTargetsAreIsolated(TestContext& ctx, const TestEnvironment& env) {
    REQUIRE(ctx, env.targetAvailable);
    std::string error;
    std::vector<std::unique_ptr<TargetSession>> sessions;
    std::vector<ScopedHandle> handles;
    for (int i = 0; i < 3; ++i) {
        sessions.push_back(TargetSession::launch(env.targetPath, error));
        REQUIRE(ctx, sessions.back() != nullptr);
        handles.push_back(sessions.back()->open(kInspectAccess));
        REQUIRE(ctx, handles.back());
    }
    CHECK(ctx, sessions[0]->pid() != sessions[1]->pid() && sessions[1]->pid() != sessions[2]->pid());

    REQUIRE_OK(ctx, sessions[1]->send("write values 8 01000000"));
    REQUIRE_OK(ctx, sessions[2]->send("live step 3"));
    for (int i = 0; i < 3; ++i) {
        std::uint32_t value = 0;
        ts::Telemetry telemetry{};
        REQUIRE(ctx, readRemote(handles[i].get(), sessions[i]->block("values").base + 8, value));
        REQUIRE(ctx, readRemote(handles[i].get(), sessions[i]->structure("Telemetry").address, telemetry));
        CHECK(ctx, value == (i == 1 ? 1u : v::kU32));
        CHECK(ctx, telemetry.tick == (i == 2 ? 3u : 0u));
    }
}

void testManyCommandsRoundTrip(TestContext& ctx, const TestEnvironment& env) {
    START_TARGET(ctx, env, session, handle);
    constexpr int kCommands = 2000;
    int failures = 0;
    const auto started = std::chrono::steady_clock::now();
    for (int i = 0; i < kCommands; ++i) {
        auto reply = session->send(i % 2 == 0 ? "ping" : "query rw " + std::to_string(i % 16));
        failures += reply.hasValue() ? 0 : 1;
    }
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
    ctx.note(std::to_string(kCommands) + " commands in " + std::to_string(ms.count()) + " ms");
    CHECK(ctx, failures == 0);
    CHECK(ctx, session->transcript().size() == 2u * kCommands);
    CHECK(ctx, ms.count() < withinValue(5000)); // ~0.05 ms per round trip expected; polling used to cost ~16 ms.
}

void testRepeatedLaunchNoLeaks(TestContext& ctx, const TestEnvironment& env) {
    REQUIRE(ctx, env.targetAvailable);
    std::string error;
    { auto warmup = TargetSession::launch(env.targetPath, error); REQUIRE(ctx, warmup != nullptr); }
    const DWORD before = currentHandleCount();
    for (int i = 0; i < 10; ++i) {
        auto session = TargetSession::launch(env.targetPath, error);
        REQUIRE(ctx, session != nullptr);
        REQUIRE_OK(ctx, session->send("ping"));
    }
    const DWORD after = currentHandleCount();
    ctx.note("handle count before=" + std::to_string(before) + " after=" + std::to_string(after));
    CHECK(ctx, after == before);
}

const TestCase kTests[] = {
    {"Manifest.MatchesLayout", testManifestMatchesLayout},
    {"Contents.MatchDocumentation", testContentsMatchDocumentation},
    {"Commands.Succeed", testCommandsSucceed},
    {"Commands.ErrorReplies", testCommandErrors},
    {"Live.StepDeterministic", testLiveStepDeterministic},
    {"Live.RunningAdvancesConsistently", testLiveRunningAdvancesConsistently},
    {"Lifecycle.ExitPaths", testLifecycleExitPaths},
    {"Lifecycle.LaunchFailure", testLaunchFailure},
    {"Isolation.ConcurrentTargets", testConcurrentTargetsAreIsolated},
    {"Reliability.ManyCommands", testManyCommandsRoundTrip},
    {"Reliability.RepeatedLaunchNoLeaks", testRepeatedLaunchNoLeaks},
};

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    return runTests("DAI Module K (Test Harness) self-tests", std::begin(kTests), std::end(kTests), argc, argv);
}
