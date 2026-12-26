#pragma once
#include <cstdint>
#include "ble_management.h"
#include <cstring>

namespace systemSettings {
enum class Action { None, Enable, Off, Scan, Connect, Disconnect, SetTime, SyncGame, Zone, InternetTime,
                    StartPhone, StopPhone };
enum class Wifi { Off, Scanning, Idle, Connecting, Online, Failed };
enum class Phone { Off, Join, Browse, Failed, Expired, Done };
struct PhoneCode {
    // Packed QR modules for versions up to 4. No connection strings in diagnostics.
    uint8_t dots[1+(33*33+7)/8]{};
    bool dark(int x,int y) const {
        int i=y*dots[0]+x;
        return dots[1+i/8] & (1u<<(i%8));
    }
};
struct Network {
    char name[33]{};
    bool secure=false, supported=false;
};
struct State {
    static constexpr int Limit=16;
    Network list[Limit];
    int count=0, zone=480;
    Wifi wifi=Wifi::Off;
    bool syncGame=false, timeReceived=false, error=false;
    char ssid[33]{};
    Phone phone=Phone::Off;
    PhoneCode code{};
    char hotspot[20]{};
    int secondsLeft=0;
    int bluetooth=0;
    unsigned passkey=0;
};
struct Request {
    Action action=Action::None;
    int value=0;
    Network ap{};
    char password[64]{};
};
// Times are local wall-clock milliseconds since midnight. An unset clock
// is kept distinct from midnight, including after a cold start.
constexpr int Day=86400000;
inline int distance(int target,int source) {
    int d=target-source;
    return d>Day/2 ? d-Day : d<-Day/2 ? d+Day : d;
}
inline void setDigits(uint8_t *io, uint32_t &divider, int ms) {
    auto bcd=[](int n){return uint8_t(n/10*16+n%10);};
    io[0x1910]=bcd(ms/1000%60);
    io[0x1914]=bcd(ms/60000%60);
    io[0x1918]=bcd(ms/3600000);
    divider=ms%1000;
}
void begin(State &state);
bool eventsPending();
void process(const Request &req, State &state);
int localMs();
bool syncEnabled();
bool setHostTime(int64_t epochMs,int zone);
int zoneMinutes();
bool setZone(int minutes);
bool setFollow(bool value);
bool setLocalTime(int minute);
bool phoneActive();
int takePhoneLevels();

struct Panel {
    enum Page { Closed, Home, Wireless, Clock, Edit, Keyboard, Mobile, Bluetooth };
    Page page=Closed;
    Request request;
    bool busy=false, held=false, moved=false, confirmBluetooth=false;
    int x=0,y=0, first=0, hour=0,minute=0, bank=0, second=-1;
    Network target{};
    char password[64]{};

    static const char *keys(int bank) {
        static constexpr const char *rows[]={
            "abcdefghijklmnopqrstuvwxyz012345",
            "ABCDEFGHIJKLMNOPQRSTUVWXYZ6789-_",
            "0123456789!@#$%^&*()-_=+[]{};:,.","~`|\\/?<>\"'0123456789!@#%&*+-=_,."
        };
        return rows[bank];
    }
    void change(Page p) {
        if (page==Mobile && p!=Mobile) send(Action::StopPhone);
        memset(password,0,sizeof password);
        page=p;
        held=moved=false; bank=0;
        confirmBluetooth=false;
    }
    void back() {
        change(page==Keyboard ? Wireless : page==Edit ? Clock :
               page==Home ? Closed : Home);
    }
    void send(Action a,int value=0) {
        request.action=a;
        request.value=value;
    }
    void tap(int px,int py,const State &s) {
        if (px<0 || px>=240 || py<0 || py>=240 || busy || request.action!=Action::None) return;
        if (py<40 && px<58) { back(); return; }
        switch(page) {
        case Home:
            if (py>=42 && py<90) { first=0; change(Wireless); }
            else if (py>=90 && py<138) change(Clock);
            else if (py>=138 && py<186) { change(Mobile); send(Action::StartPhone); }
            else if (py>=186) change(Bluetooth);
            break;
        case Bluetooth:
            if (py>=182 && py<226) {
                if (s.bluetooth==TP_MGR_PAIR && px>=32 && px<208) confirmBluetooth=true;
                else if (s.bluetooth!=TP_MGR_PAIR) back();
            }
            break;
        case Mobile:
            if (py>=166 && (s.phone==Phone::Failed || s.phone==Phone::Expired))
                send(Action::StartPhone);
            else if (s.phone==Phone::Done) back();
            break;
        case Clock:
            if (py>=43 && py<96) {
                hour=second<0 ? 12 : second/3600;
                minute=second<0 ? 0 : second/60%60;
                change(Edit);
            } else if (py>=96 && py<139 && (px<54 || px>=186)) {
                int z=s.zone+(px<54 ? -15 : 15);
                send(Action::Zone,z>840 ? -720 : z<-720 ? 840 : z);
            } else if (py>=139 && py<184 && s.wifi==Wifi::Online) send(Action::InternetTime);
            else if (py>=184) send(Action::SyncGame,!s.syncGame);
            break;
        case Edit:
            if (py>=182) { send(Action::SetTime,hour*60+minute); change(Clock); }
            else if (py>=42 && (py<91 || py>=129)) {
                int step=py<91 ? 1 : -1;
                if (px<120) hour=(hour+step+24)%24;
                else minute=(minute+step+60)%60;
            }
            break;
        case Wireless:
            if (py<40 && px>=166) {
                first=0; send(s.wifi==Wifi::Off ? Action::Enable : Action::Off); break;
            }
            if (s.wifi==Wifi::Off || s.wifi==Wifi::Scanning) break;
            if (py>=201) {
                if (px<74) first=first>=4 ? first-4 : 0;
                else if (px>=166) { if(first+4<s.count) first+=4; }
                else if (s.wifi!=Wifi::Connecting && s.wifi!=Wifi::Online) { first=0; send(Action::Scan); }
                else send(Action::Disconnect);
            } else if (py>=73 && s.wifi!=Wifi::Connecting && s.wifi!=Wifi::Online) {
                int n=first+(py-73)/32;
                if (n<s.count && s.list[n].supported) { target=s.list[n]; change(Keyboard); }
            }
            break;
        case Keyboard:
            if (py>=69 && py<197 && target.secure) {
                int k=((py-69)/32)*8+px/30;
                size_t len=strlen(password);
                if (len<63 && size_t(k)<strlen(keys(bank))) password[len]=keys(bank)[k];
            } else if (py>=197) {
                size_t len=strlen(password);
                if (px>=180 && (!target.secure || len>=8)) {
                    request.ap=target;
                    memcpy(request.password,password,sizeof password);
                    send(Action::Connect); change(Wireless);
                } else if (target.secure) {
                    if (px<60) bank=(bank+1)%4;
                    else if (px<120 && len<63) password[len]=' ';
                    else if (px<180 && len) password[len-1]=0;
                }
            }
            break;
        default: break;
        }
    }
    bool input(bool down,int px,int py,unsigned pressed,const State &s) {
        if (!down && (pressed&4)) { back(); return true; }
        if (down && !held) { x=px; y=py; held=true; moved=false; }
        if (down && (px-x>10 || x-px>10 || py-y>10 || y-py>10)) moved=true;
        if (!down && held) { held=false; if (!moved) tap(x,y,s); return true; }
        return false;
    }
};
}
