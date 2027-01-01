#pragma once
// How fast something goes, and how long it still takes.

#include <algorithm>
#include <cstdint>
#include <string>

namespace beam {

class Speed {
public:
    // Milliseconds. The first call only starts the clock, and time before `restart` does not count.
    void add(uint64_t bytes, uint64_t time) {
        if (since_ == 0) return restart(time);
        bytes_ += bytes;
        if (time - since_ < kMeasureEvery) return;
        const double latest = double(bytes_) * 1000 / double(time - since_);
        now_ = count_ == 0 ? latest : now_ * 0.7 + latest * 0.3;
        ++count_;
        average_ += (latest - average_) * std::max(1.0 / double(count_), kSlowly);
        restart(time);
    }
    void restart(uint64_t time) {
        since_ = time;
        bytes_ = 0;
    }
    double now() const { return now_; }  // Bytes a second; 0 when not known yet
    // 0: not known yet.
    uint64_t seconds_for(uint64_t bytes) const { return count_ < kEnough || average_ < 1 ? 0 : uint64_t(std::min(double(bytes) / average_, 1e9)) + 1; }

private:
    static constexpr uint64_t kMeasureEvery = 500;
    static constexpr double kSlowly = 0.02;  // For the average: about the last 25 s, so the time left does not jump.
    static constexpr int kEnough = 6;
    double now_ = 0, average_ = 0;
    uint64_t since_ = 0, bytes_ = 0;
    int count_ = 0;
};

// "about 5 h 40 min left"; nothing for 0.
inline std::string time_left_text(uint64_t seconds) {
    if (seconds == 0) return {};
    if (seconds < 60) return "less than a minute left";
    const uint64_t minutes = (seconds + 30) / 60, hours = minutes / 60, days = hours / 24;
    if (days > 0) return "about " + std::to_string(days) + " d " + std::to_string(hours % 24) + " h left";
    if (hours > 0) return "about " + std::to_string(hours) + " h " + std::to_string(minutes % 60) + " min left";
    return "about " + std::to_string(minutes) + " min left";
}

}  // namespace beam
