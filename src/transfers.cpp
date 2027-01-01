#include "transfers.h"

#include <algorithm>

namespace beam {

namespace {

constexpr uint64_t kShowEvery = 100;  // Milliseconds between progress updates
constexpr uint64_t kWorthShowing = 64 << 20;  // Takes a moment to read
constexpr char kMore[] = " and more";

std::string file_count(uint64_t count) { return count == 1 ? "1 file" : std::to_string(count) + " files"; }
// "photos/sub/a.jpg" belongs to the dropped "photos".
std::string item_name(const std::string& file) { return file.substr(0, file.find('/')); }

}  // namespace

std::optional<TransferRow> Transfers::apply(const Event& event, uint64_t now) {
    using Kind = Event::Kind;
    using Status = TransferRow::Status;
    if (event.transfer == 0) return std::nullopt;
    if (!event.incoming && event.total_files == 0) return std::nullopt;  // Only connecting, to pair
    const bool about_file = !event.file.empty() && event.kind != Kind::Connected && event.kind != Kind::Disconnected;
    // A connection that brought nothing is not a transfer.
    if (event.incoming && !about_file && !transfers_.contains(event.transfer)) return std::nullopt;

    Transfer& transfer = transfers_[event.transfer];
    TransferRow& row = transfer.row;
    row.id = event.transfer;
    row.peer = event.peer;
    row.incoming = event.incoming;
    if (about_file) {
        const std::string item = item_name(event.file);
        transfer.lost = false;
        if (row.title.empty()) row.title = item;
        else if (row.title != item && !row.title.ends_with(kMore)) row.title += kMore;
    }

    bool ended = false;
    switch (event.kind) {
        case Kind::Listening:
        case Kind::Refused:
        case Kind::Summary:
        case Kind::FileArrived: return std::nullopt;
        case Kind::Connecting:
            row.status = Status::Waiting;
            row.detail = event.text.empty() ? "Connecting..." : "Waiting: " + event.text;
            break;
        case Kind::Connected:
            row.status = Status::Active;
            row.detail = "Connected";
            transfer.speed.restart(now);
            break;
        case Kind::FileChecking:
            row.status = Status::Active;
            // One large file is always shown; of many small ones, some.
            if (event.done < kWorthShowing && now - transfer.shown_at < kShowEvery) return std::nullopt;
            if (event.verify && event.total_size > 0) row.fraction = std::min(1.0, double(transfer.finished_size) / double(event.total_size));
            row.detail = event.verify ? "Comparing " + event.file + ", " + size_text(double(event.done))
                                      : "Checking the " + size_text(double(event.done)) + " that arrived before";
            break;
        case Kind::FileStarted:
        case Kind::FileProgress: {
            const uint64_t done = transfer.finished_size + event.done;
            if (event.kind == Kind::FileStarted) {
                // Bytes an earlier attempt sent are not speed.
                if (event.done > 0 || done < transfer.measured_size) transfer.speed.restart(now), transfer.measured_size = done;
            }
            transfer.speed.add(done - std::min(done, transfer.measured_size), now);
            transfer.measured_size = done;
            row.status = Status::Active;
            if (now - transfer.shown_at < kShowEvery) return std::nullopt;
            const uint64_t total = event.incoming ? transfer.finished_size + event.size : event.total_size;
            row.fraction = total == 0 ? 0 : std::min(1.0, double(done) / double(total));
            row.detail = size_text(double(done)) + " of " + size_text(double(total));
            if (transfer.speed.now() > 0) row.detail += ", " + size_text(transfer.speed.now()) + "/s";
            // What else comes, only the sender knows.
            if (const uint64_t seconds = event.incoming ? 0 : transfer.speed.seconds_for(total - std::min(total, done))) row.detail += ", " + time_left_text(seconds);
            break;
        }
        case Kind::FileDone:
        case Kind::FileSkipped:
            // The sender asks again when the answer was lost with the connection.
            if (event.incoming && event.kind == Kind::FileSkipped && event.file == transfer.last_done) return std::nullopt;
            transfer.last_done = event.file;
            ++transfer.files;
            transfer.finished_size += event.size;
            if (event.kind == Kind::FileSkipped) transfer.measured_size += event.size;  // It took no time.
            if (event.incoming && event.kind == Kind::FileDone) row.stored = event.text;
            return std::nullopt;
        case Kind::FileFailed:
            ++transfer.failed;
            transfer.last_failure = event.text;
            transfer.last_failed = event.file;
            return std::nullopt;
        case Kind::FileLost:
            transfer.lost = true;
            return std::nullopt;
        case Kind::SendFailed:
            row.status = Status::Failed;
            row.detail = event.text;
            ended = true;
            break;
        case Kind::SendFinished:
        case Kind::Disconnected:
            if (transfer.lost) {
                row.status = Status::Failed;
                row.detail = "The connection was lost; it continues when the other PC reconnects";
                break;  // What arrived still counts then.
            }
            row.status = transfer.failed ? Status::Failed : Status::Done;
            row.fraction = 1;
            row.detail = file_count(transfer.files) + ", " + size_text(double(transfer.finished_size));
            if (event.verify) row.detail = "The same on both PCs: " + row.detail;
            if (transfer.failed && event.verify) row.detail = file_count(transfer.failed) + " not the same, " + transfer.last_failed + ": " + transfer.last_failure;
            else if (transfer.failed) row.detail = file_count(transfer.failed) + " failed: " + transfer.last_failure;
            ended = true;
            break;
    }
    transfer.shown_at = now;
    const TransferRow result = row;
    if (ended) transfers_.erase(event.transfer);
    return result;
}

}  // namespace beam
