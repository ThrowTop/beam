#pragma once
// What `--json` prints for other programs: one JSON object per line. docs/json.md describes it.

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "node.h"
#include "web_link.h"

namespace beam {

using Print = std::function<void(const std::string& line)>;  // Without the line end

std::string error_line(const std::string& problem);
// `error`: from collect(), "path: problem"
std::string failed_line(const std::string& error);

// `beam send`. Not for several threads at once.
class SendReport {
public:
    // `failed`: files that could not even be offered.
    SendReport(std::string peer, const std::vector<SourceFile>& files, uint64_t failed, Print print);
    void show(const Event& event, uint64_t now_ms);

private:
    void file_at(const Event& event, uint64_t done);
    void file_ended(const Event& event);
    void measure(uint64_t now);
    void progress(uint64_t now, bool last);

    std::string peer_;
    std::vector<uint64_t> sizes_;  // One per file, in the order they are sent
    Print print_;
    size_t index_ = 0;
    std::string file_;
    uint64_t total_files_ = 0;
    uint64_t sent_ = 0;
    uint64_t skipped_ = 0;
    uint64_t failed_ = 0;
    uint64_t total_ = 0;
    uint64_t ended_ = 0;     // Bytes of the files before this one
    uint64_t file_done_ = 0;
    uint64_t done_ = 0;      // Shown; never goes back.
    uint64_t moved_ = 0;     // Bytes that arrived now, not in an earlier attempt
    uint64_t shown_at_ = 0;
    uint64_t measured_at_ = 0;
    uint64_t measured_ = 0;
    double speed_ = 0;
};

// `beam link`
class LinkReport {
public:
    explicit LinkReport(Print print) : print_(std::move(print)) {}
    void url(const std::string& url);
    void show(const ShareState& state);

private:
    Print print_;
    ShareState last_;
};

}  // namespace beam
