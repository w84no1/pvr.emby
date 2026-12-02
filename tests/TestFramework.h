#pragma once

#include <functional>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace testfw {

struct TestCaseEntry {
  std::string name;
  std::function<void()> fn;
};

inline std::vector<TestCaseEntry>& Registry() {
  static std::vector<TestCaseEntry> entries;
  return entries;
}

struct Registrar {
  Registrar(const char* name, std::function<void()> fn) {
    Registry().push_back(TestCaseEntry{name, std::move(fn)});
  }
};

struct AssertionFailure : public std::runtime_error {
  using std::runtime_error::runtime_error;
};

template <typename T>
std::string FormatVal(const T& val) {
  std::ostringstream oss;
  if constexpr (std::is_enum_v<T>) {
    oss << static_cast<std::underlying_type_t<T>>(val);
  } else {
    oss << val;
  }
  return oss.str();
}

template <typename A, typename B>
void AssertEq(const A& actual,
              const B& expected,
              const char* actualExpr,
              const char* expectedExpr,
              const char* file,
              int line) {
  if (!(actual == expected)) {
    std::ostringstream oss;
    oss << file << ":" << line << ": REQUIRE_EQ(" << actualExpr << ", " << expectedExpr
        << ") failed: [" << FormatVal(actual) << "] != [" << FormatVal(expected) << "]";
    throw AssertionFailure(oss.str());
  }
}

inline void AssertTrue(bool cond, const char* expr, const char* file, int line) {
  if (!cond) {
    std::ostringstream oss;
    oss << file << ":" << line << ": REQUIRE(" << expr << ") failed";
    throw AssertionFailure(oss.str());
  }
}

inline int RunAllTests() {
  int passed = 0;
  int failed = 0;
  for (const auto& tc : Registry()) {
    try {
      tc.fn();
      std::cout << "[PASS] " << tc.name << "\n";
      ++passed;
    } catch (const std::exception& ex) {
      std::cerr << "[FAIL] " << tc.name << ": " << ex.what() << "\n";
      ++failed;
    }
  }
  std::cout << "\nSummary: " << passed << " passed, " << failed << " failed\n";
  return failed == 0 ? 0 : 1;
}

} // namespace testfw

#define TEST_CONCAT_INNER(a, b) a##b
#define TEST_CONCAT(a, b) TEST_CONCAT_INNER(a, b)

#define TEST_CASE(name)                                                      \
  static void TEST_CONCAT(TestFn_, __LINE__)();                              \
  static ::testfw::Registrar TEST_CONCAT(TestReg_, __LINE__)(                \
      name, TEST_CONCAT(TestFn_, __LINE__));                                 \
  static void TEST_CONCAT(TestFn_, __LINE__)()

#define REQUIRE(cond) ::testfw::AssertTrue(static_cast<bool>(cond), #cond, __FILE__, __LINE__)
#define REQUIRE_EQ(a, b) ::testfw::AssertEq((a), (b), #a, #b, __FILE__, __LINE__)
