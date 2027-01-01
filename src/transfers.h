#pragma once
// Turns a node's events into one line per transfer, for an interface.

#include <map>
#include <optional>
#include <string>

#include "node.h"

namespace beam {

struct TransferRow {
    enum class Status { Waiting, Active, Done, Failed };
    uint64_t id = 0;
    Key peer{};
    bool incoming = false;
    Status status = Status::Waiting;
    std::string title;
    std::string detail;
    std::string stored;  // Receiving: where the last file went.
    double fraction = 0;
    bool operator==(const TransferRow&) const = default;
};

class Transfers {
public:
    // The row to show after the event, or nothing when it changes nothing worth showing yet.
    std::optional<TransferRow> apply(const Event& event, uint64_t now_ms);

private:
    struct Transfer {
        TransferRow row;
        uint64_t finished_size = 0;
        uint64_t files = 0;    // Stored or already there
        uint64_t failed = 0;
        std::string last_failure, last_failed;
        std::string last_done;
        bool lost = false;  // Receiving: interrupted in the middle of a file, and it may go on.
        uint64_t shown_at = 0;
        uint64_t measured_at = 0;
        uint64_t measured_size = 0;
        double speed = 0;
    };
    std::map<uint64_t, Transfer> transfers_;
};

}  // namespace beam
