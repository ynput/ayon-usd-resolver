#include "helpers/resolutionFunctions.h"

#include <array>
#include <iostream>
#include <string>
#include <string_view>

namespace {

struct TestCase {
        std::string_view input;
        std::string_view expected;
};

}   // namespace

int
main() {
    constexpr std::array testCases = {
        TestCase{"", ""},
        TestCase{"ayon+entity://asset", "ayon+entity://asset"},
        TestCase{"ayon+entity://asset:SDF_FORMAT_ARGS", "ayon+entity://asset"},
        TestCase{"ayon+entity://asset:SDF_FORMAT_ARGS:format=usda", "ayon+entity://asset"},
        TestCase{"ayon+entity://asset:sdf_format_args:format=usda", "ayon+entity://asset:sdf_format_args:format=usda"},
        TestCase{"ayon+entity://asset:SDF_FORMAT_ARGS:first:SDF_FORMAT_ARGS:second", "ayon+entity://asset"},
        TestCase{"ayon+entity://asset:SDF_FORMAT_ARGS:format=usda\nremaining", "ayon+entity://asset"},
    };

    for (const auto &testCase: testCases) {
        std::string uri(testCase.input);
        RemoveSdfFormatArgs(uri);
        if (uri != testCase.expected) {
            std::cerr << "RemoveSdfFormatArgs failed for input: " << testCase.input << '\n'
                      << "Expected: " << testCase.expected << '\n'
                      << "Actual: " << uri << '\n';
            return 1;
        }
    }

    return 0;
}
