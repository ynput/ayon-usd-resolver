#include "cache/resolverContextCache.h"

#include "config.h"

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

void setEnvironment(const char *name, const std::string &value) {
#ifdef _WIN32
    if (_putenv_s(name, value.c_str()) != 0) {
        throw std::runtime_error("Unable to set environment variable");
    }
#else
    if (setenv(name, value.c_str(), 1) != 0) {
        throw std::runtime_error("Unable to set environment variable");
    }
#endif
}

void unsetEnvironment(const char *name) {
#ifdef _WIN32
    if (_putenv_s(name, "") != 0) {
        throw std::runtime_error("Unable to unset environment variable");
    }
#else
    if (unsetenv(name) != 0) {
        throw std::runtime_error("Unable to unset environment variable");
    }
#endif
}

void expect(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

std::string tempPath(const std::string &name) {
    return (std::filesystem::temp_directory_path() / name).generic_string();
}

AssetIdentifier makeAsset(const std::string &identifier, const std::string &resolvedPath) {
    AssetIdentifier asset;
    asset.setAssetIdentifier(identifier);
    asset.setResolvedAssetPath(resolvedPath);
    return asset;
}

std::string cacheReport(ResolverContextCache &cache) {
    std::ostringstream report;
    auto *oldBuffer = std::cout.rdbuf(report.rdbuf());
    cache.printCache();
    std::cout.rdbuf(oldBuffer);
    return report.str();
}

void testStaticPinning() {
    const std::filesystem::path pinningPath
        = std::filesystem::temp_directory_path() / "ayon-usd-resolver-cache-test-pinning.json";
    const std::string pinnedPath = tempPath("pinned.usd");
    {
        std::ofstream pinningFile(pinningPath);
        pinningFile << R"({
            "ayon_resolver_pinning_data": {
                "ayon://pinned": ")"
                     << pinnedPath << R"("
            }
        })";
    }

    setEnvironment(ENABLE_STATIC_GLOBAL_CACHE_ENV_KEY, "true");
    setEnvironment(PINNING_FILE_PATH_ENV_KEY, pinningPath.string());
    unsetEnvironment(PINNING_ROOTS_ENV_KEY);

    ResolverContextCache cache;
    expect(cache.isCacheStatic(), "pinning mode should create a static cache");
    const AssetIdentifier pinned = cache.getAsset("ayon://pinned", CacheName::AYONCACHE, true);
    expect(pinned.getResolvedAssetPath().GetPathString() == pinnedPath, "static pinning hit failed");
    expect(cache.getAsset("ayon://missing", CacheName::AYONCACHE, true).isEmpty(), "static pinning miss failed");

    std::filesystem::remove(pinningPath);
}

void configureDynamicCache() {
    setEnvironment(ENABLE_STATIC_GLOBAL_CACHE_ENV_KEY, "false");
    setEnvironment("AYON_API_KEY", "cache-test-key");
    setEnvironment("AYON_SERVER_URL", "http://127.0.0.1:1");
    setEnvironment("AYON_PROJECT_NAME", "cache-test-project");
    setEnvironment("AYON_SITE_ID", "cache-test-site");
    setEnvironment("AYON_USD_RESOLVER_LOG_FILE_ENABLED", "OFF");
    setEnvironment("AYON_USD_RESOLVER_LOG_FILE", "");
}

void testDynamicCacheContracts() {
    configureDynamicCache();
    ResolverContextCache cache;
    expect(!cache.isCacheStatic(), "dynamic mode should create a dynamic cache");
    expect(cache.getAsset("", CacheName::AYONCACHE, true).isEmpty(), "empty URI should remain a miss");

    const std::string sharedKey = "shared-cache.usd";
    const std::string ayonPath = tempPath("ayon-cache-path.usd");
    AssetIdentifier preCacheAsset = makeAsset(sharedKey, ayonPath);
    cache.insert(preCacheAsset);
    expect(cache.getAsset(sharedKey, CacheName::AYONCACHE, true).getResolvedAssetPath().GetPathString() == ayonPath,
           "pre-cache hit failed");

    cache.migratePreCacheIntoAyonCache();
    expect(cache.getAsset(sharedKey, CacheName::AYONCACHE, true).getResolvedAssetPath().GetPathString() == ayonPath,
           "migration-equivalent AYON hit failed");

    const std::string commonPath
        = cache.getAsset(sharedKey, CacheName::COMMONCACHE, false).getResolvedAssetPath().GetPathString();
    expect(!commonPath.empty() && commonPath != ayonPath, "common resolution should produce its own path");
    expect(cache.getAsset(sharedKey, CacheName::COMMONCACHE, false).getResolvedAssetPath().GetPathString()
               == commonPath,
           "common cache hit failed");

    cache.removeCachedObject(sharedKey, CacheName::COMMONCACHE);
    const std::string afterCommonDelete = cacheReport(cache);
    expect(afterCommonDelete.find("CommonCache size: 0") != std::string::npos, "common deletion failed");
    expect(afterCommonDelete.find("AyonCache size: 1") != std::string::npos,
           "CacheName deletion should preserve the AYON entry");
    cache.removeCachedObject(sharedKey);
    const std::string afterAyonDelete = cacheReport(cache);
    expect(afterAyonDelete.find("AyonCache size: 0") != std::string::npos, "AYON deletion failed");

    cache.ClearCache();
    for (std::size_t index = 0; index < PRECACHE_SIZE; ++index) {
        AssetIdentifier asset = makeAsset("ayon://migration/" + std::to_string(index),
                                          tempPath("migration-" + std::to_string(index) + ".usd"));
        cache.insert(asset);
    }
    AssetIdentifier migrationTrigger = makeAsset("ayon://migration/trigger", tempPath("migration-trigger.usd"));
    cache.insert(migrationTrigger);
    const std::string afterMigration = cacheReport(cache);
    expect(afterMigration.find("PreCache size: 1") != std::string::npos, "automatic migration count failed");
    expect(afterMigration.find("AyonCache size: 64") != std::string::npos, "automatic migration contents failed");

    cache.ClearCache();
    const std::string afterClear = cacheReport(cache);
    expect(afterClear.find("PreCache size: 0") != std::string::npos, "pre-cache clear failed");
    expect(afterClear.find("AyonCache size: 0") != std::string::npos, "AYON cache clear failed");
    expect(afterClear.find("CommonCache size: 0") != std::string::npos, "common cache clear failed");
}

void testConcurrentAccess() {
    configureDynamicCache();
    ResolverContextCache cache;
    constexpr std::size_t threadCount = 8;
    constexpr std::size_t entriesPerThread = 128;
    std::atomic_bool allReadsSucceeded = true;
    std::vector<std::thread> threads;
    threads.reserve(threadCount);

    for (std::size_t threadIndex = 0; threadIndex < threadCount; ++threadIndex) {
        threads.emplace_back([&cache, &allReadsSucceeded, threadIndex]() {
            for (std::size_t entryIndex = 0; entryIndex < entriesPerThread; ++entryIndex) {
                const std::string identifier
                    = "ayon://concurrent/" + std::to_string(threadIndex) + "/" + std::to_string(entryIndex);
                const std::string path
                    = tempPath("concurrent-" + std::to_string(threadIndex) + "-" + std::to_string(entryIndex) + ".usd");
                AssetIdentifier asset = makeAsset(identifier, path);
                cache.insert(asset);
                if (cache.getAsset(identifier, CacheName::AYONCACHE, true).getResolvedAssetPath().GetPathString()
                    != path) {
                    allReadsSucceeded = false;
                    return;
                }
            }
        });
    }

    for (std::thread &thread: threads) {
        thread.join();
    }

    expect(allReadsSucceeded, "concurrent cache read failed");
    cache.ClearCache();
    const std::string report = cacheReport(cache);
    expect(report.find("PreCache size: 0") != std::string::npos, "concurrent clear failed");
}

}  // namespace

int main() {
    try {
        testStaticPinning();
        testDynamicCacheContracts();
        testConcurrentAccess();
    }
    catch (const std::exception &error) {
        std::cerr << "Cache tests failed: " << error.what() << '\n';
        return 1;
    }
    std::cout << "Resolver context cache tests passed\n";
    return 0;
}
