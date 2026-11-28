#include "dai/interpretation/Primitive.h"

#include <string>

namespace dai::interpretation::detail {

Result<std::uint64_t> loadBits(ByteView data, std::size_t offset, std::size_t width, ByteOrder order) {
    if (width != 1 && width != 2 && width != 4 && width != 8) {
        return makeError(ErrorCode::InvalidArgument, "decode: unsupported width " + std::to_string(width));
    }
    if (data.data == nullptr && data.size != 0) {
        return makeError(ErrorCode::InvalidArgument, "decode: null data with non-zero size");
    }
    if (offset > data.size || width > data.size - offset) {
        return makeError(ErrorCode::OutOfBounds, "decode: " + std::to_string(width) + " bytes at offset " +
                                                     std::to_string(offset) + " exceed buffer of " +
                                                     std::to_string(data.size) + " bytes");
    }

    std::uint64_t bits = 0;
    const std::uint8_t* bytes = data.data + offset;
    for (std::size_t i = 0; i < width; ++i) {
        const std::size_t shift = order == ByteOrder::Little ? i : width - 1 - i;
        bits |= static_cast<std::uint64_t>(bytes[i]) << (8 * shift);
    }
    return bits;
}

} // namespace dai::interpretation::detail
