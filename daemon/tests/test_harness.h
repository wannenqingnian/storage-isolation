// SPDX-License-Identifier: Apache-2.0
//
// Minimal test harness.
//
// The daemon must build in restricted environments, so the unit tests do not
// depend on an external test framework. A test file exposes a function that
// returns the number of failed checks; the runner in main.cpp sums them up.
#ifndef YG_TESTS_TEST_HARNESS_H
#define YG_TESTS_TEST_HARNESS_H

#include <cstdio>
#include <cstdlib>
#include <string>

namespace yg {
namespace tests {

// Number of failed checks accumulated by the current test binary.
inline int& failure_count() {
    static int failures = 0;
    return failures;
}

// Number of executed checks.
inline int& check_count() {
    static int checks = 0;
    return checks;
}

inline void ReportCheck(bool ok, const char* expression, const char* file, int line) {
    ++check_count();
    if (!ok) {
        ++failure_count();
        std::fprintf(stderr, "FAIL %s:%d: %s\n", file, line, expression);
    }
}

inline void ReportCheckEq(const std::string& actual, const std::string& expected,
                           const char* expression, const char* file, int line) {
    ++check_count();
    if (actual != expected) {
        ++failure_count();
        std::fprintf(stderr, "FAIL %s:%d: %s\n  actual:   %s\n  expected: %s\n", file,
                     line, expression, actual.c_str(), expected.c_str());
    }
}

}  // namespace tests
}  // namespace yg

#define EXPECT_TRUE(expr) ::yg::tests::ReportCheck((expr), #expr, __FILE__, __LINE__)
#define EXPECT_FALSE(expr) ::yg::tests::ReportCheck(!(expr), "!" #expr, __FILE__, __LINE__)
#define EXPECT_EQ(actual, expected) \
    ::yg::tests::ReportCheck((actual) == (expected), #actual " == " #expected, __FILE__, __LINE__)
#define EXPECT_EQ_STR(actual, expected)                                           \
    ::yg::tests::ReportCheckEq((actual), (expected), #actual " == " #expected, __FILE__, \
                               __LINE__)

#endif  // YG_TESTS_TEST_HARNESS_H
