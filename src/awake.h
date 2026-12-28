#pragma once

#include <windows.h>

namespace beam {

// Windows does not go to sleep by itself while one of these is on. Windows counts it per thread, so all of a thread's belong together.
class Awake {
public:
    Awake() = default;
    ~Awake() { set(false); }
    Awake(const Awake&) = delete;
    Awake& operator=(const Awake&) = delete;

    void set(bool on) {
        if (on == on_) return;
        on_ = on;
        static thread_local int count = 0;
        count += on ? 1 : -1;
        if (on && count == 1) SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
        if (on || count != 0) return;
        // The time without input starts now: a transfer that lost its connection gets the chance to come back.
        SetThreadExecutionState(ES_SYSTEM_REQUIRED);
        SetThreadExecutionState(ES_CONTINUOUS);
    }

private:
    bool on_ = false;
};

}  // namespace beam
