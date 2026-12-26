#pragma once
#include "system_settings.h"
#include "esp_http_server.h"
#include <atomic>

namespace phoneSetup {
using namespace systemSettings;
constexpr uint32_t IdleMs=5*60*1000, MaxMs=15*60*1000;

// The HTTP worker owns the pending network change until httpd_stop joins it.
// Keep the credentials and the QR codes in RAM only.
struct Portal {
    char name[20]{}, password[17]{}, token[25]{};
    PhoneCode join, browse;
    httpd_handle_t server=nullptr;
    Request network{};
    State previous{};
    unsigned scanId=0;
    std::atomic<int> found{-1};
    std::atomic<int> levels{-1};
    std::atomic<uint32_t> touched{0};
    std::atomic<bool> finish{false};
    uint32_t opened=0;
    int volume=0, light=0;
    bool prepare();
    bool start();
    void stop();
    int remaining() const;
};
int applyJson(Portal &p,const char *data,bool &finish);
int scanNearby(Network *list);
esp_err_t games(httpd_req_t *r, Portal &p);
void protectGame(const char *identity);
void recoverGames();
bool catalogChanged();
}

