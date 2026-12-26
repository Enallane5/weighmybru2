#pragma once
// Tests that exercise firmware pieces directly rather than through the simulated hardware.
#include <functional>
#include <map>
#include <string>

struct Result {
    bool pass = true;
    std::string notes;
    std::map<std::string, double> m;
    void check(bool ok, const std::string& what) { if (!ok) { pass = false; notes += what + "; "; } }
};

using Test = std::function<void(Result&)>;
std::map<std::string, Test>& benchTests();

struct BenchTest {
    BenchTest(const char* name, Test t) { benchTests()[name] = t; }
};
