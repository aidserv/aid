#ifdef _WIN32

#include "iTunesRuntimeLocator.h"

#include <appmodel.h>
#include <tlhelp32.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cwctype>
#include <fstream>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <vector>

#pragma comment(lib, "advapi32.lib")

namespace aid2 {
namespace {

constexpr wchar_t kServiceName[] = L"Apple Mobile Device Service";
constexpr wchar_t kServiceExecutable[] = L"AppleMobileDeviceService.exe";
constexpr wchar_t kStoreRuntimeExecutable[] = L"AppleMobileDeviceProcess.exe";
constexpr wchar_t kStorePublisherId[] = L"nzyj5cx40ttqa";
constexpr int kStoreProcessWaitAttempts = 21;
constexpr DWORD kStoreProcessWaitIntervalMs = 250;
constexpr LONG kAppModelErrorNoPackage = 15700;

#if defined(_M_X64)
constexpr WORD kExpectedMachine = IMAGE_FILE_MACHINE_AMD64;
constexpr UINT32 kExpectedPackageArchitecture = PROCESSOR_ARCHITECTURE_AMD64;
constexpr wchar_t kArchSubdirectory[] = L"AMDS64";
#elif defined(_M_IX86)
constexpr WORD kExpectedMachine = IMAGE_FILE_MACHINE_I386;
constexpr UINT32 kExpectedPackageArchitecture = PROCESSOR_ARCHITECTURE_INTEL;
constexpr wchar_t kArchSubdirectory[] = L"AMDS32";
#else
#error Unsupported Windows architecture for iTunes runtime loading.
#endif

struct StorePackageIdentity {
    const wchar_t* familyName;
    const wchar_t* packageName;
};

constexpr std::array<StorePackageIdentity, 2> kStorePackageIdentities{{
    {L"AppleInc.iTunes_nzyj5cx40ttqa", L"AppleInc.iTunes"},
    {L"AppleInc.AppleDevices_nzyj5cx40ttqa", L"AppleInc.AppleDevices"},
}};

struct StorePackageInfo {
    std::wstring fullName;
    std::wstring name;
    std::wstring publisherId;
    UINT32 architecture = 0;
    PACKAGE_VERSION version = {};
    std::filesystem::path root;
};

std::wstring ToLower(std::wstring value) {
    std::transform(value.begin(), value.end(), value.begin(), [](wchar_t ch) {
        return static_cast<wchar_t>(std::towlower(ch));
    });
    return value;
}

std::wstring Trim(std::wstring value) {
    auto isSpace = [](wchar_t ch) {
        return ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n';
    };
    while (!value.empty() && isSpace(value.front())) value.erase(value.begin());
    while (!value.empty() && isSpace(value.back())) value.pop_back();
    return value;
}

std::wstring PathKey(const std::filesystem::path& path) {
    std::error_code ec;
    auto absolute = std::filesystem::absolute(path, ec);
    if (ec) absolute = path;
    return ToLower(absolute.lexically_normal().wstring());
}

void AddUniquePath(std::vector<std::filesystem::path>& paths, const std::filesystem::path& path) {
    if (path.empty()) return;
    const std::wstring key = PathKey(path);
    const auto found = std::find_if(paths.begin(), paths.end(), [&](const auto& existing) {
        return PathKey(existing) == key;
    });
    if (found == paths.end()) paths.push_back(path);
}

iTunesRuntimeInfo Failure(
    std::string code,
    const std::wstring& message,
    DWORD serviceProcessId = 0,
    const std::filesystem::path& serviceExecutable = {}) {
    iTunesRuntimeInfo result;
    result.errorCode = std::move(code);
    result.errorMessage = message;
    result.serviceProcessId = serviceProcessId;
    result.serviceExecutable = serviceExecutable;
    return result;
}

struct ServiceProcessQuery {
    bool serviceExists = false;
    std::optional<DWORD> processId;
    DWORD error = ERROR_SUCCESS;
};

ServiceProcessQuery QueryServiceProcessId() {
    ServiceProcessQuery result;
    SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!manager) {
        result.error = GetLastError();
        return result;
    }

    SC_HANDLE service = OpenServiceW(
        manager,
        kServiceName,
        SERVICE_QUERY_STATUS);
    if (!service) {
        result.error = GetLastError();
        CloseServiceHandle(manager);
        return result;
    }
    result.serviceExists = true;

    SERVICE_STATUS_PROCESS status = {};
    DWORD bytesNeeded = 0;
    if (!QueryServiceStatusEx(
            service,
            SC_STATUS_PROCESS_INFO,
            reinterpret_cast<LPBYTE>(&status),
            sizeof(status),
            &bytesNeeded)) {
        result.error = GetLastError();
    } else if (status.dwCurrentState != SERVICE_RUNNING) {
        result.error = ERROR_SERVICE_NOT_ACTIVE;
    } else if (status.dwProcessId == 0) {
        result.error = ERROR_NOT_FOUND;
    } else {
        result.processId = status.dwProcessId;
    }

    CloseServiceHandle(service);
    CloseServiceHandle(manager);
    return result;
}

std::wstring ParseServiceExecutable(const std::wstring& commandLine) {
    const std::wstring value = Trim(commandLine);
    if (value.empty()) return {};
    if (value.front() == L'"') {
        const std::size_t closing = value.find(L'"', 1);
        if (closing != std::wstring::npos) return value.substr(1, closing - 1);
    }

    const std::wstring lower = ToLower(value);
    const std::size_t exe = lower.find(L".exe");
    if (exe != std::wstring::npos) return value.substr(0, exe + 4);

    const std::size_t space = value.find(L' ');
    return space == std::wstring::npos ? value : value.substr(0, space);
}

std::filesystem::path QueryServiceExecutable() {
    SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!manager) return {};

    SC_HANDLE service = OpenServiceW(
        manager,
        kServiceName,
        SERVICE_QUERY_CONFIG);
    if (!service) {
        CloseServiceHandle(manager);
        return {};
    }

    DWORD required = 0;
    QueryServiceConfigW(service, nullptr, 0, &required);
    std::vector<std::uint8_t> buffer(required);
    std::filesystem::path result;
    if (required != 0 &&
        QueryServiceConfigW(
            service,
            reinterpret_cast<LPQUERY_SERVICE_CONFIGW>(buffer.data()),
            required,
            &required)) {
        const auto* config =
            reinterpret_cast<const QUERY_SERVICE_CONFIGW*>(buffer.data());
        if (config->lpBinaryPathName) {
            result = ParseServiceExecutable(config->lpBinaryPathName);
        }
    }

    CloseServiceHandle(service);
    CloseServiceHandle(manager);
    return result;
}

std::filesystem::path QueryProcessExecutable(DWORD processId) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
    if (!process) return {};

    std::wstring buffer(32768, L'\0');
    DWORD size = static_cast<DWORD>(buffer.size());
    std::filesystem::path result;
    if (QueryFullProcessImageNameW(process, 0, buffer.data(), &size)) {
        buffer.resize(size);
        result = buffer;
    }
    CloseHandle(process);
    return result;
}

std::optional<DWORD> FindServiceProcessByIdentity(DWORD preferredId) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return std::nullopt;

    PROCESSENTRY32W entry = {};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (entry.th32ProcessID == preferredId &&
                ToLower(entry.szExeFile) == ToLower(kServiceExecutable)) {
                CloseHandle(snapshot);
                return entry.th32ProcessID;
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return std::nullopt;
}

bool IsPathWithinRoot(
    const std::filesystem::path& root,
    const std::filesystem::path& path) {
    std::wstring rootKey = PathKey(root);
    if (rootKey.empty()) return false;
    if (rootKey.back() != L'\\') rootKey.push_back(L'\\');
    const std::wstring pathKey = PathKey(path);
    return pathKey.size() > rootKey.size() &&
        pathKey.compare(0, rootKey.size(), rootKey) == 0;
}

bool IsNewerVersion(const PACKAGE_VERSION& candidate, const PACKAGE_VERSION& current) {
    return candidate.Version > current.Version;
}

bool ReadStorePackageInfo(const std::wstring& fullName, StorePackageInfo& package) {
    UINT32 packageIdSize = 0;
    LONG result = PackageIdFromFullName(fullName.c_str(), 0, &packageIdSize, nullptr);
    if (result != ERROR_INSUFFICIENT_BUFFER || packageIdSize == 0) return false;

    std::vector<std::uint8_t> packageIdBuffer(packageIdSize);
    result = PackageIdFromFullName(
        fullName.c_str(),
        0,
        &packageIdSize,
        packageIdBuffer.data());
    if (result != ERROR_SUCCESS) return false;

    const auto* packageId =
        reinterpret_cast<const PACKAGE_ID*>(packageIdBuffer.data());
    package.fullName = fullName;
    package.name = packageId->name ? packageId->name : L"";
    package.publisherId = packageId->publisherId ? packageId->publisherId : L"";
    package.architecture = packageId->processorArchitecture;
    package.version = packageId->version;

    UINT32 pathLength = 0;
    result = GetPackagePathByFullName(fullName.c_str(), &pathLength, nullptr);
    if (result != ERROR_INSUFFICIENT_BUFFER || pathLength == 0) return false;

    std::vector<wchar_t> pathBuffer(pathLength + 1, L'\0');
    result = GetPackagePathByFullName(
        fullName.c_str(),
        &pathLength,
        pathBuffer.data());
    if (result != ERROR_SUCCESS) return false;
    package.root = std::filesystem::path(pathBuffer.data());
    return !package.root.empty();
}

void AppendStorePackagesForFamily(
    const std::wstring& familyName,
    const std::wstring& expectedName,
    std::vector<StorePackageInfo>& packages) {
    for (int attempt = 0; attempt < 3; ++attempt) {
        UINT32 count = 0;
        UINT32 bufferLength = 0;
        LONG result = GetPackagesByPackageFamily(
            familyName.c_str(),
            &count,
            nullptr,
            &bufferLength,
            nullptr);
        if (result == kAppModelErrorNoPackage || count == 0) return;
        if (result != ERROR_INSUFFICIENT_BUFFER) return;

        std::vector<PWSTR> fullNames(count, nullptr);
        std::vector<wchar_t> buffer(bufferLength, L'\0');
        result = GetPackagesByPackageFamily(
            familyName.c_str(),
            &count,
            fullNames.data(),
            &bufferLength,
            buffer.data());
        if (result == ERROR_INSUFFICIENT_BUFFER) continue;
        if (result != ERROR_SUCCESS) return;

        for (UINT32 i = 0; i < count; ++i) {
            if (!fullNames[i]) continue;
            StorePackageInfo package;
            if (!ReadStorePackageInfo(fullNames[i], package)) continue;
            if (package.name != expectedName ||
                package.publisherId != kStorePublisherId) {
                continue;
            }
            const auto duplicate = std::find_if(
                packages.begin(),
                packages.end(),
                [&](const auto& existing) {
                    return existing.fullName == package.fullName;
                });
            if (duplicate == packages.end()) packages.push_back(std::move(package));
        }
        return;
    }
}

std::vector<StorePackageInfo> EnumerateStorePackages() {
    std::vector<StorePackageInfo> packages;
    for (const auto& identity : kStorePackageIdentities) {
        AppendStorePackagesForFamily(
            identity.familyName,
            identity.packageName,
            packages);
    }
    return packages;
}

std::vector<DWORD> FindProcessIdsByExactPath(
    const wchar_t* executableName,
    const std::filesystem::path& expectedExecutable) {
    std::vector<DWORD> processIds;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return processIds;

    const std::wstring expectedName = ToLower(executableName);
    const std::wstring expectedPath = PathKey(expectedExecutable);
    PROCESSENTRY32W entry = {};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (ToLower(entry.szExeFile) != expectedName) continue;
            const auto processExecutable = QueryProcessExecutable(entry.th32ProcessID);
            if (!processExecutable.empty() &&
                PathKey(processExecutable) == expectedPath) {
                processIds.push_back(entry.th32ProcessID);
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return processIds;
}

WORD ReadPeMachine(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return 0;

    IMAGE_DOS_HEADER dos = {};
    file.read(reinterpret_cast<char*>(&dos), sizeof(dos));
    if (!file || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0) return 0;

    file.clear();
    file.seekg(dos.e_lfanew, std::ios::beg);
    DWORD signature = 0;
    IMAGE_FILE_HEADER header = {};
    file.read(reinterpret_cast<char*>(&signature), sizeof(signature));
    file.read(reinterpret_cast<char*>(&header), sizeof(header));
    if (!file || signature != IMAGE_NT_SIGNATURE) return 0;
    return header.Machine;
}

std::vector<std::filesystem::path> QueryServiceModules(DWORD processId) {
    std::vector<std::filesystem::path> modules;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, processId);
    if (snapshot == INVALID_HANDLE_VALUE) return modules;

    MODULEENTRY32W entry = {};
    entry.dwSize = sizeof(entry);
    if (Module32FirstW(snapshot, &entry)) {
        do {
            if (entry.szExePath[0] != L'\0') {
                modules.emplace_back(entry.szExePath);
            }
        } while (Module32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return modules;
}

bool IsAppleRuntimePath(const std::filesystem::path& path) {
    const std::wstring lowerPath = ToLower(path.wstring());
    if (lowerPath.find(L"\\common files\\apple\\") != std::wstring::npos ||
        lowerPath.find(L"\\program files\\itunes\\") != std::wstring::npos) {
        return true;
    }
    for (const auto& component : path) {
        const std::wstring lower = ToLower(component.wstring());
        if (lower.rfind(L"appleinc.itunes_", 0) == 0 ||
            lower.rfind(L"appleinc.appledevices_", 0) == 0) {
            return true;
        }
    }
    return false;
}

std::filesystem::path FindPackageRoot(const std::filesystem::path& path) {
    std::filesystem::path current = path;
    while (!current.empty()) {
        const std::wstring name = ToLower(current.filename().wstring());
        if (name.rfind(L"appleinc.itunes_", 0) == 0 ||
            name.rfind(L"appleinc.appledevices_", 0) == 0) {
            return current;
        }
        const auto parent = current.parent_path();
        if (parent == current) break;
        current = parent;
    }
    return {};
}

void AddCandidateDirectories(
    std::vector<std::filesystem::path>& directories,
    const std::filesystem::path& serviceExecutable,
    const std::vector<std::filesystem::path>& modules) {
    const auto serviceDirectory = serviceExecutable.parent_path();
    AddUniquePath(directories, serviceDirectory);

    const auto serviceName = ToLower(serviceDirectory.filename().wstring());
    if (serviceName == L"amds32" || serviceName == L"amds64") {
        AddUniquePath(directories, serviceDirectory.parent_path());
    }

    const auto commonApple = serviceDirectory.parent_path();
    if (!commonApple.empty()) {
        AddUniquePath(directories, commonApple / L"Apple Application Support");
    }

    const auto packageRoot = FindPackageRoot(serviceExecutable);
    if (!packageRoot.empty()) {
        AddUniquePath(directories, packageRoot);
        AddUniquePath(directories, packageRoot / kArchSubdirectory);
    }

    for (const auto& module : modules) {
        if (IsAppleRuntimePath(module)) {
            AddUniquePath(directories, module.parent_path());
        }
    }
}

std::filesystem::path FindDllInDirectories(
    const std::vector<std::filesystem::path>& directories,
    const wchar_t* name,
    std::optional<std::wstring>& architectureFailure) {
    for (const auto& directory : directories) {
        const auto candidate = directory / name;
        std::error_code ec;
        if (!std::filesystem::is_regular_file(candidate, ec) || ec) continue;
        const WORD machine = ReadPeMachine(candidate);
        if (machine != kExpectedMachine) {
            architectureFailure = candidate.wstring();
            continue;
        }
        return candidate;
    }
    return {};
}

std::filesystem::path FindPackageLoadedDll(
    const std::vector<std::filesystem::path>& modules,
    const std::filesystem::path& packageRoot,
    const wchar_t* name) {
    const std::wstring expectedName = ToLower(name);
    for (const auto& module : modules) {
        if (ToLower(module.filename().wstring()) != expectedName) continue;
        if (!IsPathWithinRoot(packageRoot, module)) continue;
        if (ReadPeMachine(module) != kExpectedMachine) continue;
        return module;
    }
    return {};
}

bool IsCurrentProcessWow64() {
#if defined(_M_IX86)
    BOOL isWow64 = FALSE;
    return IsWow64Process(GetCurrentProcess(), &isWow64) && isWow64;
#else
    return false;
#endif
}

iTunesRuntimeInfo DiscoverTraditionalRuntime() {
    const auto service = QueryServiceProcessId();
    if (!service.processId) {
        if (service.error == ERROR_ACCESS_DENIED) {
            return Failure(
                "APPLE_MOBILE_DEVICE_SERVICE_ACCESS_DENIED",
                L"Access to Apple Mobile Device Service was denied; run with sufficient privileges");
        }
        if (service.serviceExists && service.error == ERROR_SERVICE_NOT_ACTIVE) {
            std::wstring message =
                L"Apple Mobile Device Service is not running; start the service before using aid2";
            if (const auto configured = QueryServiceExecutable(); !configured.empty()) {
                message += L": " + configured.wstring();
            }
            return Failure(
                "APPLE_MOBILE_DEVICE_SERVICE_NOT_RUNNING",
                message);
        }
        if (service.error != ERROR_SUCCESS &&
            service.error != ERROR_SERVICE_DOES_NOT_EXIST) {
            return Failure(
                "APPLE_MOBILE_DEVICE_SERVICE_QUERY_FAILED",
                L"Unable to query Apple Mobile Device Service; Windows error " +
                    std::to_wstring(service.error));
        }
        if (service.serviceExists) {
            return Failure(
                "APPLE_MOBILE_DEVICE_SERVICE_NOT_RUNNING",
                L"Apple Mobile Device Service is not running; start the service before using aid2");
        }
        return Failure(
            "APPLE_MOBILE_DEVICE_SERVICE_NOT_FOUND",
            L"Apple Mobile Device Service was not found; install iTunes or Apple Mobile Device Support");
    }

    const auto processId = FindServiceProcessByIdentity(*service.processId);
    if (!processId) {
        return Failure(
            "APPLE_MOBILE_DEVICE_SERVICE_PROCESS_NOT_FOUND",
            L"Apple Mobile Device Service is running, but its process " +
                std::to_wstring(*service.processId) +
                L" is not AppleMobileDeviceService.exe");
    }

    std::filesystem::path serviceExecutable = QueryProcessExecutable(*processId);
    if (serviceExecutable.empty()) {
        serviceExecutable = QueryServiceExecutable();
    }
    if (serviceExecutable.empty()) {
        return Failure(
            "APPLE_MOBILE_DEVICE_SERVICE_PATH_UNAVAILABLE",
            L"Unable to obtain the AppleMobileDeviceService.exe path",
            *processId);
    }
    if (ToLower(serviceExecutable.filename().wstring()) != ToLower(kServiceExecutable)) {
        return Failure(
            "APPLE_MOBILE_DEVICE_SERVICE_IDENTITY_MISMATCH",
            L"The service process is not AppleMobileDeviceService.exe: " +
                serviceExecutable.wstring(),
            *processId,
            serviceExecutable);
    }
    if (ReadPeMachine(serviceExecutable) != kExpectedMachine) {
        return Failure(
            "APPLE_MOBILE_DEVICE_SERVICE_ARCHITECTURE_MISMATCH",
            L"AppleMobileDeviceService.exe architecture does not match aid2: " +
                serviceExecutable.wstring(),
            *processId,
            serviceExecutable);
    }

    const auto modules = QueryServiceModules(*processId);
    const auto serviceDirectory = serviceExecutable.parent_path();

    std::filesystem::path coreFoundation;
    std::filesystem::path mobileDevice;
    std::filesystem::path legacyMobileDevice;
    for (const auto& module : modules) {
        const std::wstring name = ToLower(module.filename().wstring());
        if (name == L"corefoundation.dll" && coreFoundation.empty()) {
            coreFoundation = module;
        } else if (name == L"mobiledevice.dll" && mobileDevice.empty()) {
            mobileDevice = module;
        } else if (name == L"itunesmobiledevice.dll" && legacyMobileDevice.empty()) {
            legacyMobileDevice = module;
        }
    }

    std::vector<std::filesystem::path> candidateDirectories;
    AddUniquePath(candidateDirectories, serviceDirectory);
    AddCandidateDirectories(candidateDirectories, serviceExecutable, modules);

    std::optional<std::wstring> architectureFailure;
    if (coreFoundation.empty() ||
        ReadPeMachine(coreFoundation) != kExpectedMachine) {
        coreFoundation = FindDllInDirectories(
            candidateDirectories,
            L"CoreFoundation.dll",
            architectureFailure);
    }
    if (mobileDevice.empty() ||
        ReadPeMachine(mobileDevice) != kExpectedMachine) {
        mobileDevice = FindDllInDirectories(
            candidateDirectories,
            L"MobileDevice.dll",
            architectureFailure);
    }
    if (mobileDevice.empty() &&
        (legacyMobileDevice.empty() ||
         ReadPeMachine(legacyMobileDevice) != kExpectedMachine)) {
        legacyMobileDevice = FindDllInDirectories(
            candidateDirectories,
            L"iTunesMobileDevice.dll",
            architectureFailure);
    }

    if (coreFoundation.empty()) {
        std::wstring message =
            L"CoreFoundation.dll for the current aid2 architecture was not found";
        if (architectureFailure) message += L"; incompatible file: " + *architectureFailure;
        return Failure(
            "COREFOUNDATION_DLL_NOT_FOUND",
            message,
            *processId,
            serviceExecutable);
    }
    if (mobileDevice.empty() && legacyMobileDevice.empty()) {
        std::wstring message =
            L"MobileDevice.dll or iTunesMobileDevice.dll for the current aid2 architecture was not found";
        if (architectureFailure) message += L"; incompatible file: " + *architectureFailure;
        return Failure(
            "MOBILEDEVICE_DLL_NOT_FOUND",
            message,
            *processId,
            serviceExecutable);
    }
    if (mobileDevice.empty()) mobileDevice = legacyMobileDevice;

    iTunesRuntimeInfo result;
    result.valid = true;
    result.source = iTunesRuntimeSource::TraditionalService;
    result.serviceProcessId = *processId;
    result.serviceExecutable = serviceExecutable;
    result.coreFoundationDll = coreFoundation;
    result.mobileDeviceDll = mobileDevice;
    result.detectionSource = !modules.empty()
        ? L"AppleMobileDeviceService.exe loaded modules"
        : L"AppleMobileDeviceService.exe directory";

    AddUniquePath(result.dependencyDirectories, serviceDirectory);
    AddUniquePath(result.dependencyDirectories, coreFoundation.parent_path());
    AddUniquePath(result.dependencyDirectories, mobileDevice.parent_path());
    std::optional<std::wstring> airTrafficArchitectureFailure;
    result.airTrafficHostDll = FindDllInDirectories(
        candidateDirectories,
        L"AirTrafficHost.dll",
        airTrafficArchitectureFailure);
    if (!result.airTrafficHostDll.empty()) {
        AddUniquePath(
            result.dependencyDirectories,
            result.airTrafficHostDll.parent_path());
    }
    for (const auto& directory : candidateDirectories) {
        std::error_code ec;
        if (std::filesystem::is_directory(directory, ec) && !ec) {
            AddUniquePath(result.dependencyDirectories, directory);
        }
    }
    return result;
}

bool GetStoreRuntimeCacheRoot(
    const std::wstring& packageFullName,
    std::filesystem::path& cacheRoot,
    std::wstring& errorMessage) {
    if (packageFullName.empty() ||
        packageFullName.find_first_of(L"\\/:*?\"<>|") != std::wstring::npos) {
        errorMessage = L"Invalid Microsoft Store package full name";
        return false;
    }

    const DWORD required = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    if (required == 0) {
        errorMessage =
            L"LOCALAPPDATA is unavailable; Windows error " +
            std::to_wstring(GetLastError());
        return false;
    }
    std::vector<wchar_t> localAppData(required, L'\0');
    const DWORD length = GetEnvironmentVariableW(
        L"LOCALAPPDATA",
        localAppData.data(),
        required);
    if (length == 0 || length >= required) {
        errorMessage =
            L"Unable to read LOCALAPPDATA; Windows error " +
            std::to_wstring(GetLastError());
        return false;
    }

    cacheRoot = std::filesystem::path(localAppData.data()) /
        L"aidserv" / L"aid" / L"runtime" / packageFullName;
    return true;
}

bool IsSafeRelativePath(const std::filesystem::path& relativePath) {
    if (relativePath.empty()) return false;
    for (const auto& component : relativePath) {
        if (component == L"..") return false;
    }
    return true;
}

bool StageStoreRuntime(
    iTunesRuntimeInfo& runtime,
    const std::vector<std::filesystem::path>& sourceFiles,
    std::string& errorCode,
    std::wstring& errorMessage) {
    std::filesystem::path cacheRoot;
    if (!GetStoreRuntimeCacheRoot(
            runtime.packageFullName,
            cacheRoot,
            errorMessage)) {
        errorCode = "STORE_RUNTIME_CACHE_PATH_UNAVAILABLE";
        return false;
    }

    std::error_code ec;
    std::filesystem::create_directories(cacheRoot, ec);
    if (ec) {
        errorCode = "STORE_RUNTIME_CACHE_CREATE_FAILED";
        errorMessage =
            L"Unable to create Store runtime cache " +
            cacheRoot.wstring() + L": " + std::to_wstring(ec.value());
        return false;
    }

    for (const auto& source : sourceFiles) {
        const auto relativePath = source.lexically_relative(runtime.packageRoot);
        if (!IsSafeRelativePath(relativePath)) {
            errorCode = "STORE_RUNTIME_SOURCE_PATH_INVALID";
            errorMessage =
                L"Runtime file is outside the registered Store package: " +
                source.wstring();
            return false;
        }

        const auto destination = cacheRoot / relativePath;
        std::filesystem::create_directories(destination.parent_path(), ec);
        if (ec) {
            errorCode = "STORE_RUNTIME_CACHE_CREATE_FAILED";
            errorMessage =
                L"Unable to create Store runtime cache directory " +
                destination.parent_path().wstring() +
                L": " + std::to_wstring(ec.value());
            return false;
        }

        const auto sourceSize = std::filesystem::file_size(source, ec);
        if (ec) {
            errorCode = "STORE_RUNTIME_SOURCE_READ_FAILED";
            errorMessage =
                L"Unable to read Store runtime file " + source.wstring() +
                L": " + std::to_wstring(ec.value());
            return false;
        }
        const auto destinationSize = std::filesystem::file_size(destination, ec);
        const bool cacheHit = !ec && destinationSize == sourceSize;
        ec.clear();

        if (!cacheHit) {
            const auto temporary = destination.wstring() +
                L".tmp." + std::to_wstring(GetCurrentProcessId()) +
                L"." + std::to_wstring(GetTickCount64());
            DeleteFileW(temporary.c_str());
            if (!CopyFileW(source.c_str(), temporary.c_str(), TRUE)) {
                const DWORD copyError = GetLastError();
                DeleteFileW(temporary.c_str());
                errorCode = "STORE_RUNTIME_STAGING_FAILED";
                errorMessage =
                    L"Unable to copy Store runtime file " + source.wstring() +
                    L" to " + destination.wstring() +
                    L"; Windows error " + std::to_wstring(copyError);
                return false;
            }
            if (!MoveFileExW(
                    temporary.c_str(),
                    destination.c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                const DWORD moveError = GetLastError();
                DeleteFileW(temporary.c_str());
                errorCode = "STORE_RUNTIME_STAGING_FAILED";
                errorMessage =
                    L"Unable to finalize Store runtime file " +
                    destination.wstring() +
                    L"; Windows error " + std::to_wstring(moveError);
                return false;
            }
        }

        if (ReadPeMachine(destination) != kExpectedMachine) {
            errorCode = "STORE_RUNTIME_STAGED_ARCHITECTURE_MISMATCH";
            errorMessage =
                L"Staged Store runtime DLL has an incompatible architecture: " +
                destination.wstring();
            return false;
        }
    }

    const auto stagedPath = [&](const std::filesystem::path& source) {
        const auto relativePath = source.lexically_relative(runtime.packageRoot);
        return IsSafeRelativePath(relativePath) ? cacheRoot / relativePath : source;
    };

    std::vector<std::filesystem::path> stagedDirectories;
    AddUniquePath(stagedDirectories, cacheRoot);
    for (const auto& directory : runtime.dependencyDirectories) {
        if (PathKey(directory) == PathKey(runtime.packageRoot)) continue;
        if (!IsPathWithinRoot(runtime.packageRoot, directory)) continue;
        const auto relativePath = directory.lexically_relative(runtime.packageRoot);
        if (!IsSafeRelativePath(relativePath)) continue;
        const auto stagedDirectory = cacheRoot / relativePath;
        if (std::filesystem::is_directory(stagedDirectory, ec) && !ec) {
            AddUniquePath(stagedDirectories, stagedDirectory);
        }
        ec.clear();
    }

    runtime.stagedPackageRoot = cacheRoot;
    runtime.coreFoundationDll = stagedPath(runtime.coreFoundationDll);
    runtime.mobileDeviceDll = stagedPath(runtime.mobileDeviceDll);
    runtime.airTrafficHostDll = stagedPath(runtime.airTrafficHostDll);
    runtime.dependencyDirectories = std::move(stagedDirectories);
    return true;
}

iTunesRuntimeInfo DiscoverStoreRuntime() {
    const auto packages = EnumerateStorePackages();
    if (packages.empty()) {
        return Failure(
            "STORE_PACKAGE_NOT_INSTALLED",
            L"Microsoft Store iTunes or Apple Devices is not installed for the current user");
    }

    const StorePackageInfo* selected = nullptr;
    for (const auto& package : packages) {
        if (package.architecture != kExpectedPackageArchitecture) continue;
        if (!selected || IsNewerVersion(package.version, selected->version)) {
            selected = &package;
        }
    }

    if (!selected) {
        if (IsCurrentProcessWow64()) {
            return Failure(
                "STORE_RUNTIME_WOW64_UNSUPPORTED",
                L"The x86 aid2 build cannot use an x64 Microsoft Store Apple runtime on 64-bit Windows");
        }
        std::wstring message =
            L"No Microsoft Store Apple package matches the current aid2 architecture";
        for (const auto& package : packages) {
            message += L"; installed package: " + package.fullName;
        }
        return Failure("STORE_PACKAGE_ARCHITECTURE_MISMATCH", message);
    }

    const auto packageRoot = selected->root;
    const auto runtimeDirectory = packageRoot / kArchSubdirectory;
    const auto runtimeExecutable =
        runtimeDirectory / kStoreRuntimeExecutable;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(runtimeExecutable, ec) || ec) {
        return Failure(
            "STORE_RUNTIME_BINARY_NOT_FOUND",
            L"The registered Store package does not contain " +
                runtimeExecutable.wstring());
    }
    if (ReadPeMachine(runtimeExecutable) != kExpectedMachine) {
        return Failure(
            "STORE_RUNTIME_ARCHITECTURE_MISMATCH",
            L"AppleMobileDeviceProcess.exe architecture does not match aid2: " +
                runtimeExecutable.wstring());
    }

    DWORD processId = 0;
    for (int attempt = 0; attempt < kStoreProcessWaitAttempts; ++attempt) {
        const auto processIds = FindProcessIdsByExactPath(
            kStoreRuntimeExecutable,
            runtimeExecutable);
        if (!processIds.empty()) {
            processId = processIds.front();
            break;
        }
        if (attempt + 1 < kStoreProcessWaitAttempts) {
            Sleep(kStoreProcessWaitIntervalMs);
        }
    }
    if (processId == 0) {
        return Failure(
            "STORE_RUNTIME_NOT_RUNNING",
            L"AppleMobileDeviceProcess.exe is not running from the registered Store package: " +
                runtimeExecutable.wstring());
    }

    const auto modules = QueryServiceModules(processId);
    std::vector<std::filesystem::path> candidateDirectories;
    AddUniquePath(candidateDirectories, packageRoot);
    AddUniquePath(candidateDirectories, runtimeDirectory);
    for (const auto& module : modules) {
        if (IsPathWithinRoot(packageRoot, module)) {
            AddUniquePath(candidateDirectories, module.parent_path());
        }
    }

    std::filesystem::path coreFoundation = FindPackageLoadedDll(
        modules,
        packageRoot,
        L"CoreFoundation.dll");
    std::filesystem::path mobileDevice = FindPackageLoadedDll(
        modules,
        packageRoot,
        L"MobileDevice.dll");
    std::filesystem::path legacyMobileDevice = FindPackageLoadedDll(
        modules,
        packageRoot,
        L"iTunesMobileDevice.dll");
    std::filesystem::path airTrafficHost = FindPackageLoadedDll(
        modules,
        packageRoot,
        L"AirTrafficHost.dll");

    std::optional<std::wstring> architectureFailure;
    if (coreFoundation.empty()) {
        coreFoundation = FindDllInDirectories(
            candidateDirectories,
            L"CoreFoundation.dll",
            architectureFailure);
    }
    if (mobileDevice.empty()) {
        mobileDevice = FindDllInDirectories(
            candidateDirectories,
            L"MobileDevice.dll",
            architectureFailure);
    }
    if (mobileDevice.empty() && legacyMobileDevice.empty()) {
        legacyMobileDevice = FindDllInDirectories(
            candidateDirectories,
            L"iTunesMobileDevice.dll",
            architectureFailure);
    }
    if (mobileDevice.empty()) mobileDevice = legacyMobileDevice;
    if (airTrafficHost.empty()) {
        airTrafficHost = FindDllInDirectories(
            candidateDirectories,
            L"AirTrafficHost.dll",
            architectureFailure);
    }

    if (coreFoundation.empty()) {
        std::wstring message =
            L"CoreFoundation.dll for the current aid2 architecture was not found in " +
            packageRoot.wstring();
        if (architectureFailure) message += L"; incompatible file: " + *architectureFailure;
        return Failure("STORE_COREFOUNDATION_DLL_NOT_FOUND", message);
    }
    if (mobileDevice.empty()) {
        std::wstring message =
            L"MobileDevice.dll or iTunesMobileDevice.dll for the current aid2 architecture was not found in " +
            runtimeDirectory.wstring();
        if (architectureFailure) message += L"; incompatible file: " + *architectureFailure;
        return Failure("STORE_MOBILEDEVICE_DLL_NOT_FOUND", message);
    }
    if (airTrafficHost.empty()) {
        std::wstring message =
            L"AirTrafficHost.dll for the current aid2 architecture was not found in " +
            runtimeDirectory.wstring();
        if (architectureFailure) message += L"; incompatible file: " + *architectureFailure;
        return Failure("STORE_AIRTRAFFIC_DLL_NOT_FOUND", message);
    }

    iTunesRuntimeInfo result;
    result.valid = true;
    result.source = iTunesRuntimeSource::StorePackage;
    result.serviceProcessId = processId;
    result.serviceExecutable = runtimeExecutable;
    result.packageFullName = selected->fullName;
    result.packageRoot = packageRoot;
    result.coreFoundationDll = coreFoundation;
    result.mobileDeviceDll = mobileDevice;
    result.airTrafficHostDll = airTrafficHost;
    result.detectionSource = !modules.empty()
        ? L"AppleMobileDeviceProcess.exe loaded modules"
        : L"registered Microsoft Store Apple package";

    AddUniquePath(result.dependencyDirectories, packageRoot);
    AddUniquePath(result.dependencyDirectories, runtimeDirectory);
    AddUniquePath(result.dependencyDirectories, coreFoundation.parent_path());
    AddUniquePath(result.dependencyDirectories, mobileDevice.parent_path());
    AddUniquePath(result.dependencyDirectories, airTrafficHost.parent_path());
    for (const auto& directory : candidateDirectories) {
        if (PathKey(directory) == PathKey(packageRoot) ||
            IsPathWithinRoot(packageRoot, directory)) {
            AddUniquePath(result.dependencyDirectories, directory);
        }
    }

    std::vector<std::filesystem::path> sourceFiles;
    for (const auto& module : modules) {
        if (!IsPathWithinRoot(packageRoot, module)) continue;
        if (ToLower(module.extension().wstring()) != L".dll") continue;
        AddUniquePath(sourceFiles, module);
    }
    AddUniquePath(sourceFiles, coreFoundation);
    AddUniquePath(sourceFiles, mobileDevice);
    AddUniquePath(sourceFiles, airTrafficHost);

    std::string stageErrorCode;
    std::wstring stageErrorMessage;
    if (!StageStoreRuntime(
            result,
            sourceFiles,
            stageErrorCode,
            stageErrorMessage)) {
        auto failed = Failure(stageErrorCode, stageErrorMessage);
        failed.source = iTunesRuntimeSource::StorePackage;
        failed.serviceProcessId = processId;
        failed.serviceExecutable = runtimeExecutable;
        failed.packageFullName = selected->fullName;
        failed.packageRoot = packageRoot;
        return failed;
    }

    return result;
}

iTunesRuntimeInfo DiscoverRuntime() {
    const auto traditional = DiscoverTraditionalRuntime();
    if (traditional.valid) return traditional;

    const auto store = DiscoverStoreRuntime();
    if (store.valid) return store;

    const bool serviceNotFound =
        traditional.errorCode == "APPLE_MOBILE_DEVICE_SERVICE_NOT_FOUND";
    const bool traditionalAbsent =
        serviceNotFound ||
        traditional.errorCode == "APPLE_MOBILE_DEVICE_SERVICE_NOT_RUNNING";
    const bool storeNotInstalled =
        store.errorCode == "STORE_PACKAGE_NOT_INSTALLED";

    if (!traditionalAbsent) return traditional;
    if (!storeNotInstalled) return store;
    if (!serviceNotFound) return traditional;

    return Failure(
        "ITUNES_RUNTIME_NOT_FOUND",
        L"No usable Apple device runtime was found. Traditional mode: " +
            traditional.errorMessage + L". Store mode: " + store.errorMessage);
}

std::mutex g_runtimeMutex;
iTunesRuntimeInfo g_runtime;
bool g_defaultDirectoriesSet = false;
std::vector<void*> g_dllDirectoryCookies;
std::set<std::wstring> g_addedDirectories;

} // namespace

iTunesRuntimeInfo LocateiTunesRuntime() {
    std::lock_guard<std::mutex> lock(g_runtimeMutex);
    if (!g_runtime.valid) {
        g_runtime = DiscoverRuntime();
    }
    return g_runtime;
}

bool addiTunesFrameworkDllDir() {
    std::lock_guard<std::mutex> lock(g_runtimeMutex);
    if (!g_runtime.valid) {
        g_runtime = DiscoverRuntime();
    }
    if (!g_runtime.valid) {
        OutputDebugStringW((g_runtime.errorMessage + L"\n").c_str());
        return false;
    }

    if (!g_defaultDirectoriesSet) {
        if (!SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS)) {
            g_runtime.errorCode = "DLL_SEARCH_PATH_INITIALIZATION_FAILED";
            g_runtime.errorMessage =
                L"SetDefaultDllDirectories failed with error " +
                std::to_wstring(GetLastError());
            return false;
        }
        g_defaultDirectoriesSet = true;
    }

    for (const auto& directory : g_runtime.dependencyDirectories) {
        const std::wstring key = PathKey(directory);
        if (g_addedDirectories.count(key) != 0) continue;
        void* cookie = AddDllDirectory(directory.c_str());
        if (!cookie) {
            g_runtime.errorCode = "ADD_DLL_DIRECTORY_FAILED";
            g_runtime.errorMessage =
                L"AddDllDirectory failed with error " +
                std::to_wstring(GetLastError()) +
                L" for " + directory.wstring();
            return false;
        }
        g_addedDirectories.insert(key);
        g_dllDirectoryCookies.push_back(cookie);
    }
    return true;
}

void RecordRuntimeLoadFailure(std::string code, std::wstring message) {
    if (!g_runtime.errorCode.empty()) return;
    g_runtime.errorCode = std::move(code);
    g_runtime.errorMessage = std::move(message);
}

HMODULE LoadiTunesRuntimeDll(const wchar_t* fileName) {
    if (!fileName || !*fileName) return nullptr;
    if (!addiTunesFrameworkDllDir()) return nullptr;

    std::lock_guard<std::mutex> lock(g_runtimeMutex);
    std::filesystem::path selected;
    const std::wstring requested = ToLower(fileName);
    std::optional<std::wstring> architectureFailure;
    if (requested == L"corefoundation.dll") {
        selected = g_runtime.coreFoundationDll;
    } else if (requested == L"mobiledevice.dll") {
        selected = g_runtime.mobileDeviceDll;
    } else if (requested == L"itunesmobiledevice.dll") {
        selected = FindDllInDirectories(
            g_runtime.dependencyDirectories,
            L"iTunesMobileDevice.dll",
            architectureFailure);
    } else {
        selected = FindDllInDirectories(
            g_runtime.dependencyDirectories,
            fileName,
            architectureFailure);
    }

    if (selected.empty()) {
        if (architectureFailure) {
            RecordRuntimeLoadFailure(
                "ITUNES_RUNTIME_DLL_ARCHITECTURE_MISMATCH",
                std::wstring(L"iTunes runtime DLL architecture does not match aid2: ") +
                    fileName + L"; incompatible file: " + *architectureFailure);
        } else {
            RecordRuntimeLoadFailure(
                "ITUNES_RUNTIME_DLL_NOT_FOUND",
                std::wstring(L"iTunes runtime DLL was not found: ") + fileName);
        }
        return nullptr;
    }

    const DWORD flags =
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR |
        LOAD_LIBRARY_SEARCH_DEFAULT_DIRS;
    HMODULE module = LoadLibraryExW(selected.c_str(), nullptr, flags);
    if (!module) {
        RecordRuntimeLoadFailure(
            "ITUNES_RUNTIME_DLL_LOAD_FAILED",
            L"LoadLibraryExW failed with error " +
                std::to_wstring(GetLastError()) +
                L" for " + selected.wstring());
    } else {
        g_runtime.errorCode.clear();
        g_runtime.errorMessage.clear();
    }
    return module;
}

} // namespace aid2

#endif
