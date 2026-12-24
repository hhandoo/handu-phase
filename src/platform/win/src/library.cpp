// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/platform/win/library.hpp"

#include <windows.h>

#include <string>
#include <system_error>

namespace hp::platform::win {

bool restrict_dll_search() noexcept {
    if (SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32) == FALSE) {
        return false;
    }
    // Removes the current directory from the search order of calls that do not use the
    // LOAD_LIBRARY_SEARCH_* flags (for example calls made by plugin code).
    return SetDllDirectoryW(L"") != FALSE;
}

LoadedLibrary load_library_restricted(const std::filesystem::path& file) {
    LoadedLibrary result;
    const std::wstring& native = file.native();
    // "\\.\" names devices and "\\?\GLOBALROOT" reaches the object manager: never plugins.
    if (!file.is_absolute() || native.starts_with(L"\\\\.\\") || native.starts_with(L"\\\\?\\GLOBALROOT")) {
        result.error = ERROR_BAD_PATHNAME;
        return result;
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec) || ec) {
        result.error = ERROR_FILE_NOT_FOUND;
        return result;
    }
    HMODULE module = LoadLibraryExW(native.c_str(), nullptr,
                                    LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (module == nullptr) {
        result.error = GetLastError();
        return result;
    }
    result.handle = std::shared_ptr<void>(module, [](void* handle) { (void)FreeLibrary(static_cast<HMODULE>(handle)); });
    return result;
}

void* library_symbol(const std::shared_ptr<void>& library, const char* name) noexcept {
    if (library == nullptr || name == nullptr) {
        return nullptr;
    }
    FARPROC symbol = GetProcAddress(static_cast<HMODULE>(library.get()), name);
    return reinterpret_cast<void*>(symbol);
}

bool is_module_loaded(const wchar_t* file_name) noexcept {
    HMODULE module = nullptr;
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, file_name, &module) != FALSE &&
           module != nullptr;
}

} // namespace hp::platform::win
