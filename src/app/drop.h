#pragma once
// Files dragged onto a window from Explorer, Filey or any other program.

#include <windows.h>

#include <functional>
#include <string>
#include <vector>

struct IDropTarget;

namespace beam {

struct DropHandler {
    std::function<void()> enter;              // Files came over the window
    std::function<std::string(POINT)> over;   // What a drop here does, shown beside the pointer; empty refuses. Client coordinates
    std::function<void()> leave;              // They left, or were dropped
    std::function<void(POINT, std::vector<std::string>)> drop;  // Absolute paths, UTF-8
};

// Ends when the window is destroyed and end_drops() was called. Needs OleInitialize.
IDropTarget* accept_drops(HWND window, DropHandler handler);
void end_drops(HWND window, IDropTarget* target);

}  // namespace beam
