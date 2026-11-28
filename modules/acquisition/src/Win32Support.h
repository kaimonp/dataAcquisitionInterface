// Win32Support.h - Private helpers for this module. Not installed.
//
// The generic Win32 error helpers are shared through dai_common_win32
// (common/win32/include/dai/common/win32/SystemError.h); this file imports
// them into the module's detail namespace.
#pragma once

#include "dai/common/win32/SystemError.h"

#include <windows.h>

namespace dai::acquisition::detail {

using dai::win32::formatSystemMessage;
using dai::win32::hex;
using dai::win32::makeSystemError;

} // namespace dai::acquisition::detail
