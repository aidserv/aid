#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

namespace aid2::local {

struct CookieDsidResult {
    bool ok = false;
    std::uint64_t dsid = 0;
    std::filesystem::path cookieFile;
    std::string errorCode;
    std::string message;
};

CookieDsidResult ResolveXDsidFromCookies();

} // namespace aid2::local
