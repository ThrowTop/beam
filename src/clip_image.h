#pragma once
// Pictures on the clipboard, as Windows' CF_DIB: a header and plain pixels, which most programs offer and take.

#include <cstdint>
#include <span>
#include <vector>

namespace beam {

// The same picture with the plainest header and nothing behind its pixels, so that no program that gets it reads past its end.
// Empty when it is not a picture beam carries: 24 or 32 bits a pixel, uncompressed, up to 128 MB.
std::vector<uint8_t> clean_image(std::span<const uint8_t> dib);

// Compressed without loss, for the way. Both clean it; empty when that fails.
std::vector<uint8_t> pack_image(std::span<const uint8_t> dib);
std::vector<uint8_t> unpack_image(std::span<const uint8_t> packed);

}  // namespace beam
