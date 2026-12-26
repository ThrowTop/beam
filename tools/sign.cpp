// Makes and uses the key that signs beam's releases (src/update.h).
//
//   beam-sign new <key file>                     makes a key and prints its public half, for src/update.cpp
//   beam-sign <key file> <version> <zip file>    prints the release's update.txt

#include <sodium.h>

#include <cstdio>
#include <filesystem>
#include <string>

#include "config.h"
#include "files.h"

int wmain(int count, wchar_t** arguments) {
    if (count < 3 || sodium_init() < 0) return 2;
    const std::wstring command = arguments[1];
    beam::Key seed, key;
    std::array<uint8_t, crypto_sign_SECRETKEYBYTES> secret;
    if (command == L"new") {
        if (std::filesystem::exists(arguments[2])) return std::fputs("That file exists.\n", stderr), 1;
        randombytes_buf(seed.data(), seed.size());
        crypto_sign_seed_keypair(key.data(), secret.data(), seed.data());
        if (!beam::write_all(arguments[2], beam::to_code(seed))) return std::fputs("The key cannot be written.\n", stderr), 1;
        std::printf("%s\n", beam::to_code(key).c_str());
        return 0;
    }
    if (count != 4) return 2;
    const auto stored = beam::from_code(beam::read_all(command).value_or(""));
    const auto info = beam::file_info(arguments[3]);
    const auto hash = info ? beam::hash_prefix(arguments[3], info->size) : std::nullopt;
    if (!stored || !hash) return std::fputs("The key or the zip cannot be read.\n", stderr), 1;
    crypto_sign_seed_keypair(key.data(), secret.data(), stored->data());
    const std::string line = "beam-update " + beam::to_utf8(arguments[2]) + " " + std::to_string(info->size) + " " + beam::to_code(*hash);
    std::array<uint8_t, crypto_sign_BYTES> signature;
    crypto_sign_detached(signature.data(), nullptr, reinterpret_cast<const uint8_t*>(line.data()), line.size(), secret.data());
    std::string hex(signature.size() * 2 + 1, '\0');
    sodium_bin2hex(hex.data(), hex.size(), signature.data(), signature.size());
    hex.pop_back();
    std::printf("%s\n%s\n", line.c_str(), hex.c_str());
    return 0;
}
