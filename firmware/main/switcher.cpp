#include "switcher.h"
#include "ble_management.h"
#include "phone_setup.h"
#include "cJSON.h"
#include "upgrade_image.h"
#include "switcher_draw.h"
#include "switcher_motion.h"
#include "quick_panel.h"
#include "figure_picker.h"
#include <atomic>
#include <cstdio>
#include <cstring>
#include <cinttypes>
extern "C" {
#include "board.h"
#include "ble_ir.h"
#include "lcd_scale.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

// Native 128x128 RGB565 preview, supersampled offline by tools/make-settings-icon.cpp.
extern const uint16_t _binary_settings_icon_bin_start[];
}

namespace switcher {
namespace {
constexpr int Slots=5, Pixels=128*128, MaxItems=64;
struct Slot { int index=-1; bool valid=false; uint16_t *pixels=nullptr; MenuBackdrop blur{}; };
struct Images {
    BatteryHistory powerLog;
    MenuBackdrop gearBlur;
    bool unopened[MaxItems];
    char names[MaxItems][96], ids[MaxItems][65];
    uint16_t playing[Pixels], restored[Pixels], fadeStart[Pixels];
    MenuBackdrop playingBlur, restoredBlur, fadeBlur;
    uint16_t saved[Slots+1][Pixels];
    FigureIcon icons[TamagoFigures::Capacity];
    uint16_t figureGame[GRAM_H][GRAM_W];
};
Images *images;
Slot slots[Slots];
unsigned catalogRevision;
SemaphoreHandle_t mutex;
struct Lock {
    Lock() { xSemaphoreTake(mutex,portMAX_DELAY); }
    ~Lock() { xSemaphoreGive(mutex); }
};
SwitcherMotion model;
QuickPanel panel;
MenuIdle idle;
TamaGoBacklight gameLight;
QuickFrame gamePaint{}, menuPaint{};
QuickStatus panelStatus;
systemSettings::Panel settings;
systemSettings::State deviceState;
int settingsIndex=-1, lastMinute=-1;
int64_t nextClockSample;
BatteryMeter meter;
int64_t nextBattery;
int64_t nextStatus;
static_assert(QuickPanel::Height == TP_PANEL_SIZE);
enum class GameDisplay { Normal, Controls, BacklightOff };
std::atomic<GameDisplay> gameDisplay{GameDisplay::Normal};
std::atomic<uint8_t> gameKeys{0};
// The game task acknowledges the request between LCD transfers. Only then
// may the switcher task own the panel and animate independently of the CPU.
enum class FigureDisplay { Closed, Requested, Owned };
std::atomic<FigureDisplay> figureDisplay{FigureDisplay::Closed};
std::atomic<bool> choiceReady{false};
FigurePicker figurePicker;
struct FigureChoice { char name[24]; unsigned id; };
FigureChoice figureChoices[TamagoFigures::Capacity];
unsigned figureCount, insertedFigure, pendingFigure, iconCount;
int selectedFigure;
bool figurePainted;
int figureHeight;
void resetPicker() {
    figurePicker.reset();
    figureHeight=0;
    choiceReady=false;
    figureDisplay=FigureDisplay::Closed;
}
bool suspended=true;
bool visible, locked, dirty, endPresented, keysGated, virtualTouch, touchDown;
int displayedItem=-1, displayedGiftFrame=-1;
bool waitForTransferRelease;
int receivePercent=-1;
bool managingSaves=false;
bool upgrading=false, upgradePainted=false;
bool playingValid, restoredValid;
int active=-1, prepared=-1, zoomOwner=-1, touchX, touchY;
uint8_t lastKeys;
char message[96];
std::atomic<bool> openRequest{false};
std::atomic<bool> inStandby{false};
TaskHandle_t inputTask;
struct {
    unsigned frames, gaps, longestDraw, longestInterval, intervals;
    uint64_t drawTotal, intervalTotal;
    int64_t previous;
    unsigned hist[48];
} stats;

void feedback(const char *msg) { snprintf(message,sizeof message,"%s",msg ? msg : ""); dirty=true; }
int distance(int a,int b) {
    int d=std::abs(a-b);
    return std::min(d,model.count-d);
}
int find(int index) {
    for (int i=0;i<Slots;++i) if (slots[i].index==index) return i;
    return -1;
}
void previews(void *context) {
    auto &figures=*static_cast<TamagoFigures *>(context);
    uint16_t *staging=images->saved[Slots];
    for (;;) {
        figures.serviceRead();
        int wanted=-1, victim=-1;
        char identity[65];
        unsigned revision;
        {
            Lock guard;
            revision=catalogRevision;
            int center=model.index(model.focus);
            if (visible && !locked && center>=0 && settings.page==systemSettings::Panel::Closed) {
                for (int delta : {0,-1,1,-2,2}) {
                    int i=model.index(center+delta);
                    if (i!=settingsIndex && i!=active && !images->unopened[i] && find(i)<0) { wanted=i; break; }
                }
                if (wanted>=0) {
                    int far=-1;
                    for (int i=0;i<Slots;++i) {
                        if (slots[i].index<0) { victim=i; break; }
                        int d=distance(slots[i].index,center);
                        if (d>far) { far=d; victim=i; }
                    }
                    strcpy(identity,images->ids[wanted]);
                }
            }
        }
        if (wanted<0) { vTaskDelay(pdMS_TO_TICKS(30)); continue; }
        char dir[96]; snprintf(dir,sizeof dir,"/sdcard/saves/%s",identity);
        bool valid=tp_session_saved_preview(dir,identity,staging);
        MenuBackdrop blur;
        if (valid) {
            menuMutePreview(staging);
            menuBlurPreview(blur,staging);
        }
        {
            Lock guard;
            if (revision==catalogRevision && visible && !locked && model.count && wanted!=active
                    && distance(wanted,model.index(model.focus))<=2) {
                std::swap(slots[victim].pixels,staging);
                slots[victim].index=wanted; slots[victim].valid=valid; dirty=true;
                if (valid) slots[victim].blur=blur;
            }
        }
        vTaskDelay(1);
    }
}
void navigate(int delta,int64_t now) {
    if (locked || !visible || model.pending) return;
    model.step(delta,now); endPresented=false; feedback("");
}
void choose(int64_t now) {
    if (locked || !visible || model.pending) return;
    model.confirm(now); endPresented=false; feedback("");
}
void input(bool down,int x,int y,uint8_t keys,int64_t now) {
    if (locked || waitForTransferRelease) {
        lastKeys=keys;
        if (!locked && !down && !keys) waitForTransferRelease=false;
        return;
    }
    if (suspended) return;
    // A swipe during the unveiling must not open a second panel or become
    // the first tap in the game.
    if (visible && model.pending && model.giftAt>=0) {
        model.ignoreUntilUp=model.down=down;
        lastKeys=keys;
        keysGated=true;
        return;
    }
    bool wasAsleep=idle.asleep;
    bool scanning=settings.page==systemSettings::Panel::Bluetooth || (settings.page==systemSettings::Panel::Mobile &&
        (deviceState.phone==systemSettings::Phone::Join || deviceState.phone==systemSettings::Phone::Browse));
    bool swallow=idle.update(!scanning && ((visible && !model.pending) || panel.lcdEnabled),down || keys,now);
    if (idle.asleep && !wasAsleep) {
        if (panel.lcdEnabled) {
            // The current display owner will blank between transfers.
            gameDisplay=GameDisplay::Controls;
        } else {
            panel.reset();
            tp_board_screen_off();
        }
    }
    if (wasAsleep && !idle.asleep) {
        dirty=true;
        if (panel.lcdEnabled) gameDisplay=GameDisplay::Controls;
    }
    uint8_t pressed=keysGated ? 0 : keys & ~lastKeys;
    if (!keys) keysGated=false;
    lastKeys=keys;
    if (swallow) return;
    if (visible && settings.page!=systemSettings::Panel::Closed) {
        if (settings.input(down,x,y,pressed,deviceState)) {
            dirty=true;
            model.ignoreUntilUp=model.down=down;
        }
        return;
    }
    if (!visible && figureCount) {
        bool previouslyOpen=figurePicker.open;
        bool wasFull=figurePicker.slide.target==FigurePicker::Height;
        if (figurePicker.touch(down,x,y,int(figureCount),selectedFigure,!panel.active(now),now)) {
            if (!previouslyOpen) {
                keysGated=true;
                panel.gesture=QuickPanel::None;
            }
            else figurePicker.key(pressed,now);
            // Refresh the game backdrop when revealing it after browsing.
            if (!previouslyOpen || (wasFull && figurePicker.slide.target<FigurePicker::Height))
                figureDisplay=FigureDisplay::Requested;
            if (figurePicker.choice>=0) choiceReady=true;
            model.ignoreUntilUp=model.down=down;
            model.drag=false;
            return;
        }
    }
    int oldVolume=panel.volume;
    int oldStyle=panel.lcdStyle;
    bool picking=panel.picking;
    bool captured=panel.touch(down,x,y,now);
    if (!picking && panel.picking) keysGated=true;
    if (picking && !down) panel.styleKey(pressed);
    if (oldStyle!=panel.lcdStyle) {
        esp_err_t err=tp_board_set_lcd_style(panel.lcdStyle);
        if (err!=ESP_OK) panel.lcdStyle=oldStyle;
        ESP_ERROR_CHECK_WITHOUT_ABORT(err);
    }
    if (panel.turnOff) {
        panel.turnOff=false;
        idle.turnOff(keys!=0);
        if (visible) tp_board_screen_off();
        else gameDisplay=GameDisplay::Controls;
        return;
    }
    if (oldVolume!=panel.volume) tp_board_set_volume(panel.volume);
    if (panel.save) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(tp_board_save_levels(panel.volume,panel.light));
        panel.save=false;
    }
    if (panel.active(now) && !visible) gameDisplay=GameDisplay::Controls;
    if (captured || panel.active(now)) {
        model.ignoreUntilUp=model.down=down;
        model.drag=false;
        return;
    }
    unsigned old=model.ticket;
    if (model.touch(visible,down,x,y,now)) { openRequest=true; panel.gesture=QuickPanel::Pass; }
    if (old!=model.ticket) { endPresented=false; feedback(""); }
    if (visible) {
        if (pressed&1) navigate(-1,now);
        else if (pressed&4) navigate(1,now);
        else if (pressed&2) choose(now);
    }
}
struct Layers { MenuFrame *menu; QuickFrame quick; };
void layers(void *context,unsigned y,unsigned rows,uint16_t *out) {
    auto &frame=*static_cast<Layers*>(context);
    unsigned covered=std::min(rows,unsigned(std::max(0,frame.quick.height-int(y))));
    if (covered) quickDrawRows(&frame.quick,y,covered,out);
    if (covered<rows) menuDrawRows(frame.menu,y+covered,rows-covered,out+covered*240);
}
// The switcher task is the only sampler. Both display owners consume the
// same snapshot, including during a partly completed opening gesture.
void updateStatus(int64_t now) {
    bool showing=!idle.asleep && !locked && !suspended && !panel.picking && panel.height(now);
    // run() is suspended during light sleep. Do not add a wake timer or redraw
    // the LCD just to track charging while the panel is closed.
    if (now>=nextBattery || (showing && !nextStatus && nextBattery-now>2000000)) {
        bool charging;
        int raw=tp_board_battery_mv(&charging);
        bool usb=tp_board_usb_host();
        meter.sample(now,raw,charging,usb);
        images->powerLog.append(meter.value);
        panelStatus.battery=meter.value.display;
        panelStatus.power=meter.value.mode;
        nextBattery=now+((usb || charging || showing || meter.smoothing()) ? 2000000 : 10000000);
    }
    if (!showing) {
        nextStatus=0;
        return;
    }
    if (now>=nextClockSample || !nextStatus) {
        int at=systemSettings::localMs();
        panelStatus.minutes=at<0 ? -1 : at/60000;
        nextClockSample=now+100000;
    }
    if (now<nextStatus) return;
    panelStatus.rssi=tp_board_wifi_rssi();
    panelStatus.linked=tp_ble_linked();
    nextStatus=now+2000000;
}
unsigned changedBand(const QuickFrame &current,const QuickFrame &previous) {
    if (current.height!=previous.height) return std::max(current.height,previous.height);
    if (current.volume!=previous.volume || current.light!=previous.light
        || current.lcdStyle!=previous.lcdStyle || current.picking!=previous.picking
        || current.lcdPage!=previous.lcdPage) return current.height;
    if (current.picking || !current.status.differs(previous.status)) return 0;
    return std::max(0,current.height-QuickPanel::Height+QuickPanel::StatusHeight);
}
void frame(int64_t now,QuickFrame quick,unsigned bottom) {
    float pos=model.position.value(now);
    float g=std::clamp(model.gallery.value(now),0.f,1.f);
    int base=int(std::lround(pos)), selected=model.index(model.focus);
    MenuFrame f{};
    f.selected=selected; f.total=model.count;
    f.settings=model.count && model.index(base)==settingsIndex;
    f.unopened=model.count && !f.settings && images->unopened[model.index(base)];
    f.name=f.settings ? "设置" : model.count ? images->names[model.index(base)] : "";
    f.current=model.count && model.index(base)==active;
    f.status=message;
    if (model.pending && !model.expanding && !*f.status) f.status="正在打开";
    f.progress=model.pending && !model.expanding ? int(now/4000%270)-15 : -1;
    if (model.pending && model.giftAt>=0) {
        f.unwrapping=true;
        f.status="";
        f.progress=-1;
        if (model.peelAt<0 && now-model.giftAt>SwitcherMotion::RibbonUs) {
            f.status="正在加载";
            f.progress=int(now/4000%270)-15;
        }
    }
    int zoom=(model.expanding || g<1.f) ? zoomOwner : active;
    MenuBackdrop zoomBackdrop;
    // Draw the central screen last so its closing zoom covers both neighbors.
    for (int offset : {-1,1,0}) {
        if (!model.count || (offset && model.count==1)) continue;
        int item=model.index(base+offset), slot=find(item);
        int cx=120+int(std::lround((base+offset-pos)*SwitcherMotion::Pitch));
        bool incoming=model.expanding && item==zoom && (zoom!=active || model.giftAt>=0);
        float z=item==zoom ? 1-g : 0;
        int size=128+int(std::lround(112*z)), cy=103+int(std::lround(17*z));
        if (cx+std::max(size/2,85)<=0 || cx-std::max(size/2,85)>=240) continue;
        MenuCard &card=f.cards[f.count++];
        card={cx,size,cy-size/2,nullptr,item==selected};
        if (item==settingsIndex) {
            card.pixels=_binary_settings_icon_bin_start;
            card.backdrop=&images->gearBlur;
        } else if (images->unopened[item] && !incoming) {
            card.giftFrame=item==selected ? std::max(0,model.giftFrame(now)) : 0;
            card.giftTheme=(images->ids[item][2]^images->ids[item][3])%4;
            if (card.giftFrame>SwitcherMotion::RibbonFrames && model.peelAt>=0 && restoredValid) {
                card.pixels=images->restored;
                // Tint the background gradually as the paper recedes.
                unsigned weight=std::min(32,card.giftFrame-SwitcherMotion::RibbonFrames);
                menuFadeBackdrop(zoomBackdrop,images->fadeBlur,images->restoredBlur,weight);
                card.backdrop=&zoomBackdrop;
            }
        } else if (incoming && restoredValid) {
            card.pixels=images->restored;
            if (model.giftAt>=0) card.backdrop=&images->restoredBlur;
            else {
                card.muted=images->fadeStart;
                card.originalWeight=unsigned(std::lround(32*z));
                menuFadeBackdrop(zoomBackdrop,images->fadeBlur,images->restoredBlur,card.originalWeight);
                card.backdrop=&zoomBackdrop;
            }
        } else if (item==active && playingValid) {
            card.pixels=images->playing;
            card.backdrop=&images->playingBlur;
        } else if (slot>=0 && slots[slot].valid) {
            card.pixels=slots[slot].pixels;
            card.backdrop=&slots[slot].blur;
        }
    }
    if (int(bottom)>quick.height) menuDrawBegin(f);
    Layers composite{&f,quick};
    if (quick.height) quickDrawBegin(quick);
    tp_board_set_brightness(panel.light);
    int64_t started=esp_timer_get_time();
    bool ok=tp_board_menu_frame(0,bottom,layers,&composite);
    int64_t finished=esp_timer_get_time();
    if (!ok) { dirty=true; return; }
    // Report the last centered card sent to the LCD, not the next target.
    if (quick.height==0 && bottom>=240) {
        displayedItem=displayedGiftFrame=-1;
        for (int k=0;k<f.count;++k) if (f.cards[k].center==120) {
            displayedItem=model.index(base);
            displayedGiftFrame=f.cards[k].giftFrame;
        }
    }
    menuPaint=quick;
    unsigned us=unsigned(finished-started);
    ++stats.frames; stats.drawTotal+=us; stats.longestDraw=std::max(stats.longestDraw,us);
    if (stats.previous) {
        unsigned gap=unsigned(finished-stats.previous);
        ++stats.intervals; stats.intervalTotal+=gap; stats.gaps+=gap>20000;
        ++stats.hist[std::min<unsigned>(47,gap/500)];
        stats.longestInterval=std::max(stats.longestInterval,gap);
    }
    stats.previous=finished;
    endPresented=model.expanding && !model.gallery.moving(now) && !model.position.moving(now);
    dirty=false;
}
// Called under the switcher lock by the task that owns the LCD. The guest
// and input sampling keep running while the panel retains its last frame.
bool prepareTamaGoDisplay(int64_t now) {
    if (gameDisplay==GameDisplay::BacklightOff) return false;
    tp_board_set_brightness(gameLight.level(idle,panel.light,now));
    if (idle.asleep) {
        gameDisplay=GameDisplay::BacklightOff;
        return false;
    }
    return true;
}
void drawFigures(int64_t now) {
    if (!prepareTamaGoDisplay(now)) return;
    figurePicker.dirty |= gameLight.repaint;
    const auto &strip=figurePicker.strip;
    int height=figurePicker.height(now);
    if (!height && !figureHeight) {
        if (figurePicker.hidden(now)) { gameKeys=0; resetPicker(); }
        return;
    }
    int pose=figurePicker.pose(now);
    bool moved=height!=figureHeight;
    if (!moved && !figurePicker.dirty && pose==figurePicker.paintedPose) return;
    if (!tp_board_menu_ready(now,true)) return;
    FigureFrame view{};
    view.top=FigurePicker::Height-height;
    view.gameRow=[](unsigned y,uint16_t *out) {
        Lcd lcd{};
        lcd.gram=images->figureGame;
        tp_tamago_lcd_row(&lcd,panel.lcdStyle,y,out);
    };
    float position=strip.position.value(now);
    int base=int(std::lround(position));
    view.total=int(figureCount);
    view.selected=strip.index(base);
    view.name=figureChoices[view.selected].name;
    view.inserted=insertedFigure; view.pending=pendingFigure;
    view.pose=pose; view.failed=figurePicker.failed;
    for (int step : {0,-1,1}) {
        if (step && figureCount==1) break;
        int index=strip.index(base+step);
        int center=120+int(std::lround((base+step-position)*FigurePicker::Pitch));
        view.cards[view.count++]={center,figureChoices[index].id,&images->icons[index]};
    }
    bool poseOnly=!moved && !figurePicker.dirty && !view.top;
    figureDrawBegin(view);
    // On the way down, restore exactly the rows uncovered since the last
    // transfer. A 16-row DMA strip can straddle the moving top edge.
    int top=gameLight.repaint ? 0 : FigurePicker::Height-std::max(height,figureHeight);
    bool ok=tp_board_menu_frame(poseOnly ? FigureFrame::IconTop : top,
        poseOnly ? FigureFrame::IconTop+FigureFrame::IconSize : FigurePicker::Height,figureDrawRows,&view);
    if (ok && gameLight.repaint) gameLight.frameReady(panel.light,esp_timer_get_time());
    figurePainted=true;
    figureHeight=ok ? height : std::max(height,figureHeight);
    figurePicker.paintedPose=pose;
    figurePicker.dirty=!ok || strip.position.moving(now);
}
void run(void *) {
    int64_t next=0, nextTouch=0, lastSample=0;
    bool hardwareDown=false;
    int x=0,y=0;
    for (;;) {
        if (inStandby.load()) {
            ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
            nextTouch=0;
            continue;
        }
        int64_t now=esp_timer_get_time();
        if (now>=nextTouch) {
            nextTouch=now+8000;
            if (tp_board_touch(&hardwareDown,&x,&y)) lastSample=now;
            else if (now-lastSample>45000) hardwareDown=false;
        }
        {
            Lock guard;
            input(virtualTouch ? touchDown : hardwareDown,virtualTouch ? touchX : x,virtualTouch ? touchY : y,
                  visible ? tp_board_buttons() : gameKeys.load(std::memory_order_relaxed),now);
            if (!visible && figureDisplay==FigureDisplay::Owned) drawFigures(now);
            if (visible && !locked) model.advance(now);
            bool moving=model.position.moving(now) || model.gallery.moving(now) || model.drag
                || (model.pending && !endPresented);
            // Render the exact final pose once, even when a segment ends between ticks.
            static bool wasMoving;
            updateStatus(now);
            QuickFrame quick{panel.height(now),panel.volume,panel.light};
            quick.status=panelStatus;
            unsigned bottom=locked ? (dirty ? 240 : 0)
                : (dirty || moving || wasMoving ? 240 : changedBand(quick,menuPaint));
            bool configuring=visible && !locked && settings.page!=systemSettings::Panel::Closed;
            if (configuring && now>=nextClockSample) {
                int at=systemSettings::localMs();
                int seconds=at<0 ? -1 : at/1000;
                if (settings.page==systemSettings::Panel::Clock && settings.second!=seconds) dirty=true;
                if (settings.page==systemSettings::Panel::Home && lastMinute!=seconds/60) dirty=true;
                settings.second=seconds;
                lastMinute=seconds/60;
                nextClockSample=now+100000;
            }
            bool requested=configuring ? dirty : bottom!=0;
            bool phaseReady=visible && !idle.asleep && tp_board_menu_ready(now,requested);
            if (visible && requested && phaseReady && (tp_board_menu_period() || now>=next)) {
                if (configuring) {
                    SettingsFrame page{&settings,&deviceState};
                    dirty=!tp_board_menu_frame(0,240,settingsDrawRows,&page);
                    wasMoving=false;
                } else if (locked && upgrading) {
                    tp_board_set_brightness(std::max(20,panel.light));
                    upgradePainted=tp_board_menu_frame(0,240,upgradeDrawRows,nullptr);
                    dirty=!upgradePainted;
                    wasMoving=false;
                } else if (locked) {
                    receiveDrawBegin(receivePercent,managingSaves);
                    tp_board_set_brightness(panel.light);
                    dirty=!tp_board_menu_frame(0,240,receiveDrawRows,&receivePercent);
                    wasMoving=false;
                } else {
                    frame(now,quick,bottom); wasMoving=moving;
                }
                next+=16667;
                if (next<=now || next>now+16667) next=now+16667;
            } else if (!visible || idle.asleep || !requested) {
                stats.previous=0; next=now;
            }
        }
        vTaskDelay(1);
    }
}
}
void begin(TamagoFigures &figures) {
    panel.volume=tp_board_volume(); panel.light=tp_board_brightness();
    panel.lcdStyle=tp_board_lcd_style();
    images=static_cast<Images*>(heap_caps_calloc(1,sizeof(Images),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    mutex=xSemaphoreCreateMutex();
    ESP_ERROR_CHECK(images && mutex ? ESP_OK : ESP_ERR_NO_MEM);
    systemSettings::begin(deviceState);
    menuBlurPreview(images->gearBlur,_binary_settings_icon_bin_start);
    for (int i=0;i<Slots;++i) slots[i].pixels=images->saved[i];
    ESP_ERROR_CHECK(xTaskCreatePinnedToCore(run,"switcher",4608,nullptr,5,&inputTask,0)==pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(xTaskCreatePinnedToCore(previews,"previews",8192,&figures,2,nullptr,0)==pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
}
bool serviceBluetooth() {
    using namespace systemSettings;
    Lock guard;
    if (settings.page!=Panel::Bluetooth) {
        if (deviceState.bluetooth) tp_mgr_close();
        deviceState.bluetooth=0;
        deviceState.passkey=0;
        return false;
    }
    if (!deviceState.bluetooth) tp_mgr_open();
    unsigned code;
    if (settings.confirmBluetooth && deviceState.bluetooth==TP_MGR_PAIR) tp_mgr_confirm();
    settings.confirmBluetooth=false;
    int state=tp_mgr_state(&code);
    if (state!=deviceState.bluetooth || code!=deviceState.passkey) {
        // Do not accept the release of a touch that began before the code was visible.
        if (state==TP_MGR_PAIR) { settings.moved=true; settings.held=true; }
        dirty=true;
    }
    deviceState.bluetooth=state;
    deviceState.passkey=code;
    if (!state) settings.back();
    return state!=0;
}

// Called on the launcher task, never on the NimBLE host. Reuse the phone
// portal's validation, persistence and WiFi state machine.
char *remoteSettings(const char *json) {
    using namespace systemSettings;
    phoneSetup::Portal p{};
    int battery;
    bool charging;
    static unsigned scanId=1;
    {
        Lock guard;
        if (settings.page!=Panel::Bluetooth || locked) return nullptr;
        p.previous=deviceState;
        p.volume=panel.volume;
        p.light=panel.light;
        battery=panelStatus.battery;
        charging=panelStatus.power==BatteryMeter::Mode::Charging;
    }
    auto &s=p.previous;
    p.scanId=scanId;
    bool finish=false;
    if (!strcmp(json,"SCAN")) {
        if (s.wifi==Wifi::Connecting || s.wifi==Wifi::Online || s.wifi==Wifi::Scanning) return nullptr;
        scanId+=State::Limit;
        p.network.action=Action::Enable;
    } else if (!strcmp(json,"DISCONNECT")) {
        if (s.wifi!=Wifi::Online && s.wifi!=Wifi::Connecting) return nullptr;
        p.network.action=Action::Disconnect;
    } else if (!strcmp(json,"NTP")) {
        if (s.wifi!=Wifi::Online) return nullptr;
        p.network.action=Action::InternetTime;
    } else if (*json && phoneSetup::applyJson(p,json,finish)!=200) return nullptr;
    if (p.network.action==Action::Connect && (s.wifi!=Wifi::Idle && s.wifi!=Wifi::Failed)) {
        explicit_bzero(p.network.password,sizeof p.network.password);
        return nullptr;
    }
    process(p.network,s);
    explicit_bzero(p.network.password,sizeof p.network.password);
    {
        Lock guard;
        deviceState=s;
        if (p.levels>=0) {
            panel.volume=p.volume;
            panel.light=p.light;
            panel.lcdStyle=tp_board_lcd_style();
            tp_board_set_volume(panel.volume);
            tp_board_set_brightness(panel.light);
        }
        dirty=true;
        nextClockSample=nextStatus=0;
    }
    if (s.error) return nullptr;
    auto *root=cJSON_CreateObject();
    if (!root) return nullptr;
    cJSON_AddNumberToObject(root,"volume",p.volume);
    cJSON_AddNumberToObject(root,"light",p.light);
    cJSON_AddNumberToObject(root,"style",tp_board_lcd_style());
    cJSON_AddNumberToObject(root,"battery",battery);
    cJSON_AddBoolToObject(root,"charging",charging);
    cJSON_AddNumberToObject(root,"zone",zoneMinutes());
    cJSON_AddNumberToObject(root,"local",localMs());
    cJSON_AddBoolToObject(root,"sync",syncEnabled());
    cJSON_AddNumberToObject(root,"wifi",int(s.wifi));
    cJSON_AddStringToObject(root,"ssid",s.ssid);
    auto *networks=cJSON_AddArrayToObject(root,"networks");
    if (networks && (s.wifi==Wifi::Idle || s.wifi==Wifi::Failed)) {
        for (int i=0;i<s.count;++i) {
            auto *item=cJSON_CreateObject();
            if (!item) break;
            cJSON_AddItemToArray(networks,item);
            cJSON_AddNumberToObject(item,"id",scanId+i);
            cJSON_AddStringToObject(item,"name",s.list[i].name);
            cJSON_AddBoolToObject(item,"secure",s.list[i].secure);
            cJSON_AddBoolToObject(item,"supported",s.list[i].supported);
        }
    }
    char *result=cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return result;
}

void serviceSettings(TpSession *session) {
    systemSettings::State snapshot;
    systemSettings::Request req;
    {
        Lock guard;
        if (settings.request.action==systemSettings::Action::None && !systemSettings::eventsPending()) return;
        snapshot=deviceState;
        req=settings.request;
        settings.request={};
        settings.busy=true;
    }
    // Keep network setup, NVS writes and callbacks outside the display lock.
    bool borrowed=systemSettings::phoneActive() || req.action==systemSettings::Action::StartPhone;
    if (req.action==systemSettings::Action::StartPhone) tp_session_pause_rom_io(session,true);
    systemSettings::process(req,snapshot);
    if (borrowed && !systemSettings::phoneActive()) tp_session_pause_rom_io(session,false);
    explicit_bzero(req.password,sizeof req.password);
    Lock guard;
    int levels=systemSettings::takePhoneLevels();
    if (levels>=0) {
        panel.volume=levels>>8;
        panel.light=levels&255;
        panel.lcdStyle=tp_board_lcd_style();
        tp_board_set_volume(panel.volume);
        tp_board_set_brightness(panel.light);
    }
    deviceState=snapshot;
    settings.busy=false;
    nextClockSample=nextStatus=0;
    if (settings.page!=systemSettings::Panel::Closed) dirty=true;
}
void catalog(const TpPackage *p,int count,int selected) {
    Lock guard;
    ++catalogRevision;
    for (auto &slot:slots) slot.index=-1;
    active=prepared=zoomOwner=-1;
    for (int i=0;i<count;++i) {
        strcpy(images->names[i],p[i].name);
        strcpy(images->ids[i],p[i].identity);
        images->unopened[i]=p[i].unopened;
    }
    if (settings.page!=systemSettings::Panel::Bluetooth) settings.change(systemSettings::Panel::Closed);
    settingsIndex=count;
    model.open(count+1,selected,false,esp_timer_get_time()); endPresented=false; dirty=true;
}
void show(int index,TpSession *session,bool animate) {
    Lock guard;
    if (settings.page!=systemSettings::Panel::Bluetooth) settings.change(systemSettings::Panel::Closed);
    suspended=false;
    if (!idle.manual && !idle.waking) idle.reset(esp_timer_get_time());
    gameDisplay=GameDisplay::Normal;
    if (panel.picking) panel.reset();
    panel.lcdEnabled=false;
    resetPicker(); figurePainted=false;
    if (session && index>=0) {
        playingValid=tp_session_preview(session,images->playing);
        if (playingValid) menuBlurPreview(images->playingBlur,images->playing);
        active=index;
    }
    else active=-1;
    zoomOwner=active;
    model.open(model.count,index>=0 ? index : std::max(0,model.index(model.focus)),animate && active>=0,esp_timer_get_time());
    visible=true; endPresented=false; keysGated=true; prepared=-1; feedback("");
}
void status(const char *msg) { Lock guard; feedback(msg); }
bool upgradeVisible() { Lock guard; return upgrading && upgradePainted; }
void receiving(bool enabled,bool saves,bool upgrade) {
    Lock guard;
    if (locked==enabled) return;
    int64_t now=esp_timer_get_time();
    locked=enabled; managingSaves=saves; waitForTransferRelease=true; keysGated=true;
    upgrading=enabled && upgrade; upgradePainted=false;
    receivePercent=-1; dirty=true; idle.reset(now);
    if (enabled) {
        if (settings.page!=systemSettings::Panel::Bluetooth) settings.change(systemSettings::Panel::Closed);
        model.cancel(now); model.down=model.drag=false;
        openRequest=false; prepared=-1; endPresented=false;
        panel.reset(); gameDisplay=GameDisplay::Normal; virtualTouch=touchDown=false;
        visible=true; suspended=false;
    }
}
void receiveProgress(int percent) {
    Lock guard;
    if (locked && percent!=receivePercent) { receivePercent=percent; dirty=true; }
}
void hide(TpSession *game,int opened) {
    Lock guard; visible=false; locked=false; dirty=false; endPresented=false;
    if (game && opened>=0 && opened<settingsIndex) images->unopened[opened]=false;
    if (settings.page!=systemSettings::Panel::Bluetooth) settings.change(systemSettings::Panel::Closed);
    suspended=!game;
    if (suspended || panel.picking) panel.reset();
    panel.lcdEnabled=game && tp_session_profile(game)==TP_MACHINE_TAMAGO;
    gameLight={};
    if (suspended || (!idle.manual && !idle.waking)) idle.reset(esp_timer_get_time());
    gamePaint={};
    resetPicker(); figurePainted=false;
    gameKeys=0;
    gameDisplay=panel.active(esp_timer_get_time()) || idle.asleep || idle.waking
        ? GameDisplay::Controls : GameDisplay::Normal;
    model.pending=model.expanding=false; model.consumed=model.down;
    openRequest=false;
}
bool wantsMenu() { return openRequest.exchange(false); }
bool figuresOpen() { return figureDisplay!=FigureDisplay::Closed; }
bool controlsOpen() { return gameDisplay.load(std::memory_order_relaxed)!=GameDisplay::Normal || figuresOpen(); }
bool allowStandby() {
    Lock guard;
    return !visible && !locked && !suspended && !openRequest && !controlsOpen() &&
        !idle.manual && !panel.lcdEnabled && panel.gesture==QuickPanel::None &&
        !model.down && !lastKeys && !virtualTouch;
}
void standby(bool enabled) {
    inStandby.store(enabled);
    if (!enabled) xTaskNotifyGive(inputTask);
}
static void updateFigure(unsigned inserted,unsigned pending) {
    insertedFigure=inserted; pendingFigure=pending;
    selectedFigure=0;
    for (unsigned i=0;i<figureCount;++i)
        if (figureChoices[i].id==(pending ? pending : inserted)) selectedFigure=int(i);
}
void figureCatalog(const TamagoFigures &figures) {
    // During package loading the picker is closed. No SD reads while swiping.
    figures.readIcons(images->icons);
    Lock guard;
    figureCount=figures.count;
    iconCount=0;
    for (unsigned i=0;i<figureCount;++i) {
        strcpy(figureChoices[i].name,figures.entries[i].name);
        figureChoices[i].id=figures.entries[i].id;
        iconCount+=images->icons[i].frames>0;
    }
    updateFigure(figures.inserted,figures.pending);
    resetPicker();
}
bool takeFigure(unsigned &id) {
    // Do not wait on a panel transfer during every millisecond of gameplay.
    if (!choiceReady.load(std::memory_order_relaxed)) return false;
    Lock guard;
    choiceReady=false;
    if (!figurePicker.open || figurePicker.choice<0) return false;
    unsigned index=unsigned(figurePicker.choice);
    figurePicker.choice=-1;
    if (index>=figureCount) return false;
    id=figureChoices[index].id;
    if (id==insertedFigure || id==pendingFigure) id=0;
    return true;
}
void figureResult(unsigned inserted,unsigned pending,bool ok) {
    Lock guard;
    updateFigure(inserted,pending);
    figurePicker.result(ok,esp_timer_get_time());
    if (ok) figureDisplay=FigureDisplay::Requested;
    keysGated=true;
}
void figureState(unsigned inserted,unsigned pending) {
    Lock guard;
    updateFigure(inserted,pending);
    figurePicker.dirty=true;
}
bool controlsTakeKeys(uint8_t raw) {
    // Gameplay presses also restart the Tama-Go backlight timeout. Sample
    // ownership first, so a wake press cannot leak into the guest.
    bool taken=controlsOpen();
    gameKeys.store(raw,std::memory_order_relaxed);
    return taken;
}
bool gameFrameDue(int64_t now,int64_t last) {
    auto display=figureDisplay.load();
    if (display!=FigureDisplay::Closed) return display==FigureDisplay::Requested;
    auto state=gameDisplay.load(std::memory_order_relaxed);
    if (state==GameDisplay::BacklightOff) return false;
    if (state==GameDisplay::Normal) return now-last>=20000;
    return tp_board_menu_ready(now,true) && now-last >= (tp_board_menu_period() ? 14000 : 16667);
}
void presentGame(TpSession *session,bool force) {
    {
        Lock guard;
        if (figurePicker.open) {
            // Only the emulation task reads live GRAM. The switcher can then
            // render independently, including the current LCD effect.
            memcpy(images->figureGame,tp_session_pixels(session),sizeof images->figureGame);
            figureDisplay=FigureDisplay::Owned;
            return;
        }
        if (panel.lcdEnabled) {
            if (!prepareTamaGoDisplay(esp_timer_get_time())) return;
            force |= gameLight.repaint;
        } else tp_board_set_brightness(panel.light);
        force |= figurePainted;
        figurePainted=false;
    }
    if (!controlsOpen()) { tp_board_present(session,force); return; }
    QuickFrame f;
    {
        Lock guard;
        if (idle.asleep && !panel.lcdEnabled) {
            tp_board_screen_off();
            gamePaint={};
            return;
        }
        f={panel.height(esp_timer_get_time()),panel.volume,panel.light,
            panel.lcdEnabled ? panel.lcdStyle : -1,panel.picking,panel.lcdPage,panelStatus};
    }
    unsigned repaint=changedBand(f,gamePaint);
    if (f.height && (repaint || force)) quickDrawBegin(f);
    if (!tp_board_present_controls(session,force,f.height,repaint,quickDrawRows,&f)) return;
    gamePaint=f;
    if (!f.height || force) {
        Lock guard;
        if (force && gameLight.repaint) gameLight.frameReady(panel.light,esp_timer_get_time());
        if (!f.height && !panel.active(esp_timer_get_time()) && !idle.asleep && !idle.waking && panel.light==f.light) {
            gameKeys=0;
            gameDisplay=GameDisplay::Normal;
        }
    }
}
bool claim(int &index,unsigned &ticket) {
    Lock guard;
    if (!visible || locked || !model.pending || model.claimed) return false;
    if (model.index(model.focus)==settingsIndex) {
        int64_t now=esp_timer_get_time();
        if (model.position.moving(now) || model.gallery.moving(now)) return false;
        model.cancel(now);
        model.down=model.ignoreUntilUp=false;
        settings.change(systemSettings::Panel::Home);
        nextClockSample=0;
        dirty=true;
        return false;
    }
    if (model.index(model.focus)!=zoomOwner && model.gallery.value(esp_timer_get_time())<1.f) return false;
    model.claimed=true; index=model.index(model.focus); ticket=model.ticket;
    if (images->unopened[index]) model.wrap(esp_timer_get_time());
    return true;
}
void loaded(int index,unsigned ticket,TpSession *session,const char *error,const uint16_t *boot) {
    Lock guard;
    if (!visible || !model.pending || ticket!=model.ticket) return;
    prepared=index;
    if (session) {
        zoomOwner=index;
        const bool gift=model.giftAt>=0, current=index==active && !gift;
        auto *pixels=current ? images->playing : images->restored;
        bool &valid=current ? playingValid : restoredValid;
        if (gift && boot) {
            memcpy(pixels,boot,sizeof images->restored);
            valid=true;
        } else valid=tp_session_preview(session,pixels);
        if (valid) menuBlurPreview(current ? images->playingBlur : images->restoredBlur,pixels);
        if (gift) {
            menuEmptyBackdrop(images->fadeBlur);
        } else if (valid && !current) {
            memcpy(images->fadeStart,pixels,sizeof images->fadeStart);
            menuMutePreview(images->fadeStart);
            menuBlurPreview(images->fadeBlur,images->fadeStart);
        }
        feedback("");
    } else feedback(error);
    model.ready(ticket,session!=nullptr,esp_timer_get_time()); dirty=true;
}
bool takeGame(int &index) {
    Lock guard;
    if (!visible || !model.expanding) return false;
    int64_t now=esp_timer_get_time();
    if (!endPresented && !(idle.asleep && !model.gallery.moving(now) && !model.position.moving(now))) return false;
    visible=false; index=prepared; endPresented=false;
    return true;
}
void invalidate(const char *id) {
    Lock guard; ++catalogRevision;
    for (auto &slot:slots) if (slot.index>=0 && !strcmp(images->ids[slot.index],id)) slot.index=-1;
}
void batteryReport(bool history) {
    if (!history) {
        BatteryMeter::Reading r;
        { Lock guard; r=meter.value; }
        printf("BATTERY seconds=%u raw_mv=%d battery_mv=%d estimate_pct=%d battery_pct=%d usb_host=%d charging=%d mode=%s\n",
               unsigned(r.seconds),r.rawMv,r.mv,r.estimate,r.display,r.host,r.mode==BatteryMeter::Mode::Charging,
               BatteryMeter::name(r.mode));
        return;
    }
    // Do not hold the display lock during a potentially slow serial transfer.
    auto *log=static_cast<BatteryHistory *>(heap_caps_malloc(sizeof(BatteryHistory),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    if (!log) { puts("ERROR battery log allocation failed"); return; }
    { Lock guard; *log=images->powerLog; }
    printf("BATTERY LOG %u\n",log->count);
    puts("seconds,raw_mv,mv,estimate_pct,display_pct,usb_host,charging,mode");
    for (unsigned i=0;i<log->count;++i) {
        const auto &r=log->at(i);
        printf("%u,%d,%d,%d,%d,%d,%d,%s\n",unsigned(r.seconds),r.rawMv,r.mv,r.estimate,r.display,
               r.host,r.mode==BatteryMeter::Mode::Charging,BatteryMeter::name(r.mode));
    }
    heap_caps_free(log);
    puts("END-BATTERY");
}
void diagnostic(const char *cmd,bool allowInput) {
    Lock guard;
    if (!*cmd) {
        unsigned writes, maxWrite; uint64_t writeUs;
        tp_board_menu_counters(&writes,&writeUs,&maxWrite);
        unsigned p95=0, cumulative=0;
        for (unsigned i=0;i<48 && stats.intervals;++i) {
            cumulative+=stats.hist[i];
            if (cumulative*100>=95*stats.intervals) {p95=i==47 ? stats.longestInterval : (i+1)*500;break;}
        }
        unsigned previews=0; for (const auto &s:slots) previews+=s.index>=0 && s.valid;
        printf("SWITCHER visible=%d focus=%d active=%d pending=%d expanding=%d touch=%u previews=%u frames=%u intervals=%u interval_us=%" PRIu64 " p95_us=%u max_gap_us=%u over20ms=%u draw_us=%" PRIu64 " max_draw_us=%u writes=%u write_us=%" PRIu64 " max_write_us=%u raster_us=%d scan_peak=%u aligned=%u sync_timeouts=%u lcd_power=%u asleep=%d panel_px=%d volume=%d brightness=%d pwm=%u receiving=%d file_percent=%d"
            " lcd_style=%d lcd_picker=%d lcd_page=%d display_pixels=%" PRIu32
            " figure_icons=%u figure_focus=%u figure_pose=%d figure_px=%d"
            " battery_mv=%d battery_pct=%d charging=%d wifi_rssi=%d ble_link=%d"
            " items=%d settings=%d wifi=%d networks=%d clock_min=%d phone=%d phone_left=%d shown=%d gift_frame=%d\n",
            visible,model.index(model.focus),active,model.pending,model.expanding,tp_board_touch_id(),previews,stats.frames,
            stats.intervals,stats.intervalTotal,p95,stats.longestInterval,stats.gaps,stats.drawTotal,stats.longestDraw,
            writes,writeUs,maxWrite,tp_board_menu_period(),tp_board_scan_peak(),tp_board_menu_aligned(),tp_board_menu_timeouts(),tp_board_lcd_power(),
            idle.asleep,panel.height(esp_timer_get_time()),panel.volume,panel.light,tp_board_backlight_duty(),locked,receivePercent,
            panel.lcdEnabled ? panel.lcdStyle : -1,panel.picking,panel.lcdPage,tp_board_display_pixels(),
            iconCount,figurePicker.open ? figureChoices[figurePicker.focus()].id : 0,figurePicker.paintedPose,figureHeight,
            meter.value.mv,panelStatus.battery,panelStatus.power==BatteryMeter::Mode::Charging,panelStatus.rssi,panelStatus.linked,
            model.count,int(settings.page),int(deviceState.wifi),deviceState.count,panelStatus.minutes,
            int(deviceState.phone),deviceState.secondsLeft,displayedItem,displayedGiftFrame);
        return;
    }
    if (!allowInput || locked) { puts("ERROR switcher busy"); return; }
    int x,y; char extra;
    if (!strcmp(cmd,"RESET")) stats={};
    else if ((!strcmp(cmd,"LEFT") || !strcmp(cmd,"RIGHT") || !strcmp(cmd,"OPEN"))
             && (visible || figurePicker.open || (panel.lcdEnabled && idle.asleep))) {
        int64_t now=esp_timer_get_time();
        uint8_t key=!strcmp(cmd,"LEFT") ? 1 : !strcmp(cmd,"RIGHT") ? 4 : 2;
        input(false,0,0,key,now); input(false,0,0,0,now);
    }
    else if (!strcmp(cmd,"UP")) { virtualTouch=false; input(false,0,0,lastKeys,esp_timer_get_time()); }
    else if (sscanf(cmd,"TOUCH %d %d %c",&x,&y,&extra)==2 && x>=0 && x<240 && y>=0 && y<240) {
        virtualTouch=touchDown=true; touchX=x; touchY=y;
        input(true,x,y,lastKeys,esp_timer_get_time());
    } else { puts("ERROR invalid switcher input"); return; }
    puts("SWITCHER OK");
}
}
