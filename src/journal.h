#pragma once
// How transfers went, in `log.txt` of the settings folder: one line for each connection, and for each new reason why there is none.
// It stays on this PC and names no files.

#include <filesystem>
#include <functional>
#include <map>
#include <string>

#include "node.h"

namespace beam {

class Journal {
public:
    Journal(const std::filesystem::path& home, std::function<std::string(const Key&)> name_of);
    void add(const Event& event);  // On one thread. Costs nothing for the events that it leaves out.

private:
    std::filesystem::path path_;
    std::function<std::string(const Key&)> name_of_;
    std::map<uint64_t, std::string> problems_;  // The last one of each send
};

std::string last_lines(const std::filesystem::path& home, size_t count);

}  // namespace beam
