#include <chrono>
#include <cstddef>
#include <iostream>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
using MappingTable = std::unordered_map<std::string, std::string>;

constexpr std::size_t kMappingCount = 10000;
constexpr std::size_t kResolveCount = 5000;

MappingTable MakeMappings() {
    MappingTable mappings;
    mappings.reserve(kMappingCount);
    for (std::size_t index = 0; index < kMappingCount; ++index) {
        const std::string source = "ayon://project/asset/" + std::to_string(index);
        mappings.emplace(source, "/show/project/assets/" + std::to_string(index) + ".usd");
    }
    return mappings;
}

std::vector<std::string> MakeQueries(const MappingTable& mappings) {
    std::vector<std::string> queries;
    queries.reserve(kResolveCount);
    for (std::size_t index = 0; index < kResolveCount; ++index) {
        queries.push_back("ayon://project/asset/" + std::to_string(index % mappings.size()));
    }
    return queries;
}

template <typename Lookup>
double Measure(const std::vector<std::string>& queries, Lookup lookup, std::size_t& checksum) {
    const auto start = Clock::now();
    for (const std::string& query: queries) {
        checksum += lookup(query);
    }
    const auto elapsed = Clock::now() - start;
    return std::chrono::duration<double, std::milli>(elapsed).count();
}

}  // namespace

int main() {
    const MappingTable mappings = MakeMappings();
    const std::vector<std::string> queries = MakeQueries(mappings);

    std::size_t copiedChecksum = 0;
    const double copiedMilliseconds = Measure(
        queries,
        [&mappings](const std::string& query) {
            // Models the old GetMappingPairs() return value and lookup.
            const std::map<std::string, std::string> copiedMappings(
                mappings.begin(), mappings.end());
            return copiedMappings.find(query) != copiedMappings.end();
        },
        copiedChecksum);

    std::size_t directChecksum = 0;
    const double directMilliseconds = Measure(
        queries,
        [&mappings](const std::string& query) {
            // Models the resolver's new direct lookup into its owned table.
            return mappings.find(query) != mappings.end();
        },
        directChecksum);

    if (copiedChecksum != directChecksum) {
        std::cerr << "Lookup checksums differ\n";
        return 1;
    }

    std::cout << "mapping_count=" << mappings.size()
              << " resolve_count=" << queries.size()
              << " copied_ms=" << copiedMilliseconds
              << " direct_ms=" << directMilliseconds
              << " speedup=" << copiedMilliseconds / directMilliseconds << "x\n";
}
