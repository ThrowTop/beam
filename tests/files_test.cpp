// Names from another PC must never reach outside the receive folder.

#include <cstdio>

#include "config.h"
#include "discovery.h"
#include "files.h"

int main() {
    int failures = 0;
    const auto check = [&](bool ok, const char* what) {
        if (!ok) std::printf("FAILED: %s\n", what), ++failures;
    };
    for (const char* name : {"", ".", "..", "../a", "a/../b", "a/..", "/a", "a/", "a//b", "C:/a", "C:a", "a:stream", "a\\b",
                             "\\\\server\\share", "nul", "NUL.txt", "a/con", "com1", "LPT9.log", "COM\xc2\xb9", "a.", "a ", "a\tb",
                             "a?", "a*", "nul .txt", ".beam/x", ".BEAM", "CONIN$", "\xff\xfe"})
        check(!beam::safe_relative_path(name), name);
    for (const char* name : {"a", "a.txt", "photos/a b.jpg", ".config", "a..b", "com10", "console", "b\xc3\xa5t/\xe6\x97\xa5.txt", "x/.beam"})
        check(beam::safe_relative_path(name).has_value(), name);

    beam::Key key;
    for (size_t i = 0; i < key.size(); ++i) key[i] = uint8_t(i * 37);
    check(beam::from_code(beam::to_code(key)) == key, "code round trip");
    check(!beam::from_code("12"), "short code");
    check(!beam::from_code(std::string(63, 'a') + "g"), "bad digit");
    const beam::Key other{1};
    check(beam::pair_number(key, other).size() == 14, "pair number");
    check(beam::pair_number(key, other) == beam::pair_number(other, key), "pair number is the same on both PCs");
    check(beam::pair_number(key, other) != beam::pair_number(key, {}), "pair number depends on the keys");
    std::printf("%s\n", failures ? "files: failed" : "files: passed");
    return failures != 0;
}
