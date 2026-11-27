#include "dai/memory/Protection.h"

#include "Win32Support.h"

namespace dai::memory::protection {

static_assert(NoAccess == PAGE_NOACCESS);
static_assert(ReadOnly == PAGE_READONLY);
static_assert(ReadWrite == PAGE_READWRITE);
static_assert(WriteCopy == PAGE_WRITECOPY);
static_assert(Execute == PAGE_EXECUTE);
static_assert(ExecuteRead == PAGE_EXECUTE_READ);
static_assert(ExecuteReadWrite == PAGE_EXECUTE_READWRITE);
static_assert(ExecuteWriteCopy == PAGE_EXECUTE_WRITECOPY);
static_assert(Guard == PAGE_GUARD);
static_assert(NoCache == PAGE_NOCACHE);
static_assert(WriteCombine == PAGE_WRITECOMBINE);

std::string describe(std::uint32_t value) {
    if (value == 0) {
        return "0";
    }

    struct Flag {
        std::uint32_t bit;
        const char* name;
    };
    static constexpr Flag kBaseNames[] = {
        {NoAccess, "PAGE_NOACCESS"},       {ReadOnly, "PAGE_READONLY"},
        {ReadWrite, "PAGE_READWRITE"},     {WriteCopy, "PAGE_WRITECOPY"},
        {Execute, "PAGE_EXECUTE"},         {ExecuteRead, "PAGE_EXECUTE_READ"},
        {ExecuteReadWrite, "PAGE_EXECUTE_READWRITE"}, {ExecuteWriteCopy, "PAGE_EXECUTE_WRITECOPY"},
    };
    static constexpr Flag kModifierNames[] = {
        {Guard, "PAGE_GUARD"}, {NoCache, "PAGE_NOCACHE"}, {WriteCombine, "PAGE_WRITECOMBINE"},
    };

    std::string text;
    std::uint32_t remaining = value;
    const auto append = [&text](const std::string& part) {
        if (!text.empty()) {
            text += '|';
        }
        text += part;
    };

    for (const Flag& flag : kBaseNames) {
        if (baseOf(value) == flag.bit) {
            append(flag.name);
            remaining &= ~flag.bit;
            break;
        }
    }
    for (const Flag& flag : kModifierNames) {
        if ((value & flag.bit) != 0) {
            append(flag.name);
            remaining &= ~flag.bit;
        }
    }
    if (remaining != 0) {
        append(detail::hex(remaining));
    }
    return text;
}

} // namespace dai::memory::protection
