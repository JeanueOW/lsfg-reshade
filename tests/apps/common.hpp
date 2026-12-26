#pragma once
#include <windows.h>
#include <wrl/client.h>
#include <cmath>
#include <bit>
#include <format>
#include <stdexcept>
#include <string>
#include <string_view>
#include "scene.hpp"

namespace lsfg {
using Microsoft::WRL::ComPtr;
inline void require(bool condition, const char* why) {
    if (!condition)
        throw std::runtime_error(why);
}
inline void check(HRESULT hr, const char* where) {
    if (FAILED(hr))
        throw std::runtime_error(std::format("{} failed: 0x{:08x}", where, static_cast<unsigned>(hr)));
}
#define CHECK(expr) ::lsfg::check((expr), #expr)
inline int64_t qpc() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return now.QuadPart;
}
inline const int64_t frequency = [] {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return f.QuadPart;
}();
inline double number(const wchar_t* s, double low, double high) {
    wchar_t* end;
    double value = wcstod(s, &end);
    require(end != s && !*end && value >= low && value <= high, "Invalid numeric argument");
    return value;
}
inline int integer(const wchar_t* s, int low, int high) {
    double value = number(s, low, high);
    require(value == floor(value), "Expected an integer");
    return static_cast<int>(value);
}
struct Handle {
    HANDLE value = nullptr;
    ~Handle() {
        if (value)
            CloseHandle(value);
    }
    Handle() = default;
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};
} // namespace lsfg
