#pragma once
// Files dragged onto a window from Explorer, Filey or any other program.

#include <windows.h>

#include <functional>
#include <string>
#include <vector>

struct IDropTarget;

namespace beam {

struct DropHandler {
    std::function<bool(POINT)> over;  // Whether files can be dropped here, in client coordinates
    std::function<void()> leave;
    std::function<void(POINT, std::vector<std::string>)> drop;  // Absolute paths, UTF-8
};

// Ends when the window is destroyed and end_drops() was called. Needs OleInitialize.
IDropTarget* accept_drops(HWND window, DropHandler handler);
void end_drops(HWND window, IDropTarget* target);

}  // namespace beam
