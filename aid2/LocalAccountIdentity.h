#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace aid2::local {

struct ScInfoFile {
    std::string relativePath;
    std::uint64_t size = 0;
    std::string sha256;
    std::string content;
};

struct AccountIdentity {
    std::uint64_t dsid = 0;
    std::uint32_t userID = 0;
    std::string rootKind;
    std::filesystem::path scInfoDirectory;
    std::filesystem::path cookieFile;
};

struct IdentityResult {
    bool ok = false;
    std::string errorCode;
    std::string message;
    AccountIdentity identity;
};

IdentityResult ResolveAccountIdentity();

bool CollectScInfoFiles(
    const std::filesystem::path& scInfoDirectory,
    std::vector<ScInfoFile>& files,
    std::string& errorMessage);

} // namespace aid2::local
