#include "AyonCppApi.h"
#include "resolver.h"
#include "resolverContext.h"

#include "pxr/usd/ar/resolverContextBinder.h"
#include "pxr/base/plug/registry.h"

#include "nlohmann/json.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#    include <Windows.h>
#endif

PXR_NAMESPACE_USING_DIRECTIVE

namespace {

using Clock = std::chrono::steady_clock;

struct Options {
    std::string scenario = "resolver";
    std::string phase = "mixed";
    std::string apiMode = "serial";
    std::string uriFile;
    std::size_t operations = 20000;
    std::size_t uniqueUris = 2000;
    std::size_t hotset = 128;
    std::size_t mappingCount = 10000;
    std::size_t warmup = 1000;
    std::size_t threads = 1;
    std::uint32_t seed = 42;
    bool withSdfArgs = true;
};

struct Metrics {
    std::string scenario;
    std::string phase;
    std::string apiMode;
    std::size_t operations = 0;
    std::size_t resolved = 0;
    std::uint64_t checksum = 0;
    double wallMs = 0.0;
    double minUs = 0.0;
    double p50Us = 0.0;
    double p95Us = 0.0;
    double p99Us = 0.0;
    double maxUs = 0.0;
};

[[noreturn]] void UsageError(const std::string &message) {
    throw std::invalid_argument(message +
                                "\nUse --help for the standalone benchmark options.");
}

std::string NextValue(int &index, int argc, char **argv) {
    if (index + 1 >= argc) {
        UsageError("Missing value for " + std::string(argv[index]));
    }
    return argv[++index];
}

std::size_t ParseSize(const std::string &value, const char *name, bool allowZero = false) {
    try {
        const auto parsed = std::stoull(value);
        if (parsed == 0 && !allowZero) {
            UsageError(std::string(name) + " must be greater than zero");
        }
        return static_cast<std::size_t>(parsed);
    }
    catch (const std::exception &) {
        UsageError(std::string("Invalid value for ") + name + ": " + value);
    }
}

Options ParseOptions(int argc, char **argv) {
    Options options;
    for (int index = 1; index < argc; ++index) {
        const std::string argument = argv[index];
        if (argument == "--help" || argument == "-h") {
            std::cout
                << "Standalone AYON USD resolver benchmark\n\n"
                << "Required build: -DAYON_USD_RESOLVER_BUILD_PERF_BENCHMARK=ON\n\n"
                << "Options:\n"
                << "  --scenario resolver|mapping|api\n"
                << "  --phase cold|warm|stream|mixed       resolver workload phase\n"
                << "  --api-mode serial|batch              api scenario mode\n"
                << "  --uri-file PATH                      newline-delimited production URIs\n"
                << "  --operations N                       measured operations (default 20000)\n"
                << "  --unique-uris N                      generated URI corpus size\n"
                << "  --hotset N                           hot URI set size\n"
                << "  --mapping-count N                    mapping corpus size\n"
                << "  --warmup N                           unmeasured warmup operations\n"
                << "  --threads N                          resolver worker threads (currently 1)\n"
                << "  --seed N                             deterministic workload seed\n"
                << "  --no-sdf-args                        disable SDF argument suffixes\n";
            std::exit(0);
        }
        if (argument == "--scenario") {
            options.scenario = NextValue(index, argc, argv);
        }
        else if (argument == "--phase") {
            options.phase = NextValue(index, argc, argv);
        }
        else if (argument == "--api-mode") {
            options.apiMode = NextValue(index, argc, argv);
        }
        else if (argument == "--uri-file") {
            options.uriFile = NextValue(index, argc, argv);
        }
        else if (argument == "--operations") {
            options.operations = ParseSize(NextValue(index, argc, argv), "--operations");
        }
        else if (argument == "--unique-uris") {
            options.uniqueUris = ParseSize(NextValue(index, argc, argv), "--unique-uris");
        }
        else if (argument == "--hotset") {
            options.hotset = ParseSize(NextValue(index, argc, argv), "--hotset");
        }
        else if (argument == "--mapping-count") {
            options.mappingCount = ParseSize(NextValue(index, argc, argv), "--mapping-count");
        }
        else if (argument == "--warmup") {
            options.warmup = ParseSize(NextValue(index, argc, argv), "--warmup", true);
        }
        else if (argument == "--threads") {
            options.threads = ParseSize(NextValue(index, argc, argv), "--threads");
        }
        else if (argument == "--seed") {
            options.seed = static_cast<std::uint32_t>(
                ParseSize(NextValue(index, argc, argv), "--seed", true));
        }
        else if (argument == "--no-sdf-args") {
            options.withSdfArgs = false;
        }
        else {
            UsageError("Unknown option: " + argument);
        }
    }

    if (options.scenario != "resolver" && options.scenario != "mapping" && options.scenario != "api") {
        UsageError("--scenario must be resolver, mapping, or api");
    }
    if (options.scenario == "api" && options.apiMode != "serial" && options.apiMode != "batch") {
        UsageError("--api-mode must be serial or batch");
    }
    if (options.scenario == "mapping" && options.phase != "mixed") {
        UsageError("--phase is only supported by the resolver scenario");
    }
    if (options.scenario != "api" && options.threads != 1) {
        UsageError(
            "--threads greater than one is not supported for resolver or mapping scenarios; "
            "the current shared fallback/cache state is not thread-safe");
    }
    if (options.hotset > options.uniqueUris) {
        options.hotset = options.uniqueUris;
    }
    return options;
}

void SetEnvironment(const std::string &key, const std::string &value) {
#ifdef _WIN32
    if (_putenv_s(key.c_str(), value.c_str()) != 0) {
        throw std::runtime_error("Unable to set environment variable " + key);
    }
#else
    if (setenv(key.c_str(), value.c_str(), 1) != 0) {
        throw std::runtime_error("Unable to set environment variable " + key);
    }
#endif
}

void RegisterStandalonePlugin() {
#ifdef AYON_RESOLVER_PERF_PLUGIN_PATH
    const std::filesystem::path usdRoot = AYON_RESOLVER_PERF_USD_ROOT;
    const std::vector<std::filesystem::path> usdPluginPaths = {
        usdRoot / "pxr/usd/ar/plugInfo.json",
        usdRoot / "plugin/usd/ar/plugInfo.json",
        usdRoot / "lib/usd/ar/plugInfo.json",
        usdRoot / "lib/usd/ar/resources/plugInfo.json",
        usdRoot / "lib/usd/plugInfo.json",
        usdRoot / "dsolib/usd_plugins/ar/resources/plugInfo.json",
        usdRoot / "dsolib/usd_plugins/plugInfo.json",
        usdRoot / "resources/plugInfo.json",
    };
    bool registeredUsdResolver = false;
    for (const auto &usdPluginPath: usdPluginPaths) {
        if (std::filesystem::exists(usdPluginPath)) {
            PlugRegistry::GetInstance().RegisterPlugins(usdPluginPath.string());
            registeredUsdResolver = true;
            break;
        }
    }
    if (!registeredUsdResolver) {
        throw std::runtime_error(
            "Unable to find the USD ArResolver plugInfo.json under " + usdRoot.string());
    }

    const auto plugInfoPath
        = std::filesystem::path(AYON_RESOLVER_PERF_PLUGIN_PATH) / "plugInfo.json";
    if (!std::filesystem::exists(plugInfoPath)) {
        throw std::runtime_error("Standalone resolver plugInfo.json is missing: " + plugInfoPath.string());
    }
    PlugRegistry::GetInstance().RegisterPlugins(plugInfoPath.string());
#endif
}

std::string EnvironmentValue(const char *key) {
    const char *value = std::getenv(key);
    return value == nullptr ? std::string() : std::string(value);
}

std::uint64_t HashString(const std::string &value) {
    std::uint64_t hash = 1469598103934665603ULL;
    for (const unsigned char character: value) {
        hash ^= character;
        hash *= 1099511628211ULL;
    }
    return hash;
}

bool IsResolvedResult(const std::string &result) {
    return !result.empty() && result.rfind("ayon:", 0) != 0
        && result.rfind("ayon+entity:", 0) != 0
        && result.rfind(":SDF_FORMAT_ARGS:", 0) != 0;
}

struct OperationResult {
    std::string value;
    bool resolved = false;
};

double Percentile(std::vector<double> values, double percentile) {
    if (values.empty()) {
        return 0.0;
    }
    std::sort(values.begin(), values.end());
    const auto position = static_cast<std::size_t>(
        std::ceil(percentile * static_cast<double>(values.size())));
    return values[std::min(position == 0 ? 0 : position - 1, values.size() - 1)];
}

Metrics Summarize(const std::string &scenario,
                 const std::string &phase,
                 const std::string &apiMode,
                 std::size_t operations,
                 std::size_t resolved,
                 std::uint64_t checksum,
                 double wallMs,
                 std::vector<double> samples) {
    Metrics metrics;
    metrics.scenario = scenario;
    metrics.phase = phase;
    metrics.apiMode = apiMode;
    metrics.operations = operations;
    metrics.resolved = resolved;
    metrics.checksum = checksum;
    metrics.wallMs = wallMs;
    if (!samples.empty()) {
        const auto minimum = std::min_element(samples.begin(), samples.end());
        const auto maximum = std::max_element(samples.begin(), samples.end());
        metrics.minUs = *minimum;
        metrics.p50Us = Percentile(samples, 0.50);
        metrics.p95Us = Percentile(samples, 0.95);
        metrics.p99Us = Percentile(samples, 0.99);
        metrics.maxUs = *maximum;
    }
    return metrics;
}

nlohmann::json MetricsJson(const Metrics &metrics) {
    const double operationsPerSecond
        = metrics.wallMs > 0.0 ? static_cast<double>(metrics.operations) / (metrics.wallMs / 1000.0) : 0.0;
    return {
        {"scenario", metrics.scenario},
        {"phase", metrics.phase},
        {"api_mode", metrics.apiMode},
        {"operations", metrics.operations},
        {"resolved", metrics.resolved},
        {"checksum", metrics.checksum},
        {"wall_ms", metrics.wallMs},
        {"operations_per_second", operationsPerSecond},
        {"min_us", metrics.minUs},
        {"p50_us", metrics.p50Us},
        {"p95_us", metrics.p95Us},
        {"p99_us", metrics.p99Us},
        {"max_us", metrics.maxUs},
    };
}

std::vector<std::string> ReadUris(const Options &options) {
    std::vector<std::string> uris;
    if (!options.uriFile.empty()) {
        std::ifstream input(options.uriFile);
        if (!input) {
            throw std::runtime_error("Unable to open URI file: " + options.uriFile);
        }
        std::string line;
        while (std::getline(input, line)) {
            if (!line.empty() && line.front() != '#') {
                uris.push_back(line);
            }
        }
        if (uris.empty()) {
            throw std::runtime_error("URI file contains no usable URIs");
        }
        return uris;
    }

    uris.reserve(options.uniqueUris);
    for (std::size_t index = 0; index < options.uniqueUris; ++index) {
        std::ostringstream uri;
        uri << "ayon://bench/project/asset/" << std::setw(6) << std::setfill('0') << index
            << "?product=usd&version=" << (index % 7 + 1) << "&representation=usd";
        uris.push_back(uri.str());
    }
    return uris;
}

std::string WithSdfArgs(const std::string &uri, std::size_t index, bool enabled) {
    if (!enabled || index % 4 != 0) {
        return uri;
    }
    return uri + ":SDF_FORMAT_ARGS:format=usda;default=true";
}

std::vector<std::string> MakeWorkload(const Options &options, const std::vector<std::string> &uris) {
    if (uris.empty()) {
        throw std::runtime_error("Cannot create a workload from an empty URI corpus");
    }

    const std::size_t hotset = std::min(options.hotset, uris.size());
    std::vector<std::string> workload;
    workload.reserve(options.operations);
    std::mt19937 generator(options.seed);
    std::uniform_int_distribution<std::size_t> hotDistribution(0, hotset - 1);

    for (std::size_t index = 0; index < options.operations; ++index) {
        std::size_t uriIndex = index % uris.size();
        if (options.phase == "warm") {
            uriIndex = hotDistribution(generator);
        }
        else if (options.phase == "stream") {
            uriIndex = (index / 2) % uris.size();
        }
        else if (options.phase == "mixed") {
            if (index % 10 < 8) {
                uriIndex = hotDistribution(generator);
            }
            else {
                uriIndex = (index / 10 + hotset) % uris.size();
            }
        }
        workload.push_back(WithSdfArgs(uris[uriIndex], index, options.withSdfArgs));
    }
    return workload;
}

std::filesystem::path MakeEmptyPinningFile() {
    const auto suffix = std::chrono::duration_cast<std::chrono::nanoseconds>(
                            Clock::now().time_since_epoch())
                            .count();
    const auto path = std::filesystem::temp_directory_path()
        / ("ayon-resolver-perf-pinning-" + std::to_string(suffix) + ".json");
    std::ofstream output(path, std::ios::trunc);
    if (!output) {
        throw std::runtime_error("Unable to create benchmark pinning file: " + path.string());
    }
    // The production handler materializes its JSON object while iterating
    // entries. Keep one harmless entry so an empty benchmark pinning lookup
    // exercises the miss path instead of calling .at() on a null JSON value.
    output << R"({"ayon_resolver_pinning_data": {"ayon://bench/pinning-sentinel": "/tmp/sentinel.usd"}})";
    return path;
}

std::filesystem::path MakeMappingTargetFile() {
    const auto suffix = std::chrono::duration_cast<std::chrono::nanoseconds>(
                            Clock::now().time_since_epoch())
                            .count();
    const auto path = std::filesystem::temp_directory_path()
        / ("ayon-resolver-perf-target-" + std::to_string(suffix) + ".usd");
    std::ofstream output(path, std::ios::trunc);
    if (!output) {
        throw std::runtime_error("Unable to create benchmark mapping target: " + path.string());
    }
    output << "# standalone resolver performance benchmark target\n";
    return path;
}

struct ResolverThreadState {
    AyonUsdResolverContext context;
    ArResolverContext resolverContext;
    std::unique_ptr<ArResolverContextBinder> binder;

    ResolverThreadState(ArResolver *resolver, const AyonUsdResolverContext &source):
        context(source),
        resolverContext(context),
        binder(std::make_unique<ArResolverContextBinder>(resolver, resolverContext)) {}
};

template <typename ThreadSetup, typename Operation>
Metrics RunTimed(const std::string &scenario,
                 const std::string &phase,
                 const std::string &apiMode,
                 const Options &options,
                 ThreadSetup threadSetup,
                 Operation operation) {
    const std::size_t threadCount = std::min(options.threads, options.operations);
    std::vector<std::vector<double>> samples(threadCount);
    std::vector<std::size_t> resolved(threadCount, 0);
    std::vector<std::uint64_t> checksums(threadCount, 0);
    std::vector<std::thread> workers;
    workers.reserve(threadCount);

    const auto start = Clock::now();
    for (std::size_t threadIndex = 0; threadIndex < threadCount; ++threadIndex) {
        workers.emplace_back([&, threadIndex]() {
            auto threadState = threadSetup(threadIndex);
            auto &threadSamples = samples[threadIndex];
            threadSamples.reserve((options.operations + threadCount - 1) / threadCount);
            for (std::size_t operationIndex = threadIndex;
                 operationIndex < options.operations;
                 operationIndex += threadCount) {
                const auto operationStart = Clock::now();
                const OperationResult result = operation(operationIndex, threadIndex, *threadState);
                const auto operationEnd = Clock::now();
                const double elapsedUs
                    = std::chrono::duration<double, std::micro>(operationEnd - operationStart).count();
                threadSamples.push_back(elapsedUs);
                if (result.resolved) {
                    ++resolved[threadIndex];
                    checksums[threadIndex] ^= HashString(
                        std::to_string(operationIndex) + "\n" + result.value);
                }
            }
        });
    }
    for (auto &worker: workers) {
        worker.join();
    }
    const auto end = Clock::now();

    std::vector<double> combinedSamples;
    combinedSamples.reserve(options.operations);
    std::size_t resolvedCount = 0;
    std::uint64_t checksum = 0;
    for (std::size_t index = 0; index < threadCount; ++index) {
        combinedSamples.insert(combinedSamples.end(), samples[index].begin(), samples[index].end());
        resolvedCount += resolved[index];
        checksum ^= checksums[index];
    }
    const double wallMs = std::chrono::duration<double, std::milli>(end - start).count();
    return Summarize(scenario, phase, apiMode, options.operations, resolvedCount, checksum, wallMs,
                     std::move(combinedSamples));
}

Metrics RunResolverScenario(const Options &options, bool mappingScenario) {
    std::filesystem::path pinningFile;
    std::filesystem::path mappingTarget;
    if (mappingScenario) {
        pinningFile = MakeEmptyPinningFile();
        mappingTarget = MakeMappingTargetFile();
        SetEnvironment("AYON_USD_RESOLVER_ENABLE_PINNING", "true");
        SetEnvironment("AYON_USD_RESOLVER_PINNING_FILE", pinningFile.string());
        SetEnvironment("AYON_USD_RESOLVER_PINNING_ROOTS", "");
    }

    std::unique_ptr<AyonUsdResolver> ownedResolver;
    ownedResolver = std::make_unique<AyonUsdResolver>();
    AyonUsdResolver *ayonResolver = ownedResolver.get();
    ArResolver *resolver = ayonResolver;
    auto context = std::make_shared<AyonUsdResolverContext>();
    std::vector<std::string> workload;

    if (mappingScenario) {
        for (std::size_t mapping = 0; mapping < options.mappingCount; ++mapping) {
            const std::string source = "ayon://bench/mapping/" + std::to_string(mapping);
            context->AddMappingPair(source, mappingTarget.string());
            // The public connected-context accessor is const, but this resolver
            // owns the fallback context for the lifetime of the benchmark.
            const_cast<AyonUsdResolverContext *>(ayonResolver->GetConnectedContext())
                ->AddMappingPair(source, mappingTarget.string());
        }
        workload.reserve(options.operations);
        for (std::size_t index = 0; index < options.operations; ++index) {
            const std::size_t mappingIndex = index % options.mappingCount;
            const std::string source = "ayon://bench/mapping/" + std::to_string(mappingIndex);
            workload.push_back(source);
        }
    }
    else {
        Options workloadOptions = options;
        if (options.phase == "cold" && options.uriFile.empty()) {
            workloadOptions.uniqueUris = std::max(options.uniqueUris, options.operations);
        }
        workload = MakeWorkload(workloadOptions, ReadUris(workloadOptions));
        if (options.warmup > 0 && options.phase != "cold" && options.phase != "stream") {
            const std::size_t warmupCount = std::min(options.warmup, workload.size());
            ResolverThreadState warmupState(resolver, *context);
            (void)warmupState;
            for (std::size_t index = 0; index < warmupCount; ++index) {
                resolver->Resolve(workload[index]);
            }
        }
    }

    const auto threadSetup = [&](std::size_t) {
        return std::make_unique<ResolverThreadState>(resolver, *context);
    };
    const auto operation = [&](std::size_t index, std::size_t, ResolverThreadState &) {
        const std::string result = resolver->Resolve(workload[index]).GetPathString();
        const bool resolved = mappingScenario ? result == mappingTarget.string() : IsResolvedResult(result);
        return OperationResult{mappingScenario ? workload[index] : result, resolved};
    };

    Metrics metrics = RunTimed(mappingScenario ? "mapping" : "resolver",
                               mappingScenario ? "lookup" : options.phase,
                               "",
                               options,
                               threadSetup,
                               operation);
    if (!pinningFile.empty()) {
        std::error_code error;
        std::filesystem::remove(pinningFile, error);
    }
    if (!mappingTarget.empty()) {
        std::error_code error;
        std::filesystem::remove(mappingTarget, error);
    }
    return metrics;
}

template <typename Api>
auto ResolveBatch(Api &api, const std::vector<std::string> &uris, int)
    -> decltype(api.batchResolvePathSerial(uris)) {
    return api.batchResolvePathSerial(uris);
}

template <typename Api>
auto ResolveBatch(Api &api, const std::vector<std::string> &uris, long)
    -> decltype(api.batchResolvePath(std::declval<std::vector<std::string> &>())) {
    std::vector<std::string> mutableUris = uris;
    return api.batchResolvePath(mutableUris);
}

Metrics RunApiScenario(const Options &options) {
    Options workloadOptions = options;
    workloadOptions.withSdfArgs = false;
    const std::vector<std::string> uris = MakeWorkload(workloadOptions, ReadUris(workloadOptions));
    const std::string apiKey = EnvironmentValue("AYON_API_KEY");
    const std::string serverUrl = EnvironmentValue("AYON_SERVER_URL");
    const std::string project = EnvironmentValue("AYON_PROJECT_NAME");
    const std::string siteId = EnvironmentValue("AYON_SITE_ID");
    if (apiKey.empty() || serverUrl.empty() || project.empty()) {
        throw std::runtime_error(
            "API scenario requires AYON_API_KEY, AYON_SERVER_URL, and AYON_PROJECT_NAME; "
            "AYON_SITE_ID is optional");
    }

    AyonApi api(std::nullopt, apiKey, serverUrl, project, siteId);
    if (options.apiMode == "batch") {
        const auto start = Clock::now();
        const auto resolved = ResolveBatch(api, uris, 0);
        const auto end = Clock::now();
        std::size_t resolvedCount = 0;
        std::uint64_t checksum = 0;
        for (std::size_t index = 0; index < uris.size(); ++index) {
            const std::string &uri = uris[index];
            const auto hit = resolved.find(uri);
            if (hit != resolved.end() && IsResolvedResult(hit->second)) {
                ++resolvedCount;
                checksum ^= HashString(
                    std::to_string(index) + "\n" + uri + "\n" + hit->second);
            }
        }
        Metrics metrics = Summarize("api", "batch", options.apiMode, uris.size(), resolvedCount, checksum,
                                    std::chrono::duration<double, std::milli>(end - start).count(), {});
        return metrics;
    }

    std::vector<double> samples;
    samples.reserve(uris.size());
    std::size_t resolvedCount = 0;
    std::uint64_t checksum = 0;
    const auto start = Clock::now();
    for (std::size_t index = 0; index < uris.size(); ++index) {
        const std::string &uri = uris[index];
        const auto operationStart = Clock::now();
        const auto result = api.resolvePath(uri);
        const auto operationEnd = Clock::now();
        samples.push_back(std::chrono::duration<double, std::micro>(operationEnd - operationStart).count());
        if (IsResolvedResult(result.second)) {
            ++resolvedCount;
            checksum ^= HashString(
                std::to_string(index) + "\n" + result.first + "\n" + result.second);
        }
    }
    const auto end = Clock::now();
    return Summarize("api", "serial", options.apiMode, uris.size(), resolvedCount, checksum,
                     std::chrono::duration<double, std::milli>(end - start).count(), std::move(samples));
}

}  // namespace

int main(int argc, char **argv) {
    try {
        const Options options = ParseOptions(argc, argv);
        RegisterStandalonePlugin();
        Metrics metrics;
        if (options.scenario == "mapping") {
            metrics = RunResolverScenario(options, true);
        }
        else if (options.scenario == "resolver") {
            metrics = RunResolverScenario(options, false);
        }
        else {
            metrics = RunApiScenario(options);
        }
        std::cout << MetricsJson(metrics).dump() << '\n';
        return metrics.resolved == metrics.operations ? 0 : 2;
    }
    catch (const std::exception &error) {
        std::cerr << "ayon_resolver_perf: " << error.what() << '\n';
        return 1;
    }
}
