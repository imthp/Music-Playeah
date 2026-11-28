#include "core/library/online_cache.hpp"

namespace mp::core::library {

std::optional<std::string> OnlineCache::get(std::string_view service, std::string_view key, std::int64_t maxAgeSeconds,
                                            std::int64_t nowSeconds) {
    Statement s = db_.prepare("SELECT body FROM online_cache WHERE service = ?1 AND key = ?2 AND fetched_at >= ?3");
    s.bind(1, service).bind(2, key).bind(3, nowSeconds - maxAgeSeconds);
    if (s.step()) {
        return s.getText(0);
    }
    return std::nullopt;
}

void OnlineCache::put(std::string_view service, std::string_view key, std::string_view body, std::int64_t nowSeconds) {
    Statement s = db_.prepare("INSERT OR REPLACE INTO online_cache(service, key, body, fetched_at) VALUES (?1, ?2, ?3, ?4)");
    s.bind(1, service).bind(2, key).bind(3, body).bind(4, nowSeconds);
    s.run();
}

int OnlineCache::prune(std::string_view service, std::int64_t maxAgeSeconds, std::int64_t nowSeconds) {
    Statement s = db_.prepare("DELETE FROM online_cache WHERE service = ?1 AND fetched_at < ?2");
    s.bind(1, service).bind(2, nowSeconds - maxAgeSeconds);
    s.run();
    return db_.changes();
}

}  // namespace mp::core::library
