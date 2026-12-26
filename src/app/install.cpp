#include "install.h"

#include <windows.h>

#include <shlobj.h>
#include <wrl/client.h>

namespace beam {

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

namespace {

std::wstring list_key(bool test) { return std::wstring(L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\") + (test ? L"beam test" : L"beam"); }

fs::path shortcut(const fs::path& test_home) {
    if (!test_home.empty()) return test_home / L"beam test.lnk";
    wchar_t* text = nullptr;
    fs::path folder;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Programs, 0, nullptr, &text))) folder = text;
    CoTaskMemFree(text);
    return folder.empty() ? folder : folder / L"beam.lnk";
}

bool write_shortcut(const fs::path& file, const std::wstring& program, const std::wstring& arguments) {
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> saved;
    return !file.empty() && SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(link.GetAddressOf()))) &&
           SUCCEEDED(link->SetPath(program.c_str())) && SUCCEEDED(link->SetArguments(arguments.c_str())) &&
           SUCCEEDED(link->SetWorkingDirectory(fs::path(program).parent_path().c_str())) &&
           SUCCEEDED(link->SetDescription(L"Send files straight to your other PCs")) && SUCCEEDED(link.As(&saved)) &&
           SUCCEEDED(saved->Save(file.c_str(), TRUE));
}

}  // namespace

bool is_registered(const fs::path& test_home) {
    return RegGetValueW(HKEY_CURRENT_USER, list_key(!test_home.empty()).c_str(), L"UninstallString", RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
}

bool set_registered(const std::wstring& program, bool on, const fs::path& test_home) {
    const bool test = !test_home.empty();
    const std::wstring key = list_key(test), home = test ? L"--home \"" + test_home.native() + L"\"" : L"";
    const fs::path file = shortcut(test_home);
    if (!on) {
        const bool gone = !file.empty() && (DeleteFileW(file.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND);
        const LSTATUS result = RegDeleteTreeW(HKEY_CURRENT_USER, key.c_str());
        return gone && (result == ERROR_SUCCESS || result == ERROR_FILE_NOT_FOUND);
    }
    bool ok = write_shortcut(file, program, home);
    const auto text = [&](const wchar_t* name, const std::wstring& value) {
        ok = ok && RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), name, REG_SZ, value.c_str(), DWORD((value.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
    };
    const auto number = [&](const wchar_t* name, DWORD value) {
        ok = ok && RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), name, REG_DWORD, &value, sizeof value) == ERROR_SUCCESS;
    };
    text(L"DisplayName", test ? L"beam test" : L"beam");
    text(L"DisplayIcon", program);
    text(L"DisplayVersion", L"" BEAM_VERSION);
    text(L"Publisher", L"ThrowTop");
    text(L"URLInfoAbout", L"https://github.com/ThrowTop/beam");
    text(L"InstallLocation", fs::path(program).parent_path().native());
    number(L"NoModify", 1);
    number(L"NoRepair", 1);
    text(L"UninstallString", L"\"" + program + L"\" " + (test ? home + L" " : L"") + L"--unregister");
    return ok;
}

}  // namespace beam
