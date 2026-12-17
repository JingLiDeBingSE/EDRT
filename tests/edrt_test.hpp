#pragma once
#include <cstdint>
#include <cstdio>
#include <vector>

namespace edrt::test {

struct Case {
    const char* name;
    void (*fn)();
};

std::vector<Case>& registry();

struct Register {
    Register(const char* name, void (*fn)());
};

extern int failures;

void check_eq_u64(const char* file, int line, uint64_t actual, uint64_t expected);
void check_eq_double(const char* file, int line, double actual, double expected, double tolerance);
void check_true(const char* file, int line, bool value);

}  // namespace edrt::test

#define EDRT_TEST(name)                                                     \
    static void edrt_test_##name();                                         \
    static ::edrt::test::Register edrt_reg_##name(#name, &edrt_test_##name); \
    static void edrt_test_##name()

#define EDRT_CHECK_EQ(actual, expected) \
    ::edrt::test::check_eq_u64(__FILE__, __LINE__, (uint64_t)(actual), (uint64_t)(expected))

#define EDRT_CHECK_NEAR(actual, expected, tolerance) \
    ::edrt::test::check_eq_double(__FILE__, __LINE__, (double)(actual), (double)(expected), (double)(tolerance))

#define EDRT_CHECK_TRUE(value) ::edrt::test::check_true(__FILE__, __LINE__, (value))
