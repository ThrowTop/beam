#pragma once
// What the app needs from Windows: one running instance, helper processes, Explorer, sign-in start.
//
// beam runs all day, so what loads Explorer's libraries (dialogs, shortcuts, opening folders) runs in
// a second beam-app that ends right after: run_self().

#include <functional>
#include <string>
#include <vector>

namespace beam::shell {

// What another start hands to the running app.
struct Request {
    enum class Kind {
        Show,
        Send,    // peer: a PC's name
        Link,
        Folder,  // Where received files go. peer: the code of the PC it is for, or empty for the default
    } kind = Kind::Show;
    std::string peer;
    std::vector<std::string> paths;  // UTF-8
};

// False when another instance has this name; it then got the request.
bool become_only_instance(const std::string& name, const Request& request);
bool hand_over(const std::string& name, const Request& request);  // False when nobody took it.
// Calls back on a thread of its own, until stop_listening().
void listen(const std::string& name, std::function<void(Request)> on_request);
void stop_listening(const std::string& name);  // Before the slow part of quitting, so a new start does not land here.

// Runs `work` on the main thread, in order. From any thread; it waits until start_posting() was called there.
void post(std::function<void()> work);
void start_posting();

std::wstring program();  // This program's path
void run_self(const std::vector<std::string>& arguments);
void do_open_folder(const std::string& path);  // Creates it when missing.
std::vector<std::string> choose(bool folder, void* owner);  // Files or one folder; empty when cancelled. Needs COM.

void open_folder(const std::string& path);
void show_in_folder(const std::string& path);
void copy_text(const std::string& text);

bool starts_at_sign_in();
void set_starts_at_sign_in(bool on);

std::vector<std::string> arguments();  // UTF-8, without the program
void show_error(const std::string& text);

}  // namespace beam::shell
