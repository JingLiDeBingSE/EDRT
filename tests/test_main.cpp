#include "edrt_test.hpp"

#include <cmath>

namespace edrt::test {

namespace {

std::vector<Case>& cases() {
    static std::vector<Case> storage;
    return storage;
}

}  // namespace

std::vector<Case>& registry() { return cases(); }

int failures = 0;

Register::Register(const char* name, void (*fn)()) { cases().push_back({name, fn}); }

void check_eq_u64(const char* file, int line, uint64_t actual, uint64_t expected) {
    if (actual != expected) {
        ++failures;
        std::printf("FAIL %s:%d  expected 0x%016llx  got 0x%016llx\n", file, line,
                    static_cast<unsigned long long>(expected),
                    static_cast<unsigned long long>(actual));
    }
}

void check_eq_double(const char* file, int line, double actual, double expected, double tolerance) {
    if (!(std::fabs(actual - expected) <= tolerance)) {
        ++failures;
        std::printf("FAIL %s:%d  expected %.9g +/- %.3g  got %.9g\n", file, line, expected, tolerance, actual);
    }
}

void check_true(const char* file, int line, bool value) {
    if (!value) {
        ++failures;
        std::printf("FAIL %s:%d  expected true  got false\n", file, line);
    }
}

}  // namespace edrt::test

int main() {
    int failed_cases = 0;

    for (const auto& test_case : edrt::test::registry()) {
        const int before = edrt::test::failures;
        test_case.fn();
        const bool ok = edrt::test::failures == before;
        std::printf("%s %s\n", ok ? "PASS" : "FAIL", test_case.name);
        if (!ok) {
            ++failed_cases;
        }
    }

    std::printf("%d cases, %d failed checks\n",
                static_cast<int>(edrt::test::registry().size()), edrt::test::failures);
    return failed_cases == 0 ? 0 : 1;
}
