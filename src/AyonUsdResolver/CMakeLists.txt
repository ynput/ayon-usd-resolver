set(CORE_LIB_TARGET AyonUsdResolver)
set(PYTHON_MOD_TARGET AyonUsdResolver_python)

if(WIN32)
    set(AR_ARCH_LIB_SUFFIX "dll")
else()
    set(AR_ARCH_LIB_SUFFIX "so")
endif()

include(AyonResolverDeps)

set(RESOLVER_SRCS
    resolver.cpp
    resolverContext.cpp
    Wrappers_Tokens/resolverTokens.cpp
    helpers/resolutionFunctions.cpp
    cache/assetIdentifierDef.cpp
    cache/resolverContextCache.cpp
    helpers/ayonApiGet.cpp
)

add_library(${CORE_LIB_TARGET} SHARED ${RESOLVER_SRCS})
target_link_libraries(${CORE_LIB_TARGET} PRIVATE AyonResolver::DccDeps)
target_include_directories(${CORE_LIB_TARGET} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
set_target_properties(${CORE_LIB_TARGET} PROPERTIES PREFIX "" OUTPUT_NAME "ayonUsdResolver")

if(UNIX)
    target_link_options(${CORE_LIB_TARGET} PRIVATE "LINKER:--no-undefined")
    # Prevent our statically-linked OpenSSL 3 symbols from being exported into
    # the global dynamic symbol table. Without this, a host process (e.g.
    # Houdini) that has already loaded its own, incompatible OpenSSL version
    # (e.g. 1.1) will interpose on these symbol names, silently redirecting
    # our SSL calls to the wrong OpenSSL implementation and corrupting
    # certificate verification.
    target_link_options(${CORE_LIB_TARGET} PRIVATE "LINKER:--exclude-libs,libssl.a")
    target_link_options(${CORE_LIB_TARGET} PRIVATE "LINKER:--exclude-libs,libcrypto.a")
endif()

if(WIN32)
    target_compile_definitions(${CORE_LIB_TARGET} PRIVATE AR_AYONUSDRESOLVER_EXPORTS)
endif()

if(MSVC)
    target_compile_options(${CORE_LIB_TARGET} PRIVATE /Zc:inline-)
    target_link_options(${CORE_LIB_TARGET} PRIVATE /OPT:NOREF)
endif()

if(AYON_USD_RESOLVER_BUILD_TESTS)
    add_executable(AyonUsdResolverCacheTests "${CMAKE_SOURCE_DIR}/tests/resolverContextCacheTest.cpp")
    target_include_directories(AyonUsdResolverCacheTests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${USD_INCLUDE_DIR}"
        "${CMAKE_SOURCE_DIR}/ext/ayon-cpp-api/src/AyonCppApi"
        "${CMAKE_SOURCE_DIR}/ext/ayon-cpp-api/ext/ayon-cpp-dev-tools/src"
        "${CMAKE_SOURCE_DIR}/ext/ayon-cpp-api/ext/ayon-cpp-dev-tools/src/lib"
        "${CMAKE_SOURCE_DIR}/ext/ayon-cpp-api/ext/cpp-httplib"
        "${CMAKE_SOURCE_DIR}/ext/ayon-cpp-api/ext/json/include"
        "${CMAKE_SOURCE_DIR}/ext/ayon-cpp-api/ext/spdlog/include"
    )
    target_link_libraries(AyonUsdResolverCacheTests PRIVATE
        ${CORE_LIB_TARGET}
        AyonResolver::DccDeps
        Threads::Threads
    )
    add_test(NAME AyonUsdResolverCacheTests COMMAND AyonUsdResolverCacheTests)
endif()

if(AYON_USD_RESOLVER_BUILD_BENCHMARKS)
    add_executable(AyonUsdResolverCacheDesignBenchmark "${CMAKE_SOURCE_DIR}/tests/cache_design_benchmark.cpp")
    target_compile_features(AyonUsdResolverCacheDesignBenchmark PRIVATE cxx_std_17)
    if(UNIX)
        target_link_libraries(AyonUsdResolverCacheDesignBenchmark PRIVATE pthread)
    endif()
endif()

add_library(${PYTHON_MOD_TARGET} MODULE
    Wrappers_Tokens/wrapResolverContext.cpp
    Wrappers_Tokens/wrapResolver.cpp
    Wrappers_Tokens/wrapResolverTokens.cpp
    pluginData/moduleDeps.cpp
    pluginData/module.cpp
)

target_link_libraries(${PYTHON_MOD_TARGET}
    PUBLIC
        ${CORE_LIB_TARGET}
        AyonResolver::DccDeps
        AyonResolver::PythonDeps
)
target_include_directories(${PYTHON_MOD_TARGET} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(${PYTHON_MOD_TARGET} PRIVATE AR_AYONUSDRESOLVER_EXPORTS)

if(UNIX)
    target_link_options(${PYTHON_MOD_TARGET} PRIVATE "LINKER:--no-undefined")
endif()

if(MSVC)
    target_compile_options(${PYTHON_MOD_TARGET} PRIVATE /Zc:inline-)
    target_link_options(${PYTHON_MOD_TARGET} PRIVATE /OPT:NOREF)
endif()

set(PLUGIN_BASE_DIR "ayonUsdResolver")
set(AR_AYONUSDRESOLVER_USD_CXX_CLASS_NAME "AyonUsdResolver")
set(AR_AYONUSDRESOLVER_USD_PLUGIN_NAME "ayonUsdResolver")
set(AR_AYONUSDRESOLVER_USD_PYTHON_MODULE_FULLNAME "usdAssetResolver.AyonUsdResolver")
set(AR_AYONUSDRESOLVER_TARGET_LIB "ayonUsdResolver")

set(AYON_USD_MODULE_DEFINITIONS
    MFB_ALT_PACKAGE_NAME=AyonUsdResolver
    MFB_PACKAGE_NAME=ayonUsdResolver
    MFB_PACKAGE_MODULE=usdAssetResolver.AyonUsdResolver
    AR_AYONUSDRESOLVER_USD_PYTHON_MODULE_FULLNAME=usdAssetResolver.AyonUsdResolver
)

target_compile_definitions(${PYTHON_MOD_TARGET} PRIVATE ${AYON_USD_MODULE_DEFINITIONS})

if(WIN32)
    set_target_properties(${PYTHON_MOD_TARGET} PROPERTIES
        PREFIX "" SUFFIX ".pyd" OUTPUT_NAME "_ayonUsdResolver")
else()
    set_target_properties(${PYTHON_MOD_TARGET} PROPERTIES
        PREFIX "" SUFFIX ".so" OUTPUT_NAME "_ayonUsdResolver")
endif()

configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/plugInfo.json.in
    ${CMAKE_BINARY_DIR}/plugInfo.json
    @ONLY
)

install(FILES ${CMAKE_BINARY_DIR}/plugInfo.json
    DESTINATION ${PLUGIN_BASE_DIR}/resources)
install(TARGETS ${CORE_LIB_TARGET}
    DESTINATION ${PLUGIN_BASE_DIR}/lib)
install(TARGETS ${PYTHON_MOD_TARGET}
    DESTINATION ${PLUGIN_BASE_DIR}/lib/python/usdAssetResolver/AyonUsdResolver)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/__init__.py")
    install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/__init__.py
        DESTINATION ${PLUGIN_BASE_DIR}/lib/python/usdAssetResolver/AyonUsdResolver)
endif()

if(WIN32)
    message(STATUS "[AYON] Configuring install for OpenSSL DLLs from: ${OPENSSL_ROOT_DIR}")

    if(EXISTS "${OPENSSL_ROOT_DIR}/libcrypto-3-x64.dll")
        install(FILES
            "${OPENSSL_ROOT_DIR}/libcrypto-3-x64.dll"
            "${OPENSSL_ROOT_DIR}/libssl-3-x64.dll"
            DESTINATION ${PLUGIN_BASE_DIR}/lib
        )
    elseif(EXISTS "${OPENSSL_ROOT_DIR}/bin/libcrypto-3-x64.dll")
        install(FILES
            "${OPENSSL_ROOT_DIR}/bin/libcrypto-3-x64.dll"
            "${OPENSSL_ROOT_DIR}/bin/libssl-3-x64.dll"
            DESTINATION ${PLUGIN_BASE_DIR}/lib
        )
    else()
        message(WARNING
            "[AYON] Could not find OpenSSL DLLs in ${OPENSSL_ROOT_DIR} to install. "
            "The plugin might fail to load.")
    endif()
endif()
