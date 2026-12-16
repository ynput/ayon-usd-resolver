#ifndef AR_AYONUSDRESOLVER_RESOLVER_CONTEXT_CACHE_H
#define AR_AYONUSDRESOLVER_RESOLVER_CONTEXT_CACHE_H

#include "../pluginData/api.h"
#include "../cache/assetIdentifierDef.h"
#include "AyonCppApi.h"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <cstddef>
#include <memory>
#include <optional>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

enum class CacheName { AYONCACHE, COMMONCACHE };

class PinningFileHandler {
    public:
        PinningFileHandler(const std::string &pinningFilePath,
                           const std::unordered_map<std::string, std::string> &rootReplaceData);
        ~PinningFileHandler() = default;

        AssetIdentifier getAssetData(const std::string &resolveKey);

    private:
        std::filesystem::path m_pinningFilePath;
        nlohmann::json m_pinningFileData;

        std::unordered_map<std::string, std::string> m_rootReplaceData;
};


/**
 * @class ResolverContextCache
 * @brief Handles everything related to asset caching
 */
class ResolverContextCache {
    public:
        AR_AYONUSDRESOLVER_API
        ResolverContextCache();
        AR_AYONUSDRESOLVER_API
        ~ResolverContextCache();

        /**
         * @brief Move the asset into the preCache. Checks space and migrates if needed.
         * This function is both locking and blocking.
         * @param sourceAssetIdent The asset data to add to the cache
         */
        AR_AYONUSDRESOLVER_API
        void insert(AssetIdentifier &sourceAssetIdent);

        /**
         * @brief Move the precache into the AyonCache to free the precache
         */
        AR_AYONUSDRESOLVER_API
        void migratePreCacheIntoAyonCache();

        /**
         * @brief Return an asset by searching the selected cache. If not found, resolve
         * against AYON. Returns empty path if resolution fails.
         * @param assetIdentifier The asset URI to resolve
         * @param selectedCache Which cache to search first
         * @param isAyonPath Whether this is an AYON URI
         * @return AssetIdentifier with resolved path
         */
        AR_AYONUSDRESOLVER_API
        AssetIdentifier getAsset(const std::string &assetIdentifier,
                                 const CacheName selectedCache,
                                 const bool isAyonPath);

        /**
         * @brief Set up the cache from a pinning file
         * @param pinningFilePath Path to the pinning file
         */
        void setCacheFromPinningFile(const std::string &pinningFilePath);

        /**
         * @brief Delete an entry from the cache
         * @param key The asset identifier/URI
         */
        AR_AYONUSDRESOLVER_API
        void removeCachedObject(const std::string &key);

        /**
         * @brief Delete an entry from a selected cache. PreCache is always searched.
         * @param key The asset identifier/URI
         * @param selectedCache Which cache to remove from
         */
        AR_AYONUSDRESOLVER_API
        void removeCachedObject(const std::string &key, const CacheName selectedCache);

        /**
         * @brief Clear the complete cache
         */
        AR_AYONUSDRESOLVER_API
        void ClearCache();

        /**
         * @brief Print every object in the cache for debugging
         */
        AR_AYONUSDRESOLVER_API
        void printCache() const;

        /**
         * @brief Check if cache is static (no dynamic resolution)
         */
        AR_AYONUSDRESOLVER_API
        bool isCacheStatic() const;

    private:
        struct CacheEntry {
                std::optional<AssetIdentifier> preCache;
                std::optional<AssetIdentifier> ayonCache;
                std::optional<AssetIdentifier> commonCache;
        };

        void migratePreCacheIntoAyonCacheLocked();
        void insertIntoCommonCache(const AssetIdentifier &asset);

        std::unordered_map<std::string, CacheEntry> m_cache;
        std::vector<std::string> m_preCacheKeys;
        std::size_t m_preCacheCount = 0;

        mutable std::shared_mutex m_cacheSharedMutex;

        std::optional<std::unique_ptr<AyonApi>> m_ayon;
        bool m_staticCache;

        std::optional<PinningFileHandler> m_pinningFileHandler;
};

#endif   // AR_AYONUSDRESOLVER_RESOLVER_CONTEXT_CACHE_H
