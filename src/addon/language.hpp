#pragma once
#include <string>
#include <string_view>
namespace lsfg {
// Everything the user reads exists in English and in Simplified Chinese.
struct Language {
    bool zh;
    const char* operator()(const char* cn, const char* en) const { return zh ? cn : en; }
    // Translates the reason of a status. The log always has it in English.
    std::string status(std::string_view reason) const;
};
// The language of ReShade's own interface, since its font only has the characters for that
// one: what was chosen in its settings, otherwise what Windows prefers. While ReShade draws,
// its choice is also set on the thread, so the name is only needed elsewhere.
Language language(std::string_view chosen = {}) noexcept;
} // namespace lsfg
