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
//     PAGESIZE <bytes>
//     REGION <name> 0x<baseHex> <pages>      one line per block
//     READY
//   Commands (page offsets and counts are relative to the named block;
//   protections are hex PAGE_* values):
//     ping                                    -> OK
//     protect  <name> <first> <count> <prot>  -> OK old=0x<hex>     (VirtualProtect)
//     commit   <name> <first> <count> <prot>  -> OK                 (VirtualAlloc MEM_COMMIT)
//     decommit <name> <first> <count>         -> OK                 (VirtualFree MEM_DECOMMIT)
//     release  <name>                         -> OK                 (VirtualFree MEM_RELEASE)
//     exit <code>                             -> OK, then the process exits with <code>
//   Failures reply:  ERR <win32-error> <description>
//   End of stdin (the parent closed the pipe or exited) ends the process.

#include "dai/testing/TestTargetLayout.h"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

namespace layout = dai::testing::layout;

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

bool buildLayout(std::vector<Block>& blocks, std::size_t pageSize) {
    for (const layout::SimpleBlock& spec : layout::kSimpleBlocks) {
        void* base = ::VirtualAlloc(nullptr, spec.pages * pageSize, spec.allocationType, spec.protection);
        if (base == nullptr) {
            const DWORD systemError = ::GetLastError();
            std::cout << errorReply(systemError, std::string("VirtualAlloc ") + spec.name) << std::endl;
            return false;
        }
        blocks.push_back(Block{spec.name, static_cast<std::uint8_t*>(base), spec.pages});
    }

    void* mixed = ::VirtualAlloc(nullptr, layout::kMixedPages * pageSize, MEM_RESERVE,
                                 layout::kMixedAllocationProtection);
    if (mixed == nullptr) {
        std::cout << errorReply(::GetLastError(), "VirtualAlloc mixed") << std::endl;
        return false;
    }
    auto* mixedBase = static_cast<std::uint8_t*>(mixed);
    for (const layout::MixedSegment& segment : layout::kMixedSegments) {
        if (!segment.committed) {
            continue;
        }
        if (::VirtualAlloc(mixedBase + segment.firstPage * pageSize, segment.pageCount * pageSize, MEM_COMMIT,
                           segment.protection) == nullptr) {
            std::cout << errorReply(::GetLastError(), "VirtualAlloc mixed segment") << std::endl;
            return false;
        }
    }
    blocks.push_back(Block{layout::kMixedName, mixedBase, layout::kMixedPages});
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

struct CommandOutcome {
    std::string reply;
    bool exitRequested = false;
    int exitCode = 0;
};

CommandOutcome handleCommand(const std::string& line, std::vector<Block>& blocks, std::size_t pageSize) {
    std::istringstream input(line);
    std::string command;
    input >> command;

    if (command == "ping") {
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

    if (command == "release") {
        if (!::VirtualFree(block->base, 0, MEM_RELEASE)) {
            return {errorReply(::GetLastError(), "VirtualFree MEM_RELEASE")};
        }
        blocks.erase(blocks.begin() + (block - blocks.data()));
        return {"OK"};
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

    std::cout << "PAGESIZE " << pageSize << '\n';
    for (const Block& block : blocks) {
        std::cout << "REGION " << block.name << ' ' << hex(reinterpret_cast<std::uintptr_t>(block.base)) << ' '
                  << block.pages << '\n';
    }
    std::cout << "READY" << std::endl;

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
        const CommandOutcome outcome = handleCommand(line, blocks, pageSize);
        std::cout << outcome.reply << std::endl;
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
