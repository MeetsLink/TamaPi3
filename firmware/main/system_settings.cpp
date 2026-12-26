#include "system_settings.h"
#include "phone_setup.h"
#include <new>
#include <atomic>
#include <sys/time.h>
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_sntp.h"
#include "esp_timer.h"
#include "nvs.h"

namespace systemSettings {
namespace {
std::atomic<int> zone{480};
std::atomic<bool> follow{false};
std::atomic<unsigned> events{0};
enum : unsigned { ScanDone=1, Lost=2, Online=4, Synced=8, Joined=16, Left=32 };
esp_netif_t *station,*accessPoint;
phoneSetup::Portal *portal;
int phoneLevels=-1;
int64_t finishAt;
bool handlers, initialized, started, ntp;
int64_t deadline;

bool save(const char *key,int value) {
    nvs_handle_t h;
    if (nvs_open("tamapi3",NVS_READWRITE,&h)!=ESP_OK) return false;
    bool ok=nvs_set_i32(h,key,value)==ESP_OK && nvs_commit(h)==ESP_OK;
    nvs_close(h);
    return ok;
}
bool updateZone(int minutes) {
    if (minutes < -720 || minutes > 840) return false;
    if (zone==minutes) return true;
    if (!save("utc_min",minutes)) return false;
    zone=minutes;
    return true;
}
int64_t epoch() {
    timeval tv{};
    gettimeofday(&tv,nullptr);
    return int64_t(tv.tv_sec)*1000+tv.tv_usec/1000;
}
bool setTime(int64_t ms) {
    timeval tv{};
    tv.tv_sec=ms/1000; tv.tv_usec=(ms%1000)*1000;
    return settimeofday(&tv,nullptr)==0;
}
void radioEvent(void *,esp_event_base_t base,int32_t id,void *) {
    if (base==IP_EVENT && id==IP_EVENT_AP_STAIPASSIGNED) events.fetch_or(Joined);
    if (base==WIFI_EVENT && id==WIFI_EVENT_AP_STADISCONNECTED) events.fetch_or(Left);
    if (base==IP_EVENT && id==IP_EVENT_STA_GOT_IP) events.fetch_or(Online);
    if (base==WIFI_EVENT && id==WIFI_EVENT_STA_DISCONNECTED) events.fetch_or(Lost);
    if (base==WIFI_EVENT && id==WIFI_EVENT_SCAN_DONE) events.fetch_or(ScanDone);
}
void stopTimeService() {
    if (ntp) { esp_sntp_stop(); ntp=false; }
}
void startTimeService(State &s) {
    stopTimeService();
    s.timeReceived=false;
    esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
    esp_sntp_setservername(0,"pool.ntp.org");
    esp_sntp_set_time_sync_notification_cb([](timeval *){events.fetch_or(Synced);});
    esp_sntp_init();
    ntp=true;
}
bool initRadio() {
    if (!station) {
        if (esp_netif_init()!=ESP_OK) return false;
        esp_err_t loop=esp_event_loop_create_default();
        if (loop!=ESP_OK && loop!=ESP_ERR_INVALID_STATE) return false;
        station=esp_netif_create_default_wifi_sta();
        if (!station) return false;
    }
    if (!handlers) {
        if (esp_event_handler_register(WIFI_EVENT,ESP_EVENT_ANY_ID,radioEvent,nullptr)!=ESP_OK ||
            esp_event_handler_register(IP_EVENT,ESP_EVENT_ANY_ID,radioEvent,nullptr)!=ESP_OK) return false;
        handlers=true;
    }
    if (!initialized) {
        wifi_init_config_t cfg=WIFI_INIT_CONFIG_DEFAULT();
        cfg.nvs_enable=0;
        if (esp_wifi_init(&cfg)!=ESP_OK) return false;
        initialized=true;
    }
    return esp_wifi_set_storage(WIFI_STORAGE_RAM)==ESP_OK;
}
bool enable() {
    if (!started) {
        if (!initRadio() ||
            esp_wifi_set_mode(WIFI_MODE_STA)!=ESP_OK || esp_wifi_start()!=ESP_OK) return false;
        started=true;
    }
    return true;
}
void disable(State &s) {
    stopTimeService();
    if (started) {
        esp_wifi_scan_stop();
        esp_wifi_clear_ap_list();
        if (esp_wifi_stop()!=ESP_OK) { s.error=true; return; }
        started=false;
    }
    if (initialized && esp_wifi_deinit()==ESP_OK) initialized=false;
    s.count=0; s.wifi=Wifi::Off; s.ssid[0]=0;
    s.timeReceived=false;
    deadline=0;
    events=0;
}
void scan(State &s) {
    s.count=0;
    if (esp_wifi_scan_start(nullptr,false)!=ESP_OK) { s.wifi=Wifi::Failed; return; }
    s.wifi=Wifi::Scanning;
    deadline=esp_timer_get_time()+15000000;
}
int readNetworks(Network *list) {
    uint16_t count=0;
    int found=0;
    if (esp_wifi_scan_get_ap_num(&count)!=ESP_OK) found=-1;
    for (unsigned i=0;found>=0 && i<count && found<State::Limit;++i) {
        wifi_ap_record_t ap{};
        if (esp_wifi_scan_get_ap_record(&ap)!=ESP_OK) { found=-1; break; }
        if (!ap.ssid[0]) continue;
        bool duplicate=false;
        for (int n=0;n<found;++n)
            duplicate|=!strcmp(list[n].name,reinterpret_cast<char*>(ap.ssid));
        if (duplicate) continue;
        Network &row=list[found++];
        memcpy(row.name,ap.ssid,32); row.name[32]=0;
        row.secure=ap.authmode!=WIFI_AUTH_OPEN;
        row.supported=!row.secure || ap.authmode==WIFI_AUTH_WPA2_PSK ||
            ap.authmode==WIFI_AUTH_WPA_WPA2_PSK || ap.authmode==WIFI_AUTH_WPA3_PSK ||
            ap.authmode==WIFI_AUTH_WPA2_WPA3_PSK;
    }
    esp_wifi_clear_ap_list();
    return found;
}
void results(State &s) {
    int found=readNetworks(s.list);
    s.count=found<0 ? 0 : found;
    s.wifi=found<0 ? Wifi::Failed : Wifi::Idle;
    deadline=0;
}
void connect(const Request &r,State &s) {
    if (!started || !r.ap.supported || !r.ap.name[0]) return;
    wifi_config_t cfg{};
    memcpy(cfg.sta.ssid,r.ap.name,sizeof cfg.sta.ssid);
    memcpy(cfg.sta.password,r.password,sizeof r.password);
    cfg.sta.threshold.authmode=r.ap.secure ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    cfg.sta.pmf_cfg.capable=true;
    cfg.sta.sae_pwe_h2e=WPA3_SAE_PWE_BOTH;
    bool ok=esp_wifi_set_config(WIFI_IF_STA,&cfg)==ESP_OK && esp_wifi_connect()==ESP_OK;
    explicit_bzero(&cfg,sizeof cfg);
    memcpy(s.ssid,r.ap.name,sizeof s.ssid);
    s.wifi=ok ? Wifi::Connecting : Wifi::Failed;
    deadline=ok ? esp_timer_get_time()+20000000 : 0;
}

void readLevels() {
    int levels=portal->levels.exchange(-1);
    if (levels>=0) phoneLevels=levels;
}
void endPhone(State &s,Phone reason) {
    s.code={}; s.hotspot[0]=0; s.secondsLeft=0;
    s.phone=reason;
    if (!portal) return;
    portal->stop(); // Join the HTTP worker before reading its final WiFi choice.
    readLevels();
    if (portal->finish) s.phone=Phone::Done;
    auto &restore=portal->network;
    disable(s);
    if (started) {
        // Keep the context so that the next service tick retries radio shutdown.
        s.phone=Phone::Failed;
        deadline=esp_timer_get_time()+500000;
        return;
    }
    if (restore.action!=Action::Off) {
        if (!enable()) { disable(s); s.error=true; }
        else if (restore.action==Action::Connect) connect(restore,s);
        else scan(s);
    }
    portal->~Portal();
    explicit_bzero(portal,sizeof *portal);
    heap_caps_free(portal);
    portal=nullptr;
    finishAt=0;
}
bool beginPhone(State &s) {
    void *mem=heap_caps_malloc(sizeof(phoneSetup::Portal),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if (!mem) return false;
    portal=new(mem) phoneSetup::Portal{};
    portal->previous=s;
    portal->previous.count=0;
    auto &restore=portal->network;
    restore.action=s.wifi==Wifi::Off ? Action::Off : Action::Enable;
    if (s.wifi==Wifi::Online || s.wifi==Wifi::Connecting) {
        wifi_config_t cfg{};
        if (esp_wifi_get_config(WIFI_IF_STA,&cfg)!=ESP_OK) {
            heap_caps_free(portal); portal=nullptr;
            return false;
        }
        restore.action=Action::Connect;
        memcpy(restore.ap.name,cfg.sta.ssid,32);
        memcpy(restore.password,cfg.sta.password,sizeof restore.password);
        restore.ap.secure=cfg.sta.threshold.authmode!=WIFI_AUTH_OPEN;
        restore.ap.supported=true;
        explicit_bzero(&cfg,sizeof cfg);
    }
    // The station scans only. Disconnect before starting the HTTP server
    // and defer association with a home network until after it has stopped.
    disable(s);
    if (started || !initRadio()) return false;
    if (!accessPoint) accessPoint=esp_netif_create_default_wifi_ap();
    if (!accessPoint || esp_wifi_set_mode(WIFI_MODE_APSTA)!=ESP_OK || !portal->prepare()) return false;
    wifi_config_t cfg{};
    strcpy(reinterpret_cast<char*>(cfg.ap.ssid),portal->name);
    strcpy(reinterpret_cast<char*>(cfg.ap.password),portal->password);
    cfg.ap.authmode=WIFI_AUTH_WPA2_PSK;
    cfg.ap.max_connection=1;
    cfg.ap.channel=6;
    bool ok=esp_wifi_set_config(WIFI_IF_AP,&cfg)==ESP_OK && esp_wifi_start()==ESP_OK;
    explicit_bzero(&cfg,sizeof cfg);
    if (!ok) return false;
    started=true;
    if (!portal->start()) return false;
    strcpy(s.hotspot,portal->name);
    s.code=portal->join;
    s.phone=Phone::Join;
    s.secondsLeft=portal->remaining();
    deadline=esp_timer_get_time()+1000000;
    return true;
}
}

void begin(State &s) {
    nvs_handle_t h;
    if (nvs_open("tamapi3",NVS_READONLY,&h)==ESP_OK) {
        int32_t n;
        if (nvs_get_i32(h,"utc_min",&n)==ESP_OK && n>=-720 && n<=840) zone=n;
        if (nvs_get_i32(h,"follow_clock",&n)==ESP_OK) follow=n==1;
        nvs_close(h);
    }
    s.zone=zone; s.syncGame=follow;
}
int zoneMinutes() { return zone; }
bool setHostTime(int64_t ms,int offset) {
    return ms>=946684800000LL && ms<4102444800000LL && updateZone(offset) && setTime(ms);
}
int localMs() {
    int64_t t=epoch();
    if (t<946598400000LL) return -1;
    return int((t+int64_t(zone)*60000)%Day);
}
bool syncEnabled() { return follow; }
bool setZone(int minutes) { return updateZone(minutes); }
bool setFollow(bool value) {
    if (follow==value) return true;
    if (!save("follow_clock",value)) return false;
    follow=value;
    return true;
}
bool setLocalTime(int minute) {
    int64_t day=(epoch()+int64_t(zone)*60000)/Day;
    if (day<10957) day=10957;
    return minute>=0 && minute<1440 && setTime(day*Day+int64_t(minute-zone)*60000);
}
bool phoneActive() { return portal!=nullptr; }
int takePhoneLevels() {
    int result=phoneLevels;
    phoneLevels=-1;
    return result;
}
bool eventsPending() {
    int64_t limit=deadline;
    return events.load() || (limit && esp_timer_get_time()>=limit) ||
        (portal && (portal->levels>=0 || (portal->finish && !finishAt)));
}
void process(const Request &r,State &s) {
    s.error=false;
    unsigned flags=events.exchange(0);
    if (r.action==Action::StartPhone && !portal) {
        if (!beginPhone(s)) endPhone(s,Phone::Failed);
        return;
    }
    if (r.action==Action::StopPhone) {
        endPhone(s,Phone::Off);
        s.zone=zone; s.syncGame=follow;
        return;
    }
    if (portal) {
        readLevels();
        int found=portal->found.load();
        if (found>=0) s.count=found;
        int64_t now=esp_timer_get_time();
        if (portal->finish && !finishAt) finishAt=now+750000;
        s.secondsLeft=portal->remaining();
        if (!portal->server || !s.secondsLeft || (finishAt && now>=finishAt))
            endPhone(s,portal->server ? Phone::Expired : Phone::Failed);
        else {
            if (flags&Left) { s.phone=Phone::Join; s.code=portal->join; }
            if (flags&Joined) { s.phone=Phone::Browse; s.code=portal->browse; }
            deadline=finishAt ? finishAt : now+1000000;
        }
        s.zone=zone; s.syncGame=follow;
        return;
    }
    if ((flags&ScanDone) && s.wifi==Wifi::Scanning) results(s);
    if ((flags&Online) && s.wifi==Wifi::Connecting) {
        s.wifi=Wifi::Online; deadline=0;
        startTimeService(s);
    }
    if ((flags&Synced) && ntp) s.timeReceived=true;
    if ((flags&Lost) && (s.wifi==Wifi::Online || s.wifi==Wifi::Connecting)) {
        stopTimeService(); s.wifi=Wifi::Failed; deadline=0;
    }
    int64_t limit=deadline;
    if (limit && esp_timer_get_time()>=limit) {
        if (s.wifi==Wifi::Scanning) { esp_wifi_scan_stop(); esp_wifi_clear_ap_list(); }
        if (s.wifi==Wifi::Connecting) esp_wifi_disconnect();
        s.wifi=Wifi::Failed; deadline=0;
    }
    switch (r.action) {
    case Action::Enable:
        if (enable()) scan(s);
        else { disable(s); s.error=true; }
        break;
    case Action::Off: disable(s); break;
    case Action::Scan: if (started) scan(s); break;
    case Action::Connect: connect(r,s); break;
    case Action::Disconnect:
        stopTimeService(); esp_wifi_disconnect(); deadline=0;
        s.wifi=Wifi::Idle; s.ssid[0]=0; s.timeReceived=false;
        break;
    case Action::SetTime: s.error=!setLocalTime(r.value); break;
    case Action::Zone: s.error=!updateZone(r.value); break;
    case Action::SyncGame: s.error=!setFollow(r.value); break;
    case Action::InternetTime: if (s.wifi==Wifi::Online) startTimeService(s); break;
    default: break;
    }
    s.zone=zone; s.syncGame=follow;
}
}

int phoneSetup::scanNearby(Network *list) {
    // Only the HTTP worker calls this, after switching to AP+STA mode. Spend
    // time on the hotspot's channel between probes to keep the phone online.
    wifi_scan_config_t scan{};
    scan.scan_type=WIFI_SCAN_TYPE_ACTIVE;
    scan.scan_time.active.min=30;
    scan.scan_time.active.max=75;
    scan.home_chan_dwell_time=55;
    if (esp_wifi_scan_start(&scan,true)!=ESP_OK) {
        esp_wifi_scan_stop();
        esp_wifi_clear_ap_list();
        return -1;
    }
    return systemSettings::readNetworks(list);
}
