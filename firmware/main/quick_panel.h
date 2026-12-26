#pragma once
#include "switcher_motion.h"
#include "tamago_lcd.h"

struct MenuIdle {
    static constexpr int64_t Timeout = 60000000;
    int64_t last = 0;
    bool asleep = false, waking = false, manual = false, waitRelease = false;

    void reset(int64_t now) { last = now; asleep = waking = manual = waitRelease = false; }
    void turnOff(bool held) { asleep = manual = true; waitRelease = held; }
    // Consume the entire wake gesture, including its release.
    bool update(bool eligible, bool input, int64_t now) {
        if (!eligible) last = now;
        if (waitRelease) { waitRelease = input; return true; }
        if (asleep && input) { asleep = manual = false; waking = true; }
        if (input) last = now;
        if (waking) { waking = input; return true; }
        if (eligible && now - last >= Timeout) asleep = true;
        return asleep;
    }
};

// Keep the stored slider value independent of the temporary PWM level.
// This runs on display ticks, even when the guest has no new pixels.
struct TamaGoBacklight {
    static constexpr int64_t DimAfter = 30000000;
    static constexpr int WakeDuration = 240000;
    static constexpr int DimLevel = 5;
    MenuCurve light;
    bool reduced = false, repaint = false;

    int level(const MenuIdle &idle, int setting, int64_t now) {
        // Keep the backlight dark until a fresh frame has actually arrived.
        // A failed or deferred transfer must not reveal the old image.
        if (idle.asleep) repaint = true;
        if (repaint || now-idle.last >= DimAfter) {
            reduced = true;
            light.place(repaint ? 0 : std::min(setting,DimLevel));
        } else if (reduced) {
            reduced = false;
            light.go(setting,now,WakeDuration);
        } else if (light.target != setting) {
            light.place(setting);
        }
        return light.moving(now) ? int(std::lround(light.value(now))) : int(light.target);
    }
    void frameReady(int setting, int64_t now) {
        if (!repaint) return;
        repaint = reduced = false;
        light.go(setting,now,WakeDuration);
    }
};

struct QuickPanel {
    static constexpr int Height = 240, StatusHeight = 35, Left = 23, Right = 217;
    static constexpr int VolumeY = StatusHeight+57, LightY = StatusHeight+121, MinLight = 5;
    static constexpr int SleepY = StatusHeight+161, SleepLeft = 60, SleepRight = 180;
    static constexpr int SlidersTop = StatusHeight+8, LightTop = StatusHeight+79, SlidersEnd = SleepY-21;
    static constexpr int GripTop = Height-24;
    static constexpr int LcdLeft = 16, LcdRight = 127, SplitSleepLeft = 137, SplitSleepRight = 224;
    static constexpr int PerPage = 4, StyleWidth = 240 / (PerPage + 2);
    static_assert(TP_LCD_STYLES == 2 * PerPage);
    enum Gesture { None, Edge, Pass, Inside, Pull, Volume, Light, StyleTap, StyleSwipe, CancelTap };
    MenuCurve slide;
    Gesture gesture = None;
    int startX = 0, startY = 0, startHeight = 0;
    int volume = 50, light = 100;
    bool changed = false, save = false, turnOff = false;
    bool lcdEnabled = false, picking = false;
    int lcdStyle = TP_LCD_ORIGINAL, lcdPage = 0;

    int height(int64_t now) const {
        if (picking) return TP_GO_LCD_TOP;
        if (!slide.moving(now)) return int(slide.target);
        return std::clamp(int(std::lround(slide.value(now))), 0, Height);
    }
    bool active(int64_t now) const { return picking || slide.target > 0 || slide.moving(now) || gesture == Pull; }
    void adjust(bool brightness, int x) {
        int min = brightness ? MinLight : 0;
        int value = min + ((std::clamp(x, Left, Right) - Left) * (100-min) + (Right-Left)/2) / (Right-Left);
        int &setting = brightness ? light : volume;
        changed |= setting != value;
        setting = value;
    }
    void reset() { slide.place(0); gesture = None; save |= changed; changed = turnOff = picking = false; }

    void styleKey(unsigned pressed) {
        if (!picking || gesture != None) return;
        if (pressed & 2) picking = false;
        else if (pressed & 5) {
            lcdStyle = (lcdStyle + TP_LCD_STYLES + ((pressed & 1) ? -1 : 1)) % TP_LCD_STYLES;
            lcdPage = lcdStyle / PerPage;
        }
    }

    // Non-vertical gestures that start on the top edge still reach the carousel.
    bool touch(bool down, int x, int y, int64_t now) {
        // Cover only the top icon strip while comparing effects in the game.
        if (picking) {
            if (!down) {
                if (gesture == StyleTap) {
                    int slot = startX / StyleWidth;
                    if (startY >= TP_GO_LCD_TOP || slot > PerPage) picking = false;
                    else if (slot == PerPage) lcdPage ^= 1;
                    else lcdStyle = lcdPage * PerPage + slot;
                } else if (gesture == StyleSwipe) lcdPage ^= 1;
                gesture = None;
            } else if (gesture == None) {
                startX = x; startY = y; gesture = StyleTap;
            } else if (gesture != StyleSwipe) {
                int dx = std::abs(x-startX), dy = std::abs(y-startY);
                if (dx >= 24 && dx > dy && startY < TP_GO_LCD_TOP) gesture = StyleSwipe;
                else if (dx >= 9 || dy >= 9) gesture = CancelTap;
            }
            return true;
        }
        if (!down) {
            bool owned = gesture != None && gesture != Edge && gesture != Pass;
            if (gesture == Pull) {
                slide.settlePull(startHeight, Height, now);
            } else if (gesture == Inside) {
                int local = startY + Height - startHeight;
                if (local >= GripTop) slide.go(0, now, 165000);
                else if (std::abs(local-SleepY)<=20) {
                    if (lcdEnabled && startX>=LcdLeft && startX<=LcdRight) {
                        picking=true;
                        lcdPage=lcdStyle / PerPage;
                        slide.place(0);
                    } else if (startX >= (lcdEnabled ? SplitSleepLeft : SleepLeft)
                            && startX <= (lcdEnabled ? SplitSleepRight : SleepRight)) turnOff=true;
                }
                else if (local >= SlidersTop && local < SlidersEnd) adjust(local >= LightTop, startX);
            }
            save |= changed; changed = false; gesture = None;
            return owned;
        }
        if (gesture == None) {
            startX = x; startY = y; startHeight = height(now);
            if (slide.moving(now)) {
                slide.place(startHeight);
                gesture = Pull;
            } else gesture = active(now) ? Inside : y <= 23 ? Edge : Pass;
        }
        int dx = x-startX, dy = y-startY;
        if (gesture == Edge) {
            if (std::abs(dx) >= 10 && std::abs(dx) >= dy) gesture = Pass;
            else if (dy >= 10 && dy > std::abs(dx)) gesture = Pull;
        } else if (gesture == Inside) {
            int local = startY + Height - startHeight;
            if (std::abs(dy) >= 9 && std::abs(dy) > std::abs(dx)) gesture = Pull;
            else if (std::abs(dx) >= 7) {
                gesture = local >= SlidersTop && local < SlidersEnd ? (local < LightTop ? Volume : Light) : CancelTap;
            }
        }
        if (gesture == Pull) slide.place(std::clamp(startHeight+dy, 0, Height));
        else if (gesture == Volume || gesture == Light) adjust(gesture == Light,x);
        return gesture != Edge && gesture != Pass;
    }
};
