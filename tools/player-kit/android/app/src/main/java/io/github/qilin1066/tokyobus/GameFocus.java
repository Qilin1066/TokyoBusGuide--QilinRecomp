package io.github.qilin1066.tokyobus;

// Whether the game has been told that it is in front. Another window can keep Android's focus while the player
// plays (a handheld's floating panel, a chat bubble, the other half of a split screen): the game stood still, or
// took no control, for as long. A touch or a press reaches a window only when it is meant for it, so one that
// arrives puts the game in front again. (From Mario Kart: Double Dash!!'s.)
final class GameFocus {
    private boolean told = true;

    void system(boolean has) { told = has; }

    // A touch or a press came: true if the game must be told that it is in front.
    boolean input() {
        if (told) return false;
        return told = true;
    }
}
