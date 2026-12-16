add_executable(ayon_resolver_perf
    ayon_resolver_perf.cpp
)

target_link_libraries(ayon_resolver_perf
    PRIVATE
        AyonUsdResolver
        AyonResolver::DccDeps
)

target_include_directories(ayon_resolver_perf
    PRIVATE
        "${CMAKE_SOURCE_DIR}/src/AyonUsdResolver"
)

# The standalone runner constructs AyonUsdResolver directly, but USD still
# resolves its primary resolver through the plugin registry when the resolver
# accesses its thread-local context. Generate a build-tree plugin record so
# the runner does not depend on a DCC's plugin environment.
set(_ayon_resolver_perf_plugin_info [=[{
  "Plugins": [
    {
      "Info": {
        "Types": {
          "AyonUsdResolver": {
            "bases": ["ArResolver"],
            "implementsContexts": true
          }
        }
      },
      "LibraryPath": "$<TARGET_FILE:AyonUsdResolver>",
      "Name": "ayonUsdResolver",
      "Root": ".",
      "Type": "library"
    }
  ]
}
]=])
file(GENERATE
    OUTPUT "${CMAKE_BINARY_DIR}/ayonUsdResolverPerfPlugin/$<CONFIG>/plugInfo.json"
    CONTENT "${_ayon_resolver_perf_plugin_info}"
)

target_compile_definitions(ayon_resolver_perf
    PRIVATE
        AYON_RESOLVER_PERF_PLUGIN_PATH="${CMAKE_BINARY_DIR}/ayonUsdResolverPerfPlugin/$<CONFIG>"
        AYON_RESOLVER_PERF_USD_ROOT="${USD_ROOT}"
)

set_target_properties(ayon_resolver_perf PROPERTIES
    BUILD_RPATH "$<TARGET_FILE_DIR:AyonUsdResolver>"
)
