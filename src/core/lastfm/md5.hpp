#pragma once

#include <string>
#include <string_view>

namespace mp::core::lastfm {

// MD5 as 32 lowercase hex digits. Needed only for Last.fm's request signature (api_sig); not for anything secret.
// Written out here so the core stays free of Qt and of a crypto library for one 60-line function.
std::string md5Hex(std::string_view data);

}  // namespace mp::core::lastfm
