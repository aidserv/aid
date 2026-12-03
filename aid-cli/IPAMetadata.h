#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

struct IPAMetadataDsidResult {
    bool ok = false;
    std::int64_t dsid = 0;
    std::string sourceKey;
    std::string errorCode;
    std::string message;
};

IPAMetadataDsidResult ReadIPAMetadataDsid(const std::filesystem::path& ipaPath);
