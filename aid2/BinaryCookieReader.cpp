#include "BinaryCookieReader.h"

#include <Windows.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <charconv>
#include <fstream>
#include <set>
#include <system_error>
#include <thread>
#include <vector>

namespace aid2::local {
namespace {

constexpr std::uint32_t kMaxCookiePages = 1'000'000;
constexpr std::uint32_t kMaxCookiesPerPage = 1'000'000;

struct CookieDsid {
    std::uint64_t value = 0;
    std::filesystem::path sourceFile;
};

std::filesystem::path EnvironmentPath(const wchar_t* name) {
    DWORD required = GetEnvironmentVariableW(name, nullptr, 0);
    if (required == 0) return {};

    std::wstring value(required, L'\0');
    DWORD written = GetEnvironmentVariableW(name, value.data(), required);
    if (written == 0 || written >= required) return {};
    value.resize(written);
    return std::filesystem::path(value);
}

std::string PathKey(const std::filesystem::path& path) {
    std::error_code ec;
    auto absolute = std::filesystem::absolute(path, ec);
    if (ec) absolute = path;
    std::string key = absolute.lexically_normal().generic_u8string();
    std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return key;
}

void AddCookieFile(
    std::vector<std::filesystem::path>& cookieFiles,
    const std::filesystem::path& cookieFile) {
    if (cookieFile.empty()) return;
    const std::string key = PathKey(cookieFile);
    const auto duplicate = std::find_if(cookieFiles.begin(), cookieFiles.end(), [&](const auto& existing) {
        return PathKey(existing) == key;
    });
    if (duplicate == cookieFiles.end()) {
        cookieFiles.push_back(cookieFile);
    }
}

std::vector<std::filesystem::path> DiscoverCookieFiles() {
    std::vector<std::filesystem::path> cookieFiles;
    const auto appData = EnvironmentPath(L"APPDATA");
    const auto localAppData = EnvironmentPath(L"LOCALAPPDATA");

    if (!appData.empty()) {
        AddCookieFile(
            cookieFiles,
            appData / L"Apple Computer" / L"iTunes" / L"Cookies" / L"Cookies.binarycookies");
    }

    if (!localAppData.empty()) {
        const auto packagesDirectory = localAppData / L"Packages";
        std::error_code ec;
        std::vector<std::filesystem::path> packageDirectories;
        for (std::filesystem::directory_iterator it(packagesDirectory, ec), end;
             !ec && it != end;
             it.increment(ec)) {
            const std::wstring name = it->path().filename().wstring();
            if (name.rfind(L"AppleInc.iTunes_", 0) == 0) {
                packageDirectories.push_back(it->path());
            }
        }

        std::sort(packageDirectories.begin(), packageDirectories.end());
        for (const auto& packageDirectory : packageDirectories) {
            AddCookieFile(
                cookieFiles,
                packageDirectory /
                    L"LocalCache" /
                    L"Roaming" /
                    L"Apple Computer" /
                    L"iTunes" /
                    L"Cookies" /
                    L"Cookies.binarycookies");
        }
    }

    return cookieFiles;
}

bool ReadFileBytes(const std::filesystem::path& path, std::string& data, std::string& errorMessage) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        errorMessage = "unable to open " + path.generic_u8string();
        return false;
    }

    file.seekg(0, std::ios::end);
    const std::streamoff size = file.tellg();
    if (size < 0) {
        errorMessage = "unable to determine file size: " + path.generic_u8string();
        return false;
    }
    file.seekg(0, std::ios::beg);

    data.resize(static_cast<std::size_t>(size));
    if (!data.empty()) {
        file.read(data.data(), static_cast<std::streamsize>(data.size()));
        if (!file) {
            errorMessage = "unable to read file: " + path.generic_u8string();
            return false;
        }
    }
    return true;
}

std::uint32_t ReadU32LE(const std::string& data, std::size_t offset) {
    return static_cast<std::uint32_t>(static_cast<unsigned char>(data[offset])) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(data[offset + 1])) << 8) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(data[offset + 2])) << 16) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(data[offset + 3])) << 24);
}

std::uint32_t ReadU32BE(const std::string& data, std::size_t offset) {
    return (static_cast<std::uint32_t>(static_cast<unsigned char>(data[offset])) << 24) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(data[offset + 1])) << 16) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(data[offset + 2])) << 8) |
           static_cast<std::uint32_t>(static_cast<unsigned char>(data[offset + 3]));
}

bool EqualsAsciiIgnoreCase(const std::string& value, const char* expected) {
    const std::size_t expectedSize = std::char_traits<char>::length(expected);
    if (value.size() != expectedSize) return false;
    for (std::size_t i = 0; i < value.size(); ++i) {
        const unsigned char actual = static_cast<unsigned char>(value[i]);
        const unsigned char wanted = static_cast<unsigned char>(expected[i]);
        if (std::tolower(actual) != std::tolower(wanted)) return false;
    }
    return true;
}

bool ReadCString(
    const std::string& data,
    std::size_t start,
    std::size_t limit,
    std::string& value) {
    if (start >= limit || start >= data.size()) return false;
    const std::size_t end = data.find('\0', start);
    if (end == std::string::npos || end >= limit) return false;
    value.assign(data.data() + start, end - start);
    return true;
}

bool ParseCookieDsids(
    const std::filesystem::path& path,
    std::vector<std::uint64_t>& values,
    std::string& errorMessage) {
    std::string data;
    if (!ReadFileBytes(path, data, errorMessage)) return false;
    if (data.size() < 8 || data.compare(0, 4, "cook") != 0) {
        errorMessage = "invalid binarycookies header: " + path.generic_u8string();
        return false;
    }

    const std::uint32_t pageCount = ReadU32BE(data, 4);
    if (pageCount == 0 || pageCount > kMaxCookiePages) {
        errorMessage = "invalid binarycookies page count: " + path.generic_u8string();
        return false;
    }

    const std::uint64_t tableEnd64 = 8ULL + static_cast<std::uint64_t>(pageCount) * 4ULL;
    if (tableEnd64 > data.size()) {
        errorMessage = "truncated binarycookies page table: " + path.generic_u8string();
        return false;
    }
    std::size_t pageStart = static_cast<std::size_t>(tableEnd64);
    std::string invalidValueMessage;

    for (std::uint32_t pageIndex = 0; pageIndex < pageCount; ++pageIndex) {
        const std::uint32_t pageSize = ReadU32BE(data, 8ULL + pageIndex * 4ULL);
        if (pageSize < 8 || pageStart + pageSize > data.size()) {
            errorMessage = "invalid binarycookies page size: " + path.generic_u8string();
            return false;
        }

        const std::size_t pageEnd = pageStart + pageSize;
        const std::uint32_t cookieCount = ReadU32LE(data, pageStart + 4);
        if (cookieCount > kMaxCookiesPerPage) {
            errorMessage = "invalid binarycookies record count: " + path.generic_u8string();
            return false;
        }
        const std::uint64_t recordTableEnd64 =
            static_cast<std::uint64_t>(pageStart) + 8ULL + static_cast<std::uint64_t>(cookieCount) * 4ULL;
        if (recordTableEnd64 > pageEnd) {
            errorMessage = "truncated binarycookies record table: " + path.generic_u8string();
            return false;
        }

        for (std::uint32_t cookieIndex = 0; cookieIndex < cookieCount; ++cookieIndex) {
            const std::uint32_t recordOffset =
                ReadU32LE(data, pageStart + 8ULL + static_cast<std::size_t>(cookieIndex) * 4ULL);
            const std::uint64_t recordStart64 = static_cast<std::uint64_t>(pageStart) + recordOffset;
            if (recordStart64 + 32ULL > pageEnd) {
                errorMessage = "invalid binarycookies record offset: " + path.generic_u8string();
                return false;
            }
            const std::size_t recordStart = static_cast<std::size_t>(recordStart64);

            const std::uint32_t nameOffset = ReadU32LE(data, recordStart + 20);
            const std::uint32_t valueOffset = ReadU32LE(data, recordStart + 28);
            const std::uint64_t nameStart64 =
                static_cast<std::uint64_t>(recordStart) + static_cast<std::uint64_t>(nameOffset);
            const std::uint64_t valueStart64 =
                static_cast<std::uint64_t>(recordStart) + static_cast<std::uint64_t>(valueOffset);
            if (nameStart64 >= pageEnd || valueStart64 >= pageEnd) {
                errorMessage = "invalid binarycookies field offset: " + path.generic_u8string();
                return false;
            }

            std::string name;
            if (!ReadCString(data, static_cast<std::size_t>(nameStart64), pageEnd, name)) {
                errorMessage = "unterminated binarycookies name: " + path.generic_u8string();
                return false;
            }
            if (!EqualsAsciiIgnoreCase(name, "X-Dsid")) continue;

            std::string cookieValue;
            if (!ReadCString(data, static_cast<std::size_t>(valueStart64), pageEnd, cookieValue)) {
                errorMessage = "unterminated X-Dsid cookie value: " + path.generic_u8string();
                return false;
            }
            while (!cookieValue.empty() &&
                   std::isspace(static_cast<unsigned char>(cookieValue.front()))) {
                cookieValue.erase(cookieValue.begin());
            }
            while (!cookieValue.empty() &&
                   std::isspace(static_cast<unsigned char>(cookieValue.back()))) {
                cookieValue.pop_back();
            }
            if (cookieValue.size() >= 2 &&
                ((cookieValue.front() == '"' && cookieValue.back() == '"') ||
                 (cookieValue.front() == '\'' && cookieValue.back() == '\''))) {
                cookieValue = cookieValue.substr(1, cookieValue.size() - 2);
            }
            if (!cookieValue.empty() && cookieValue.front() == '+') {
                cookieValue.erase(cookieValue.begin());
            }
            if (cookieValue.empty()) {
                invalidValueMessage =
                    "X-Dsid value is empty in " + path.generic_u8string();
                continue;
            }

            std::uint64_t dsid = 0;
            const auto parsed = std::from_chars(
                cookieValue.data(),
                cookieValue.data() + cookieValue.size(),
                dsid,
                10);
            if (parsed.ec == std::errc::result_out_of_range) {
                invalidValueMessage =
                    "X-Dsid exceeds the unsigned 64-bit range in " +
                    path.generic_u8string();
                continue;
            }
            if (parsed.ec != std::errc() ||
                parsed.ptr != cookieValue.data() + cookieValue.size()) {
                invalidValueMessage =
                    "X-Dsid is not a decimal integer (length=" +
                    std::to_string(cookieValue.size()) + ") in " +
                    path.generic_u8string();
                continue;
            }
            if (dsid == 0) {
                invalidValueMessage =
                    "X-Dsid is zero in " + path.generic_u8string() +
                    "; complete iTunes sign-in and Authorize This Computer";
                continue;
            }
            values.push_back(dsid);
        }

        pageStart = pageEnd;
    }

    std::sort(values.begin(), values.end());
    values.erase(std::unique(values.begin(), values.end()), values.end());
    if (values.empty()) {
        errorMessage = invalidValueMessage.empty()
            ? "X-Dsid cookie not found in " + path.generic_u8string()
            : invalidValueMessage;
        return false;
    }
    return true;
}

} // namespace

CookieDsidResult ResolveXDsidFromCookies() {
    CookieDsidResult result;
    const auto cookieFiles = DiscoverCookieFiles();
    if (cookieFiles.empty()) {
        result.errorCode = "COOKIE_NOT_FOUND";
        result.message = "Cookies.binarycookies was not found";
        return result;
    }

    std::vector<CookieDsid> parsedCookies;
    std::string lastError;
    bool foundCookieFile = false;
    for (int attempt = 0; attempt < 3 && parsedCookies.empty(); ++attempt) {
        parsedCookies.clear();
        lastError.clear();
        foundCookieFile = false;
        for (const auto& cookieFile : cookieFiles) {
            std::error_code ec;
            if (!std::filesystem::is_regular_file(cookieFile, ec) || ec) continue;
            foundCookieFile = true;

            std::vector<std::uint64_t> values;
            std::string error;
            if (ParseCookieDsids(cookieFile, values, error)) {
                for (const auto value : values) {
                    parsedCookies.push_back({value, cookieFile});
                }
            } else {
                lastError = error;
            }
        }
        if (parsedCookies.empty() && attempt < 2) {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
    }

    if (parsedCookies.empty()) {
        result.errorCode = foundCookieFile ? "COOKIE_INVALID" : "COOKIE_NOT_FOUND";
        result.message = lastError.empty()
            ? "X-Dsid cookie was not found"
            : lastError;
        return result;
    }

    std::sort(parsedCookies.begin(), parsedCookies.end(), [](const CookieDsid& left, const CookieDsid& right) {
        return left.value < right.value;
    });
    parsedCookies.erase(
        std::unique(parsedCookies.begin(), parsedCookies.end(), [](const CookieDsid& left, const CookieDsid& right) {
            return left.value == right.value;
        }),
        parsedCookies.end());

    if (parsedCookies.size() != 1) {
        result.errorCode = "X_DSID_AMBIGUOUS";
        result.message =
            "multiple different X-Dsid values were found in Cookies.binarycookies";
        return result;
    }

    result.ok = true;
    result.dsid = parsedCookies.front().value;
    result.cookieFile = parsedCookies.front().sourceFile;
    return result;
}

} // namespace aid2::local
