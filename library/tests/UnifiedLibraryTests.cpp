// UnifiedLibraryTests.cpp - Tests for Module G (unified library + AcquisitionSession).
//
// This executable links ONLY dai.lib (plus the header-only test support), so
// building and passing it proves the unified library is self-contained.
//
// Usage: UnifiedLibraryTests.exe [--target <TestTarget.exe>] [--filter <substring>]

#include "dai/dai.h"
#include "dai/testing/TestHarness.h"
#include "dai/testing/TestLayouts.h"
#include "dai/testing/TestStructures.h"
#include "dai/testing/TestTargetLayout.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace dai::testing;
namespace di = dai::interpretation;
namespace ts = dai::testing::structures;
using dai::ErrorCode;
using std::chrono::milliseconds;

namespace {

// ---------------------------------------------------------------- helpers

std::shared_ptr<const di::StructLayout> shared(dai::Result<di::StructLayout> layout) {
    return layout ? std::make_shared<const di::StructLayout>(std::move(layout).value()) : nullptr;
}

bool consistentTelemetry(const di::StructValue& value) {
    const auto sequence = value.find("sequence")->asUnsigned();
    const auto sequenceEnd = value.find("sequenceEnd")->asUnsigned();
    const auto tick = value.find("tick")->asUnsigned();
    const auto reading = value.find("value")->asFloat();
    const auto checksum = value.find("checksum")->asUnsigned();
    return *sequence % 2 == 0 && *sequence == *sequenceEnd && *reading == ts::telemetryValue(*tick) &&
           *checksum == ts::telemetryChecksum(*tick, *reading);
}

dai::Result<void> telemetryValidator(const dai::Sample& sample) {
    return consistentTelemetry(sample.front())
               ? dai::Result<void>{}
               : dai::Result<void>{dai::makeError(ErrorCode::ValidationFailed, "telemetry torn")};
}

bool matchesPlayer(const di::StructValue& value, int index) {
    const ts::PlayerRecord expected = ts::makePlayer(index);
    const di::Value* name = value.findPath("name");
    return value.findPath("magic")->asUnsigned() == expected.magic &&
           value.findPath("score")->asSigned() == expected.score &&
           value.findPath("position.y")->asFloat() == static_cast<double>(expected.position.y) &&
           value.findPath("health")->asFloat() == expected.health &&
           value.findPath("inventory[3]")->asSigned() == expected.inventory[3] && name && name->asString() &&
           *name->asString() == expected.name;
}

dai::AcquisitionPoint playersPoint(const TargetSession& session) {
    dai::AcquisitionPoint point;
    point.name = "players";
    point.address = session.structure("PlayerRecord").address;
    point.layout = shared(layouts::player());
    point.count = layout::structs::kPlayerCount;
    point.interval = milliseconds(10);
    point.historyCapacity = 16;
    return point;
}

dai::AcquisitionPoint telemetryPoint(const TargetSession& session) {
    dai::AcquisitionPoint point;
    point.name = "telemetry";
    point.address = session.structure("Telemetry").address;
    point.layout = shared(layouts::telemetry());
    point.interval = milliseconds(2);
    point.staleAfter = milliseconds(100);
    point.validate = telemetryValidator;
    point.attemptsPerRun = 3;
    return point;
}

#define LAUNCH(ctx, env, session)                                                             REQUIRE(ctx, (env).targetAvailable);                                                      std::string launchError_##session;                                                        auto session = TargetSession::launch((env).targetPath, launchError_##session);            if (!session) {                                                                               (ctx).fail("could not start TestTarget: " + launchError_##session);                       return;                                                                               }

// ---------------------------------------------------------------- the unified library itself

void testOneLibraryAllModules(TestContext& ctx, const TestEnvironment&) {
    // One call into each module, all resolved from dai.lib through dai/dai.h.
    CHECK(ctx, std::string(dai::kVersionString) == "1.0.0");
    auto processes = dai::process::enumerateProcesses();                                     // A
    REQUIRE_OK(ctx, processes);
    CHECK(ctx, dai::memory::systemMemoryInfo().pageSize == 4096u);                          // B
    dai::acquisition::MemoryReader reader{nullptr};                                         // C
    auto noHandle = reader.read<int>(0x10000);
    REQUIRE_ERROR(ctx, noHandle, ErrorCode::InvalidArgument);
    const std::vector<std::uint8_t> bytes = {0x12, 0x34};
    auto decoded = di::decode<std::uint16_t>(bytes, 0, di::ByteOrder::Big);                 // D
    REQUIRE_OK(ctx, decoded);
    CHECK(ctx, decoded.value() == 0x1234);
    const auto plan = dai::scheduling::planNextRun(dai::scheduling::SchedulePolicy::FixedRate, milliseconds(10),
                                                   dai::scheduling::Clock::time_point{}, 0,
                                                   dai::scheduling::Clock::time_point{} + milliseconds(35)); // E
    CHECK(ctx, plan.skippedSlots == 3u);
    auto channel = dai::transport::SnapshotChannel<int>::create({"unified"});                // F
    REQUIRE_OK(ctx, channel);
    REQUIRE_OK(ctx, channel.value()->publish(1));
    CHECK(ctx, channel.value()->latest().sequence() == 1u);
}

void testSharedWin32HelpersStillDescribeErrors(TestContext& ctx, const TestEnvironment& env) {
    // Module A: system message text comes from the merged helper.
    dai::process::ProcessConnection connection{{dai::process::ProcessAccess::Inspect, false}};
    auto system = connection.connect(4);
    if (!system.hasValue()) {
        CHECK(ctx, system.error().code == ErrorCode::AccessDenied);
        CHECK(ctx, system.error().context.find("Access is denied") != std::string::npos);
    }
    // Modules B and C on a live target.
    LAUNCH(ctx, env, session);
    ScopedHandle syncOnly = session->open(SYNCHRONIZE);
    auto region = dai::memory::queryRegion(syncOnly.get(), session->block("rw").base);
    REQUIRE_ERROR(ctx, region, ErrorCode::AccessDenied);
    CHECK(ctx, region.error().context.find("Access is denied") != std::string::npos);
    CHECK(ctx, region.error().context.find("0x") != std::string::npos); // hex() from the merged helper.
    ScopedHandle queryOnly = session->open(PROCESS_QUERY_INFORMATION);
    dai::acquisition::MemoryReader reader{queryOnly.get()};
    auto read = reader.read<int>(session->block("rw").base);
    REQUIRE_ERROR(ctx, read, ErrorCode::AccessDenied);
    CHECK(ctx, read.error().context.find("Access is denied") != std::string::npos);
}

// ---------------------------------------------------------------- AcquisitionSession

void testAttachErrors(TestContext& ctx, const TestEnvironment& env) {
    auto zero = dai::AcquisitionSession::attach(0);
    REQUIRE_ERROR(ctx, zero, ErrorCode::InvalidArgument);
    auto missing = dai::AcquisitionSession::attachByName(L"DaiNoSuchProcess_91c2.exe");
    REQUIRE_ERROR(ctx, missing, ErrorCode::ProcessNotFound);

    LAUNCH(ctx, env, first);
    LAUNCH(ctx, env, second); // At least two TestTarget processes now exist.
    auto ambiguous = dai::AcquisitionSession::attachByName(L"TestTarget.exe");
    REQUIRE_ERROR(ctx, ambiguous, ErrorCode::InvalidArgument);
    CHECK(ctx, ambiguous.error().context.find(std::to_string(first->pid())) != std::string::npos);

    auto byPid = dai::AcquisitionSession::attach(second->pid());
    REQUIRE_OK(ctx, byPid);
    CHECK(ctx, byPid.value()->target().pid == second->pid());
    CHECK(ctx, byPid.value()->target().architecture == dai::process::ProcessArchitecture::X64);
}

void testAddPointValidation(TestContext& ctx, const TestEnvironment& env) {
    LAUNCH(ctx, env, session);
    dai::SessionConfig config;
    config.reader.maxReadSize = 4096;
    auto attached = dai::AcquisitionSession::attach(session->pid(), config);
    REQUIRE_OK(ctx, attached);
    dai::AcquisitionSession& acquisition = *attached.value();

    auto noPoints = acquisition.start();
    REQUIRE_ERROR(ctx, noPoints, ErrorCode::InvalidState);

    struct Case {
        const char* description;
        dai::AcquisitionPoint point;
        ErrorCode expected;
    };
    const dai::AcquisitionPoint valid = playersPoint(*session);
    auto with = [&](auto change) {
        dai::AcquisitionPoint point = valid;
        change(point);
        return point;
    };
    auto vec3 = layouts::vec3();
    std::vector<Case> cases = {
        {"empty name", with([](auto& p) { p.name.clear(); }), ErrorCode::InvalidArgument},
        {"no layout", with([](auto& p) { p.layout.reset(); }), ErrorCode::InvalidArgument},
        {"count 0", with([](auto& p) { p.count = 0; }), ErrorCode::InvalidArgument},
        {"stride too small", with([](auto& p) { p.stride = 40; }), ErrorCode::InvalidArgument},
        {"zero interval", with([](auto& p) { p.interval = std::chrono::nanoseconds{0}; }), ErrorCode::InvalidArgument},
        {"zero attempts", with([](auto& p) { p.attemptsPerRun = 0; }), ErrorCode::InvalidArgument},
        {"misaligned address", with([](auto& p) { p.address += 4; }), ErrorCode::InvalidArgument},
        {"larger than maxReadSize", with([](auto& p) { p.count = 60; }), ErrorCode::LimitExceeded},
        {"no-access page", with([&](auto& p) { p.address = session->block("noaccess").base; p.count = 1; }),
         ErrorCode::MemoryInaccessible},
        {"reserved page", with([&](auto& p) { p.address = session->block("reserved").base; p.count = 1; }),
         ErrorCode::MemoryInaccessible},
        {"runs off the page", with([&](auto& p) { p.address = session->block("structs").base + 4096 - 40; p.count = 1; }),
         ErrorCode::MemoryInaccessible},
        {"above user space", with([](auto& p) { p.address = 0x7FFFFFFFFFF0ull; p.count = 1; p.layout = layouts::vec3(); }),
         ErrorCode::InvalidAddress},
    };
    for (Case& test : cases) {
        auto result = acquisition.addPoint(test.point);
        if (result.hasValue()) {
            ctx.fail(std::string(test.description) + ": accepted");
        } else if (result.error().code != test.expected) {
            ctx.fail(std::string(test.description) + ": " + result.error().describe());
        }
    }
    ctx.note(std::to_string(cases.size()) + " invalid points rejected before any acquisition");

    auto ok = acquisition.addPoint(valid);
    REQUIRE_OK(ctx, ok);
    auto duplicate = acquisition.addPoint(valid);
    REQUIRE_ERROR(ctx, duplicate, ErrorCode::InvalidArgument);
    auto unknown = acquisition.channel("nope");
    REQUIRE_ERROR(ctx, unknown, ErrorCode::InvalidArgument);
    REQUIRE_OK(ctx, acquisition.channel("players"));

    REQUIRE_OK(ctx, acquisition.start());
    auto twice = acquisition.start();
    REQUIRE_ERROR(ctx, twice, ErrorCode::InvalidState);
    auto late = acquisition.addPoint(telemetryPoint(*session));
    REQUIRE_ERROR(ctx, late, ErrorCode::InvalidState);
}

void testEndToEndThroughSession(TestContext& ctx, const TestEnvironment& env) {
    LAUNCH(ctx, env, session);
    TARGET_COMMAND(ctx, session, "live start 1", started);
    auto attached = dai::AcquisitionSession::attach(session->pid());
    REQUIRE_OK(ctx, attached);
    dai::AcquisitionSession& acquisition = *attached.value();

    dai::AcquisitionPoint wire;
    wire.name = "wire";
    wire.address = session->structure("WireHeader").address;
    wire.layout = shared(layouts::wireHeader());
    wire.interval = milliseconds(20);
    auto players = acquisition.addPoint(playersPoint(*session));
    auto telemetry = acquisition.addPoint(telemetryPoint(*session));
    auto header = acquisition.addPoint(wire);
    REQUIRE_OK(ctx, players);
    REQUIRE_OK(ctx, telemetry);
    REQUIRE_OK(ctx, header);

    // Consumer threads, one per channel, checking every snapshot they receive.
    std::atomic<int> violations{0};
    std::atomic<std::uint64_t> telemetryReceived{0};
    std::atomic<std::uint64_t> tornRejected{0};
    std::atomic<std::uint64_t> playersReceived{0};
    std::thread telemetryConsumer([&] {
        std::uint64_t last = 0, lastTick = 0;
        for (;;) {
            auto next = telemetry.value()->waitForNewer(last, milliseconds(3000));
            if (!next) {
                violations += next.error().code == ErrorCode::ChannelClosed ? 0 : 1;
                return;
            }
            last = next->sequence();
            if (!next->isValid()) {
                // Allowed: the session refused a torn sample (the target's writer
                // was paused mid-update for longer than the retries). Any other
                // failure is a violation.
                violations += next->error()->code == ErrorCode::ValidationFailed ? 0 : 1;
                ++tornRejected;
                continue;
            }
            const di::StructValue& value = next->value()->front();
            const std::uint64_t tick = *value.find("tick")->asUnsigned();
            violations += consistentTelemetry(value) && tick >= lastTick ? 0 : 1;
            lastTick = tick;
            ++telemetryReceived;
        }
    });
    std::thread playerConsumer([&] {
        std::uint64_t last = 0;
        for (;;) {
            auto next = players.value()->waitForNewer(last, milliseconds(3000));
            if (!next) {
                violations += next.error().code == ErrorCode::ChannelClosed ? 0 : 1;
                return;
            }
            last = next->sequence();
            const dai::Sample* sample = next->value();
            bool ok = sample != nullptr && sample->size() == layout::structs::kPlayerCount;
            for (std::size_t i = 0; ok && i < sample->size(); ++i) {
                ok = matchesPlayer((*sample)[i], static_cast<int>(i));
            }
            violations += ok ? 0 : 1;
            ++playersReceived;
        }
    });

    REQUIRE_OK(ctx, acquisition.start());
    std::this_thread::sleep_for(milliseconds(400));
    const dai::SessionStatus running = acquisition.status();
    REQUIRE_OK(ctx, acquisition.stop());
    telemetryConsumer.join();
    playerConsumer.join();
    TARGET_COMMAND(ctx, session, "live stop", stopped);

    CHECK(ctx, violations == 0);
    CHECK(ctx, running.started && !running.stopped);
    CHECK(ctx, running.process.state == dai::process::ConnectionState::Connected);
    REQUIRE(ctx, running.points.size() == 3u);
    for (const dai::PointStatus& point : running.points) {
        ctx.note(point.name + ": " + std::to_string(point.task.runs) + " runs, " +
                 std::to_string(point.channel.valuesPublished) + " snapshots, " +
                 std::to_string(point.reads.readsComplete) + " complete reads");
        CHECK(ctx, point.task.runs > 0u && !point.stoppedByFailures);
        CHECK(ctx, point.reads.readsFailed == 0u); // Every read itself succeeded.
        if (point.name == "telemetry") {
            // Correctness, not speed: a run may only fail by refusing torn data
            // (more likely on a busy machine), rarely, and the point keeps going.
            CHECK(ctx, point.task.failures <= std::max<std::uint64_t>(1, point.task.runs / 50));
            CHECK(ctx, point.task.failures == 0u ||
                           (point.task.lastError && point.task.lastError->code == ErrorCode::ValidationFailed));
            CHECK(ctx, point.channel.failuresPublished <= point.task.failures);
        } else {
            CHECK(ctx, point.task.failures == 0u && point.channel.failuresPublished == 0u); // Static data: never.
        }
    }
    CHECK(ctx, telemetryReceived >= atLeast(50));
    if (tornRejected > 0) {
        ctx.note(std::to_string(tornRejected.load()) + " torn telemetry sample(s) refused and reported as ValidationFailed");
    }
    CHECK(ctx, playersReceived >= atLeast(10));

    const auto headerSample = header.value()->latest();
    REQUIRE(ctx, headerSample.isValid());
    CHECK(ctx, headerSample.value()->front().find("id")->asUnsigned() == ts::kWireId);
    auto playerHistory = players.value()->readSince(0);
    REQUIRE_OK(ctx, playerHistory);
    CHECK(ctx, !playerHistory->snapshots.empty() && playerHistory->snapshots.size() <= 16u);
}

void testTargetDeathStopsAllWork(TestContext& ctx, const TestEnvironment& env) {
    LAUNCH(ctx, env, session);
    dai::SessionConfig config;
    config.maxConsecutiveFailures = 5;
    auto attached = dai::AcquisitionSession::attach(session->pid(), config);
    REQUIRE_OK(ctx, attached);
    dai::AcquisitionSession& acquisition = *attached.value();
    auto players = acquisition.addPoint(playersPoint(*session));
    auto telemetry = acquisition.addPoint(telemetryPoint(*session));
    REQUIRE_OK(ctx, players);
    REQUIRE_OK(ctx, telemetry);
    REQUIRE_OK(ctx, acquisition.start());
    REQUIRE_OK(ctx, players.value()->waitForNewer(0, milliseconds(2000)));

    TARGET_COMMAND(ctx, session, "kill 9", killed);
    REQUIRE(ctx, session->waitForExit(5000));

    // Both points stop by themselves after 5 failed runs.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    dai::SessionStatus status;
    for (;;) {
        status = acquisition.status();
        const bool allStopped = status.points[0].stoppedByFailures && status.points[1].stoppedByFailures &&
                                status.points[0].task.state == dai::scheduling::TaskState::Stopped &&
                                status.points[1].task.state == dai::scheduling::TaskState::Stopped;
        if (allStopped || std::chrono::steady_clock::now() > deadline) {
            break;
        }
        std::this_thread::sleep_for(milliseconds(5));
    }

    for (const dai::PointStatus& point : status.points) {
        ctx.note(point.name + ": " + std::to_string(point.task.successes) + " ok, " +
                 std::to_string(point.task.failures) + " failed runs, " +
                 std::to_string(point.channel.failuresPublished) + " failure snapshot, " +
                 std::to_string(point.channel.failuresSuppressed) + " suppressed");
        CHECK(ctx, point.stoppedByFailures);
        CHECK(ctx, point.task.state == dai::scheduling::TaskState::Stopped);
        CHECK(ctx, point.task.failures == 5u);           // Exactly the limit: no further reads.
        CHECK(ctx, point.channel.failuresPublished == 1u); // Consumers told once.
        CHECK(ctx, point.channel.failuresSuppressed == 4u);
        CHECK(ctx, point.channel.closed);
        REQUIRE(ctx, point.channel.closeReason.has_value());
        CHECK(ctx, point.channel.closeReason->code == ErrorCode::ProcessTerminated);
    }
    CHECK(ctx, status.process.state == dai::process::ConnectionState::Terminated);
    CHECK(ctx, status.process.exitCode == 9u);

    // No more work happens afterwards.
    const std::uint64_t runsBefore = status.points[0].task.runs + status.points[1].task.runs;
    std::this_thread::sleep_for(milliseconds(100));
    const dai::SessionStatus later = acquisition.status();
    CHECK(ctx, later.points[0].task.runs + later.points[1].task.runs == runsBefore);

    // Consumers: told the channel closed and why; the last good data is still there.
    auto waited = players.value()->waitForNewer(players.value()->latest().sequence(), milliseconds(1000));
    REQUIRE_ERROR(ctx, waited, ErrorCode::ChannelClosed);
    CHECK(ctx, waited.error().context.find("ProcessTerminated") != std::string::npos);
    const auto lastGood = players.value()->latestValid();
    REQUIRE(ctx, lastGood.isValid());
    CHECK(ctx, matchesPlayer(lastGood.value()->at(7), 7));
}

void testValidationRetriesWithinRun(TestContext& ctx, const TestEnvironment& env) {
    LAUNCH(ctx, env, session);
    auto run = [&](std::uint32_t attempts, std::uint64_t& failures, std::uint64_t& successes) -> bool {
        dai::SessionConfig config;
        config.maxConsecutiveFailures = 0; // Never stop in this test.
        auto attached = dai::AcquisitionSession::attach(session->pid(), config);
        if (!attached) {
            return false;
        }
        std::atomic<int> calls{0};
        dai::AcquisitionPoint point = telemetryPoint(*session);
        point.attemptsPerRun = attempts;
        point.validate = [&calls](const dai::Sample&) -> dai::Result<void> {
            // Every first call of a pair fails: a read that keeps landing mid-update.
            return ++calls % 2 == 1 ? dai::Result<void>{dai::makeError(ErrorCode::ValidationFailed, "odd call")}
                                    : dai::Result<void>{};
        };
        point.interval = milliseconds(3);
        auto channel = attached.value()->addPoint(point);
        if (!channel || !attached.value()->start()) {
            return false;
        }
        std::this_thread::sleep_for(milliseconds(150));
        (void)attached.value()->stop();
        const dai::PointStatus status = attached.value()->status().points.front();
        failures = status.task.failures;
        successes = status.task.successes;
        return true;
    };
    std::uint64_t failures = 0, successes = 0;
    REQUIRE(ctx, run(2, failures, successes));
    ctx.note("attemptsPerRun 2: " + std::to_string(successes) + " ok, " + std::to_string(failures) + " failed");
    CHECK(ctx, failures == 0u && successes > atLeast(10)); // Second attempt always succeeds.

    REQUIRE(ctx, run(1, failures, successes));
    ctx.note("attemptsPerRun 1: " + std::to_string(successes) + " ok, " + std::to_string(failures) + " failed");
    CHECK(ctx, failures > atLeast(10) && successes > atLeast(10)); // Alternating: one run fails, the next succeeds.
}

void testStopAndDestructorCloseChannels(TestContext& ctx, const TestEnvironment& env) {
    LAUNCH(ctx, env, session);
    std::shared_ptr<const dai::SampleChannel> kept;
    {
        auto attached = dai::AcquisitionSession::attach(session->pid());
        REQUIRE_OK(ctx, attached);
        auto channel = attached.value()->addPoint(playersPoint(*session));
        REQUIRE_OK(ctx, channel);
        kept = channel.value();
        REQUIRE_OK(ctx, attached.value()->start());
        REQUIRE_OK(ctx, kept->waitForNewer(0, milliseconds(2000)));

        REQUIRE_OK(ctx, attached.value()->stop());
        REQUIRE_OK(ctx, attached.value()->stop()); // Idempotent.
        auto restart = attached.value()->start();
        REQUIRE_ERROR(ctx, restart, ErrorCode::InvalidState);
        CHECK(ctx, kept->status().closed);
        REQUIRE(ctx, kept->status().closeReason.has_value());
        CHECK(ctx, kept->status().closeReason->code == ErrorCode::Cancelled);
        CHECK(ctx, attached.value()->status().stopped);
    }
    // The session is gone; the consumer's channel and its last snapshot remain valid.
    REQUIRE(ctx, kept->latest().isValid());
    CHECK(ctx, matchesPlayer(kept->latest().value()->at(0), 0));

    // Destroying a running session wakes a blocked consumer.
    auto attached = dai::AcquisitionSession::attach(session->pid());
    REQUIRE_OK(ctx, attached);
    auto channel = attached.value()->addPoint(playersPoint(*session));
    REQUIRE_OK(ctx, channel);
    REQUIRE_OK(ctx, attached.value()->start());
    std::shared_ptr<const dai::SampleChannel> consumerChannel = channel.value();
    std::atomic<bool> sawClose{false};
    std::thread consumer([&] {
        std::uint64_t last = 0;
        for (;;) {
            auto next = consumerChannel->waitForNewer(last, milliseconds(5000));
            if (!next) {
                sawClose = next.error().code == ErrorCode::ChannelClosed;
                return;
            }
            last = next->sequence();
        }
    });
    std::this_thread::sleep_for(milliseconds(50));
    const auto destroyStarted = std::chrono::steady_clock::now();
    attached.value().reset();
    consumer.join();
    const auto took = std::chrono::steady_clock::now() - destroyStarted;
    CHECK(ctx, sawClose.load());
    CHECK(ctx, took < within(milliseconds(1000)));
}

void testSessionFailureBackoff(TestContext& ctx, const TestEnvironment& env) {
    LAUNCH(ctx, env, session);
    dai::SessionConfig config;
    config.maxConsecutiveFailures = 0; // Never stop: rely on backoff alone.
    config.failureBackoff.enabled = true;
    config.failureBackoff.multiplier = 2.0;
    config.failureBackoff.maxDelay = milliseconds(40);
    auto attached = dai::AcquisitionSession::attach(session->pid(), config);
    REQUIRE_OK(ctx, attached);
    dai::AcquisitionPoint point = telemetryPoint(*session); // 2 ms interval
    auto channel = attached.value()->addPoint(point);
    REQUIRE_OK(ctx, channel);
    REQUIRE_OK(ctx, attached.value()->start());
    REQUIRE_OK(ctx, channel.value()->waitForNewer(0, milliseconds(2000)));

    TARGET_COMMAND(ctx, session, "kill 2", killed);
    REQUIRE(ctx, session->waitForExit(5000));
    std::this_thread::sleep_for(milliseconds(400));
    const dai::PointStatus status = attached.value()->status().points.front();
    REQUIRE_OK(ctx, attached.value()->stop());

    ctx.note(std::to_string(status.task.failures) + " failed attempts in ~400 ms after the target died (" +
             std::to_string(status.task.backoffDelays) + " backoff delays, now " +
             std::to_string(std::chrono::duration_cast<milliseconds>(status.task.currentBackoff).count()) + " ms)");
    CHECK(ctx, !status.stoppedByFailures);
    CHECK(ctx, status.task.failures >= 3u && status.task.failures <= 20u); // ~200 without backoff.
    CHECK(ctx, status.task.currentBackoff == milliseconds(40));
    CHECK(ctx, status.channel.failuresPublished == 1u); // Still one failure snapshot for consumers.
}

void testSessionPublishOnlyChanges(TestContext& ctx, const TestEnvironment& env) {
    LAUNCH(ctx, env, session);
    auto attached = dai::AcquisitionSession::attach(session->pid());
    REQUIRE_OK(ctx, attached);
    dai::AcquisitionPoint point = playersPoint(*session); // Static data, read every 10 ms.
    point.publishOnlyChanges = true;
    point.staleAfter = milliseconds(50);
    auto channel = attached.value()->addPoint(point);
    REQUIRE_OK(ctx, channel);
    REQUIRE_OK(ctx, attached.value()->start());
    REQUIRE_OK(ctx, channel.value()->waitForNewer(0, milliseconds(2000)));

    std::this_thread::sleep_for(milliseconds(300)); // 6x staleAfter of unchanged data.
    const dai::PointStatus steady = attached.value()->status().points.front();
    const auto latest = channel.value()->latest();
    ctx.note(std::to_string(steady.task.runs) + " runs, " + std::to_string(steady.channel.valuesPublished) +
             " snapshot(s), " + std::to_string(steady.channel.confirmations) + " confirmations");
    CHECK(ctx, steady.task.runs >= atLeast(20));
    CHECK(ctx, steady.channel.latestSequence == 1u);         // One snapshot for unchanged data.
    // Task and channel counters are separate snapshots: a run in progress may
    // already have confirmed (channel) before it is counted as a success
    // (task). Allow exactly that one run; the exact check follows after stop().
    CHECK(ctx, steady.channel.confirmations + 1 >= steady.task.successes);
    CHECK(ctx, steady.channel.confirmations <= steady.task.successes);
    CHECK(ctx, latest.isValid() && matchesPlayer(latest.value()->at(7), 7)); // Valid...
    CHECK(ctx, channel.value()->freshness(latest) == dai::transport::Freshness::Fresh); // ...and Fresh.
    CHECK(ctx, latest.age() > milliseconds(250));

    // The target changes one byte (player 2's flags): a new snapshot follows.
    const std::uint64_t flagsOffset = 2 * sizeof(ts::PlayerRecord) + offsetof(ts::PlayerRecord, flags);
    TARGET_COMMAND(ctx, session, "write structs " + std::to_string(flagsOffset) + " 7F", wrote);
    auto next = channel.value()->waitForNewer(1, milliseconds(2000));
    REQUIRE_OK(ctx, next);
    CHECK(ctx, next->sequence() == 2u);
    CHECK(ctx, next->value()->at(2).find("flags")->asUnsigned() == 0x7Fu);
    CHECK(ctx, matchesPlayer(next->value()->at(3), 3)); // Everything else unchanged.

    // Acquisition stops: nothing is in flight, so the counters must agree
    // exactly - every successful run either published or confirmed.
    REQUIRE_OK(ctx, attached.value()->stop());
    const dai::PointStatus stopped = attached.value()->status().points.front();
    CHECK(ctx, stopped.channel.valuesPublished + stopped.channel.confirmations == stopped.task.successes);
    CHECK(ctx, stopped.channel.valuesPublished == 2u);
    // ...and the unchanged data becomes Stale.
    std::this_thread::sleep_for(milliseconds(80));
    CHECK(ctx, channel.value()->freshness(channel.value()->latest()) == dai::transport::Freshness::Stale);
}

const TestCase kTests[] = {
    {"Unified.OneLibraryAllModules", testOneLibraryAllModules},
    {"Unified.SharedWin32Helpers", testSharedWin32HelpersStillDescribeErrors},
    {"Session.AttachErrors", testAttachErrors},
    {"Session.AddPointValidation", testAddPointValidation},
    {"Session.EndToEnd", testEndToEndThroughSession},
    {"Session.TargetDeathStopsAllWork", testTargetDeathStopsAllWork},
    {"Session.ValidationRetriesWithinRun", testValidationRetriesWithinRun},
    {"Session.StopAndDestructorCloseChannels", testStopAndDestructorCloseChannels},
    {"Session.FailureBackoff", testSessionFailureBackoff},
    {"Session.PublishOnlyChanges", testSessionPublishOnlyChanges},
};

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    return runTests("DAI Module G (unified library) tests", std::begin(kTests), std::end(kTests), argc, argv);
}
