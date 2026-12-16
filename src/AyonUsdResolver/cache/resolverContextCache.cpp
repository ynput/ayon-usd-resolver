#include "resolverContextCache.h"

#include "../codes/debugCodes.h"
#include "../config.h"
#include "../helpers/ayonApiGet.h"
#include "../helpers/resolutionFunctions.h"
#include <ynput/core/iostd/envVarHelpers.hpp>
#include <ynput/tool/ayon/rootHelpers.hpp>

#include "nlohmann/json_fwd.hpp"
#include "pxr/base/arch/systemInfo.h"
#include "pxr/base/tf/pathUtils.h"
#include "pxr/usd/ar/resolvedPath.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>

PXR_NAMESPACE_USING_DIRECTIVE
// TODO pinning file hanlder should construct its cache directly at construction getAssetData should not call
// rootReplace
PinningFileHandler::PinningFileHandler(const std::string &pinningFilePath,
                                       const std::unordered_map<std::string, std::string> &rootReplaceData):
    m_pinningFilePath(pinningFilePath),
    m_rootReplaceData(rootReplaceData) {
    std::ifstream pinningFile(m_pinningFilePath);

    if (!pinningFile.is_open()) {
        throw std::runtime_error("PinningFileHandler was not able to open PinningFile: "
                                 + m_pinningFilePath.string());
    }

    nlohmann::json raw_pinning_file;
    try {
        raw_pinning_file = nlohmann::json::parse(pinningFile);
    }
    catch (const nlohmann::json::parse_error &e) {
        throw std::runtime_error("The pining File is not in the Correct Format: ");
    }

    nlohmann::json pinningData = raw_pinning_file.at("ayon_resolver_pinning_data");
    pinningData.erase("ayon_pinning_data_entry_scene");

    for (auto &entry: pinningData.items()) {
        std::string pathed_key = ynput::tool::ayon::rootReplace(entry.key(), m_rootReplaceData);
        std::string pathed_val = ynput::tool::ayon::rootReplace(entry.value(), m_rootReplaceData);
        m_pinningFileData[pathed_key] = pathed_val;
    }
};

/**
 * @brief return AssetIdentifier populated with root rootReplaceData from the pinning file using the pinning file data loaded
 * at construction and the AYON_USD_RESOLVER_PINNING_ROOTS env variable.
 * this is not a cached function it will reconstruct the AssetIdentifier. it will not reload the file or the env var however.
 *
 * @param resolveKey UsdAssetIdent
 * @return populated AssetIdentifier if key was found in pinning file. Empty AssetIdentifier if key was not found
 */
AssetIdentifier
PinningFileHandler::getAssetData(const std::string &resolveKey) {
    AssetIdentifier assetEntry;

    std::string pinnedAssetPath;
    try {
        pinnedAssetPath = m_pinningFileData.at(resolveKey);
    }
    catch (const nlohmann::json::out_of_range &e) {
        return assetEntry;
    }

    if (!pinnedAssetPath.empty()) {
        assetEntry.setAssetIdentifier(resolveKey);
        assetEntry.setResolvedAssetPath(pinnedAssetPath);
    }

    return assetEntry;
};

ResolverContextCache::ResolverContextCache(): m_staticCache(true) {
    m_cache.reserve(PRECACHE_SIZE);
    m_preCacheKeys.reserve(PRECACHE_SIZE);
    TF_DEBUG(AYONUSDRESOLVER_RESOLVER_CONTEXT).Msg("ResolverContextCache::ResolverContextCache() \n");

    const char* enable_static_env_var = std::getenv(ENABLE_STATIC_GLOBAL_CACHE_ENV_KEY);
    if (enable_static_env_var == nullptr || std::strcmp(enable_static_env_var, "false") == 0) {
        std::unique_ptr<AyonApi> api = getAyonApiFromEnv();
        m_ayon.emplace(std::move(api));

        m_staticCache = false;
    }
    else {
        std::map<std::string, std::string> projectRootsEnvMap = ynput::core::iostd::getEnvMap(PINNING_ROOTS_ENV_KEY);
        std::unordered_map<std::string, std::string> projectRootsEnvUMap(
            std::make_move_iterator(projectRootsEnvMap.begin()), std::make_move_iterator(projectRootsEnvMap.end()));
        m_pinningFileHandler.emplace(ynput::core::iostd::getEnvKey(PINNING_FILE_PATH_ENV_KEY),
                                           projectRootsEnvUMap);
    }
};

ResolverContextCache::~ResolverContextCache() {
};

// TODO when ayonLogger.h has the header guards then we can import it and use logging from there
void
ResolverContextCache::printCache() const {
    TF_DEBUG(AYONUSDRESOLVER_RESOLVER_CONTEXT).Msg("ResolverContextCache::printCache \n");

    std::shared_lock<std::shared_mutex> cacheReadLock(m_cacheSharedMutex);

    std::size_t ayonCacheSize = 0;
    std::size_t commonCacheSize = 0;
    for (const auto &cachePair: m_cache) {
        const CacheEntry &entry = cachePair.second;
        ayonCacheSize += entry.ayonCache.has_value();
        commonCacheSize += entry.commonCache.has_value();
    }

    std::cout << "Printing out the Cache Entries \n";

    std::cout << "PreCache size: " << m_preCacheCount << "\n";
    for (const auto &cachePair: m_cache) {
        const CacheEntry &entry = cachePair.second;
        if (entry.preCache.has_value()) {
            entry.preCache->printInfo();
        }
    }
    std::cout << "AyonCache size: " << ayonCacheSize << "\n";
    for (const auto &cachePair: m_cache) {
        const CacheEntry &entry = cachePair.second;
        if (entry.ayonCache.has_value()) {
            entry.ayonCache->printInfo();
        }
    }
    std::cout << "CommonCache size: " << commonCacheSize << "\n";
    for (const auto &cachePair: m_cache) {
        const CacheEntry &entry = cachePair.second;
        if (entry.commonCache.has_value()) {
            entry.commonCache->printInfo();
        }
    }
    std::ostringstream oss;
    oss << static_cast<const void*>(this);
    std::cout << "ResolverContextCache infos;" << " Instance_M_Pose; " << oss.str().c_str() << " Instance_m_Size; "
              << std::to_string(sizeof(*this)).c_str() << "\n";

    std::cout << "-----------------------------------------------------\n" << std::endl;
};

void
ResolverContextCache::insert(AssetIdentifier &sourceAssetIdent) {
    TF_DEBUG(AYONUSDRESOLVER_RESOLVER_CONTEXT)
        .Msg("ResolverContextCache::insert(%s) \n", sourceAssetIdent.getAssetIdentifier().c_str());

    std::unique_lock<std::shared_mutex> cacheWriteLock(m_cacheSharedMutex);
    if (m_preCacheCount == PRECACHE_SIZE) {
        migratePreCacheIntoAyonCacheLocked();
    }

    const std::string key = sourceAssetIdent.getAssetIdentifier();
    auto [cacheIt, newEntry] = m_cache.try_emplace(key);
    CacheEntry &entry = cacheIt->second;
    if (!entry.preCache.has_value()) {
        const bool keyAlreadyTracked
            = std::find(m_preCacheKeys.begin(), m_preCacheKeys.end(), key) != m_preCacheKeys.end();
        if (!keyAlreadyTracked) {
            try {
                m_preCacheKeys.emplace_back(key);
            }
            catch (...) {
                if (newEntry) {
                    m_cache.erase(cacheIt);
                }
                throw;
            }
        }
        try {
            entry.preCache.emplace(std::move(sourceAssetIdent));
        }
        catch (...) {
            if (!keyAlreadyTracked) {
                m_preCacheKeys.pop_back();
            }
            if (newEntry) {
                m_cache.erase(cacheIt);
            }
            throw;
        }
        ++m_preCacheCount;
    }
};

void
ResolverContextCache::migratePreCacheIntoAyonCache() {
    TF_DEBUG(AYONUSDRESOLVER_RESOLVER_CONTEXT).Msg("ResolverContextCache::migratePreCacheIntoAyonCache \n");
    std::unique_lock<std::shared_mutex> cacheWriteLock(m_cacheSharedMutex);
    migratePreCacheIntoAyonCacheLocked();
};

void
ResolverContextCache::migratePreCacheIntoAyonCacheLocked() {
    for (const std::string &key: m_preCacheKeys) {
        const auto cacheIt = m_cache.find(key);
        if (cacheIt == m_cache.end() || !cacheIt->second.preCache.has_value()) {
            continue;
        }
        CacheEntry &entry = cacheIt->second;

        if (!entry.ayonCache.has_value()) {
            entry.ayonCache.emplace(*entry.preCache);
        }
        entry.preCache.reset();
        --m_preCacheCount;
    }
    m_preCacheKeys.clear();
    m_preCacheCount = 0;
};

void
ResolverContextCache::insertIntoCommonCache(const AssetIdentifier &asset) {
    const std::string key = asset.getAssetIdentifier();
    std::unique_lock<std::shared_mutex> cacheWriteLock(m_cacheSharedMutex);

    CacheEntry &entry = m_cache.try_emplace(key).first->second;
    if (!entry.commonCache.has_value()) {
        entry.commonCache.emplace(asset);
    }
};

AssetIdentifier
ResolverContextCache::getAsset(const std::string &assetIdentifier,
                               const CacheName selectedCache,
                               const bool isAyonPath) {
    TF_DEBUG(AYONUSDRESOLVER_RESOLVER_CONTEXT).Msg("ResolverContextCache::getAsset: (%s) \n", assetIdentifier.c_str());

    AssetIdentifier asset;

    if (assetIdentifier.empty()) {
        return asset;
    }
    if (m_staticCache) {
        return m_pinningFileHandler->getAssetData(assetIdentifier);
    }

    std::shared_lock<std::shared_mutex> cacheReadLock(m_cacheSharedMutex);
    const auto cacheIt = m_cache.find(assetIdentifier);
    if (cacheIt != m_cache.end()) {
        const CacheEntry &entry = cacheIt->second;
        if (entry.preCache.has_value()) {
            asset = *entry.preCache;
            TF_DEBUG(AYONUSDRESOLVER_RESOLVER_CONTEXT).Msg("ResolverContextCache::getAsset: PreCache Hit \n");
        }
        else if (selectedCache == CacheName::AYONCACHE && entry.ayonCache.has_value()) {
            asset = *entry.ayonCache;
            TF_DEBUG(AYONUSDRESOLVER_RESOLVER_CONTEXT).Msg("ResolverContextCache::getAsset: AyonCache Hit \n");
        }
        else if (selectedCache == CacheName::COMMONCACHE && entry.commonCache.has_value()) {
            asset = *entry.commonCache;
            TF_DEBUG(AYONUSDRESOLVER_RESOLVER_CONTEXT).Msg("ResolverContextCache::getAsset: CommonCache Hit \n");
        }
    }

    cacheReadLock.unlock();

    if (!asset.isEmpty()) {
        TF_DEBUG(AYONUSDRESOLVER_RESOLVER_CONTEXT)
            .Msg("ResolverContextCache::getAsset: Cache Hit with (%s) with (%s) \n", asset.getAssetIdentifier().c_str(),
                 asset.getResolvedAssetPath().GetPathString().c_str());
        return asset;
    }

    TF_DEBUG(AYONUSDRESOLVER_RESOLVER_CONTEXT).Msg("ResolverContextCache::getAsset: No Cache Hit \n");
    if (isAyonPath) {
        std::pair<std::string, std::string> resolvedAsset = m_ayon->get()->resolvePath(assetIdentifier);

        asset.setAssetIdentifier(std::move(resolvedAsset.first));
        asset.setResolvedAssetPath(std::move(resolvedAsset.second));

        TF_DEBUG(AYONUSDRESOLVER_RESOLVER_CONTEXT).Msg("ResolverContextCache::getAsset: called ayon.resolvePath() \n");
        this->insert(asset);
    }
    else {
        if (_IsRelativePath(assetIdentifier)) {
            asset.setResolvedAssetPath(_ResolveAnchored(ArchGetCwd(), assetIdentifier));
        }
        else {
            asset.setResolvedAssetPath(ArResolvedPath(TfNormPath(TfAbsPath(assetIdentifier))));
        }
        if (!asset.getResolvedAssetPath().empty()) {
            asset.setAssetIdentifier(assetIdentifier);

            TF_DEBUG(AYONUSDRESOLVER_RESOLVER_CONTEXT)
                .Msg("ResolverContextCache::getAsset: insert into CommonCache \n");
            insertIntoCommonCache(asset);
        }
    }

    return asset;
};

void
ResolverContextCache::removeCachedObject(const std::string &key) {
    TF_DEBUG(AYONUSDRESOLVER_RESOLVER_CONTEXT).Msg("ResolverContextCache::removeCachedObject (%s) \n", key.c_str());

    std::unique_lock<std::shared_mutex> cacheWriteLock(m_cacheSharedMutex);
    auto cacheIt = m_cache.find(key);
    if (cacheIt != m_cache.end() && cacheIt->second.preCache.has_value()) {
        cacheIt->second.preCache.reset();
        m_preCacheKeys.erase(std::remove(m_preCacheKeys.begin(), m_preCacheKeys.end(), key), m_preCacheKeys.end());
        --m_preCacheCount;
        if (!cacheIt->second.ayonCache.has_value() && !cacheIt->second.commonCache.has_value()) {
            m_cache.erase(cacheIt);
        }
        TF_DEBUG(AYONUSDRESOLVER_RESOLVER_CONTEXT)
            .Msg("ResolverContextCache::removeCachedObject removed object from PreCache");
        return;
    }

    if (cacheIt != m_cache.end() && cacheIt->second.ayonCache.has_value()) {
        cacheIt->second.ayonCache.reset();
        if (!cacheIt->second.commonCache.has_value()) {
            m_cache.erase(cacheIt);
        }
        TF_DEBUG(AYONUSDRESOLVER_RESOLVER_CONTEXT)
            .Msg("ResolverContextCache::removeCachedObject removed object from AyonCache");
        return;
    }

    if (cacheIt != m_cache.end() && cacheIt->second.commonCache.has_value()) {
        cacheIt->second.commonCache.reset();
        m_cache.erase(cacheIt);
        TF_DEBUG(AYONUSDRESOLVER_RESOLVER_CONTEXT)
            .Msg("ResolverContextCache::removeCachedObject removed object from CommonCache");
        return;
    }

    TF_DEBUG(AYONUSDRESOLVER_RESOLVER_CONTEXT)
        .Msg("ResolverContextCache::removeCachedObject the object could not be found");
};

void
ResolverContextCache::removeCachedObject(const std::string &key, const CacheName selectedCache) {
    TF_DEBUG(AYONUSDRESOLVER_RESOLVER_CONTEXT).Msg("ResolverContextCache::removeCachedObject (%s) \n", key.c_str());

    std::unique_lock<std::shared_mutex> cacheWriteLock(m_cacheSharedMutex);
    auto cacheIt = m_cache.find(key);
    if (cacheIt != m_cache.end() && cacheIt->second.preCache.has_value()) {
        cacheIt->second.preCache.reset();
        m_preCacheKeys.erase(std::remove(m_preCacheKeys.begin(), m_preCacheKeys.end(), key), m_preCacheKeys.end());
        --m_preCacheCount;
        if (!cacheIt->second.ayonCache.has_value() && !cacheIt->second.commonCache.has_value()) {
            m_cache.erase(cacheIt);
        }
        TF_DEBUG(AYONUSDRESOLVER_RESOLVER_CONTEXT)
            .Msg("ResolverContextCache::removeCachedObject removed object from PreCache");

        return;
    }

    if (cacheIt != m_cache.end()) {
        if (selectedCache == CacheName::AYONCACHE && cacheIt->second.ayonCache.has_value()) {
            cacheIt->second.ayonCache.reset();
            if (!cacheIt->second.commonCache.has_value()) {
                m_cache.erase(cacheIt);
            }
            TF_DEBUG(AYONUSDRESOLVER_RESOLVER_CONTEXT)
                .Msg("ResolverContextCache::removeCachedObject removed object from AyonCache");
            return;
        }
        if (selectedCache == CacheName::COMMONCACHE && cacheIt->second.commonCache.has_value()) {
            cacheIt->second.commonCache.reset();
            if (!cacheIt->second.ayonCache.has_value()) {
                m_cache.erase(cacheIt);
            }
            TF_DEBUG(AYONUSDRESOLVER_RESOLVER_CONTEXT)
                .Msg("ResolverContextCache::removeCachedObject removed object from CommonCache");
            return;
        }
    }

    TF_DEBUG(AYONUSDRESOLVER_RESOLVER_CONTEXT)
        .Msg("ResolverContextCache::removeCachedObject the object could not be found");
};

void
ResolverContextCache::ClearCache() {
    TF_DEBUG(AYONUSDRESOLVER_RESOLVER_CONTEXT).Msg("ResolverContextCache::ClearCache \n");

    std::unique_lock<std::shared_mutex> cacheWriteLock(m_cacheSharedMutex);
    m_cache.clear();
    m_preCacheKeys.clear();
    m_preCacheCount = 0;
};

bool
ResolverContextCache::isCacheStatic() const {
    return m_staticCache;
};
