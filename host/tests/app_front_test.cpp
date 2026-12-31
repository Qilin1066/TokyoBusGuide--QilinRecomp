// The app leaving the front and coming back (app_front.hpp), in every order the system's words can come in.
// (The iPad's picture stood still for the rest of a run once the game had been left: the word that it was in
// front again never arrived where it was waited for.)
#include "qilin/host/app_front.hpp"

#include <cstdio>
#include <initializer_list>

namespace {
using qilin::host::AppFront;
using Word = AppFront::Word;
using Turn = AppFront::Turn;

int g_failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failures;
}

struct Told {
    int left = 0, back = 0;
    bool away = false, returned = false;
};
Told run(std::initializer_list<Word> words) {
    AppFront app;
    Told t;
    for (const Word w : words) {
        const Turn turn = app.said(w);
        t.left += turn == Turn::left, t.back += turn == Turn::back;
    }
    t.away = app.away(), t.returned = app.take_return();
    return t;
}
bool back_once(const Told& t) { return t.left == 1 && t.back == 1 && !t.away && t.returned; }
}  // namespace

int main() {
    constexpr Word kWords[] = {Word::will_leave, Word::has_left, Word::will_come_back, Word::in_front, Word::ending};
    check(back_once(run({Word::will_leave, Word::has_left, Word::will_come_back, Word::in_front})), "the home screen and back");
    check(back_once(run({Word::will_leave, Word::in_front})), "Control Centre or a call over the game, and back");
    {
        // Away and back within one picture: no word of it, but another window (Android).
        const int first = 0, second = 0;
        qilin::host::SurfaceWindow on;
        on.made_on(&first);
        check(!on.another(&first) && !on.another(nullptr), "the same window, or none just now: the surface stays");
        check(on.another(&second), "another window without a word from the system: another surface");
        on.made_on(&second);
        check(!on.another(&second), "made on it: once");
    }
    check(back_once(run({Word::will_leave, Word::will_leave, Word::has_left, Word::has_left, Word::will_come_back, Word::in_front, Word::in_front})),
          "every word twice: told once each way");
    check(back_once(run({Word::has_left, Word::in_front})), "leaving known only once it has happened");
    {
        const Told t = run({Word::will_leave, Word::has_left, Word::will_come_back});
        check(t.away && t.left == 1 && !t.back && !t.returned, "coming back, but not in front yet: nothing is drawn");
    }
    {
        const Told t = run({Word::in_front, Word::will_come_back});
        check(!t.away && !t.left && !t.back && !t.returned, "in front all along: nothing changes");
    }
    {
        const Told t = run({Word::ending});
        check(t.away && t.left == 1, "ended by the system without leaving first: told as leaving");
    }
    {
        AppFront app;
        (void)app.said(Word::will_leave), (void)app.said(Word::in_front);
        (void)app.said(Word::will_leave);
        check(app.away(), "left again before a picture was drawn");
        (void)app.said(Word::in_front);
        check(app.take_return() && !app.take_return(), "however often it came back, the window's images are made again once");
    }
    // Every order of up to five words: away exactly when the last word of leaving has no "in front" after it, and
    // the leavings and returns told in turn. So no order leaves the picture standing still once the app is in front.
    bool right = true;
    for (unsigned length = 1, count = 5; length <= 5; ++length, count *= 5) {
        for (unsigned n = 0; n < count; ++n) {
            AppFront app;
            bool away = false, came_back = false;
            for (unsigned k = 0, rest = n; k < length; ++k, rest /= 5) {
                const Word w = kWords[rest % 5];
                const bool was = away;
                if (w == Word::in_front) away = false;
                else if (w != Word::will_come_back) away = true;
                came_back |= was && !away;
                right &= app.said(w) == (was == away ? Turn::none : away ? Turn::left : Turn::back) && app.away() == away;
            }
            right &= app.take_return() == came_back;
            (void)app.said(Word::in_front);
            right &= !app.away();
        }
    }
    check(right, "every order of up to five words ends as its last one says");
    std::printf("app_front_test: %s\n", g_failures ? "FAILED" : "passed");
    return g_failures ? 1 : 0;
}
