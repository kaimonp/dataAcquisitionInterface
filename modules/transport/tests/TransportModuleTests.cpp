// TransportModuleTests.cpp - Tests for Module F (Data Transport).
//
// Organised by the six priorities: immutable snapshots, producer/consumer
// synchronization, multiple simultaneous readers, timestamps and sequence
// numbers, no partially published data, and consumer behaviour when updates
// stop. No target process is needed (the pipeline tests cover live data).
//
// Usage: TransportModuleTests.exe [--filter <substring>]

#include "dai/testing/TestHarness.h"
#include "dai/transport/Snapshot.h"
#include "dai/transport/SnapshotChannel.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <iterator>
#include <set>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

using namespace dai;
using namespace dai::transport;
using namespace dai::testing;
using namespace std::chrono_literals;
using std::chrono::milliseconds;

namespace {

template <typename T>
typename SnapshotChannel<T>::Pointer makeChannel(TestContext& ctx, ChannelConfig config) {
    auto channel = SnapshotChannel<T>::create(std::move(config));
    if (!channel) {
        ctx.fail("create failed: " + channel.error().describe());
        return nullptr;
    }
    return channel.value();
}

ChannelConfig named(const char* name) {
    ChannelConfig config;
    config.name = name;
    return config;
}

// 8 KiB payload whose every element encodes the same value; a torn read would
// show elements from two different publications.
struct Frame {
    std::array<std::uint64_t, 1024> words;
    static Frame of(std::uint64_t value) {
        Frame frame;
        frame.words.fill(value * 0x9E3779B97F4A7C15ull);
        return frame;
    }
    bool uniform() const {
        for (std::uint64_t word : words) {
            if (word != words[0]) {
                return false;
            }
        }
        return true;
    }
};

// ---------------------------------------------------------------- configuration

void testCreateAndEmptyChannel(TestContext& ctx, const TestEnvironment&) {
    auto unnamed = SnapshotChannel<int>::create(ChannelConfig{});
    REQUIRE_ERROR(ctx, unnamed, ErrorCode::InvalidArgument);
    ChannelConfig negative = named("n");
    negative.staleAfter = -1ms;
    auto badStale = SnapshotChannel<int>::create(negative);
    REQUIRE_ERROR(ctx, badStale, ErrorCode::InvalidArgument);

    auto channel = makeChannel<int>(ctx, named("empty"));
    REQUIRE(ctx, channel != nullptr);
    const Snapshot<int> nothing = channel->latest();
    CHECK(ctx, nothing.empty() && nothing.sequence() == 0u && !nothing.isValid());
    CHECK(ctx, nothing.value() == nullptr && !nothing.error().has_value());
    CHECK(ctx, channel->latestValid().empty());
    CHECK(ctx, channel->freshness(nothing) == Freshness::NoData);
    CHECK(ctx, channel->status().latestSequence == 0u && !channel->status().closed);
    auto noHistory = channel->readSince(0);
    REQUIRE_ERROR(ctx, noHistory, ErrorCode::InvalidState);
}

// ---------------------------------------------------------------- 1. immutable snapshots

void testSnapshotsAreImmutable(TestContext& ctx, const TestEnvironment&) {
    static_assert(std::is_same_v<decltype(std::declval<Snapshot<std::string>>().value()), const std::string*>,
                  "consumers only ever get const access");

    auto channel = makeChannel<std::vector<int>>(ctx, named("immutable"));
    REQUIRE(ctx, channel != nullptr);
    std::vector<int> source = {1, 2, 3};
    auto first = channel->publish(source);
    REQUIRE_OK(ctx, first);
    source.push_back(4); // The producer's own copy changing later has no effect.

    const Snapshot<std::vector<int>> held = channel->latest();
    const std::vector<int>* address = held.value();
    for (int i = 0; i < 50; ++i) {
        REQUIRE_OK(ctx, channel->publish(std::vector<int>(1000, i)));
    }
    CHECK(ctx, held.sequence() == 1u);
    CHECK(ctx, held.value() == address); // Same storage, never reallocated.
    CHECK(ctx, *held.value() == (std::vector<int>{1, 2, 3}));
    CHECK(ctx, held.sameAs(first.value()));
    CHECK(ctx, !held.sameAs(channel->latest()));

    // Copies share the record; they are handles, not deep copies.
    const Snapshot<std::vector<int>> copy = held;
    CHECK(ctx, copy.value() == held.value());

    // A held snapshot outlives the channel itself.
    Snapshot<std::vector<int>> survivor = channel->latest();
    channel.reset();
    CHECK(ctx, survivor.sequence() == 51u && survivor.value()->size() == 1000u && (*survivor.value())[0] == 49);
}

// ---------------------------------------------------------------- 2. producer/consumer synchronization

void testWaitForNewer(TestContext& ctx, const TestEnvironment&) {
    auto channel = makeChannel<int>(ctx, named("wait"));
    REQUIRE(ctx, channel != nullptr);

    // Consumer blocks until the producer publishes.
    std::thread producer([&] {
        std::this_thread::sleep_for(30ms);
        (void)channel->publish(7);
    });
    const auto started = Clock::now();
    auto received = channel->waitForNewer(0, 2000ms);
    const auto waited = Clock::now() - started;
    producer.join();
    REQUIRE_OK(ctx, received);
    CHECK(ctx, received->sequence() == 1u && *received->value() == 7);
    CHECK(ctx, waited >= 25ms && waited < within(1000ms));

    // Already newer: returns immediately.
    auto immediate = channel->waitForNewer(0, 2000ms);
    REQUIRE_OK(ctx, immediate);
    CHECK(ctx, immediate->sequence() == 1u);

    // Nothing newer: Timeout after about the requested time.
    const auto timeoutStart = Clock::now();
    auto timeout = channel->waitForNewer(1, 50ms);
    const auto timeoutTook = Clock::now() - timeoutStart;
    REQUIRE_ERROR(ctx, timeout, ErrorCode::Timeout);
    CHECK(ctx, timeoutTook >= 45ms && timeoutTook < within(1000ms));
}

void testOrderingRules(TestContext& ctx, const TestEnvironment&) {
    auto channel = makeChannel<int>(ctx, named("ordering"));
    REQUIRE(ctx, channel != nullptr);
    const auto t0 = Clock::now();
    REQUIRE_OK(ctx, channel->publish(1, t0));
    auto older = channel->publish(2, t0 - 1ms);
    REQUIRE_ERROR(ctx, older, ErrorCode::InvalidArgument);
    auto future = channel->publish(3, Clock::now() + 1s);
    REQUIRE_ERROR(ctx, future, ErrorCode::InvalidArgument);
    REQUIRE_OK(ctx, channel->publish(4, t0)); // Equal time is allowed.
    CHECK(ctx, channel->latest().sequence() == 2u);
    CHECK(ctx, *channel->latest().value() == 4);
    CHECK(ctx, channel->status().rejectedPublications == 2u);
}

void testConcurrentProducers(TestContext& ctx, const TestEnvironment&) {
    ChannelConfig config = named("producers");
    config.historyCapacity = 10000;
    auto channel = makeChannel<int>(ctx, config);
    REQUIRE(ctx, channel != nullptr);
    constexpr int kProducers = 4;
    constexpr int kEach = 500;
    std::atomic<int> rejected{0};
    std::vector<std::thread> producers;
    for (int p = 0; p < kProducers; ++p) {
        producers.emplace_back([&, p] {
            for (int i = 0; i < kEach; ++i) {
                // Default acquisition time: assigned under the channel lock, so
                // concurrent producers are never out of order.
                if (!channel->publish(p * kEach + i)) {
                    ++rejected;
                }
            }
        });
    }
    for (std::thread& producer : producers) {
        producer.join();
    }
    auto history = channel->readSince(0);
    REQUIRE_OK(ctx, history);
    std::set<int> values;
    bool contiguous = true;
    for (std::size_t i = 0; i < history->snapshots.size(); ++i) {
        contiguous = contiguous && history->snapshots[i].sequence() == i + 1;
        values.insert(*history->snapshots[i].value());
    }
    CHECK(ctx, rejected == 0);
    CHECK(ctx, contiguous);
    CHECK(ctx, values.size() == static_cast<std::size_t>(kProducers * kEach)); // Every value exactly once.
    bool timesOrdered = true;
    for (std::size_t i = 1; i < history->snapshots.size(); ++i) {
        timesOrdered = timesOrdered &&
                       history->snapshots[i].acquisitionTime() >= history->snapshots[i - 1].acquisitionTime();
    }
    CHECK(ctx, timesOrdered);

    // Explicit acquisition times are validated; a time older than the latest is rejected.
    auto strict = makeChannel<int>(ctx, named("explicit"));
    REQUIRE(ctx, strict != nullptr);
    // Explicit, clearly separated times: two back-to-back Clock::now() calls can be equal.
    const auto acquired = Clock::now();
    REQUIRE_OK(ctx, strict->publish(1, acquired));
    auto late = strict->publish(2, acquired - 1ms);
    REQUIRE_ERROR(ctx, late, ErrorCode::InvalidArgument);
    CHECK(ctx, strict->status().rejectedPublications == 1u);
}

// ---------------------------------------------------------------- 3. multiple simultaneous readers

void testManyReadersMonotonic(TestContext& ctx, const TestEnvironment&) {
    auto channel = makeChannel<std::uint64_t>(ctx, named("readers"));
    REQUIRE(ctx, channel != nullptr);
    constexpr int kReaders = 8;
    constexpr std::uint64_t kPublications = 3000;

    std::atomic<int> violations{0};
    std::vector<std::uint64_t> lastSeen(kReaders, 0);
    std::vector<std::uint64_t> received(kReaders, 0);
    std::vector<std::thread> readers;
    for (int r = 0; r < kReaders; ++r) {
        readers.emplace_back([&, r] {
            std::uint64_t last = 0;
            for (;;) {
                // Half the readers block, half poll latest().
                Snapshot<std::uint64_t> snapshot;
                if (r % 2 == 0) {
                    auto next = channel->waitForNewer(last, 2000ms);
                    if (!next) {
                        violations += next.error().code == ErrorCode::ChannelClosed ? 0 : 1;
                        break;
                    }
                    snapshot = next.value();
                } else {
                    // Observe "closed" before reading: the producer publishes its
                    // final snapshot before closing, so a closed channel's latest
                    // snapshot is final. (Checking after reading would race.)
                    const bool closedBeforeRead = channel->status().closed;
                    snapshot = channel->latest();
                    if (snapshot.sequence() == last) {
                        if (closedBeforeRead) {
                            break;
                        }
                        std::this_thread::yield();
                        continue;
                    }
                }
                // Strictly increasing per reader; value matches its sequence.
                violations += snapshot.sequence() > last && *snapshot.value() == snapshot.sequence() * 10 ? 0 : 1;
                last = snapshot.sequence();
                ++received[r];
            }
            lastSeen[r] = last;
        });
    }
    for (std::uint64_t i = 1; i <= kPublications; ++i) {
        REQUIRE_OK(ctx, channel->publish(i * 10));
    }
    channel->close();
    for (std::thread& reader : readers) {
        reader.join();
    }
    std::uint64_t minimum = kPublications;
    for (int r = 0; r < kReaders; ++r) {
        CHECK(ctx, lastSeen[r] == kPublications); // Every reader reaches the final snapshot.
        minimum = std::min(minimum, received[r]);
    }
    ctx.note(std::to_string(kReaders) + " readers; fewest snapshots seen by one reader: " + std::to_string(minimum) +
             " of " + std::to_string(kPublications) + " (latest-value semantics may skip)");
    CHECK(ctx, violations == 0);
}

void testHistoryForConsumersThatNeedEverySnapshot(TestContext& ctx, const TestEnvironment&) {
    ChannelConfig config = named("history");
    config.historyCapacity = 5;
    auto channel = makeChannel<int>(ctx, config);
    REQUIRE(ctx, channel != nullptr);
    for (int i = 1; i <= 12; ++i) {
        REQUIRE_OK(ctx, channel->publish(i));
    }
    auto fromStart = channel->readSince(0);
    REQUIRE_OK(ctx, fromStart);
    CHECK(ctx, fromStart->snapshots.size() == 5u);
    CHECK(ctx, fromStart->snapshots.front().sequence() == 8u && fromStart->snapshots.back().sequence() == 12u);
    CHECK(ctx, fromStart->missed == 7u); // Sequences 1-7 already dropped: the consumer knows it fell behind.

    auto caughtUp = channel->readSince(9);
    REQUIRE_OK(ctx, caughtUp);
    CHECK(ctx, caughtUp->snapshots.size() == 3u && caughtUp->missed == 0u);
    auto nothingNew = channel->readSince(12);
    REQUIRE_OK(ctx, nothingNew);
    CHECK(ctx, nothingNew->snapshots.empty() && nothingNew->missed == 0u);

    // A reader that keeps up sees every snapshot exactly once.
    ChannelConfig big = named("history-big");
    big.historyCapacity = 64;
    auto complete = makeChannel<int>(ctx, big);
    REQUIRE(ctx, complete != nullptr);
    std::vector<std::uint64_t> seen;
    std::thread reader([&] {
        std::uint64_t last = 0;
        while (true) {
            auto next = complete->waitForNewer(last, 2000ms);
            if (!next) {
                break;
            }
            auto batch = complete->readSince(last);
            if (!batch) {
                break;
            }
            for (const Snapshot<int>& snapshot : batch->snapshots) {
                seen.push_back(snapshot.sequence());
            }
            last = batch->snapshots.empty() ? last : batch->snapshots.back().sequence();
            if (batch->missed != 0) {
                seen.push_back(0); // Marker: would indicate loss.
            }
        }
    });
    for (int i = 1; i <= 500; ++i) {
        REQUIRE_OK(ctx, complete->publish(i));
        if (i % 50 == 0) {
            std::this_thread::sleep_for(1ms);
        }
    }
    std::this_thread::sleep_for(20ms);
    complete->close();
    reader.join();
    bool exact = seen.size() == 500;
    for (std::size_t i = 0; exact && i < seen.size(); ++i) {
        exact = seen[i] == i + 1;
    }
    CHECK(ctx, exact);
}

// ---------------------------------------------------------------- 4. timestamps and sequence numbers

void testTimestampsAndSequences(TestContext& ctx, const TestEnvironment&) {
    auto channel = makeChannel<int>(ctx, named("timestamps"));
    REQUIRE(ctx, channel != nullptr);
    const auto wallBefore = WallClock::now();
    std::vector<Snapshot<int>> published;
    for (int i = 0; i < 20; ++i) {
        const auto acquired = Clock::now();
        std::this_thread::sleep_for(1ms); // Publication happens after acquisition.
        auto snapshot = i % 4 == 3 ? channel->publishFailure(makeError(ErrorCode::Timeout, "t" + std::to_string(i)), acquired)
                                   : channel->publish(i, acquired);
        REQUIRE_OK(ctx, snapshot);
        published.push_back(snapshot.value());
    }
    const auto wallAfter = WallClock::now();

    bool ok = true;
    for (std::size_t i = 0; i < published.size(); ++i) {
        const Snapshot<int>& s = published[i];
        ok = ok && s.sequence() == i + 1 && s.acquisitionTime() <= s.publishTime() &&
             s.publishTime() - s.acquisitionTime() >= 1ms && s.wallTime() >= wallBefore && s.wallTime() <= wallAfter;
        if (i > 0) {
            ok = ok && s.acquisitionTime() >= published[i - 1].acquisitionTime() &&
                 s.publishTime() >= published[i - 1].publishTime();
        }
    }
    CHECK(ctx, ok);
    // Failures take sequence numbers too, so consumers see every state change in order.
    CHECK(ctx, !published[3].isValid() && published[3].error()->code == ErrorCode::Timeout);
    CHECK(ctx, published[3].consecutiveFailures() == 1u && published[4].consecutiveFailures() == 0u);
    CHECK(ctx, published.back().age(published.back().acquisitionTime() + 5ms) == 5ms);

    const ChannelStatus status = channel->status();
    CHECK(ctx, status.latestSequence == 20u && status.valuesPublished == 15u && status.failuresPublished == 5u);
    REQUIRE(ctx, status.lastPublishTime.has_value());
    CHECK(ctx, *status.lastPublishTime == published.back().publishTime());
}

// ---------------------------------------------------------------- 5. no partially published data

void testNoPartialPublication(TestContext& ctx, const TestEnvironment&) {
    auto channel = makeChannel<Frame>(ctx, named("frames"));
    REQUIRE(ctx, channel != nullptr);
    std::atomic<bool> done{false};
    std::atomic<std::uint64_t> checked{0};
    std::atomic<int> torn{0};
    std::atomic<int> mismatched{0};
    std::vector<std::thread> readers;
    for (int r = 0; r < 6; ++r) {
        readers.emplace_back([&] {
            while (!done) {
                const Snapshot<Frame> snapshot = channel->latest();
                if (snapshot.empty()) {
                    continue;
                }
                const Frame& frame = *snapshot.value();
                torn += frame.uniform() ? 0 : 1;
                mismatched += frame.words[0] == Frame::of(snapshot.sequence()).words[0] ? 0 : 1;
                ++checked;
            }
        });
    }
    for (std::uint64_t i = 1; i <= 5000; ++i) {
        REQUIRE_OK(ctx, channel->publish(Frame::of(i)));
    }
    done = true;
    for (std::thread& reader : readers) {
        reader.join();
    }
    ctx.note(std::to_string(checked.load()) + " 8 KiB snapshots verified by 6 readers during 5000 publications");
    CHECK(ctx, torn == 0);
    CHECK(ctx, mismatched == 0); // Metadata (sequence) always belongs to the same publication as the payload.
    CHECK(ctx, checked > atLeast(1000));
}

// ---------------------------------------------------------------- validity, failures, coalescing

void testFailuresAndLatestValid(TestContext& ctx, const TestEnvironment&) {
    auto channel = makeChannel<int>(ctx, named("validity"));
    REQUIRE(ctx, channel != nullptr);
    REQUIRE_OK(ctx, channel->publish(42));
    auto failure = channel->publishFailure(makeError(ErrorCode::MemoryInaccessible, "read failed"));
    REQUIRE_OK(ctx, failure);

    const Snapshot<int> latest = channel->latest();
    CHECK(ctx, latest.sequence() == 2u && !latest.isValid() && latest.value() == nullptr);
    REQUIRE(ctx, latest.error().has_value());
    CHECK(ctx, latest.error()->code == ErrorCode::MemoryInaccessible); // The producer's stage-specific error.
    CHECK(ctx, channel->freshness(latest) == Freshness::Failed);

    const Snapshot<int> lastGood = channel->latestValid();
    CHECK(ctx, lastGood.sequence() == 1u && *lastGood.value() == 42);
    CHECK(ctx, channel->freshness(lastGood) == Freshness::Fresh);

    REQUIRE_OK(ctx, channel->publish(43));
    CHECK(ctx, channel->latestValid().sequence() == 3u);
    CHECK(ctx, channel->status().consecutiveFailures == 0u);
}

void testRepeatedFailuresCoalesced(TestContext& ctx, const TestEnvironment&) {
    auto channel = makeChannel<int>(ctx, named("coalesce"));
    REQUIRE(ctx, channel != nullptr);
    REQUIRE_OK(ctx, channel->publish(1));

    std::atomic<int> wakeups{0};
    std::atomic<bool> stopWaiting{false};
    std::thread consumer([&] {
        std::uint64_t last = 1;
        while (!stopWaiting) {
            auto next = channel->waitForNewer(last, 20ms);
            if (next) {
                ++wakeups;
                last = next->sequence();
            }
        }
    });
    // The target exited: every scheduled run fails the same way.
    for (int i = 0; i < 100; ++i) {
        REQUIRE_OK(ctx, channel->publishFailure(makeError(ErrorCode::ProcessTerminated, "run " + std::to_string(i))));
    }
    std::this_thread::sleep_for(60ms);
    const ChannelStatus coalesced = channel->status();
    CHECK(ctx, coalesced.latestSequence == 2u);    // One failure snapshot, not 100.
    CHECK(ctx, coalesced.failuresPublished == 1u);
    CHECK(ctx, coalesced.failuresSuppressed == 99u);
    CHECK(ctx, coalesced.consecutiveFailures == 100u);
    CHECK(ctx, wakeups == 1);                       // Consumers are not woken for repeats.
    CHECK(ctx, channel->latest().error()->context == "run 0"); // First occurrence kept.

    // A different failure is a real state change and is published.
    REQUIRE_OK(ctx, channel->publishFailure(makeError(ErrorCode::AccessDenied, "denied")));
    CHECK(ctx, channel->status().latestSequence == 3u);
    std::this_thread::sleep_for(60ms); // Let the consumer take it before the next change.
    // Recovery resets the count.
    REQUIRE_OK(ctx, channel->publish(2));
    CHECK(ctx, channel->status().consecutiveFailures == 0u && channel->latest().isValid());
    std::this_thread::sleep_for(60ms);
    stopWaiting = true;
    consumer.join();
    CHECK(ctx, wakeups == 3);

    // With coalescing off, every failure is its own snapshot.
    ChannelConfig verbose = named("verbose");
    verbose.coalesceRepeatedFailures = false;
    auto uncoalesced = makeChannel<int>(ctx, verbose);
    REQUIRE(ctx, uncoalesced != nullptr);
    for (int i = 0; i < 10; ++i) {
        REQUIRE_OK(ctx, uncoalesced->publishFailure(makeError(ErrorCode::ProcessTerminated, "x")));
    }
    CHECK(ctx, uncoalesced->status().latestSequence == 10u && uncoalesced->status().failuresSuppressed == 0u);
    CHECK(ctx, uncoalesced->latest().consecutiveFailures() == 10u);
}

// ---------------------------------------------------------------- 6. consumer behaviour when updates stop

void testStaleWhenUpdatesStop(TestContext& ctx, const TestEnvironment&) {
    ChannelConfig config = named("stale");
    config.staleAfter = 50ms;
    auto channel = makeChannel<int>(ctx, config);
    REQUIRE(ctx, channel != nullptr);
    REQUIRE_OK(ctx, channel->publish(5));
    const Snapshot<int> snapshot = channel->latest();
    CHECK(ctx, channel->freshness(snapshot) == Freshness::Fresh);

    // The producer goes quiet.
    std::this_thread::sleep_for(80ms);
    const Snapshot<int> later = channel->latest();
    CHECK(ctx, later.sameAs(snapshot));  // Still readable, unchanged, never cleared.
    CHECK(ctx, channel->freshness(later) == Freshness::Stale);
    CHECK(ctx, later.age() >= 80ms);
    auto waiting = channel->waitForNewer(later.sequence(), 30ms);
    REQUIRE_ERROR(ctx, waiting, ErrorCode::Timeout);

    // Freshness is evaluated against a caller-supplied time, so it is deterministic.
    CHECK(ctx, channel->freshness(snapshot, snapshot.acquisitionTime() + 50ms) == Freshness::Fresh);
    CHECK(ctx, channel->freshness(snapshot, snapshot.acquisitionTime() + 51ms) == Freshness::Stale);

    // Updates resume: fresh again.
    REQUIRE_OK(ctx, channel->publish(6));
    CHECK(ctx, channel->freshness(channel->latest()) == Freshness::Fresh);

    // Without staleAfter, data never becomes stale.
    auto never = makeChannel<int>(ctx, named("never-stale"));
    REQUIRE(ctx, never != nullptr);
    REQUIRE_OK(ctx, never->publish(1));
    CHECK(ctx, never->freshness(never->latest(), Clock::now() + 24h) == Freshness::Fresh);
}

void testCloseWakesConsumers(TestContext& ctx, const TestEnvironment&) {
    auto channel = makeChannel<int>(ctx, named("close"));
    REQUIRE(ctx, channel != nullptr);
    REQUIRE_OK(ctx, channel->publish(1));

    std::atomic<int> closedResults{0};
    std::atomic<long long> slowestWakeMs{0};
    std::vector<std::thread> waiters;
    std::atomic<Clock::rep> closedAt{0};
    for (int i = 0; i < 4; ++i) {
        waiters.emplace_back([&] {
            auto result = channel->waitForNewer(1, 10000ms);
            const auto woke = Clock::now().time_since_epoch().count();
            if (!result && result.error().code == ErrorCode::ChannelClosed &&
                result.error().context.find("target exited") != std::string::npos) {
                ++closedResults;
            }
            const auto latency = std::chrono::duration_cast<milliseconds>(Clock::duration(woke - closedAt.load())).count();
            slowestWakeMs = std::max(slowestWakeMs.load(), static_cast<long long>(latency));
        });
    }
    std::this_thread::sleep_for(30ms);
    closedAt = Clock::now().time_since_epoch().count();
    channel->close(makeError(ErrorCode::ProcessTerminated, "target exited"));
    for (std::thread& waiter : waiters) {
        waiter.join();
    }
    ctx.note("slowest waiter woke " + std::to_string(slowestWakeMs.load()) + " ms after close");
    CHECK(ctx, closedResults == 4);
    CHECK(ctx, slowestWakeMs < withinValue(500));

    // The last value stays readable; publishing is refused; close is idempotent.
    CHECK(ctx, channel->latest().sequence() == 1u && *channel->latest().value() == 1);
    auto afterClose = channel->publish(2);
    REQUIRE_ERROR(ctx, afterClose, ErrorCode::ChannelClosed);
    channel->close(makeError(ErrorCode::Timeout, "second reason ignored"));
    REQUIRE(ctx, channel->status().closeReason.has_value());
    CHECK(ctx, channel->status().closeReason->code == ErrorCode::ProcessTerminated);
    // A consumer behind the latest snapshot still receives it after close.
    auto pending = channel->waitForNewer(0, 10ms);
    REQUIRE_OK(ctx, pending);
    CHECK(ctx, pending->sequence() == 1u);
}

// ---------------------------------------------------------------- change-only publishing

void testUnchangedValuesNotRepublished(TestContext& ctx, const TestEnvironment&) {
    auto channel = makeChannel<std::vector<int>>(ctx, named("changes"));
    REQUIRE(ctx, channel != nullptr);
    auto first = channel->publishIfChanged({1, 2, 3});
    REQUIRE_OK(ctx, first);
    CHECK(ctx, first->sequence() == 1u); // Nothing to compare with: published.

    std::atomic<int> wakeups{0};
    std::atomic<bool> stop{false};
    std::thread consumer([&] {
        std::uint64_t last = 1;
        while (!stop) {
            if (auto next = channel->waitForNewer(last, 10ms)) {
                ++wakeups;
                last = next->sequence();
            }
        }
    });
    for (int i = 0; i < 50; ++i) {
        auto repeat = channel->publishIfChanged({1, 2, 3});
        REQUIRE_OK(ctx, repeat);
        CHECK(ctx, repeat->sameAs(first.value())); // The existing snapshot, unchanged.
    }
    std::this_thread::sleep_for(30ms);
    ChannelStatus status = channel->status();
    CHECK(ctx, status.latestSequence == 1u && status.valuesPublished == 1u);
    CHECK(ctx, status.confirmations == 50u);
    CHECK(ctx, wakeups == 0); // Consumers are not woken for unchanged data.

    auto different = channel->publishIfChanged({1, 2, 4});
    REQUIRE_OK(ctx, different);
    CHECK(ctx, different->sequence() == 2u);
    std::this_thread::sleep_for(30ms);
    CHECK(ctx, wakeups == 1);
    stop = true;
    consumer.join();

    // publish() still always creates a snapshot, equal or not.
    REQUIRE_OK(ctx, channel->publish({1, 2, 4}));
    CHECK(ctx, channel->status().latestSequence == 3u);
}

void testUnchangedDataStaysValidAndFresh(TestContext& ctx, const TestEnvironment&) {
    ChannelConfig config = named("fresh-unchanged");
    config.staleAfter = 50ms;
    auto channel = makeChannel<int>(ctx, config);
    REQUIRE(ctx, channel != nullptr);
    REQUIRE_OK(ctx, channel->publishIfChanged(7));
    const Snapshot<int> snapshot = channel->latest();

    // Keep acquiring the same value for 3x staleAfter.
    const auto until = Clock::now() + 150ms;
    while (Clock::now() < until) {
        REQUIRE_OK(ctx, channel->publishIfChanged(7));
        std::this_thread::sleep_for(5ms);
    }
    const Snapshot<int> latest = channel->latest();
    CHECK(ctx, latest.sameAs(snapshot));               // Still the original snapshot...
    CHECK(ctx, latest.isValid() && *latest.value() == 7); // ...still valid...
    CHECK(ctx, latest.age() >= 150ms);                 // ...whose own age is large,
    CHECK(ctx, channel->dataAge(latest) < 50ms);       // but the data was just confirmed,
    CHECK(ctx, channel->freshness(latest) == Freshness::Fresh); // so it is Fresh.
    ctx.note("snapshot age " + std::to_string(std::chrono::duration_cast<milliseconds>(latest.age()).count()) +
             " ms, data age " + std::to_string(std::chrono::duration_cast<milliseconds>(channel->dataAge(latest)).count()) +
             " ms, " + std::to_string(channel->status().confirmations) + " confirmations");

    // Acquisition stops: the same data becomes Stale.
    std::this_thread::sleep_for(80ms);
    CHECK(ctx, channel->freshness(latest) == Freshness::Stale);
    // Deterministic boundary, relative to the last confirmation.
    const auto confirmed = *channel->status().lastConfirmedTime;
    CHECK(ctx, channel->freshness(latest, confirmed + 50ms) == Freshness::Fresh);
    CHECK(ctx, channel->freshness(latest, confirmed + 51ms) == Freshness::Stale);

    // An older (superseded) snapshot keeps its own age.
    REQUIRE_OK(ctx, channel->publishIfChanged(8));
    CHECK(ctx, channel->dataAge(snapshot) >= 230ms);
    CHECK(ctx, channel->freshness(snapshot) == Freshness::Stale);
    CHECK(ctx, channel->freshness(channel->latest()) == Freshness::Fresh);
}

void testChangeOnlyStateTransitions(TestContext& ctx, const TestEnvironment&) {
    auto channel = makeChannel<int>(ctx, named("transitions"));
    REQUIRE(ctx, channel != nullptr);
    REQUIRE_OK(ctx, channel->publishIfChanged(5));
    REQUIRE_OK(ctx, channel->publishFailure(makeError(ErrorCode::MemoryInaccessible, "blip")));
    // Same value as before the failure: the state changed (failed -> valid), so it is published.
    auto recovered = channel->publishIfChanged(5);
    REQUIRE_OK(ctx, recovered);
    CHECK(ctx, recovered->sequence() == 3u && recovered->isValid());
    CHECK(ctx, channel->status().consecutiveFailures == 0u);

    // Ordering rules apply to confirmations too.
    const auto now = Clock::now();
    REQUIRE_OK(ctx, channel->publishIfChanged(5, now));
    auto older = channel->publishIfChanged(5, now - 1ms);
    REQUIRE_ERROR(ctx, older, ErrorCode::InvalidArgument);
    auto future = channel->publishIfChanged(5, Clock::now() + 1s);
    REQUIRE_ERROR(ctx, future, ErrorCode::InvalidArgument);

    // Closed: confirmations are refused like publications.
    channel->close();
    auto closed = channel->publishIfChanged(5);
    REQUIRE_ERROR(ctx, closed, ErrorCode::ChannelClosed);
    CHECK(ctx, channel->status().confirmations == 1u);
}

void testChangeOnlyConcurrentProducers(TestContext& ctx, const TestEnvironment&) {
    ChannelConfig config = named("change-producers");
    config.historyCapacity = 100000;
    auto channel = makeChannel<int>(ctx, config);
    REQUIRE(ctx, channel != nullptr);
    // 4 producers each publish values that change only every 10 calls.
    std::vector<std::thread> producers;
    std::atomic<int> errors{0};
    for (int p = 0; p < 4; ++p) {
        producers.emplace_back([&] {
            for (int i = 0; i < 1000; ++i) {
                errors += channel->publishIfChanged(i / 10) ? 0 : 1;
            }
        });
    }
    for (std::thread& producer : producers) {
        producer.join();
    }
    auto history = channel->readSince(0);
    REQUIRE_OK(ctx, history);
    bool noAdjacentDuplicates = true;
    for (std::size_t i = 1; i < history->snapshots.size(); ++i) {
        noAdjacentDuplicates = noAdjacentDuplicates &&
                               *history->snapshots[i].value() != *history->snapshots[i - 1].value();
    }
    const ChannelStatus status = channel->status();
    ctx.note(std::to_string(status.valuesPublished) + " snapshots and " + std::to_string(status.confirmations) +
             " confirmations from 4000 calls");
    CHECK(ctx, errors == 0);
    CHECK(ctx, noAdjacentDuplicates); // Never two consecutive snapshots with equal values.
    CHECK(ctx, status.valuesPublished + status.confirmations == 4000u);
}

const TestCase kTests[] = {
    {"Config.CreateAndEmpty", testCreateAndEmptyChannel},
    {"Immutable.SnapshotsNeverChange", testSnapshotsAreImmutable},
    {"Sync.WaitForNewer", testWaitForNewer},
    {"Sync.OrderingRules", testOrderingRules},
    {"Sync.ConcurrentProducers", testConcurrentProducers},
    {"Readers.ManySimultaneousMonotonic", testManyReadersMonotonic},
    {"Readers.HistoryWithoutLoss", testHistoryForConsumersThatNeedEverySnapshot},
    {"Metadata.TimestampsAndSequences", testTimestampsAndSequences},
    {"Atomic.NoPartialPublication", testNoPartialPublication},
    {"Validity.FailuresAndLatestValid", testFailuresAndLatestValid},
    {"Validity.RepeatedFailuresCoalesced", testRepeatedFailuresCoalesced},
    {"Stopped.StaleWhenUpdatesStop", testStaleWhenUpdatesStop},
    {"Stopped.CloseWakesConsumers", testCloseWakesConsumers},
    {"Changes.UnchangedNotRepublished", testUnchangedValuesNotRepublished},
    {"Changes.UnchangedDataStaysValidAndFresh", testUnchangedDataStaysValidAndFresh},
    {"Changes.StateTransitions", testChangeOnlyStateTransitions},
    {"Changes.ConcurrentProducers", testChangeOnlyConcurrentProducers},
};

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    return runTests("DAI Module F (Data Transport) tests", std::begin(kTests), std::end(kTests), argc, argv);
}
