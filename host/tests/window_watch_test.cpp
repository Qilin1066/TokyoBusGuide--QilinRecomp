// window_watch.hpp (something refused, asked for again for a while; the log's word on pictures that don't
// arrive) and card_choice.hpp (graphics cards of one name told apart).
#include "qilin/host/card_choice.hpp"
#include "qilin/host/window_watch.hpp"

#include <cstdio>

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) ++failures;
}
}  // namespace

int main() {
    using namespace qilin::host;
    using namespace std::chrono_literals;
    const auto t0 = std::chrono::steady_clock::now();
    {
        FailingFor f;
        check(f.failed(t0) == 0s, "the first refusal: no time yet");
        check(f.failed(t0 + 1s) == 1s && f.failed(t0 + 2500ms) == 2500ms, "refused again and again: the time since the first");
        check(f.failed(t0 + 60s) == 0s, "a break (minimised, asleep) starts the time anew");
        f.failed(t0 + 61s);
        f.worked();
        check(f.failed(t0 + 62s) == 0s, "and so does one that worked");
    }
    {
        ShowWatch w;
        check(w.missed(t0, "a").empty() && w.missed(t0 + 2s, "a").empty(), "a short gap says nothing");
        check(w.shown(t0 + 2500ms).empty(), "nor its end");
        w.missed(t0 + 10s, "why");
        check(w.missed(t0 + 13s, "why") == "no picture has reached the window for 3 s: why", "three seconds are said, with why");
        check(w.missed(t0 + 14s, "why").empty(), "once");
        check(w.shown(t0 + 15s) == "pictures reach the window again, after 5.0 s", "and the end");
        w.idle();
        check(!w.remake(t0 + 60s), "nothing missing: the images aren't made again");
        w.missed(t0 + 100s, "b");
        check(!w.remake(t0 + 101s) && w.remake(t0 + 102s) && !w.remake(t0 + 105s) && w.remake(t0 + 106s), "made again after 2 s, then 4 s");
    }
    {
        const auto card = [](const char* name, uint8_t id) {
            Card c;
            c.name = name, c.id[0] = id;
            return c;
        };
        std::vector<Card> cards{card("X", 1), card("Y", 2), card("X", 3), card("X", 1), card("X", 4)};
        label_cards(cards);
        check(cards[0].label == "X" && cards[1].label == "Y", "a card is chosen by its name");
        check(cards[2].label == "X (2)" && cards[4].label == "X (3)", "others of that name are numbered");
        check(cards[3].label == "X", "one listed twice is one card");
    }
    return failures ? 1 : 0;
}
