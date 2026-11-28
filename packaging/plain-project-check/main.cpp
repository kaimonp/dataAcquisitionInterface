// dai plain-project consumer check - see README.md.
//
// Uses only the packaged headers/libs through a plain .vcxproj (no CMake).
// It launches TestTarget.exe --serve itself (own pipe handling, no dai test
// harness code), then exercises the public API against the documented
// TestTarget layout:
//   A attach / metadata        B region classification
//   C raw reads                D interpretation (PlayerRecord[8], Telemetry)
//   G AcquisitionSession (E scheduling + F channel) against live telemetry
//   negative: NOACCESS read, System-process attach, target kill -> ProcessTerminated
//
// dai/testing/TestStructures.h (header-only, std only) is used ONLY for the
// documented expected values (makePlayer, telemetry checksum).
//
// <windows.h> first, without NOMINMAX / WIN32_LEAN_AND_MEAN, like a typical app.
#include <windows.h>

#include "dai/dai.h"
#include "dai/testing/TestStructures.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace {

namespace di = dai::interpretation;
namespace ts = dai::testing::structures;
using std::chrono::milliseconds;

int g_failures = 0;

void check(bool ok, const char* what, const std::string& detail = {}) {
    std::printf("%s  %s%s%s\n", ok ? "PASS" : "FAIL", what, detail.empty() ? "" : ": ", detail.c_str());
    if (!ok) {
        ++g_failures;
    }
}

// ------------------------------------------------------------ TestTarget process

struct Block {
    std::uint64_t base = 0;
    std::uint32_t pages = 0;
};
struct StructInfo {
    std::uint64_t address = 0;
    std::uint32_t count = 0;
    std::uint32_t stride = 0;
};

class Target {
public:
    ~Target() {
        if (in_) ::CloseHandle(in_); // EOF on stdin ends the target
        if (process_) {
            if (::WaitForSingleObject(process_, 5000) != WAIT_OBJECT_0) ::TerminateProcess(process_, 99);
            ::CloseHandle(process_);
        }
        if (out_) ::CloseHandle(out_);
    }

    bool launch(const std::wstring& exe, std::string& error) {
        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        HANDLE childIn = nullptr, childOut = nullptr;
        if (!::CreatePipe(&childIn, &in_, &sa, 0) || !::CreatePipe(&out_, &childOut, &sa, 0)) {
            error = "CreatePipe failed";
            return false;
        }
        ::SetHandleInformation(in_, HANDLE_FLAG_INHERIT, 0);
        ::SetHandleInformation(out_, HANDLE_FLAG_INHERIT, 0);

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = childIn;
        si.hStdOutput = childOut;
        si.hStdError = childOut;
        PROCESS_INFORMATION pi{};
        std::wstring cmd = L"\"" + exe + L"\" --serve --exit-after-ms 60000";
        const BOOL ok = ::CreateProcessW(exe.c_str(), &cmd[0], nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                                         nullptr, &si, &pi);
        ::CloseHandle(childIn);
        ::CloseHandle(childOut);
        if (!ok) {
            error = "CreateProcessW failed, error " + std::to_string(::GetLastError());
            return false;
        }
        ::CloseHandle(pi.hThread);
        process_ = pi.hProcess;
        pid_ = pi.dwProcessId;

        // Startup listing, ending with READY.
        for (std::string line; readLine(line);) {
            char name[64] = {};
            unsigned long long a = 0;
            unsigned b = 0, c = 0;
            const unsigned cap = static_cast<unsigned>(sizeof(name));
            if (sscanf_s(line.c_str(), "PROTOCOL %u", &b) == 1) protocol_ = b;
            else if (sscanf_s(line.c_str(), "REGION %63s 0x%llx %u", name, cap, &a, &b) == 3) blocks_[name] = {a, b};
            else if (sscanf_s(line.c_str(), "STRUCT %63s 0x%llx %u %u", name, cap, &a, &b, &c) == 4) structs_[name] = {a, b, c};
            else if (line == "READY") return true;
        }
        error = "target ended before READY";
        return false;
    }

    // One command, one reply line.
    std::string send(const std::string& command) {
        const std::string text = command + "\n";
        DWORD written = 0;
        ::WriteFile(in_, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
        std::string reply;
        readLine(reply);
        return reply;
    }

    DWORD pid() const { return pid_; }
    unsigned protocol() const { return protocol_; }
    const Block& block(const std::string& n) { return blocks_[n]; }
    const StructInfo& structure(const std::string& n) { return structs_[n]; }
    bool waitExit(DWORD ms, DWORD& code) {
        if (::WaitForSingleObject(process_, ms) != WAIT_OBJECT_0) return false;
        ::GetExitCodeProcess(process_, &code);
        return true;
    }

private:
    bool readLine(std::string& line) {
        line.clear();
        for (;;) {
            const auto nl = buffer_.find('\n');
            if (nl != std::string::npos) {
                line = buffer_.substr(0, nl);
                buffer_.erase(0, nl + 1);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                return true;
            }
            char chunk[4096];
            DWORD got = 0;
            if (!::ReadFile(out_, chunk, sizeof(chunk), &got, nullptr) || got == 0) return false;
            buffer_.append(chunk, got);
        }
    }

    HANDLE in_ = nullptr, out_ = nullptr, process_ = nullptr;
    DWORD pid_ = 0;
    unsigned protocol_ = 0;
    std::string buffer_;
    std::map<std::string, Block> blocks_;
    std::map<std::string, StructInfo> structs_;
};

// ------------------------------------------------------------ layouts (Module D)

template <typename T>
T need(dai::Result<T> r, const char* what) {
    if (!r) {
        std::printf("FATAL %s: %s\n", what, r.error().describe().c_str());
        std::exit(2);
    }
    return std::move(r).value();
}

std::shared_ptr<const di::StructLayout> playerLayout() {
    auto vec3 = std::make_shared<const di::StructLayout>(need(
        di::StructLayout::create("Vec3", 12, 4,
                                 {di::scalarField("x", di::PrimitiveType::Float32, 0),
                                  di::scalarField("y", di::PrimitiveType::Float32, 4),
                                  di::scalarField("z", di::PrimitiveType::Float32, 8)}),
        "Vec3 layout"));
    return std::make_shared<const di::StructLayout>(need(
        di::StructLayout::create(
            "PlayerRecord", 80, 8,
            {di::scalarField("magic", di::PrimitiveType::UInt32, 0),
             di::scalarField("version", di::PrimitiveType::UInt16, 4).range(1, 3),
             di::scalarField("flags", di::PrimitiveType::UInt8, 6),
             di::scalarField("active", di::PrimitiveType::Bool8, 7),
             di::scalarField("score", di::PrimitiveType::Int64, 8),
             di::structField("position", vec3, 16),
             di::scalarField("health", di::PrimitiveType::Float64, 32).range(0, 100).finite(),
             di::arrayField("inventory", di::PrimitiveType::Int32, 40, 4),
             di::stringField("name", 56, 16),
             di::scalarField("state", di::PrimitiveType::UInt8, 72).oneOf({0, 1, 2})}),
        "PlayerRecord layout"));
}

std::shared_ptr<const di::StructLayout> telemetryLayout() {
    return std::make_shared<const di::StructLayout>(need(
        di::StructLayout::create("Telemetry", 40, 8,
                                 {di::scalarField("sequence", di::PrimitiveType::UInt64, 0),
                                  di::scalarField("tick", di::PrimitiveType::UInt64, 8),
                                  di::scalarField("value", di::PrimitiveType::Float64, 16),
                                  di::scalarField("checksum", di::PrimitiveType::UInt64, 24),
                                  di::scalarField("sequenceEnd", di::PrimitiveType::UInt64, 32)}),
        "Telemetry layout"));
}

std::uint64_t u(const di::StructValue& s, const char* f) { return s.find(f)->asUnsigned().value(); }
std::int64_t i(const di::StructValue& s, const char* f) { return s.find(f)->asSigned().value(); }
double d(const di::StructValue& s, const char* f) { return s.find(f)->asFloat().value(); }

ts::Telemetry toTelemetry(const di::StructValue& s) {
    ts::Telemetry t{};
    t.sequence = u(s, "sequence");
    t.tick = u(s, "tick");
    t.value = d(s, "value");
    t.checksum = u(s, "checksum");
    t.sequenceEnd = u(s, "sequenceEnd");
    return t;
}

bool playerMatches(const di::StructValue& s, int index, std::string& why) {
    const ts::PlayerRecord e = ts::makePlayer(index);
    const di::StructValue* pos = s.find("position")->asStruct();
    const auto* inv = s.find("inventory")->asArray();
    bool ok = u(s, "magic") == e.magic && u(s, "version") == e.version && u(s, "flags") == e.flags &&
              s.find("active")->asBool().value() == e.active && i(s, "score") == e.score &&
              d(*pos, "x") == e.position.x && d(*pos, "y") == e.position.y && d(*pos, "z") == e.position.z &&
              d(s, "health") == e.health && *s.find("name")->asString() == std::string(e.name) &&
              u(s, "state") == static_cast<std::uint64_t>(e.state) && inv && inv->size() == 4;
    for (int k = 0; ok && k < 4; ++k) ok = (*inv)[k].asSigned().value() == e.inventory[k];
    if (!ok) why = "player " + std::to_string(index) + ": " + di::toString(s);
    return ok;
}

// Default: the repository build of the same configuration. This exe is at
// build\plain-project-check\<Config>\, TestTarget at build\vs2022-x64\bin\<Config>\.
std::wstring defaultTargetPath() {
    wchar_t self[MAX_PATH] = {};
    const DWORD length = ::GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring dir(self, length);
    dir.resize(dir.find_last_of(L'\\') + 1);
#ifdef _DEBUG
    return dir + L"..\\..\\vs2022-x64\\bin\\Debug\\TestTarget.exe";
#else
    return dir + L"..\\..\\vs2022-x64\\bin\\Release\\TestTarget.exe";
#endif
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    std::printf("dai plain consumer: dai %s, _MSC_VER %d, _ITERATOR_DEBUG_LEVEL %d, %s\n", dai::kVersionString,
                _MSC_VER, _ITERATOR_DEBUG_LEVEL,
#ifdef _DEBUG
                "Debug /MDd + daid.lib"
#else
                "Release /MD + dai.lib"
#endif
    );
    check(std::string(dai::kVersionString) == "1.0.0", "version 1.0.0");

    // ---- TestTarget
    Target target;
    std::string error;
    const std::wstring exe = argc > 1 ? argv[1] : defaultTargetPath();
    if (!target.launch(exe, error)) {
        check(false, "launch TestTarget", error);
        return 1;
    }
    check(target.protocol() == 2, "TestTarget --serve ready", "pid " + std::to_string(target.pid()) +
                                                                   ", protocol " + std::to_string(target.protocol()));

    // ---- A: attach with Inspect access
    dai::process::ProcessConnection connection;
    dai::process::ProcessConnectionConfig cfg;
    cfg.access = dai::process::ProcessAccess::Inspect;
    cfg.requireSameArchitecture = true;
    (void)connection.configure(cfg);
    auto connected = connection.connect(target.pid());
    check(connected.hasValue(), "A connect (Inspect)", connected ? "" : connected.error().describe());
    if (!connected) return 1;
    const auto& meta = *connection.metadata();
    check(meta.pid == target.pid() && meta.architecture == dai::process::ProcessArchitecture::X64 && !meta.isWow64,
          "A metadata", std::string("arch ") + dai::process::toString(meta.architecture));
    const auto handle = connection.nativeHandle();

    // ---- B: region classification
    auto classify = [&](const char* name) {
        auto r = dai::memory::queryRegion(handle, target.block(name).base);
        return r ? r.value().accessibility() : dai::memory::RegionAccessibility::NotCommitted;
    };
    check(classify("structs") == dai::memory::RegionAccessibility::Readable &&
              classify("noaccess") == dai::memory::RegionAccessibility::Inaccessible &&
              classify("guard") == dai::memory::RegionAccessibility::Inaccessible &&
              classify("reserved") == dai::memory::RegionAccessibility::NotCommitted,
          "B regions: structs Readable, noaccess/guard Inaccessible, reserved NotCommitted");

    // ---- C + D: PlayerRecord[8]
    const auto players = target.structure("PlayerRecord");
    dai::acquisition::MemoryReader reader(handle);
    auto bytes = reader.readBytes(players.address, std::size_t{players.count} * players.stride);
    check(bytes.hasValue(), "C read PlayerRecord[8]",
          bytes ? std::to_string(bytes.value().size()) + " bytes" : bytes.error().describe());
    if (bytes) {
        auto records = di::interpretArray(*playerLayout(), di::ByteView(bytes.value()), players.count, players.stride);
        bool all = records.hasValue() && records.value().size() == 8;
        std::string why = records ? "" : records.error().describe();
        for (int k = 0; all && k < 8; ++k) all = playerMatches(records.value()[k], k, why);
        check(all, "D interpret PlayerRecord[8] == makePlayer(0..7)", why);
    }

    // ---- C + D: deterministic telemetry
    const auto live = target.structure("Telemetry");
    const std::string stepReply = target.send("live step 5");
    auto tbytes = reader.readBytes(live.address, 40);
    bool stepOk = stepReply == "OK tick=5" && tbytes.hasValue();
    if (stepOk) {
        auto tv = di::interpretStruct(*telemetryLayout(), di::ByteView(tbytes.value()));
        stepOk = tv.hasValue() && toTelemetry(tv.value()).tick == 5 && ts::isConsistent(toTelemetry(tv.value()));
    }
    check(stepOk, "C+D live step 5 -> tick 5, consistent", stepReply);

    // ---- negative: unreadable memory, protected process
    auto denied = reader.readBytes(target.block("noaccess").base, 64);
    check(!denied && denied.error().code == dai::ErrorCode::MemoryInaccessible, "neg: NOACCESS read",
          denied ? "unexpectedly succeeded" : denied.error().describe());
    dai::process::ProcessConnection system(cfg);
    auto sys = system.connect(4);
    check(!sys && sys.error().code == dai::ErrorCode::AccessDenied, "neg: attach System (pid 4)",
          sys ? "unexpectedly succeeded" : sys.error().describe());

    // ---- G: AcquisitionSession against live, updating telemetry
    auto session = dai::AcquisitionSession::attach(target.pid());
    check(session.hasValue(), "G AcquisitionSession::attach", session ? "" : session.error().describe());
    if (!session) return 1;
    auto& s = *session.value();

    dai::AcquisitionPoint point;
    point.name = "telemetry";
    point.address = live.address;
    point.layout = telemetryLayout();
    point.interval = milliseconds(5);
    point.attemptsPerRun = 5; // retry torn reads within a run
    point.validate = [](const dai::Sample& sample) -> dai::Result<void> {
        if (ts::isConsistent(toTelemetry(sample.front()))) return {};
        return dai::makeError(dai::ErrorCode::ValidationFailed, "torn telemetry");
    };
    auto channel = s.addPoint(point);
    check(channel.hasValue(), "G addPoint (region verified)", channel ? "" : channel.error().describe());
    if (!channel) return 1;
    const std::string startReply = target.send("live start 2");
    auto started = s.start();
    check(started.hasValue() && startReply == "OK", "G start + live start 2ms",
          started ? startReply : started.error().describe());

    std::uint64_t seq = 0, lastTick = 0, consistent = 0, regressions = 0;
    for (int n = 0; n < 50; ++n) {
        auto snap = channel.value()->waitForNewer(seq, milliseconds(2000));
        if (!snap) break;
        seq = snap.value().sequence();
        if (const auto* sample = snap.value().value()) {
            const auto t = toTelemetry(sample->front());
            consistent += ts::isConsistent(t) ? 1 : 0;
            regressions += t.tick < lastTick ? 1 : 0;
            lastTick = t.tick;
        }
    }
    check(consistent == 50 && regressions == 0 && lastTick > 5, "G consume 50 snapshots",
          std::to_string(consistent) + " consistent, last tick " + std::to_string(lastTick) + ", " +
              std::to_string(regressions) + " regressions");

    // ---- target killed while scheduled
    target.send("kill 3");
    DWORD exitCode = 0;
    const bool exited = target.waitExit(5000, exitCode);
    dai::Error closed{};
    for (int n = 0; n < 200; ++n) {
        auto snap = channel.value()->waitForNewer(seq, milliseconds(2000));
        if (!snap) {
            closed = snap.error();
            break;
        }
        seq = snap.value().sequence();
    }
    const auto status = channel.value()->status();
    const bool terminated = status.closed && status.closeReason &&
                            status.closeReason->code == dai::ErrorCode::ProcessTerminated;
    check(exited && exitCode == 3 && closed.code == dai::ErrorCode::ChannelClosed && terminated,
          "G target kill 3 -> channel closed with ProcessTerminated",
          status.closeReason ? status.closeReason->describe() : closed.describe());
    (void)connection.refreshState();
    check(connection.status().state == dai::process::ConnectionState::Terminated &&
              connection.status().exitCode.value_or(0) == 3,
          "A connection reports Terminated, exit code 3");
    (void)s.stop();

    std::printf("dai plain consumer: %s (%d failure%s)\n", g_failures ? "FAIL" : "PASS", g_failures,
                g_failures == 1 ? "" : "s");
    return g_failures ? 1 : 0;
}
