# Module F: Data Transport (`dai_transport`)

Thread-safe producer/consumer exchange of immutable, timestamped, sequenced
snapshots. It's header-only, because `SnapshotChannel<T>` and `Snapshot<T>`
are templates over the payload type, and it has no dependency on Modules A to
E or on the Windows API.

```
E: PeriodicTask run ─► C: read ─► D: interpret ─► F: channel.publish(value, run.startTime)
                                                         │
                     consumers (any number of threads) ◄─┴─ latest() / waitForNewer() / readSince()
```

## Public headers (`include/dai/transport/`)

| Header | Contents |
|---|---|
| `Snapshot.h` | `Snapshot<T>`: immutable handle with value or error, sequence, timestamps |
| `SnapshotChannel.h` | `SnapshotChannel<T>`, `ChannelConfig`, `ChannelStatus`, `Freshness`, `HistoryRead<T>` |

Dependencies: `dai_common` only (adds `ErrorCode::ChannelClosed`).

## API summary

```cpp
using namespace dai::transport;
auto channel = SnapshotChannel<Reading>::create({"telemetry", /*staleAfter*/ 100ms, /*history*/ 0}).value();

// Producer (e.g. a Module E task)
channel->publish(reading, run.startTime);                  // or publish(reading): time assigned under the lock
channel->publishFailure(readResult.error(), run.startTime); // keeps Module C/D error codes
channel->close(makeError(ErrorCode::ProcessTerminated, "target exited"));

// Consumers (any thread, any number)
Snapshot<Reading> s = channel->latest();                   // never blocks for data
auto next = channel->waitForNewer(s.sequence(), 1000ms);   // Timeout / ChannelClosed
if (next && next->isValid()) use(*next->value(), next->sequence(), next->acquisitionTime());
Freshness f = channel->freshness(s);                       // NoData / Fresh / Stale / Failed
Snapshot<Reading> good = channel->latestValid();           // last successful value
```

| Shared-interface role | Module F |
|---|---|
| Initialization / Configuration | `SnapshotChannel<T>::create(ChannelConfig)` |
| Execution | producer: `publish`, `publishFailure`, `close`; consumer: `latest`, `latestValid`, `waitForNewer`, `readSince` |
| Status | `status()`, `freshness()` |
| Error reporting | `Result<T>`; failure snapshots carry the producer's `Error` |
| Cleanup | `close()`; freed when the last `shared_ptr` is released. Held snapshots stay valid |

## Guarantees

1. **Immutable snapshots.**
   - A record is never modified after publication, and consumers only get
     `const T*`.
   - Copying a `Snapshot` copies a handle, not the data.
   - A held snapshot stays unchanged and alive through later publications,
     and even after the channel itself is destroyed.
2. **Producer/consumer synchronization.**
   - `waitForNewer` blocks on a condition variable, with no polling.
   - `close()` wakes every waiter at once (measured: under 1 ms).
   - Any number of producers may publish concurrently.
3. **Multiple simultaneous readers.**
   - Readers hold the lock only to copy a shared pointer; they never copy the
     value under it.
   - Every reader sees sequence numbers strictly increasing.
   - This is a latest-value channel: a slow reader may skip intermediate
     snapshots. A reader that must see every snapshot uses a history
     (`historyCapacity`) and `readSince()`, which reports exactly how many
     snapshots it `missed`.
4. **Timestamps and sequence numbers.**
   - Sequences go 1, 2, 3, …, and failures take sequence numbers too, so
     every state change is ordered.
   - Each snapshot records `acquisitionTime` (from the producer, e.g. the
     scheduled run's start), `publishTime` (steady clock) and `wallTime`.
   - Acquisition times never go backwards: an explicit time that is older
     than the latest snapshot, or in the future, is rejected with
     InvalidArgument. Without an explicit time, the time is taken under the
     channel's lock, so concurrent producers are never out of order.
5. **No partially published data.** A record is fully built before the lock
   is taken, then published with one shared-pointer assignment. Verified with
   8 KiB payloads: 39,600 reads by 6 threads during 5,000 publications found
   no torn data, and every payload matched its sequence number.
6. **Consumer behavior when updates stop.**

   | Situation | What consumers see |
   |---|---|
   | Producer goes quiet | `latest()` keeps returning the same snapshot, never cleared; `freshness()` turns `Stale` after `staleAfter` (judged by acquisition time); `waitForNewer` times out |
   | Producer reports failures | A failed snapshot carrying the producer's error; `latestValid()` still returns the last good value with its own timestamp |
   | Producer closes | Waiters wake with `ChannelClosed` and the close reason. Any newer snapshot is delivered first; `latest()` stays readable; further publishing is refused |

## Change-only publishing (`publishIfChanged`)

`publishIfChanged(value[, acquisitionTime])` requires `T::operator==`.

When the latest snapshot is valid and equal to `value`:
- **No snapshot is created** and waiting consumers are not woken.
- **A confirmation is recorded instead** (`ChannelStatus::confirmations`,
  `lastConfirmedTime`), and the existing snapshot is returned.
- **Unchanged data stays valid and fresh.** For the latest snapshot,
  `dataAge()` and `freshness()` are measured from its most recent
  confirmation, so data that keeps being re-acquired unchanged remains
  `Fresh`, even though the snapshot itself (`Snapshot::age()`) is old. It
  turns `Stale` only when acquisition stops. An older, superseded snapshot
  keeps its own age.
- **State changes are still published:** a different value, or the same
  value after a failure (failed → valid).
- **Ordering and closing apply to confirmations too:** old or future times
  give InvalidArgument; after `close()`, ChannelClosed.
- **Atomic with concurrent producers.** The comparison runs outside the
  lock, but the decision is committed only if the snapshot it compared with
  is still the latest; otherwise it compares again. Two consecutive
  snapshots are never equal (tested with 4 producers × 1000 calls).

`publish()` is unchanged and always creates a snapshot.

## Repeated failures (excess logging and work)

When an acquisition keeps failing the same way, as after the target exits
(`ProcessTerminated` on every scheduled run), `coalesceRepeatedFailures`
(on by default) keeps it cheap:
- **One snapshot for the first failure.** Repeats with the same `ErrorCode`
  are only counted (`failuresSuppressed`, live `consecutiveFailures`). They
  create no snapshots and don't wake consumers.
- **A real change is still published:** a different error code, or a
  recovery.

In the pipeline test, 10 failed runs after the target was killed became 1
snapshot and 9 suppressed repeats. The producer then closed the channel after
10 consecutive failures. `consecutiveFailures` gives producers that policy
directly.

## Integration instructions

1. CMake: `add_subdirectory(modules/transport)` and
   `target_link_libraries(<target> PRIVATE dai::transport)`. Without CMake:
   add `modules/transport/include` and `common/include` to the include path.
2. Publish from the scheduled task with `run.startTime` as the acquisition
   time, and pass Module C/D errors to `publishFailure` unchanged.
3. Payloads must be movable. `dai::interpretation::StructValue` works as-is,
   and so does any application type.
