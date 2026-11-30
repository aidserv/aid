#include "LocalAccountIdentity.h"

#include <Windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <system_error>

#include "HardwareInfo.h"

#pragma comment(lib, "bcrypt.lib")

namespace aid2::local {
namespace {

constexpr std::uint32_t kSiddVersion = 0x00010001;
constexpr std::size_t kAtomHeaderSize = 20;
constexpr std::uint32_t kMaxCookiePages = 1'000'000;
constexpr std::uint32_t kMaxCookiesPerPage = 1'000'000;
constexpr int kMaxAtomDepth = 64;

constexpr std::array<std::uint8_t, 16> kSiddIv = {
    0x2C, 0x67, 0xD5, 0xC1, 0x0C, 0xF4, 0x27, 0x3D,
    0xD4, 0x06, 0xCE, 0x0F, 0x8F, 0xD0, 0x42, 0xA6
};

struct AccountSource {
    std::filesystem::path scInfoDirectory;
    std::filesystem::path cookieFile;
    std::string rootKind;
};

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

void AddSource(
    std::vector<AccountSource>& sources,
    const std::filesystem::path& scInfoDirectory,
    const std::filesystem::path& cookieFile,
    const std::string& rootKind) {
    std::error_code ec;
    if (!std::filesystem::is_directory(scInfoDirectory, ec) || ec) return;

    const std::string key = PathKey(scInfoDirectory);
    const auto duplicate = std::find_if(sources.begin(), sources.end(), [&](const AccountSource& source) {
        return PathKey(source.scInfoDirectory) == key;
    });
    if (duplicate == sources.end()) {
        sources.push_back({scInfoDirectory, cookieFile, rootKind});
    }
}

std::vector<AccountSource> DiscoverAccountSources() {
    std::vector<AccountSource> sources;

    const auto programData = EnvironmentPath(L"PROGRAMDATA");
    const auto appData = EnvironmentPath(L"APPDATA");
    const auto localAppData = EnvironmentPath(L"LOCALAPPDATA");

    if (!programData.empty()) {
        AddSource(
            sources,
            programData / L"Apple Computer" / L"iTunes" / L"SC Info",
            appData / L"Apple Computer" / L"iTunes" / L"Cookies" / L"Cookies.binarycookies",
            "traditional");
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
            const auto roaming = packageDirectory / L"LocalCache" / L"Roaming";
            AddSource(
                sources,
                roaming / L"Apple Computer" / L"iTunes" / L"SC Info",
                roaming / L"Apple Computer" / L"iTunes" / L"Cookies" / L"Cookies.binarycookies",
                "uwp");
        }
    }

    return sources;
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

            std::uint64_t dsid = 0;
            const auto parsed = std::from_chars(
                cookieValue.data(),
                cookieValue.data() + cookieValue.size(),
                dsid,
                10);
            if (parsed.ec != std::errc() ||
                parsed.ptr != cookieValue.data() + cookieValue.size() ||
                dsid == 0) {
                errorMessage = "X-Dsid is not a positive 64-bit integer in " +
                               path.generic_u8string();
                return false;
            }
            values.push_back(dsid);
        }

        pageStart = pageEnd;
    }

    std::sort(values.begin(), values.end());
    values.erase(std::unique(values.begin(), values.end()), values.end());
    if (values.empty()) {
        errorMessage = "X-Dsid cookie not found in " + path.generic_u8string();
        return false;
    }
    return true;
}

bool HashDigest(
    LPCWSTR algorithm,
    const void* data,
    std::size_t size,
    std::vector<std::uint8_t>& digest,
    std::string& errorMessage) {
    if (size > (std::numeric_limits<ULONG>::max)()) {
        errorMessage = "hash input is too large";
        return false;
    }

    BCRYPT_ALG_HANDLE provider = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    std::vector<std::uint8_t> hashObject;
    std::uint8_t buffer[64] = {};
    std::vector<std::uint8_t> result(64);

    auto close = [&]() {
        if (hash) BCryptDestroyHash(hash);
        if (provider) BCryptCloseAlgorithmProvider(provider, 0);
    };

    if (BCryptOpenAlgorithmProvider(&provider, algorithm, nullptr, 0) != 0) {
        errorMessage = "unable to open hash provider";
        return false;
    }

    ULONG objectSize = 0;
    ULONG digestSize = 0;
    ULONG received = 0;
    if (BCryptGetProperty(
            provider,
            BCRYPT_OBJECT_LENGTH,
            reinterpret_cast<PUCHAR>(&objectSize),
            sizeof(objectSize),
            &received,
            0) != 0 ||
        BCryptGetProperty(
            provider,
            BCRYPT_HASH_LENGTH,
            reinterpret_cast<PUCHAR>(&digestSize),
            sizeof(digestSize),
            &received,
            0) != 0 ||
        digestSize == 0 ||
        digestSize > result.size()) {
        close();
        errorMessage = "unable to query hash properties";
        return false;
    }

    hashObject.resize(objectSize);
    if (BCryptCreateHash(
            provider,
            &hash,
            hashObject.data(),
            static_cast<ULONG>(hashObject.size()),
            nullptr,
            0,
            0) != 0) {
        close();
        errorMessage = "unable to create hash";
        return false;
    }

    if (size != 0 &&
        BCryptHashData(
            hash,
            reinterpret_cast<PUCHAR>(const_cast<void*>(data)),
            static_cast<ULONG>(size),
            0) != 0) {
        close();
        errorMessage = "unable to hash data";
        return false;
    }

    if (BCryptFinishHash(hash, buffer, digestSize, 0) != 0) {
        close();
        errorMessage = "unable to finish hash";
        return false;
    }

    digest.assign(buffer, buffer + digestSize);
    close();
    return true;
}

bool Md5Digest(
    const void* data,
    std::size_t size,
    std::array<std::uint8_t, 16>& digest,
    std::string& errorMessage) {
    std::vector<std::uint8_t> value;
    if (!HashDigest(BCRYPT_MD5_ALGORITHM, data, size, value, errorMessage) ||
        value.size() != digest.size()) {
        if (errorMessage.empty()) errorMessage = "unexpected MD5 digest size";
        return false;
    }
    std::copy(value.begin(), value.end(), digest.begin());
    return true;
}

std::string Sha256Hex(const std::string& data, std::string& errorMessage) {
    std::vector<std::uint8_t> digest;
    if (!HashDigest(BCRYPT_SHA256_ALGORITHM, data.data(), data.size(), digest, errorMessage)) {
        return {};
    }

    static constexpr char hex[] = "0123456789abcdef";
    std::string result;
    result.reserve(digest.size() * 2);
    for (const std::uint8_t byte : digest) {
        result.push_back(hex[byte >> 4]);
        result.push_back(hex[byte & 0x0F]);
    }
    return result;
}

std::array<std::uint8_t, 16> DeriveSiddKey(
    HardwareInfo& hardware,
    const std::string& productId,
    std::string& errorMessage) {
    std::array<std::uint8_t, 16> key = {};

    std::array<std::uint8_t, 16> volumeDigest = {};
    std::array<std::uint8_t, 16> biosDigest = {};
    std::array<std::uint8_t, 16> processorDigest = {};
    std::array<std::uint8_t, 16> productDigest = {};
    std::array<std::uint8_t, 16> hardwareDigest = {};

    const std::uint32_t volume = static_cast<std::uint32_t>(hardware.VolumeSerial());
    const std::string bios = hardware.SystemBiosVersion();
    const std::string processor = hardware.ProcessorName();
    const std::array<std::uint8_t, 4> volumeBytes = {
        static_cast<std::uint8_t>(volume & 0xFF),
        static_cast<std::uint8_t>((volume >> 8) & 0xFF),
        static_cast<std::uint8_t>((volume >> 16) & 0xFF),
        static_cast<std::uint8_t>((volume >> 24) & 0xFF)
    };

    if (volume == 0 ||
        bios.empty() ||
        processor.empty() ||
        productId.empty() ||
        !Md5Digest(volumeBytes.data(), volumeBytes.size(), volumeDigest, errorMessage) ||
        !Md5Digest(bios.data(), bios.size(), biosDigest, errorMessage) ||
        !Md5Digest(processor.data(), processor.size(), processorDigest, errorMessage) ||
        !Md5Digest(productId.data(), productId.size(), productDigest, errorMessage)) {
        if (errorMessage.empty()) errorMessage = "required hardware identity value is missing";
        return {};
    }

    std::string keyMaterial = "cache-controlEthernet";
    keyMaterial.append(reinterpret_cast<const char*>(volumeDigest.data()), 4);
    keyMaterial.append(reinterpret_cast<const char*>(biosDigest.data()), 4);
    keyMaterial.append(reinterpret_cast<const char*>(processorDigest.data()), 4);
    keyMaterial.append(reinterpret_cast<const char*>(productDigest.data()), 4);
    if (!Md5Digest(keyMaterial.data(), keyMaterial.size(), hardwareDigest, errorMessage)) {
        return {};
    }

    for (std::size_t i = 0; i < key.size(); ++i) {
        const std::uint32_t byte = hardwareDigest[i % 6];
        const std::uint64_t left =
            (static_cast<std::uint64_t>(i) * 0x3BB000ULL +
             0x3BB0ULL * byte +
             0x7769C46ULL) *
            0x84DB7605ULL;
        key[i] = static_cast<std::uint8_t>(
            (((left >> 0x2F) * 0x5CULL) + byte * 0xB0ULL + 0x46ULL) & 0xFFULL);
    }
    return key;
}

bool AesCbcDecrypt(
    const std::array<std::uint8_t, 16>& key,
    const std::string& ciphertext,
    std::string& plaintext,
    std::string& errorMessage) {
    if (ciphertext.empty() || ciphertext.size() % 16 != 0) {
        errorMessage = "SIDD ciphertext is not AES block aligned";
        return false;
    }
    if (ciphertext.size() > (std::numeric_limits<ULONG>::max)()) {
        errorMessage = "SIDD ciphertext is too large";
        return false;
    }

    BCRYPT_ALG_HANDLE provider = nullptr;
    BCRYPT_KEY_HANDLE keyHandle = nullptr;
    std::vector<std::uint8_t> keyObject;
    plaintext.resize(ciphertext.size());
    std::vector<std::uint8_t> iv(kSiddIv.begin(), kSiddIv.end());

    auto close = [&]() {
        if (keyHandle) BCryptDestroyKey(keyHandle);
        if (provider) BCryptCloseAlgorithmProvider(provider, 0);
    };

    if (BCryptOpenAlgorithmProvider(&provider, BCRYPT_AES_ALGORITHM, nullptr, 0) != 0 ||
        BCryptSetProperty(
            provider,
            BCRYPT_CHAINING_MODE,
            reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_CBC)),
            sizeof(BCRYPT_CHAIN_MODE_CBC),
            0) != 0) {
        close();
        errorMessage = "unable to initialize AES-CBC";
        return false;
    }

    ULONG objectSize = 0;
    ULONG received = 0;
    if (BCryptGetProperty(
            provider,
            BCRYPT_OBJECT_LENGTH,
            reinterpret_cast<PUCHAR>(&objectSize),
            sizeof(objectSize),
            &received,
            0) != 0) {
        close();
        errorMessage = "unable to query AES key size";
        return false;
    }

    keyObject.resize(objectSize);
    if (BCryptGenerateSymmetricKey(
            provider,
            &keyHandle,
            keyObject.data(),
            static_cast<ULONG>(keyObject.size()),
            const_cast<PUCHAR>(key.data()),
            static_cast<ULONG>(key.size()),
            0) != 0) {
        close();
        errorMessage = "unable to create AES key";
        return false;
    }

    ULONG outputSize = 0;
    if (BCryptDecrypt(
            keyHandle,
            reinterpret_cast<PUCHAR>(const_cast<char*>(ciphertext.data())),
            static_cast<ULONG>(ciphertext.size()),
            nullptr,
            iv.data(),
            static_cast<ULONG>(iv.size()),
            reinterpret_cast<PUCHAR>(plaintext.data()),
            static_cast<ULONG>(plaintext.size()),
            &outputSize,
            0) != 0) {
        close();
        errorMessage = "unable to decrypt SC Info.sidd";
        return false;
    }

    plaintext.resize(outputSize);
    close();
    return true;
}

bool IsContainerAtom(const std::string& type) {
    static const std::set<std::string> containers = {
        "dbag", "grup", "head", "user", "usag", "tail", "key "
    };
    return containers.count(type) != 0;
}

bool WalkAtoms(
    const std::string& data,
    std::size_t start,
    std::size_t end,
    int depth,
    std::set<std::uint32_t>& userIds) {
    if (depth > kMaxAtomDepth) return false;

    std::size_t position = start;
    while (position < end) {
        if (end - position < kAtomHeaderSize) return false;
        const std::uint32_t size = ReadU32BE(data, position);
        if (size < kAtomHeaderSize || size > end - position) return false;

        const std::string type = data.substr(position + 4, 4);
        if (type == "user") {
            userIds.insert(ReadU32BE(data, position + 8));
        }
        if (IsContainerAtom(type) &&
            !WalkAtoms(data, position + kAtomHeaderSize, position + size, depth + 1, userIds)) {
            return false;
        }
        position += size;
    }
    return position == end;
}

bool ReadScInfoUserIds(
    const std::filesystem::path& scInfoDirectory,
    std::set<std::uint32_t>& userIds,
    std::string& errorMessage) {
    std::string sidd;
    if (!ReadFileBytes(scInfoDirectory / L"SC Info.sidd", sidd, errorMessage)) {
        return false;
    }
    if (sidd.size() < 4 || ReadU32BE(sidd, 0) != kSiddVersion) {
        errorMessage = "unsupported SC Info.sidd version";
        return false;
    }

    std::string productId;
    if (!ReadFileBytes(scInfoDirectory / L"SC Info.txt", productId, errorMessage)) {
        return false;
    }
    if (productId.empty()) {
        errorMessage = "SC Info.txt is empty";
        return false;
    }

    HardwareInfo hardware;
    const auto key = DeriveSiddKey(hardware, productId, errorMessage);
    if (!errorMessage.empty()) return false;

    std::string plaintext;
    if (!AesCbcDecrypt(key, sidd.substr(4), plaintext, errorMessage)) {
        return false;
    }

    std::size_t rootStart = 0;
    while (rootStart + 4 <= plaintext.size() &&
           plaintext.compare(rootStart, 4, std::string(4, '\0')) == 0) {
        rootStart += 4;
    }
    if (rootStart + kAtomHeaderSize > plaintext.size() ||
        plaintext.substr(rootStart + 4, 4) != "dbag") {
        errorMessage = "SC Info.sidd does not contain a dbag atom";
        return false;
    }

    const std::uint32_t rootSize = ReadU32BE(plaintext, rootStart);
    if (rootSize < kAtomHeaderSize || rootStart + rootSize > plaintext.size()) {
        errorMessage = "SC Info.sidd has an invalid dbag size";
        return false;
    }

    if (!WalkAtoms(
            plaintext,
            rootStart + kAtomHeaderSize,
            rootStart + rootSize,
            0,
            userIds) ||
        userIds.empty()) {
        errorMessage = "SC Info.sidd does not contain a valid user atom";
        return false;
    }
    return true;
}

} // namespace

IdentityResult ResolveAccountIdentity() {
    IdentityResult result;
    const auto sources = DiscoverAccountSources();
    if (sources.empty()) {
        result.errorCode = "SC_INFO_NOT_FOUND";
        result.message = "SC Info directory was not found";
        return result;
    }

    std::set<std::uint32_t> availableUserIds;
    std::vector<std::pair<AccountSource, std::set<std::uint32_t>>> parsedSources;
    std::string lastSourceError;
    for (const auto& source : sources) {
        std::set<std::uint32_t> sourceUserIds;
        std::string error;
        if (ReadScInfoUserIds(source.scInfoDirectory, sourceUserIds, error)) {
            availableUserIds.insert(sourceUserIds.begin(), sourceUserIds.end());
            parsedSources.emplace_back(source, std::move(sourceUserIds));
        } else {
            lastSourceError = error;
        }
    }
    if (parsedSources.empty()) {
        result.errorCode = "IDENTITY_UNREADABLE";
        result.message = lastSourceError.empty()
            ? "SC Info userID could not be read"
            : lastSourceError;
        return result;
    }

    std::vector<CookieDsid> cookieDsids;
    std::set<std::string> parsedCookieFiles;
    std::string lastCookieError;
    for (const auto& source : sources) {
        if (source.cookieFile.empty()) continue;
        const std::string key = PathKey(source.cookieFile);
        if (!parsedCookieFiles.insert(key).second) continue;

        std::error_code ec;
        if (!std::filesystem::is_regular_file(source.cookieFile, ec) || ec) continue;

        std::vector<std::uint64_t> values;
        std::string error;
        if (ParseCookieDsids(source.cookieFile, values, error)) {
            for (const auto value : values) {
                cookieDsids.push_back({value, source.cookieFile});
            }
        } else {
            lastCookieError = error;
        }
    }
    if (cookieDsids.empty()) {
        result.errorCode = "COOKIE_NOT_FOUND";
        result.message = lastCookieError.empty()
            ? "Cookies.binarycookies containing X-Dsid was not found"
            : lastCookieError;
        return result;
    }

    std::sort(cookieDsids.begin(), cookieDsids.end(), [](const CookieDsid& left, const CookieDsid& right) {
        return left.value < right.value;
    });
    cookieDsids.erase(
        std::unique(cookieDsids.begin(), cookieDsids.end(), [](const CookieDsid& left, const CookieDsid& right) {
            return left.value == right.value;
        }),
        cookieDsids.end());

    struct Match {
        AccountSource source;
        std::uint64_t dsid;
        std::uint32_t userID;
    };
    std::vector<Match> matches;
    for (const auto& pair : parsedSources) {
        for (const auto userID : pair.second) {
            for (const auto& cookie : cookieDsids) {
                if (static_cast<std::uint32_t>(cookie.value) == userID) {
                    matches.push_back({pair.first, cookie.value, userID});
                }
            }
        }
    }

    std::sort(matches.begin(), matches.end(), [](const Match& left, const Match& right) {
        if (left.dsid != right.dsid) return left.dsid < right.dsid;
        return left.userID < right.userID;
    });
    matches.erase(
        std::unique(matches.begin(), matches.end(), [](const Match& left, const Match& right) {
            return left.dsid == right.dsid && left.userID == right.userID;
        }),
        matches.end());

    if (matches.empty()) {
        result.errorCode = "ACCOUNT_MISMATCH";
        result.identity.dsid = cookieDsids.front().value;
        result.identity.userID = *availableUserIds.begin();
        result.message =
            "SC Info userID and X-Dsid do not match in their low 32 bits";
        return result;
    }
    if (matches.size() > 1) {
        result.errorCode = "ACCOUNT_AMBIGUOUS";
        result.message = "more than one SC Info/X-Dsid account pair matched";
        return result;
    }

    const auto& match = matches.front();
    result.ok = true;
    result.identity.dsid = match.dsid;
    result.identity.userID = match.userID;
    result.identity.rootKind = match.source.rootKind;
    result.identity.scInfoDirectory = match.source.scInfoDirectory;
    result.identity.cookieFile = match.source.cookieFile;
    return result;
}

bool CollectScInfoFiles(
    const std::filesystem::path& scInfoDirectory,
    std::vector<ScInfoFile>& files,
    std::string& errorMessage) {
    files.clear();
    std::error_code ec;
    std::filesystem::recursive_directory_iterator it(scInfoDirectory, ec);
    const std::filesystem::recursive_directory_iterator end;
    if (ec) {
        errorMessage = "unable to enumerate SC Info: " + ec.message();
        return false;
    }

    for (; it != end; it.increment(ec)) {
        if (ec) {
            errorMessage = "unable to enumerate SC Info: " + ec.message();
            return false;
        }

        const auto linkStatus = it->symlink_status(ec);
        if (ec) {
            errorMessage = "unable to inspect SC Info entry: " + ec.message();
            return false;
        }
        if (std::filesystem::is_symlink(linkStatus)) continue;
        if (!std::filesystem::is_regular_file(linkStatus)) continue;

        ScInfoFile file;
        if (!ReadFileBytes(it->path(), file.content, errorMessage)) return false;
        file.relativePath =
            it->path().lexically_relative(scInfoDirectory).generic_u8string();
        file.size = file.content.size();
        file.sha256 = Sha256Hex(file.content, errorMessage);
        if (file.sha256.empty()) return false;
        files.push_back(std::move(file));
    }

    std::sort(files.begin(), files.end(), [](const ScInfoFile& left, const ScInfoFile& right) {
        return left.relativePath < right.relativePath;
    });
    if (files.empty()) {
        errorMessage = "SC Info directory is empty";
        return false;
    }
    return true;
}

} // namespace aid2::local
