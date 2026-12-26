#pragma once
// Windows' clipboard, on a thread of its own that exists only while the clipboard is shared: the program something was
// copied in may take long to hand it over. Windows reports every change, so nothing has to look.

#include <functional>
#include <memory>

#include "clips.h"

namespace beam {

class Clipboard {
public:
    // Called on the clipboard's thread for text and pictures that were copied on this PC. Not for what a program asks to keep out
    // of such tools, as password managers do.
    explicit Clipboard(std::function<void(Clip)> on_copy);
    ~Clipboard();  // No call comes after it.
    Clipboard(const Clipboard&) = delete;
    Clipboard& operator=(const Clipboard&) = delete;

    void put(Clip clip);  // It does not come back as copied.

private:
    struct Shared;
    std::shared_ptr<Shared> shared_;
};

}  // namespace beam
