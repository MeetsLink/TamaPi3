#pragma once
#include "switcher_motion.h"

struct FigurePicker {
    static constexpr int Height = 240, Header = 38, Footer = 197, Pitch = 132, Side = 60;
    static constexpr int ActionLeft = 48, ActionRight = 192;
    SwitcherMotion strip;
    MenuCurve slide;
    bool open = false, down = false, edge = false, dirty = false, failed = false;
    bool pulling = false, tap = false;
    int startX = 0, startY = 0, startHeight = 0, choice = -1;
    int64_t poseStart = 0;
    int paintedPose = -1;

    void reset() { *this = {}; }
    int height(int64_t now) const {
        return std::clamp(int(std::lround(slide.value(now))), 0, Height);
    }
    bool hidden(int64_t now) const {
        return !pulling && !slide.moving(now) && slide.target == 0;
    }
    int focus() const { return strip.index(strip.focus); }
    int pose(int64_t now) const {
        return strip.drag || strip.position.moving(now) ? 0 : int((now-poseStart)/650000 % 2);
    }
    void confirm(int64_t now) {
        if (!strip.pending) strip.confirm(now);
        choice = focus();
    }
    void result(bool ok, int64_t now) {
        if (ok) slide.go(0, now, 170000);
        else {
            strip.pending = false;
            failed = dirty = true;
        }
    }
    void key(unsigned pressed, int64_t now) {
        if (!open || down || strip.pending || slide.moving(now) || hidden(now) || !pressed) return;
        if (pressed & 2u) confirm(now);
        else if (pressed & 5u) {
            strip.step(pressed & 1u ? -1 : 1, now);
            poseStart = now;
            failed = false;
            dirty = true;
        }
    }

    bool touch(bool pressed, int x, int y, int count, int selected, bool canOpen, int64_t now) {
        if (strip.pending) return true;
        bool began = pressed && !down, ended = !pressed && down;
        down = pressed;
        if (began) {
            startX = x; startY = y;
            startHeight = height(now);
            edge = !open && canOpen && y >= Height-24;
            tap = true;
            if (open && (slide.moving(now) || startHeight < Height)) pulling = true;
        }
        int dx = std::abs(x-startX), dy = startY-y;
        if (!open) {
            if (!pressed || !canOpen || (dx >= 10 && dx >= dy)) edge = false;
            if (!edge || !count || dy < 10) return false;
            open = dirty = pulling = true;
            edge = false;
            poseStart = now;
            strip.open(count, selected, false, now);
        }
        // Lock to the first drag axis. A vertical pull must never become a
        // tap on a card, including when the finger returns to its origin.
        if (pressed && !pulling && !strip.drag && std::abs(dy) >= 9 && std::abs(dy) > dx) {
            pulling = true;
            if (strip.down) {
                strip.moved = true;
                strip.touch(true, false, x, y, now, Pitch, Side);
                dirty = true;
            }
        }
        if (pulling) {
            if (pressed) slide.place(std::clamp(startHeight+dy, 0, Height));
            else {
                pulling = false;
                slide.settlePull(startHeight, Height, now);
            }
            return true;
        }
        if (startY < Header || startY >= Footer) {
            if (pressed && (dx>8 || std::abs(dy)>8)) tap = false;
            if (ended && tap && startY < Header && startX >= 192) slide.go(0, now, 170000);
            else if (ended && tap && startY >= Footer && startX >= ActionLeft && startX < ActionRight
                     && !strip.position.moving(now)) confirm(now);
            return true;
        }
        if (pressed || ended) {
            int old = focus();
            strip.touch(true, pressed, x, y, now, Pitch, Side);
            if (strip.pending) confirm(now);
            if (focus() != old) { failed = false; poseStart = now; }
            dirty |= strip.drag || ended;
        }
        return true;
    }
};
