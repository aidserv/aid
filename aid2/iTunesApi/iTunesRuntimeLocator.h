#pragma once

#ifdef _WIN32

#include <Windows.h>

#include <filesystem>
#include <string>
#include <vector>

namespace aid2 {

enum class iTunesRuntimeSource {
    None = 0,
    TraditionalService,
    StorePackage
};

struct iTunesRuntimeInfo {
    bool valid = false;
    iTunesRuntimeSource source = iTunesRuntimeSource::None;
    DWORD serviceProcessId = 0;
    std::filesystem::path serviceExecutable;
    std::wstring packageFullName;
    std::filesystem::path packageRoot;
    std::filesystem::path stagedPackageRoot;
    std::filesystem::path coreFoundationDll;
    std::filesystem::path mobileDeviceDll;
    std::filesystem::path airTrafficHostDll;
    std::vector<std::filesystem::path> dependencyDirectories;
    std::wstring detectionSource;
    std::string errorCode;
    std::wstring errorMessage;
};

iTunesRuntimeInfo LocateiTunesRuntime();
bool addiTunesFrameworkDllDir();
HMODULE LoadiTunesRuntimeDll(const wchar_t* fileName);

} // namespace aid2

#endif
