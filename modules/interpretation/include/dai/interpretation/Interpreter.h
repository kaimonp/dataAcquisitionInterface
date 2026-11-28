// Interpreter.h - Turns raw bytes into StructValue objects using a StructLayout.
//
// Lifecycle (shared module interface):
//   Initialization / Configuration  StructLayout::create(...) + InterpretOptions
//   Execution                       interpretStruct / interpretArray
//   Status / Error reporting        Result<T>; error context names the field path,
//                                   e.g. "PlayerRecord.position.x"
//   Cleanup                         none (stateless; nothing is retained)
//
// Errors produced here (never by a memory read):
//   InvalidArgument  null data, count 0, stride smaller than the layout
//   OutOfBounds      buffer shorter than the structure / array
//   MalformedData    Bool8 not 0/1, constraint violation, bad string,
//                    non-zero padding (if required), misaligned source address
#pragma once

#include "dai/common/Result.h"
#include "dai/interpretation/InterpretationTypes.h"
#include "dai/interpretation/StructLayout.h"
#include "dai/interpretation/Value.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace dai::interpretation {

struct InterpretOptions {
    // Target address the bytes were read from (debugging aid). With
    // AlignmentPolicy::RequireNatural, an address that is not a multiple of the
    // layout alignment is MalformedData: it usually means a wrong address.
    std::optional<std::uint64_t> sourceAddress;
};

// Interprets layout.size() bytes at the start of `data`. Extra trailing bytes
// are ignored; fewer bytes is OutOfBounds.
Result<StructValue> interpretStruct(const StructLayout& layout, ByteView data, const InterpretOptions& options = {});

// `count` structures, `stride` bytes apart (0 = layout.size()), starting at
// the beginning of `data`. Fails on the first invalid element, naming its index.
Result<std::vector<StructValue>> interpretArray(const StructLayout& layout, ByteView data, std::size_t count,
                                                std::size_t stride = 0, const InterpretOptions& options = {});

} // namespace dai::interpretation
