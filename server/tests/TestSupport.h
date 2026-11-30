#pragma once

#include <functional>
#include <initializer_list>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace test {

inline void Check(bool passed, const char* expression, const char* file, int line)
{
    if (!passed) {
        std::ostringstream message;
        message << file << ':' << line << ": " << expression;
        throw std::runtime_error(message.str());
    }
}

template<class Actual, class Expected>
void CheckEqual(const Actual& actual, const Expected& expected, const char* expression,
                const char* file, int line)
{
    if (actual != expected) {
        std::ostringstream message;
        message << file << ':' << line << ": " << expression
                << " (actual: " << actual << ", expected: " << expected << ')';
        throw std::runtime_error(message.str());
    }
}

struct Case {
    const char* name;
    std::function<void()> run;
};

inline int Run(std::initializer_list<Case> cases)
{
    int failed = 0;
    for (const auto& item : cases) {
        std::cout << item.name << std::endl;
        try {
            item.run();
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            ++failed;
        }
    }
    return failed == 0 ? 0 : 1;
}

} // namespace test

#define CHECK(condition) ::test::Check(static_cast<bool>(condition), #condition, __FILE__, __LINE__)
#define CHECK_EQ(actual, expected) \
    ::test::CheckEqual((actual), (expected), #actual " == " #expected, __FILE__, __LINE__)
