#include "test.h"

std::vector<TestCase>& tests() { static std::vector<TestCase> t; return t; }
int g_failures = 0;

int main() {
    int failed = 0;
    for (auto& t : tests()) {
        int before = g_failures;
        try { t.fn(); } catch (const std::exception& e) { std::printf("  FAIL %s threw: %s\n", t.name, e.what()); g_failures++; }
        std::printf("test %s ... %s\n", t.name, g_failures == before ? "ok" : "FAILED");
        if (g_failures != before) failed++;
    }
    std::printf("test result: %s. %zu passed; %d failed\n", failed ? "FAILED" : "ok", tests().size() - failed, failed);
    return failed ? 1 : 0;
}
