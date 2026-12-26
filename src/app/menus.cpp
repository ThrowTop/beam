#include "menus.h"

#include <windows.h>

#include <shlobj.h>
#include <wrl/client.h>
#include <wrl/implements.h>

#include <algorithm>

#include "files.h"

namespace beam {

namespace fs = std::filesystem;
using Microsoft::WRL::ClassicCom;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::RuntimeClass;
using Microsoft::WRL::RuntimeClassFlags;

namespace {

// Of the class Windows asks for after a click; a test has its own.
constexpr CLSID kClick = {0x8f0c4a52, 0x6d1b, 0x4c1e, {0x9a, 0x37, 0x2e, 0x5b, 0x71, 0xc0, 0xd4, 0x16}};
constexpr CLSID kTestClick = {0x8f0c4a53, 0x6d1b, 0x4c1e, {0x9a, 0x37, 0x2e, 0x5b, 0x71, 0xc0, 0xd4, 0x16}};
constexpr std::wstring_view kLink = L"link";
constexpr size_t kCodeStart = 16;  // Windows shows entries with long key names, but clicks on them do nothing.
constexpr UINT kWaitForClick = 30000;

std::wstring text_of(const CLSID& id) {
    wchar_t text[40];
    return StringFromGUID2(id, text, 40) ? text : L"";
}

bool set(const std::wstring& key, const wchar_t* name, const std::wstring& text) {
    return RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), name, REG_SZ, text.c_str(), DWORD((text.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

// A name as it reads in a menu: & would underline the next letter, and @ at the start means a text inside a program.
std::wstring menu_text(const std::string& name) {
    std::wstring text;
    for (const wchar_t c : to_wide(name)) text.append(c == L'&' ? 2 : 1, c);
    return text.starts_with(L'@') ? L" " + text : text;
}

// Windows gives it the clicked entry's key name and the files, then calls Execute.
class Click : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IExecuteCommand, IObjectWithSelection, IInitializeCommand> {
public:
    explicit Click(std::optional<shell::Request>& result) : result_(result) {}

    IFACEMETHODIMP Initialize(PCWSTR name, IPropertyBag*) override {
        name_ = name ? name : L"";
        return S_OK;
    }
    IFACEMETHODIMP SetSelection(IShellItemArray* items) override {
        items_ = items;
        return S_OK;
    }
    IFACEMETHODIMP GetSelection(REFIID id, void** out) override {
        *out = nullptr;
        return items_ ? items_.CopyTo(id, out) : E_FAIL;
    }
    IFACEMETHODIMP Execute() override {
        // "03-<code>" or "99-link"; the number is only for the order.
        const std::wstring who = name_.size() > 3 ? name_.substr(3) : L"";
        shell::Request request{who == kLink ? shell::Request::Kind::Link : shell::Request::Kind::Send, who == kLink ? "" : to_utf8(who),
                               shell::paths_of(items_.Get())};
        if (!who.empty() && !request.paths.empty()) result_ = std::move(request);
        PostQuitMessage(0);
        return S_OK;
    }
    IFACEMETHODIMP SetKeyState(DWORD) override { return S_OK; }
    IFACEMETHODIMP SetParameters(LPCWSTR) override { return S_OK; }
    IFACEMETHODIMP SetPosition(POINT) override { return S_OK; }
    IFACEMETHODIMP SetShowWindow(int) override { return S_OK; }
    IFACEMETHODIMP SetNoShowUI(BOOL) override { return S_OK; }
    IFACEMETHODIMP SetDirectory(LPCWSTR) override { return S_OK; }

private:
    std::optional<shell::Request>& result_;
    std::wstring name_;
    ComPtr<IShellItemArray> items_;
};

class Factory : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IClassFactory> {
public:
    explicit Factory(std::optional<shell::Request>& result) : result_(result) {}

    IFACEMETHODIMP CreateInstance(IUnknown* outer, REFIID id, void** out) override {
        *out = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        const ComPtr<Click> click = Microsoft::WRL::Make<Click>(result_);
        return click ? click.CopyTo(id, out) : E_OUTOFMEMORY;
    }
    IFACEMETHODIMP LockServer(BOOL) override { return S_OK; }

private:
    std::optional<shell::Request>& result_;
};

constexpr wchar_t kLinkSuffix[] = L" (beam).lnk";  // Marked the Send to entries that were ours.
constexpr std::string_view kStart = "# beam: these lines are beam's own; turn them off in its Settings.";
constexpr std::string_view kEnd = "# beam: end";

std::string without_beam_lines(std::string actions) {
    const std::string newline = actions.contains("\r\n") ? "\r\n" : "\n";
    if (const size_t start = actions.find(kStart); start != std::string::npos) {
        size_t end = actions.find(kEnd, start);
        // Without its end, only the first line is known to be ours.
        end = end == std::string::npos ? start + kStart.size() : end + kEnd.size();
        end = std::min(actions.size(), actions.find('\n', end) == std::string::npos ? actions.size() : actions.find('\n', end) + 1);
        actions.erase(start, end - start);
        // And the empty line that was put before them.
        if (std::string_view(actions).substr(0, start).ends_with(newline + newline)) actions.erase(start - newline.size(), newline.size());
    }
    return actions;
}

}  // namespace

bool update_menu(const std::wstring& program, const std::vector<Peer>& peers, bool on, const fs::path& test_home) {
    const bool test = !test_home.empty();
    const std::wstring classes = L"Software\\Classes\\", id = text_of(test ? kTestClick : kClick), server = classes + L"CLSID\\" + id;
    const std::wstring menu = classes + (test ? L"SystemFileAssociations\\.beam-test\\shell\\beam-test" : L"AllFilesystemObjects\\shell\\beam");
    const auto remove = [](const std::wstring& key) {
        const LSTATUS result = RegDeleteTreeW(HKEY_CURRENT_USER, key.c_str());
        return result == ERROR_SUCCESS || result == ERROR_FILE_NOT_FOUND;
    };
    if (!remove(menu)) return false;
    if (!on) return remove(server);

    const std::wstring home = test ? L" --home \"" + test_home.native() + L"\"" : L"";
    bool ok = set(server, nullptr, L"beam") && set(server + L"\\LocalServer32", nullptr, L"\"" + program + L"\"" + home + L" --verb");
    ok = ok && set(menu, L"MUIVerb", test ? L"Beam test" : L"Beam") && set(menu, L"Icon", L"\"" + program + L"\"") && set(menu, L"SubCommands", L"") &&
         set(menu, L"MultiSelectModel", L"Player");
    const auto add = [&](const std::wstring& name, const std::wstring& text) {
        const std::wstring key = menu + L"\\shell\\" + name;
        ok = ok && set(key, L"MUIVerb", text) && set(key, L"MultiSelectModel", L"Player") && set(key + L"\\command", L"DelegateExecute", id);
        return key;
    };
    for (size_t i = 0; i < std::min(peers.size(), size_t(90)); ++i) {
        const std::wstring number = std::to_wstring(i);
        add((number.size() < 2 ? L"0" : L"") + number + L"-" + to_wide(to_code(peers[i].key).substr(0, kCodeStart)), menu_text(peers[i].name));
    }
    const std::wstring link = add(L"99-" + std::wstring(kLink), L"Anyone, with a link");
    if (const DWORD line_before = ECF_SEPARATORBEFORE; !peers.empty())
        RegSetKeyValueW(HKEY_CURRENT_USER, link.c_str(), L"CommandFlags", REG_DWORD, &line_before, sizeof line_before);
    return ok;
}

std::optional<shell::Request> take_click(bool test) {
    std::optional<shell::Request> result;
    const ComPtr<Factory> factory = Microsoft::WRL::Make<Factory>(result);
    DWORD cookie = 0;
    if (!factory || FAILED(CoRegisterClassObject(test ? kTestClick : kClick, factory.Get(), CLSCTX_LOCAL_SERVER, REGCLS_SINGLEUSE, &cookie))) return {};
    SetTimer(nullptr, 0, kWaitForClick, [](HWND, UINT, UINT_PTR, DWORD) { PostQuitMessage(1); });  // Nobody asked.
    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) DispatchMessageW(&message);
    CoRevokeClassObject(cookie);
    CoDisconnectObject(factory.Get(), 0);
    return result;
}

void remove_old_send_to(const fs::path& folder) {
    std::error_code error;
    for (fs::directory_iterator it(folder, error), end; !error && it != end; it.increment(error))
        if (it->path().native().ends_with(kLinkSuffix)) DeleteFileW(it->path().c_str());
}

void remove_old_filey(const fs::path& folder) {
    std::error_code error;
    fs::path path = folder / L"Actions" / L"Actions.conf";
    if (const fs::path real = fs::canonical(path, error); !error) path = real;  // A linked file stays a link.
    const std::optional<std::string> before = read_all(path);
    if (!before) return;
    if (const std::string after = without_beam_lines(*before); after != before) write_all(path, after);
}

void remove_old_menus() {
    const auto known = [](const KNOWNFOLDERID& id) {
        wchar_t* text = nullptr;
        fs::path folder;
        if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &text))) folder = text;
        CoTaskMemFree(text);
        return folder;
    };
    remove_old_send_to(known(FOLDERID_SendTo));
    remove_old_filey(known(FOLDERID_RoamingAppData) / L"Filey");
}

}  // namespace beam
