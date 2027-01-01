#include "report.h"

#include <nlohmann/json.hpp>

#include <algorithm>

namespace beam {

namespace {

using Json = nlohmann::ordered_json;

constexpr uint64_t kShowEvery = 200;  // Milliseconds
constexpr uint64_t kMeasureEvery = 500;

// Text from another PC may not be valid UTF-8.
std::string line(const Json& value) { return value.dump(-1, ' ', false, Json::error_handler_t::replace); }

const char* state_text(ShareState::Receiver::State state) {
    using State = ShareState::Receiver::State;
    switch (state) {
        case State::Connecting: return "connecting";
        case State::Looking: return "looking";
        case State::Receiving: return "receiving";
        case State::Done: return "done";
        case State::Left: return "left";
        case State::Failed: return "failed";
    }
    return "";
}

}  // namespace

std::string error_line(const std::string& problem) { return line({{"event", "error"}, {"problem", problem}}); }

std::string failed_line(const std::string& error) {
    const size_t colon = error.find(": ");  // A path has none: Windows allows no colon in names.
    const std::string path = error.substr(0, colon);
    return line({{"event", "failed"},
                 {"file", path.starts_with("\\\\?\\") ? path.substr(4) : path},
                 {"problem", colon == std::string::npos ? "" : error.substr(colon + 2)}});
}

SendReport::SendReport(std::string peer, const std::vector<SourceFile>& files, uint64_t failed, Print print)
    : peer_(std::move(peer)), print_(std::move(print)), total_files_(files.size() + failed), failed_(failed) {
    for (const SourceFile& file : files) {
        sizes_.push_back(file.size);
        total_ += file.size;
    }
}

void SendReport::show(const Event& event, uint64_t now) {
    using Kind = Event::Kind;
    switch (event.kind) {
        case Kind::Connecting: {
            Json value{{"event", "connecting"}, {"peer", peer_}};
            if (!event.text.empty()) value["problem"] = event.text;
            print_(line(value));
            break;
        }
        case Kind::Connected:
            print_(line({{"event", "connected"}, {"peer", peer_}}));
            // The time without a connection is not part of the speed.
            measured_at_ = now;
            measured_ = moved_;
            break;
        case Kind::FileChecking:
            print_(line({{"event", "checking"}, {"file", event.file}, {"bytes", event.done}}));
            break;
        case Kind::FileStarted:
            file_at(event, event.done);
            progress(now, false);
            break;
        case Kind::FileArrived:
            if (event.done > file_done_) moved_ += event.done - file_done_;
            file_at(event, event.done);
            measure(now);
            progress(now, false);
            break;
        case Kind::FileDone:
            if (event.size > file_done_) moved_ += event.size - file_done_;
            ++sent_;
            file_ended(event);
            measure(now);
            progress(now, false);
            break;
        case Kind::FileSkipped:
            ++skipped_;
            file_ended(event);
            progress(now, false);
            break;
        case Kind::FileFailed:
            ++failed_;
            print_(line({{"event", "failed"}, {"file", event.file}, {"problem", event.text}}));
            file_ended(event);
            progress(now, false);
            break;
        case Kind::SendFinished:
            if (speed_ == 0 && now > measured_at_) speed_ = double(moved_ - measured_) * 1000 / double(now - measured_at_);
            progress(now, true);
            print_(line({{"event", "finished"}, {"sent", sent_}, {"skipped", skipped_}, {"failed", failed_}}));
            break;
        case Kind::SendFailed:
            if (!file_.empty()) progress(now, true);
            print_(error_line(event.text));
            break;
        case Kind::Listening:
        case Kind::Refused:
        case Kind::FileLost:
        case Kind::Summary:
        case Kind::FileProgress:  // Counts what is still on its way.
        case Kind::Disconnected: break;
    }
}

void SendReport::file_at(const Event& event, uint64_t done) {
    file_ = event.file;
    file_done_ = done;
    if (index_ < sizes_.size() && sizes_[index_] != event.size) {  // It changed since it was counted.
        total_ = total_ - sizes_[index_] + event.size;
        sizes_[index_] = event.size;
    }
    done_ = std::min(total_, std::max(done_, ended_ + done));
}

// A failed file counts as done too: nothing more of it will come, and the rest must still reach the total.
void SendReport::file_ended(const Event& event) {
    file_at(event, event.size);
    ended_ += event.size;
    file_done_ = 0;
    ++index_;
}

void SendReport::measure(uint64_t now) {
    if (now - measured_at_ < kMeasureEvery) return;
    const double speed = double(moved_ - measured_) * 1000 / double(now - measured_at_);
    speed_ = speed_ == 0 ? speed : speed_ * 0.7 + speed * 0.3;
    measured_at_ = now;
    measured_ = moved_;
}

void SendReport::progress(uint64_t now, bool last) {
    if (!last && shown_at_ != 0 && now - shown_at_ < kShowEvery) return;
    shown_at_ = now;
    print_(line({{"event", "progress"}, {"file", file_}, {"done", done_}, {"total", total_}, {"files", sent_ + skipped_},
                 {"total_files", total_files_}, {"speed", uint64_t(speed_)}}));
}

void LinkReport::url(const std::string& url) { print_(line({{"event", "link"}, {"url", url}})); }

void LinkReport::show(const ShareState& state) {
    using Receiver = ShareState::Receiver;
    using Status = ShareState::Status;
    const auto show = [this](const Receiver& receiver) {
        const bool moving = receiver.state == Receiver::State::Receiving;
        Json event{{"event", "receiver"}, {"number", receiver.number}, {"state", state_text(receiver.state)}, {"done", receiver.written},
                   {"total", receiver.total}, {"speed", uint64_t(moving ? receiver.speed : 0)}};
        if (receiver.relay) event["relay"] = true;
        print_(line(event));
    };
    if (state.status != last_.status) {
        if (state.status == Status::Ready) print_(line({{"event", "ready"}}));
        else if (state.status == Status::Refused) print_(error_line("the server refused the link"));
        else print_(line({{"event", "reconnecting"}}));
    }
    for (const Receiver& receiver : state.receivers)
        if (!std::ranges::contains(last_.receivers, receiver)) show(receiver);
    // Those that left before they asked for anything are only missing.
    for (Receiver receiver : last_.receivers) {
        if (std::ranges::contains(state.receivers, receiver.number, &Receiver::number)) continue;
        receiver.state = Receiver::State::Left;
        show(receiver);
    }
    last_ = state;
}

}  // namespace beam
