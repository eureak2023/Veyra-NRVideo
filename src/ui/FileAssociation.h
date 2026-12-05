#pragma once

// Per-user video file association (HKCU, no elevation).
//
// Windows 10/11 do not let a program make itself the default for a file type:
// the per-type UserChoice is protected and only the user can set it in
// Settings. What a program may do, and what this registers, is:
//   * a ProgID (Veyra.Video) with an open command and icon;
//   * the ProgID under each extension's OpenWithProgids ("Open with" list);
//   * Applications\<player exe> with SupportedTypes;
//   * Capabilities + RegisteredApplications, so Veyra appears in
//     Settings > Apps > Default apps, where the user picks it.
// Every function takes the registry root (HKEY_CURRENT_USER in the product,
// a private hive in tests) and only touches keys and values Veyra owns.

#include "LoginStartup.h"

#include <array>
#include <filesystem>
#include <string>
#include <string_view>
#include <windows.h>

namespace veyra::ui::file_association {

inline constexpr wchar_t progId[] = L"Veyra.Video";
inline constexpr wchar_t appName[] = L"Veyra";
inline constexpr wchar_t classesKey[] = L"Software\\Classes\\";
inline constexpr wchar_t capabilitiesKey[] = L"Software\\Veyra\\Capabilities";
inline constexpr wchar_t registeredAppsKey[] = L"Software\\RegisteredApplications";

inline constexpr std::array<std::wstring_view, 24> videoExtensions{
    L".mp4", L".m4v", L".mkv", L".webm", L".avi", L".mov", L".wmv", L".asf",
    L".flv", L".f4v", L".ts", L".m2ts", L".mts", L".m2t", L".mpg", L".mpeg",
    L".vob", L".3gp", L".3g2", L".ogv", L".rm", L".rmvb", L".divx", L".hevc"};

// The executable Windows should start: the portable package's root launcher
// when the player runs from a version directory, else the player itself.
inline std::filesystem::path executableForPlayer(const std::filesystem::path& player) {
    return login_startup::executableForPlayer(player);
}

inline std::wstring openCommandFor(const std::filesystem::path& executable) {
    const auto quoted = login_startup::commandFor(executable);
    return quoted.empty() ? std::wstring{} : quoted + L" \"%1\"";
}

namespace detail {
inline LSTATUS setString(HKEY root, const std::wstring& key, const wchar_t* name, const std::wstring& value) {
    return RegSetKeyValueW(root, key.c_str(), name, REG_SZ, value.c_str(),
                           static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
}
inline std::wstring readString(HKEY root, const std::wstring& key, const wchar_t* name) {
    wchar_t buffer[2048]{};
    DWORD bytes = sizeof(buffer);
    if (RegGetValueW(root, key.c_str(), name, RRF_RT_REG_SZ | RRF_NOEXPAND, nullptr, buffer, &bytes) != ERROR_SUCCESS)
        return {};
    return buffer;
}
inline LSTATUS deleteTree(HKEY root, const std::wstring& key) {
    const auto status = RegDeleteTreeW(root, key.c_str());
    if (status != ERROR_SUCCESS && status != ERROR_FILE_NOT_FOUND) return status;
    const auto removed = RegDeleteKeyW(root, key.c_str());
    return removed == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : removed;
}
inline LSTATUS deleteValue(HKEY root, const std::wstring& key, const wchar_t* name) {
    const auto status = RegDeleteKeyValueW(root, key.c_str(), name);
    return status == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : status;
}
inline std::wstring classes(std::wstring_view tail) { return std::wstring(classesKey) + std::wstring(tail); }
inline std::wstring applicationKey(const std::filesystem::path& executable) {
    return classes(L"Applications\\") + executable.filename().wstring();
}
} // namespace detail

// True when this copy of Veyra is the registered open command.
inline bool isRegistered(HKEY root, const std::filesystem::path& executable) {
    const auto command = openCommandFor(executable);
    if (command.empty()) return false;
    const auto actual = detail::readString(root, detail::classes(progId) + L"\\shell\\open\\command", nullptr);
    return actual.size() == command.size() &&
        CompareStringOrdinal(actual.c_str(), static_cast<int>(actual.size()), command.c_str(),
                             static_cast<int>(command.size()), TRUE) == CSTR_EQUAL;
}

// Registers (or re-points, after the package moved) every key listed above.
// Description and type name are shown by Explorer and Settings.
inline LSTATUS registerFor(HKEY root, const std::filesystem::path& executable,
                           const std::wstring& typeName, const std::wstring& description) {
    const auto command = openCommandFor(executable);
    if (command.empty()) return ERROR_INVALID_NAME;
    const auto attrs = GetFileAttributesW(executable.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) return GetLastError();
    if (attrs & FILE_ATTRIBUTE_DIRECTORY) return ERROR_DIRECTORY;
    const auto icon = login_startup::commandFor(executable) + L",0";
    using namespace detail;

    const auto prog = classes(progId);
    LSTATUS status = setString(root, prog, nullptr, typeName);
    if (status == ERROR_SUCCESS) status = setString(root, prog + L"\\DefaultIcon", nullptr, icon);
    if (status == ERROR_SUCCESS) status = setString(root, prog + L"\\shell\\open\\command", nullptr, command);

    const auto app = applicationKey(executable);
    if (status == ERROR_SUCCESS) status = setString(root, app, L"FriendlyAppName", appName);
    if (status == ERROR_SUCCESS) status = setString(root, app + L"\\DefaultIcon", nullptr, icon);
    if (status == ERROR_SUCCESS) status = setString(root, app + L"\\shell\\open\\command", nullptr, command);

    if (status == ERROR_SUCCESS) status = setString(root, capabilitiesKey, L"ApplicationName", appName);
    if (status == ERROR_SUCCESS) status = setString(root, capabilitiesKey, L"ApplicationDescription", description);
    if (status == ERROR_SUCCESS) status = setString(root, capabilitiesKey, L"ApplicationIcon", icon);

    for (const auto extension : videoExtensions) {
        if (status != ERROR_SUCCESS) break;
        const std::wstring ext(extension);
        status = RegSetKeyValueW(root, classes(ext + L"\\OpenWithProgids").c_str(), progId, REG_NONE, nullptr, 0);
        if (status == ERROR_SUCCESS) status = setString(root, app + L"\\SupportedTypes", ext.c_str(), L"");
        if (status == ERROR_SUCCESS)
            status = setString(root, std::wstring(capabilitiesKey) + L"\\FileAssociations", ext.c_str(), progId);
    }
    if (status == ERROR_SUCCESS) status = setString(root, registeredAppsKey, appName, capabilitiesKey);
    return status;
}

// Removes what registerFor wrote. Another program's ProgIDs, an extension's
// own default and the user's UserChoice are left untouched.
inline LSTATUS unregister(HKEY root, const std::filesystem::path& executable) {
    using namespace detail;
    LSTATUS status = deleteTree(root, classes(progId));
    for (const auto extension : videoExtensions) {
        const auto result = deleteValue(root, classes(std::wstring(extension) + L"\\OpenWithProgids"), progId);
        if (status == ERROR_SUCCESS) status = result;
    }
    for (const auto& result : {deleteTree(root, applicationKey(executable)),
                               deleteTree(root, capabilitiesKey),
                               deleteValue(root, registeredAppsKey, appName)})
        if (status == ERROR_SUCCESS) status = result;
    return status;
}

} // namespace veyra::ui::file_association
