#pragma once
// The app, and its helper modes. src/main.cpp calls it when the program is not started as a command.

#include <string>
#include <vector>

namespace beam {

int app_main(const std::vector<std::string>& arguments);

}  // namespace beam
