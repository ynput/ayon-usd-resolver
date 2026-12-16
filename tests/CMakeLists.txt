add_executable(
    RemoveSdfFormatArgsTest
    RemoveSdfFormatArgs.cpp
    "${CMAKE_SOURCE_DIR}/src/AyonUsdResolver/helpers/resolutionFunctions.cpp"
    "${CMAKE_SOURCE_DIR}/src/AyonUsdResolver/codes/debugCodes.cpp"
)

target_include_directories(RemoveSdfFormatArgsTest
    PRIVATE
        "${CMAKE_SOURCE_DIR}/src/AyonUsdResolver"
        "${USD_INCLUDE_DIR}"
)
target_link_libraries(RemoveSdfFormatArgsTest PRIVATE AyonResolver::DccDeps)

add_test(NAME RemoveSdfFormatArgs COMMAND RemoveSdfFormatArgsTest)

set_target_properties(RemoveSdfFormatArgsTest PROPERTIES BUILD_RPATH "${USD_LIB_DIR}")

if(WIN32)
    set(_usdRuntimePath
        "${USD_LIB_DIR};${USD_ROOT}/lib/usd;${USD_ROOT}/bin;$ENV{PATH}"
    )
    string(REPLACE ";" "\\;" _escapedUsdRuntimePath "${_usdRuntimePath}")
    set_tests_properties(RemoveSdfFormatArgs
        PROPERTIES ENVIRONMENT "PATH=${_escapedUsdRuntimePath}"
    )
endif()
