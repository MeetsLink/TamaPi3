#pragma once
#include <cstdint>
#include "figure_icon.h"
#include "battery_meter.h"
#include "system_settings.h"

struct MenuTint { uint8_t r, g, b; };
struct MenuBackdrop { MenuTint cells[8][8]; };
void menuEmptyBackdrop(MenuBackdrop &out);
void menuBlurPreview(MenuBackdrop &out, const uint16_t *pixels);
void menuMutePreview(uint16_t pixels[128 * 128]);
void menuFadeBackdrop(MenuBackdrop &out,const MenuBackdrop &from,const MenuBackdrop &to,unsigned originalWeight);

struct MenuCard {
    int center, size, top;
    const uint16_t *pixels;
    bool selected;
    const MenuBackdrop *backdrop = nullptr;
    const uint16_t *muted = nullptr;
    unsigned originalWeight = 32;
    int giftFrame = -1;
    unsigned giftTheme = 0;
};
struct MenuFrame {
    MenuCard cards[3];
    int count, selected, total, progress;
    const char *name, *status;
    bool current;
    bool settings=false;
    bool unopened=false;
    bool unwrapping=false;
};
const char *menuGameTitle(const char *name);
void menuDrawBegin(const MenuFrame &frame);
void menuDrawRows(void *context, unsigned top, unsigned rows, uint16_t *out);
void receiveDrawBegin(int percent, bool saves=false);
void receiveDrawRows(void *context, unsigned top, unsigned rows, uint16_t *out);

struct QuickStatus {
    int battery = -1; // Unknown when no calibrated reading is available.
    int rssi = 0;     // Zero means no station connection.
    BatteryMeter::Mode power = BatteryMeter::Mode::Battery;
    bool linked = false;
    int minutes = -1;

    int signal() const {
        return rssi>=0 ? 0 : rssi>=-55 ? 4 : rssi>=-67 ? 3 : rssi>=-77 ? 2 : 1;
    }
    bool differs(const QuickStatus &other) const {
        return minutes!=other.minutes || battery!=other.battery || signal()!=other.signal() || power!=other.power || linked!=other.linked;
    }
};
struct QuickFrame {
    int height, volume, light;
    int lcdStyle = -1;
    bool picking = false;
    int lcdPage = 0;
    QuickStatus status{};
};
void quickDrawBegin(const QuickFrame &frame);
void quickDrawRows(void *context, unsigned top, unsigned rows, uint16_t *out);
struct SettingsFrame {
    const systemSettings::Panel *panel;
    const systemSettings::State *state;
};
void settingsDrawRows(void *context,unsigned top,unsigned rows,uint16_t *out);

struct FigureCard {
    int center;
    unsigned id;
    const FigureIcon *icon;
};
struct FigureFrame {
    static constexpr int IconTop=47, Scale=5, IconSize=FigureIcon::Size*Scale;
    FigureCard cards[3];
    int count, selected, total, pose;
    unsigned inserted, pending;
    const char *name;
    bool failed;
    // Screen rows above this translating sheet belong to the game.
    unsigned top = 0;
    void (*gameRow)(unsigned y, uint16_t *out) = nullptr;
};
void figureDrawBegin(const FigureFrame &frame);
void figureDrawRows(void *context, unsigned top, unsigned rows, uint16_t *out);
