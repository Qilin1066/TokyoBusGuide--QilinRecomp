// The language a game starts in (player_language.hpp): the player's first one that the disc has.
#include "qilin/host/player_language.hpp"

#include <array>
#include <cstdio>
#include <string_view>

namespace {
int g_failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failures;
}
}  // namespace

int main() {
    using namespace std::string_view_literals;
    constexpr std::array codes{"ja"sv, "en"sv, "de"sv, "fr"sv, "es"sv, "it"sv};
    const auto all = [](unsigned) { return true; };
    const auto usa = [](unsigned code) { return code == 1 || code == 3; };
    const auto pick = [&](std::initializer_list<std::string_view> wanted, auto offered) {
        return qilin::host::language_wanted(std::span(wanted.begin(), wanted.size()), codes, offered);
    };
    check(pick({"de"sv, "en"sv}, all) == 2, "the first language the player reads");
    check(pick({"nl"sv, "fr"sv, "en"sv}, all) == 3, "one the game doesn't know is passed over");
    check(pick({"de"sv, "en"sv}, usa) == 1, "and one this disc hasn't");
    check(pick({"nl"sv, "de"sv}, usa) == -1, "none of them: the setting stays as it is");
    check(pick({}, all) == -1 && pick({""sv}, all) == -1, "and with no language told");
    check(g_failures == 0, "all");
    return g_failures != 0;
}
