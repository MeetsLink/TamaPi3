#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

// Cubic Hermite segments start with the position and velocity on screen at
// retarget time. A reversal can decelerate before moving the other way.
struct MenuCurve {
    float start = 0, target = 0, velocity = 0;
    int64_t at = 0;
    int duration = 0;
    bool moving(int64_t t) const { return duration && t < at + duration; }
    float value(int64_t t) const {
        if (!moving(t)) return target;
        float u = float(std::max<int64_t>(0,t-at)) / duration, v = 1 - u;
        return start + (target - start) * u * u * (3 - 2*u) + velocity * duration * u * v * v;
    }
    float speed(int64_t t) const {
        if (!moving(t)) return 0;
        float u = float(std::max<int64_t>(0,t-at)) / duration;
        return (target - start) * 6*u*(1-u) / duration + velocity*(1-u)*(1-3*u);
    }
    void place(float x) { start = target = x; velocity = 0; duration = 0; }
    void go(float x, int64_t t, int us) {
        if (target == x && moving(t)) return;
        float v = speed(t), p = value(t);
        start = p; target = x; at = t; velocity = v; duration = p == x && v == 0 ? 0 : us;
    }
    // Both edge panels track revealed pixels, regardless of which edge they use.
    void settlePull(int initial, int full, int64_t t) {
        int h = int(std::lround(value(t))), delta = h - initial;
        bool expand = std::abs(delta) >= 28 ? delta > 0 : h >= full/2;
        go(expand ? full : 0, t, 170000);
    }
};

struct SwitcherMotion {
    static constexpr int Pitch = 160;
    MenuCurve position, gallery;
    int count = 0, focus = 0;
    unsigned ticket = 0;
    bool pending = false, claimed = false, expanding = false, drag = false;
    bool down = false, consumed = false, moved = false, ignoreUntilUp = false;
    int pressX = 0, pressY = 0;
    float anchor = 0;
    int64_t pressed = 0;
    // Hold the closed paper after the ribbons clear if loading is still busy.
    static constexpr int RibbonFrames=48, GiftFrames=120, GiftFps=60;
    static constexpr int RibbonUs=RibbonFrames*1000000/GiftFps;
    static constexpr int PaperUs=(GiftFrames-RibbonFrames)*1000000/GiftFps;
    int64_t giftAt=-1, peelAt=-1;
    void wrap(int64_t now) {
        if (!pending || expanding) return;
        giftAt=position.moving(now) ? position.at+position.duration : now;
        peelAt=-1;
    }
    int giftFrame(int64_t now) const {
        if (!pending || giftAt<0 || expanding) return -1;
        int64_t elapsed=std::clamp<int64_t>(now-giftAt,0,RibbonUs);
        if (peelAt>=0) elapsed+=std::clamp<int64_t>(now-peelAt,0,PaperUs);
        return std::min(GiftFrames-1,int(elapsed*GiftFps/1000000));
    }
    void advance(int64_t now) {
        if (pending && !expanding && peelAt>=0 && now>=peelAt+PaperUs) {
            expanding=true;
            gallery.go(0,now,275000);
        }
    }

    int index(int item) const { return count ? (item % count + count) % count : -1; }
    void cancel(int64_t t) {
        giftAt=peelAt=-1;
        ++ticket; pending = claimed = expanding = false;
        gallery.go(1, t, 260000);
    }
    void open(int number, int chosen, bool fromGame, int64_t t) {
        count = number; focus = chosen; position.place(chosen);
        gallery.place(fromGame ? 0 : 1); cancel(t);
        drag = false; consumed = down; anchor = chosen;
    }
    void step(int delta, int64_t t) {
        if (!count || pending) return;
        cancel(t); drag = false; consumed = down;
        if (count > 1) focus += delta;
        position.go(focus, t, 255000);
    }
    void confirm(int64_t t) {
        if (!count || pending) return;
        giftAt=peelAt=-1;
        drag=false;
        ignoreUntilUp=down;
        ++ticket; pending = true; claimed = expanding = false;
        position.go(focus, t, 190000);
    }
    void ready(unsigned id, bool ok, int64_t t) {
        if (!pending || id != ticket) return;
        if (!ok) { cancel(t); return; }
        if (giftAt>=0) {
            peelAt=std::max(t,giftAt+RibbonUs);
            return;
        }
        expanding = true; gallery.go(0, t, 275000);
    }
    // Called in gameplay too, so the finger that opens the menu can continue
    // into a drag. Releasing the long press alone never confirms a selection.
    bool touch(bool menu, bool contact, int x, int y, int64_t t, int pitch=Pitch, int side=43) {
        if ((menu && pending) || ignoreUntilUp) {
            down=consumed=ignoreUntilUp=contact;
            drag=moved=false;
            return false;
        }
        if (contact && !down) {
            down = true; consumed = moved = drag = false;
            pressX = x; pressY = y; pressed = t; anchor = position.value(t);
            if (menu && position.moving(t)) { position.place(anchor); moved = true; }
        }
        if (contact) {
            int dx = x - pressX, dy = y - pressY;
            if (std::abs(dx) > 8 || std::abs(dy) > 8) moved = true;
            if (!menu && !consumed && !moved && t - pressed >= 520000) {
                consumed = true; return true;
            }
            if (menu && count > 1 && (drag || (std::abs(dx) > 8 && std::abs(dx) > std::abs(dy)))) {
                if (!drag) { cancel(t); drag = true; }
                position.place(anchor - float(dx) / pitch);
                focus = int(std::lround(position.target));
            }
        } else if (down) {
            down = false;
            if (menu && drag) {
                float distance = position.target - anchor;
                if (std::abs(distance) > .19f && t - pressed < 310000)
                    focus = int(std::lround(anchor)) + (distance > 0 ? 1 : -1);
                position.go(focus, t, 200000);
            } else if (menu && !consumed && !moved && pressY >= 16 && pressY <= 213) {
                if (pressX < side) step(-1, t);
                else if (pressX >= 240-side) step(1, t);
                else confirm(t);
            }
            if (menu && !drag && !pending) position.go(focus,t,200000);
            drag = false;
        }
        return false;
    }
};
