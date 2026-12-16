// Standalone benchmark for the resolver cache lookup design.
//
// Build with:
//   c++ -std=c++17 -O3 -DNDEBUG -pthread tests/cache_design_benchmark.cpp -o cache_design_benchmark
//
// This models the URI lookup and synchronization costs only. It does not
// include USD path normalization, AYON requests, or filesystem access.

#include <chrono>
#include <cstddef>
#include <algorithm>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <optional>
#include <random>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

struct Config {
    std::size_t keys = 200000;
    std::size_t warmPasses = 10;
    std::size_t immediateReads = 3;
    std::size_t mixedOperations = 1000000;
    std::size_t hotWindow = 64;
    std::size_t preCacheSize = 64;
};

struct CachedAsset {
    std::string uri;
    std::string resolvedPath;

    bool operator==(const CachedAsset &other) const {
        return uri == other.uri;
    }
};

struct CachedAssetHash {
    std::size_t operator()(const CachedAsset &asset) const {
        return std::hash<std::string>()(asset.uri);
    }
};

CachedAsset makeAsset(const std::string &uri) {
    return {uri, "/tmp/resolved/" + std::to_string(uri.size()) + "/" + uri};
}

class TwoLevelCache {
public:
    explicit TwoLevelCache(std::size_t preCacheSize): m_preCacheSize(preCacheSize) {
        m_preCache.reserve(m_preCacheSize);
    }

    void insert(const std::string &uri) {
        if (m_preCache.size() == m_preCacheSize) {
            migratePreCache();
        }

        std::unique_lock<std::shared_mutex> preLock(m_preMutex);
        std::unique_lock<std::shared_mutex> ayonLock(m_ayonMutex);
        m_preCache.insert(makeAsset(uri));
    }

    bool contains(const std::string &uri) const {
        CachedAsset result;
        {
            std::shared_lock<std::shared_mutex> preLock(m_preMutex);
            const auto hit = m_preCache.find(CachedAsset{uri, {}});
            if (hit != m_preCache.end()) {
                result = *hit;
            }
        }

        if (result.uri.empty()) {
            std::shared_lock<std::shared_mutex> ayonLock(m_ayonMutex);
            const auto hit = m_ayonCache.find(CachedAsset{uri, {}});
            if (hit != m_ayonCache.end()) {
                result = *hit;
            }
        }
        return !result.uri.empty();
    }

private:
    void migratePreCache() {
        std::unique_lock<std::shared_mutex> preLock(m_preMutex);
        std::unique_lock<std::shared_mutex> ayonLock(m_ayonMutex);
        m_ayonCache.reserve(m_ayonCache.size() + m_preCache.size());
        m_ayonCache.insert(m_preCache.begin(), m_preCache.end());
        m_preCache.clear();
    }

    const std::size_t m_preCacheSize;
    std::unordered_set<CachedAsset, CachedAssetHash> m_preCache;
    std::unordered_set<CachedAsset, CachedAssetHash> m_ayonCache;
    mutable std::shared_mutex m_preMutex;
    mutable std::shared_mutex m_ayonMutex;
};

class SingleUriCache {
public:
    explicit SingleUriCache(std::size_t preCacheSize): m_preCacheSize(preCacheSize) {
        m_cache.reserve(m_preCacheSize);
        m_preCacheKeys.reserve(m_preCacheSize);
    }

    void insert(const std::string &uri) {
        std::unique_lock<std::shared_mutex> lock(m_cacheMutex);
        if (m_preCacheCount == m_preCacheSize) {
            for (const std::string &preCacheKey: m_preCacheKeys) {
                CachedEntry &entry = m_cache.at(preCacheKey);
                entry.ayonCache.emplace(*entry.preCache);
                entry.preCache.reset();
            }
            m_preCacheKeys.clear();
            m_preCacheCount = 0;
        }

        const auto [cacheIt, inserted] = m_cache.try_emplace(uri);
        if (inserted) {
            cacheIt->second.preCache.emplace(makeAsset(uri));
            if (std::find(m_preCacheKeys.begin(), m_preCacheKeys.end(), uri) == m_preCacheKeys.end()) {
                m_preCacheKeys.emplace_back(uri);
            }
            ++m_preCacheCount;
        }
    }

    bool contains(const std::string &uri) const {
        std::shared_lock<std::shared_mutex> lock(m_cacheMutex);
        const auto cacheIt = m_cache.find(uri);
        if (cacheIt == m_cache.end()) {
            return false;
        }

        const CachedEntry &entry = cacheIt->second;
        if (entry.preCache.has_value()) {
            const CachedAsset result = *entry.preCache;
            return !result.uri.empty();
        }
        if (entry.ayonCache.has_value()) {
            const CachedAsset result = *entry.ayonCache;
            return !result.uri.empty();
        }
        if (entry.commonCache.has_value()) {
            const CachedAsset result = *entry.commonCache;
            return !result.uri.empty();
        }
        return false;
    }

private:
    struct CachedEntry {
        std::optional<CachedAsset> preCache;
        std::optional<CachedAsset> ayonCache;
        std::optional<CachedAsset> commonCache;
    };

    const std::size_t m_preCacheSize;
    std::unordered_map<std::string, CachedEntry> m_cache;
    std::vector<std::string> m_preCacheKeys;
    std::size_t m_preCacheCount = 0;
    mutable std::shared_mutex m_cacheMutex;
};

std::vector<std::string> makeUris(std::size_t count) {
    std::vector<std::string> uris;
    uris.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        uris.emplace_back("ayon://asset/" + std::to_string(index));
    }
    return uris;
}

template <typename CacheFactory>
double benchmarkWarmReads(const std::vector<std::string> &uris, std::size_t passes, CacheFactory makeCache) {
    auto cache = makeCache();
    for (const std::string &uri: uris) {
        cache.insert(uri);
    }

    volatile std::size_t hits = 0;
    const auto start = Clock::now();
    for (std::size_t pass = 0; pass < passes; ++pass) {
        for (const std::string &uri: uris) {
            hits += cache.contains(uri);
        }
    }
    const auto end = Clock::now();
    if (hits == 0) {
        std::cerr << "warm-read benchmark produced no hits\n";
    }
    return std::chrono::duration<double, std::micro>(end - start).count();
}

template <typename CacheFactory>
double benchmarkStreaming(const std::vector<std::string> &uris,
                          std::size_t immediateReads,
                          CacheFactory makeCache) {
    auto cache = makeCache();
    volatile std::size_t hits = 0;
    const auto start = Clock::now();
    for (const std::string &uri: uris) {
        cache.insert(uri);
        for (std::size_t read = 0; read < immediateReads; ++read) {
            hits += cache.contains(uri);
        }
    }
    const auto end = Clock::now();
    if (hits == 0) {
        std::cerr << "streaming benchmark produced no hits\n";
    }
    return std::chrono::duration<double, std::micro>(end - start).count();
}

template <typename CacheFactory>
double benchmarkMixed(const std::vector<std::string> &uris,
                      std::size_t operations,
                      std::size_t hotWindow,
                      CacheFactory makeCache) {
    auto cache = makeCache();
    std::mt19937 random(12345);
    std::uniform_int_distribution<int> readOrInsert(0, 4);
    volatile std::size_t hits = 0;
    std::size_t inserted = 0;

    const auto start = Clock::now();
    for (std::size_t operation = 0; operation < operations; ++operation) {
        if (inserted < uris.size() && readOrInsert(random) == 0) {
            cache.insert(uris[inserted++]);
            continue;
        }
        if (inserted == 0) {
            continue;
        }

        const std::size_t begin = inserted > hotWindow ? inserted - hotWindow : 0;
        std::uniform_int_distribution<std::size_t> pick(begin, inserted - 1);
        hits += cache.contains(uris[pick(random)]);
    }
    const auto end = Clock::now();
    if (hits == 0 && inserted > 1) {
        std::cerr << "mixed benchmark produced no hits\n";
    }
    return std::chrono::duration<double, std::micro>(end - start).count();
}

void printComparison(const char *name, double single, double twoLevel) {
    std::cout << name << " (microseconds)\n"
              << "  single URI cache: " << single << "\n"
              << "  two-level cache: " << twoLevel << "\n"
              << "  ratio two/single: " << twoLevel / single << "\n\n";
}

}  // namespace

int main() {
    const Config config;
    const std::vector<std::string> uris = makeUris(config.keys);
    const auto makeSingle = [&config]() { return SingleUriCache(config.preCacheSize); };
    const auto makeTwoLevel = [&config]() { return TwoLevelCache(config.preCacheSize); };

    const double singleWarm = benchmarkWarmReads(uris, config.warmPasses, makeSingle);
    const double twoLevelWarm = benchmarkWarmReads(uris, config.warmPasses, makeTwoLevel);
    const double singleStreaming = benchmarkStreaming(uris, config.immediateReads, makeSingle);
    const double twoLevelStreaming = benchmarkStreaming(uris, config.immediateReads, makeTwoLevel);
    const double singleMixed = benchmarkMixed(uris, config.mixedOperations, config.hotWindow, makeSingle);
    const double twoLevelMixed = benchmarkMixed(uris, config.mixedOperations, config.hotWindow, makeTwoLevel);

    std::cout << std::fixed << std::setprecision(2)
              << "Config: keys=" << config.keys << ", warm_passes=" << config.warmPasses
              << ", immediate_reads=" << config.immediateReads << ", mixed_operations=" << config.mixedOperations
              << ", hot_window=" << config.hotWindow << ", precache_size=" << config.preCacheSize << "\n\n";
    printComparison("Warm read-heavy benchmark", singleWarm, twoLevelWarm);
    printComparison("Streaming insert + immediate reuse benchmark", singleStreaming, twoLevelStreaming);
    printComparison("Mixed hot-window benchmark", singleMixed, twoLevelMixed);
}
