#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "core/library/database.hpp"

namespace mp::core::library {

// Answers of online services kept in the database (`online_cache`, schema v9), so a repeated search costs no request.
// The key is whatever identifies the request (the caller normalizes it); the body is stored as received.
// Not thread-safe: the Library's connection, UI thread.
class OnlineCache {
public:
    explicit OnlineCache(Database& db) : db_(db) {}

    // The stored body if it is younger than `maxAgeSeconds`, else nullopt.
    std::optional<std::string> get(std::string_view service, std::string_view key, std::int64_t maxAgeSeconds, std::int64_t nowSeconds);
    void put(std::string_view service, std::string_view key, std::string_view body, std::int64_t nowSeconds);
    // Removes the answers of a service that are older than `maxAgeSeconds`. Returns how many.
    int prune(std::string_view service, std::int64_t maxAgeSeconds, std::int64_t nowSeconds);

private:
    Database& db_;
};

}  // namespace mp::core::library
