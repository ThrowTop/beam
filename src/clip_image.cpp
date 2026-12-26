#include "clip_image.h"

#include <windows.h>

#include <compressapi.h>

#include <cstring>
#include <memory>

namespace beam {

namespace {
constexpr size_t kMaxImage = 128 * 1024 * 1024;
constexpr DWORD kMethod = COMPRESS_ALGORITHM_XPRESS_HUFF;  // Fast; it keeps the sizes with the data.
}  // namespace

std::vector<uint8_t> clean_image(std::span<const uint8_t> dib) {
    BITMAPINFOHEADER header;
    if (dib.size() < sizeof header) return {};
    std::memcpy(&header, dib.data(), sizeof header);
    // The later headers begin like the first one, and their masks are where its masks follow it.
    const bool first = header.biSize == sizeof header;
    if (!first && header.biSize != sizeof(BITMAPV4HEADER) && header.biSize != sizeof(BITMAPV5HEADER)) return {};
    if (header.biWidth < 1 || header.biWidth > 32767 || header.biHeight < -32767 || header.biHeight > 32767 || header.biHeight == 0) return {};
    if (header.biPlanes != 1 || (header.biBitCount != 24 && header.biBitCount != 32) || header.biClrUsed != 0) return {};
    if (header.biCompression != BI_RGB && (header.biCompression != BI_BITFIELDS || header.biBitCount != 32)) return {};

    const size_t masks = header.biCompression == BI_BITFIELDS ? 3 * sizeof(DWORD) : 0;
    const size_t pixels = (size_t(header.biWidth) * header.biBitCount + 31) / 32 * 4 * size_t(std::abs(header.biHeight));
    const size_t start = first ? sizeof header + masks : header.biSize;
    if (pixels > kMaxImage || dib.size() < start || dib.size() - start < pixels) return {};

    header.biSize = sizeof header;
    header.biSizeImage = DWORD(pixels);
    header.biClrImportant = 0;
    std::vector<uint8_t> clean(sizeof header);
    std::memcpy(clean.data(), &header, sizeof header);
    clean.reserve(sizeof header + masks + pixels);
    const auto add = [&](std::span<const uint8_t> part) { clean.insert(clean.end(), part.begin(), part.end()); };
    add(dib.subspan(sizeof header, masks));
    add(dib.subspan(start, pixels));
    return clean;
}

std::vector<uint8_t> pack_image(std::span<const uint8_t> dib) {
    const std::vector<uint8_t> clean = clean_image(dib);
    COMPRESSOR_HANDLE handle;
    if (clean.empty() || !CreateCompressor(kMethod, nullptr, &handle)) return {};
    const std::unique_ptr<std::remove_pointer_t<decltype(handle)>, decltype(&CloseCompressor)> close(handle, CloseCompressor);
    SIZE_T size = 0;
    Compress(handle, clean.data(), clean.size(), nullptr, 0, &size);
    std::vector<uint8_t> packed(size);
    if (!Compress(handle, clean.data(), clean.size(), packed.data(), packed.size(), &size)) return {};
    packed.resize(size);
    return packed;
}

std::vector<uint8_t> unpack_image(std::span<const uint8_t> packed) {
    DECOMPRESSOR_HANDLE handle;
    if (packed.empty() || !CreateDecompressor(kMethod, nullptr, &handle)) return {};
    const std::unique_ptr<std::remove_pointer_t<decltype(handle)>, decltype(&CloseDecompressor)> close(handle, CloseDecompressor);
    SIZE_T size = 0;
    Decompress(handle, packed.data(), packed.size(), nullptr, 0, &size);
    if (size == 0 || size > kMaxImage + 100) return {};
    std::vector<uint8_t> dib(size);
    if (!Decompress(handle, packed.data(), packed.size(), dib.data(), dib.size(), &size) || size > dib.size()) return {};
    dib.resize(size);
    return clean_image(dib);
}

}  // namespace beam
