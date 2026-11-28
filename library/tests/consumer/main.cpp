// Package smoke test. Deliberately no <windows.h> and no UNICODE/NOMINMAX
// definitions: the installed public headers must not need them.
#include "dai/dai.h"

#include <cstdio>

int main() {
    auto processes = dai::process::enumerateProcesses();
    auto session = dai::AcquisitionSession::attach(0);
    const bool ok = processes && !processes->empty() && !session &&
                    session.error().code == dai::ErrorCode::InvalidArgument;
    std::printf("dai %s package smoke test: %zu processes; attach(0) -> %s: %s\n", dai::kVersionString,
                processes ? processes->size() : 0, session ? "ok" : session.error().describe().c_str(),
                ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
