#pragma once

#include <cmath>
#include <cstdio>
#include <string>

namespace testh {

inline int failures = 0;
inline int checks = 0;

inline void check(bool condition, const char* expression, const char* file, int line,
                  const std::string& detail = {}) {
    ++checks;
    if (!condition) {
        ++failures;
        std::fprintf(stderr, "FAIL %s:%d: %s%s%s\n", file, line, expression,
                     detail.empty() ? "" : " — ", detail.c_str());
    }
}

inline void checkNear(double actual, double expected, double tolerance, const char* expression,
                      const char* file, int line) {
    ++checks;
    if (!std::isfinite(actual) || std::abs(actual - expected) > tolerance) {
        ++failures;
        std::fprintf(stderr, "FAIL %s:%d: %s (actual %.9f expected %.9f tol %.9f)\n", file,
                     line, expression, actual, expected, tolerance);
    }
}

}  // namespace testh

#define CHECK(expr) ::testh::check((expr), #expr, __FILE__, __LINE__)
#define CHECK_NEAR(actual, expected, tol) \
    ::testh::checkNear((actual), (expected), (tol), #actual, __FILE__, __LINE__)
#define CHECK_EQ(actual, expected) \
    ::testh::check((actual) == (expected), #actual " == " #expected, __FILE__, __LINE__)
