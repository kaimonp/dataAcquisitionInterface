// TestTarget.cpp - Controlled, deterministic process used by the DAI module tests.
//
// Usage:
//   TestTarget.exe [--exit-after-ms N] [--exit-code C] [--serve]
//     --exit-after-ms N   Exit after N milliseconds. 0 = no time limit.
//                         Default: 30000 (safety cap so an orphaned target ends).
//     --exit-code C       Exit code used for the timed exit. Default: 0.
//     --serve             Build the memory layout from TestTargetLayout.h and
//                         serve commands on stdin (see below). Without this flag
//                         the process only sleeps (lifetime tests, Module A).
//
// On start it always prints:  TestTarget pid=<pid> exit-after-ms=<N> exit-code=<C>
//
// --serve protocol (line-based, ASCII, one reply line per command):
//   Startup output, after the pid line:
//     PROTOCOL <version>                     layout::kProtocolVersion
//     PAGESIZE <bytes>
//     REGION <name> 0x<baseHex> <pages>      one line per block
//     STRUCT <type> 0x<addressHex> <count> <stride>   documented structures
//     READY
//   Commands (page offsets and counts are relative to the named block;
//   protections are hex PAGE_* values):
//     ping                                    -> OK
//     protect  <name> <first> <count> <prot>  -> OK old=0x<hex>     (VirtualProtect)
//     commit   <name> <first> <count> <prot>  -> OK                 (VirtualAlloc MEM_COMMIT)
//     decommit <name> <first> <count>         -> OK                 (VirtualFree MEM_DECOMMIT)
//     release  <name>                         -> OK                 (VirtualFree MEM_RELEASE)
//     write    <name> <offset> <hexbytes>     -> OK                 (memcpy; range must be writable)
//     query    <name> <page>                  -> OK state=0x<hex> protect=0x<hex>  (own VirtualQuery)
//     exit <code>                             -> OK, then the process exits with <code>
//     kill <code>                             -> OK, then TerminateProcess(self, <code>) (abrupt)
//     exit-after <ms> <code>                  -> OK; ExitProcess(<code>) after <ms> (commands keep working)
//     info                                    -> OK protocol=<v> pid=<pid>
//     live step <n>                           -> OK tick=<t>   (n Telemetry updates now; not while running)
//     live start <ms>                         -> OK            (update every <ms>, 1..10000, on a thread)
//     live stop                               -> OK tick=<t>
//     live status                             -> OK running=<0|1> tick=<t>
//   While "live" runs, protect/decommit/release of the live block are refused.
//   <offset> is a byte offset from the block base; <hexbytes> is an even-length
//   hex string written in order (e.g. 44332211 stores the uint32 0x11223344).
//   Failures reply:  ERR <win32-error> <description>
//   End of stdin (the parent closed the pipe or exited) ends the process.

#include "dai/testing/TestStructures.h"
#include "dai/testing/TestTargetLayout.h"

#include <windows.h>
#include <timeapi.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

namespace layout = dai::testing::layout;
namespace structures = dai::testing::structures;

struct Block {
    std::string name;
    std::uint8_t* base = nullptr;
    std::uint32_t pages = 0;
};

bool parseUnsigned(const wchar_t* text, unsigned long& value) {
    if (text == nullptr || *text == L'\0') {
        return false;
    }
    wchar_t* end = nullptr;
    value = std::wcstoul(text, &end, 10);
    return end != nullptr && *end == L'\0';
}

void printUsage() {
    std::fprintf(stderr, "Usage: TestTarget.exe [--exit-after-ms N] [--exit-code C] [--serve]\n");
}

std::string errorReply(DWORD systemError, const std::string& description) {
    return "ERR " + std::to_string(systemError) + " " + description;
}

std::string hex(std::uint64_t value) {
    std::ostringstream text;
    text << "0x" << std::hex << std::uppercase << value;
    return text.str();
}

void fillPattern(std::uint8_t* base, std::uint64_t firstOffset, std::size_t size, std::uint32_t seed) {
    for (std::size_t i = 0; i < size; ++i) {
        base[firstOffset + i] = layout::patternByte(seed, firstOffset + i);
    }
}

template <typename T>
void store(std::uint8_t* base, std::uint64_t offset, T value) {
    std::memcpy(base + offset, &value, sizeof(value));
}

void fillValues(std::uint8_t* base, std::size_t pageSize) {
    namespace v = layout::values;
    store(base, v::kU8Offset, v::kU8);
    store(base, v::kI8Offset, v::kI8);
    store(base, v::kU16Offset, v::kU16);
    store(base, v::kI16Offset, v::kI16);
    store(base, v::kU32Offset, v::kU32);
    store(base, v::kI32Offset, v::kI32);
    store(base, v::kU64Offset, v::kU64);
    store(base, v::kI64Offset, v::kI64);
    store(base, v::kF32Offset, v::kF32);
    store(base, v::kF64Offset, v::kF64);
    store(base, v::kF32NaNOffset, v::kF32NaN);
    store(base, v::kF64InfOffset, v::kF64Inf);
    store(base, v::kUnalignedU32Offset, v::kUnalignedU32);
    for (std::uint32_t i = 0; i < v::kArrayCount; ++i) {
        store(base, v::kArrayOffset + i * sizeof(std::uint32_t), v::arrayElement(i));
    }
    store(base, pageSize - v::kTailBytesFromEnd, v::kTailU32);
}

bool buildLayout(std::vector<Block>& blocks, std::size_t pageSize) {
    for (const layout::SimpleBlock& spec : layout::kSimpleBlocks) {
        void* base = ::VirtualAlloc(nullptr, spec.pages * pageSize, spec.allocationType, spec.protection);
        if (base == nullptr) {
            const DWORD systemError = ::GetLastError();
            std::cout << errorReply(systemError, std::string("VirtualAlloc ") + spec.name) << std::endl;
            return false;
        }
        blocks.push_back(Block{spec.name, static_cast<std::uint8_t*>(base), spec.pages});
        auto* bytes = static_cast<std::uint8_t*>(base);
        const std::string_view name = spec.name;
        if (name == "rw") {
            fillPattern(bytes, 0, spec.pages * pageSize, layout::kPatternSeedRw);
        } else if (name == "dynamic") {
            fillPattern(bytes, 0, spec.pages * pageSize, layout::kPatternSeedDynamic);
        } else if (name == "values") {
            fillValues(bytes, pageSize);
        } else if (name == "structs") {
            for (std::uint32_t i = 0; i < layout::structs::kPlayerCount; ++i) {
                structures::writePlayer(bytes + layout::structs::kPlayersOffset + i * sizeof(structures::PlayerRecord),
                                        structures::makePlayer(static_cast<int>(i)));
            }
            const std::vector<std::uint8_t> wire = structures::wireHeaderBytes();
            std::memcpy(bytes + layout::structs::kWireOffset, wire.data(), wire.size());
        } else if (name == "live") {
            const structures::Telemetry initial = structures::initialTelemetry();
            std::memcpy(bytes + layout::live::kTelemetryOffset, &initial, sizeof(initial));
        }
    }

    void* mixed = ::VirtualAlloc(nullptr, layout::kMixedPages * pageSize, MEM_RESERVE,
                                 layout::kMixedAllocationProtection);
    if (mixed == nullptr) {
        const DWORD systemError = ::GetLastError();
        std::cout << errorReply(systemError, "VirtualAlloc mixed") << std::endl;
        return false;
    }
    auto* mixedBase = static_cast<std::uint8_t*>(mixed);
    for (const layout::MixedSegment& segment : layout::kMixedSegments) {
        if (!segment.committed) {
            continue;
        }
        // Commit writable, fill, then apply the documented protection. The
        // allocation protection stays the reservation's PAGE_NOACCESS.
        std::uint8_t* segmentBase = mixedBase + segment.firstPage * pageSize;
        const std::size_t segmentSize = segment.pageCount * pageSize;
        if (::VirtualAlloc(segmentBase, segmentSize, MEM_COMMIT, PAGE_READWRITE) == nullptr) {
            const DWORD systemError = ::GetLastError();
            std::cout << errorReply(systemError, "VirtualAlloc mixed segment") << std::endl;
            return false;
        }
        fillPattern(mixedBase, segment.firstPage * pageSize, segmentSize, layout::kPatternSeedMixed);
        DWORD old = 0;
        if (!::VirtualProtect(segmentBase, segmentSize, segment.protection, &old)) {
            const DWORD systemError = ::GetLastError();
            std::cout << errorReply(systemError, "VirtualProtect mixed segment") << std::endl;
            return false;
        }
    }
    blocks.push_back(Block{layout::kMixedName, mixedBase, layout::kMixedPages});
    return true;
}

bool isWritableRange(const std::uint8_t* address, std::size_t size) {
    const std::uint8_t* cursor = address;
    const std::uint8_t* end = address + size;
    while (cursor < end) {
        MEMORY_BASIC_INFORMATION info{};
        if (::VirtualQuery(cursor, &info, sizeof(info)) == 0 || info.State != MEM_COMMIT) {
            return false;
        }
        const DWORD base = info.Protect & 0xFF;
        const bool writable = base == PAGE_READWRITE || base == PAGE_EXECUTE_READWRITE;
        if (!writable || (info.Protect & PAGE_GUARD) != 0) {
            return false;
        }
        cursor = static_cast<const std::uint8_t*>(info.BaseAddress) + info.RegionSize;
    }
    return true;
}

bool parseHexBytes(const std::string& text, std::vector<std::uint8_t>& bytes) {
    if (text.empty() || text.size() % 2 != 0) {
        return false;
    }
    for (std::size_t i = 0; i < text.size(); i += 2) {
        char* end = nullptr;
        const std::string pair = text.substr(i, 2);
        const unsigned long value = std::strtoul(pair.c_str(), &end, 16);
        if (end == nullptr || *end != '\0') {
            return false;
        }
        bytes.push_back(static_cast<std::uint8_t>(value));
    }
    return true;
}

Block* findBlock(std::vector<Block>& blocks, const std::string& name) {
    for (Block& block : blocks) {
        if (block.name == name) {
            return &block;
        }
    }
    return nullptr;
}

// Rewrites the Telemetry record with the sequence-lock protocol documented in
// TestStructures.h, either on request (step) or periodically on a thread.
class LiveUpdater {
public:
    explicit LiveUpdater(std::uint8_t* blockBase)
        : telemetry_(reinterpret_cast<volatile structures::Telemetry*>(blockBase + layout::live::kTelemetryOffset)) {}
    ~LiveUpdater() { stop(); }
    LiveUpdater(const LiveUpdater&) = delete;
    LiveUpdater& operator=(const LiveUpdater&) = delete;

    bool running() const { return thread_.joinable(); }
    std::uint64_t tick() const { return tick_.load(); }

    void step(std::uint64_t count) {
        for (std::uint64_t i = 0; i < count; ++i) {
            publish(tick_.load() + 1);
        }
    }

    // Raises this process's timer resolution to 1 ms while running, so short
    // intervals are honoured (the default resolution is ~15.6 ms). On Windows 11
    // the setting affects only this process.
    void start(DWORD intervalMs) {
        ::timeBeginPeriod(1);
        stopRequested_ = false;
        thread_ = std::thread([this, intervalMs] {
            while (!stopRequested_.load()) {
                ::Sleep(intervalMs);
                if (stopRequested_.load()) {
                    break;
                }
                publish(tick_.load() + 1);
            }
        });
    }

    void stop() {
        if (running()) {
            stopRequested_ = true;
            thread_.join();
            ::timeEndPeriod(1);
        }
    }

private:
    void publish(std::uint64_t tick) {
        volatile structures::Telemetry* telemetry = telemetry_;
        const std::uint64_t odd = telemetry->sequence + 1;
        telemetry->sequence = odd;
        std::atomic_thread_fence(std::memory_order_seq_cst);
        const double value = structures::telemetryValue(tick);
        telemetry->tick = tick;
        telemetry->value = value;
        telemetry->checksum = structures::telemetryChecksum(tick, value);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        telemetry->sequenceEnd = odd + 1;
        std::atomic_thread_fence(std::memory_order_seq_cst);
        telemetry->sequence = odd + 1;
        tick_.store(tick);
    }

    volatile structures::Telemetry* telemetry_;
    std::atomic<std::uint64_t> tick_{0};
    std::atomic<bool> stopRequested_{false};
    std::thread thread_;
};

struct CommandOutcome {
    std::string reply;
    bool exitRequested = false;
    int exitCode = 0;
    bool killRequested = false;
};

CommandOutcome handleLive(std::istringstream& input, LiveUpdater& live) {
    std::string action;
    input >> action;
    if (action == "status") {
        return {"OK running=" + std::string(live.running() ? "1" : "0") + " tick=" + std::to_string(live.tick())};
    }
    if (action == "stop") {
        live.stop();
        return {"OK tick=" + std::to_string(live.tick())};
    }
    if (action == "step") {
        std::uint64_t count = 0;
        if (!(input >> count) || count == 0 || count > 1000000) {
            return {errorReply(ERROR_INVALID_PARAMETER, "usage: live step <1..1000000>")};
        }
        if (live.running()) {
            return {errorReply(ERROR_BUSY, "live updates are running; stop them first")};
        }
        live.step(count);
        return {"OK tick=" + std::to_string(live.tick())};
    }
    if (action == "start") {
        DWORD intervalMs = 0;
        if (!(input >> intervalMs) || intervalMs == 0 || intervalMs > 10000) {
            return {errorReply(ERROR_INVALID_PARAMETER, "usage: live start <1..10000 ms>")};
        }
        if (live.running()) {
            return {errorReply(ERROR_BUSY, "live updates are already running")};
        }
        live.start(intervalMs);
        return {"OK"};
    }
    return {errorReply(ERROR_INVALID_PARAMETER, "usage: live step|start|stop|status")};
}

CommandOutcome handleCommand(const std::string& line, std::vector<Block>& blocks, std::size_t pageSize,
                             LiveUpdater& live) {
    std::istringstream input(line);
    std::string command;
    input >> command;

    if (command == "ping") {
        return {"OK"};
    }
    if (command == "info") {
        return {"OK protocol=" + std::to_string(layout::kProtocolVersion) +
                " pid=" + std::to_string(::GetCurrentProcessId())};
    }
    if (command == "live") {
        return handleLive(input, live);
    }
    if (command == "kill") {
        UINT code = 0;
        if (!(input >> code)) {
            return {errorReply(ERROR_INVALID_PARAMETER, "usage: kill <code>")};
        }
        CommandOutcome outcome{"OK"};
        outcome.killRequested = true;
        outcome.exitCode = static_cast<int>(code);
        return outcome;
    }
    if (command == "exit-after") {
        DWORD delayMs = 0;
        UINT code = 0;
        if (!(input >> delayMs >> code)) {
            return {errorReply(ERROR_INVALID_PARAMETER, "usage: exit-after <ms> <code>")};
        }
        std::thread([delayMs, code] {
            ::Sleep(delayMs);
            ::ExitProcess(code);
        }).detach();
        return {"OK"};
    }
    if (command == "exit") {
        int code = 0;
        if (!(input >> code)) {
            return {errorReply(ERROR_INVALID_PARAMETER, "usage: exit <code>")};
        }
        return {"OK", true, code};
    }

    std::string name;
    input >> name;
    Block* block = findBlock(blocks, name);
    if (block == nullptr) {
        return {errorReply(ERROR_INVALID_PARAMETER, "unknown block '" + name + "'")};
    }
    if (name == "live" && live.running() &&
        (command == "protect" || command == "decommit" || command == "release")) {
        return {errorReply(ERROR_BUSY, "live updates are running; stop them first")};
    }

    if (command == "release") {
        if (!::VirtualFree(block->base, 0, MEM_RELEASE)) {
            return {errorReply(::GetLastError(), "VirtualFree MEM_RELEASE")};
        }
        blocks.erase(blocks.begin() + (block - blocks.data()));
        return {"OK"};
    }

    const std::size_t blockSize = block->pages * pageSize;

    if (command == "write") {
        std::uint64_t offset = 0;
        std::string hexBytes;
        std::vector<std::uint8_t> bytes;
        if (!(input >> offset >> hexBytes) || !parseHexBytes(hexBytes, bytes) || offset > blockSize ||
            bytes.size() > blockSize - offset) {
            return {errorReply(ERROR_INVALID_PARAMETER, "usage: write <name> <offset> <hexbytes> (inside block)")};
        }
        if (!isWritableRange(block->base + offset, bytes.size())) {
            return {errorReply(ERROR_NOACCESS, "range is not writable")};
        }
        std::memcpy(block->base + offset, bytes.data(), bytes.size());
        return {"OK"};
    }

    if (command == "query") {
        std::uint32_t page = 0;
        if (!(input >> page) || page >= block->pages) {
            return {errorReply(ERROR_INVALID_PARAMETER, "usage: query <name> <page>")};
        }
        MEMORY_BASIC_INFORMATION info{};
        if (::VirtualQuery(block->base + page * pageSize, &info, sizeof(info)) == 0) {
            const DWORD systemError = ::GetLastError();
            return {errorReply(systemError, "VirtualQuery")};
        }
        return {"OK state=" + hex(info.State) + " protect=" + hex(info.Protect)};
    }

    std::uint32_t first = 0;
    std::uint32_t count = 0;
    if (!(input >> first >> count) || count == 0 || first + count > block->pages) {
        return {errorReply(ERROR_INVALID_PARAMETER, "page range outside block")};
    }
    std::uint8_t* address = block->base + first * pageSize;
    const std::size_t size = count * pageSize;

    if (command == "decommit") {
#pragma warning(suppress : 6250) // MEM_DECOMMIT without MEM_RELEASE is the point of this command.
        if (!::VirtualFree(address, size, MEM_DECOMMIT)) {
            return {errorReply(::GetLastError(), "VirtualFree MEM_DECOMMIT")};
        }
        return {"OK"};
    }

    DWORD protection = 0;
    if (!(input >> std::hex >> protection)) {
        return {errorReply(ERROR_INVALID_PARAMETER, "missing protection")};
    }
    if (command == "protect") {
        DWORD old = 0;
        if (!::VirtualProtect(address, size, protection, &old)) {
            return {errorReply(::GetLastError(), "VirtualProtect")};
        }
        return {"OK old=" + hex(old)};
    }
    if (command == "commit") {
        if (::VirtualAlloc(address, size, MEM_COMMIT, protection) == nullptr) {
            return {errorReply(::GetLastError(), "VirtualAlloc MEM_COMMIT")};
        }
        return {"OK"};
    }
    return {errorReply(ERROR_INVALID_PARAMETER, "unknown command '" + command + "'")};
}

int serve(unsigned long exitAfterMs, unsigned long exitCode) {
    SYSTEM_INFO info{};
    ::GetSystemInfo(&info);
    const std::size_t pageSize = info.dwPageSize;

    std::vector<Block> blocks;
    if (!buildLayout(blocks, pageSize)) {
        return 3;
    }

    std::cout << "PROTOCOL " << layout::kProtocolVersion << '\n';
    std::cout << "PAGESIZE " << pageSize << '\n';
    std::uint8_t* structsBase = nullptr;
    std::uint8_t* liveBase = nullptr;
    for (const Block& block : blocks) {
        std::cout << "REGION " << block.name << ' ' << hex(reinterpret_cast<std::uintptr_t>(block.base)) << ' '
                  << block.pages << '\n';
        if (block.name == "structs") {
            structsBase = block.base;
        } else if (block.name == "live") {
            liveBase = block.base;
        }
    }
    const auto structLine = [](const char* type, const std::uint8_t* address, std::uint32_t count, std::size_t stride) {
        std::cout << "STRUCT " << type << ' ' << hex(reinterpret_cast<std::uintptr_t>(address)) << ' ' << count << ' '
                  << stride << '\n';
    };
    structLine("PlayerRecord", structsBase + layout::structs::kPlayersOffset, layout::structs::kPlayerCount,
               sizeof(structures::PlayerRecord));
    structLine("WireHeader", structsBase + layout::structs::kWireOffset, 1, sizeof(structures::WireHeader));
    structLine("Telemetry", liveBase + layout::live::kTelemetryOffset, 1, sizeof(structures::Telemetry));
    std::cout << "READY" << std::endl;

    LiveUpdater live{liveBase};

    if (exitAfterMs != 0) {
        std::thread([exitAfterMs, exitCode] {
            ::Sleep(exitAfterMs);
            ::ExitProcess(static_cast<UINT>(exitCode));
        }).detach();
    }

    std::string line;
    while (std::getline(std::cin, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty()) {
            continue;
        }
        const CommandOutcome outcome = handleCommand(line, blocks, pageSize, live);
        std::cout << outcome.reply << std::endl;
        if (outcome.killRequested) {
            ::TerminateProcess(::GetCurrentProcess(), static_cast<UINT>(outcome.exitCode));
        }
        if (outcome.exitRequested) {
            return outcome.exitCode;
        }
    }
    return static_cast<int>(exitCode);
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    unsigned long exitAfterMs = 30000;
    unsigned long exitCode = 0;
    bool serveMode = false;

    for (int i = 1; i < argc; ++i) {
        const std::wstring_view argument = argv[i];
        const bool hasValue = i + 1 < argc;
        if (argument == L"--exit-after-ms" && hasValue && parseUnsigned(argv[i + 1], exitAfterMs)) {
            ++i;
        } else if (argument == L"--exit-code" && hasValue && parseUnsigned(argv[i + 1], exitCode)) {
            ++i;
        } else if (argument == L"--serve") {
            serveMode = true;
        } else {
            printUsage();
            return 2;
        }
    }

    std::printf("TestTarget pid=%lu exit-after-ms=%lu exit-code=%lu\n", ::GetCurrentProcessId(), exitAfterMs,
                exitCode);
    std::fflush(stdout);

    if (serveMode) {
        return serve(exitAfterMs, exitCode);
    }

    ::Sleep(exitAfterMs == 0 ? INFINITE : exitAfterMs);
    return static_cast<int>(exitCode);
}
