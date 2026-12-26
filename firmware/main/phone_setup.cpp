#include "phone_setup.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "qrcodegen.h"
#include "cJSON.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
extern "C" {
#include "board.h"
#include "tamago_lcd.h"
extern const char _binary_phone_html_start[], _binary_phone_html_end[];
}

namespace phoneSetup {
namespace {
uint32_t nowMs() { return uint32_t(esp_timer_get_time()/1000); }

void hex(char *output,size_t digits) {
    uint8_t random[12];
    esp_fill_random(random,digits/2);
    for (size_t i=0;i<digits;++i)
        output[i]="0123456789abcdef"[(random[i/2]>>(4*(i&1)))&15];
    output[digits]=0;
    explicit_bzero(random,sizeof random);
}

bool encode(const char *text,PhoneCode &code) {
    uint8_t work[qrcodegen_BUFFER_LEN_FOR_VERSION(4)];
    static_assert(sizeof work==sizeof code.dots);
    bool ok=qrcodegen_encodeText(text,work,code.dots,qrcodegen_Ecc_MEDIUM,1,4,qrcodegen_Mask_AUTO,true);
    explicit_bzero(work,sizeof work);
    return ok;
}

esp_err_t reply(httpd_req_t *r,const char *body,const char *status="200 OK") {
    httpd_resp_set_status(r,status);
    httpd_resp_set_type(r,"application/json; charset=utf-8");
    return httpd_resp_sendstr(r,body);
}

bool header(httpd_req_t *r,const char *key,const char *value) {
    char buf[64];
    return httpd_req_get_hdr_value_str(r,key,buf,sizeof buf)==ESP_OK && !strcmp(buf,value);
}

bool integer(cJSON *root,const char *key,double lo,double hi,double &out) {
    const auto *item=cJSON_GetObjectItemCaseSensitive(root,key);
    if (!cJSON_IsNumber(item)) return false;
    double x=item->valuedouble;
    if (!(x>=lo && x<=hi && std::floor(x)==x)) return false;
    out=x;
    return true;
}

const char *field(cJSON *root,const char *key) {
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root,key));
}

int apply(Portal &p,cJSON *obj,bool &finish) {
    const char *op=field(obj,"op");
    if (!op) return 400;
    if (!strcmp(op,"finish")) {
        const char *mode=field(obj,"wifi");
        if (!mode) return 400;
        if (!strcmp(mode,"join")) {
            const char *key=field(obj,"password");
            double id;
            if (!p.scanId || !p.previous.count ||
                !integer(obj,"id",p.scanId,p.scanId+p.previous.count-1,id)) return 400;
            const Network &ap=p.previous.list[unsigned(id)-p.scanId];
            if (!ap.supported || !key || strlen(key)>63 ||
                (ap.secure ? strlen(key)<8 : *key!=0)) return 400;
            p.network={};
            p.network.action=Action::Connect;
            p.network.ap=ap;
            strcpy(p.network.password,key);
        } else if (!strcmp(mode,"off")) p.network.action=Action::Off;
        else if (!strcmp(mode,"on")) p.network.action=Action::Enable;
        else if (strcmp(mode,"keep")) return 400;
        finish=true;
        return 200;
    }
    if (!strcmp(op,"levels")) {
        double v,b,l;
        if (!integer(obj,"volume",0,100,v) || !integer(obj,"light",5,100,b) ||
            !integer(obj,"style",0,TP_LCD_STYLES-1,l)) return 400;
        if (tp_board_set_lcd_style(unsigned(l))!=ESP_OK ||
            tp_board_save_levels(unsigned(v),unsigned(b))!=ESP_OK) return 500;
        p.volume=int(v); p.light=int(b);
        p.levels=(int(v)<<8)|int(b);
        return 200;
    }
    if (!strcmp(op,"clock")) {
        double z,t=0;
        const char *mode=field(obj,"mode");
        auto *sync=cJSON_GetObjectItemCaseSensitive(obj,"sync");
        if (!mode || !integer(obj,"zone",-720,840,z) || int(z)%15 || !cJSON_IsBool(sync)) return 400;
        if (!strcmp(mode,"phone")) {
            if (!integer(obj,"epoch",946684800000.,4102444799999.,t)) return 400;
        } else if (!strcmp(mode,"manual")) {
            if (!integer(obj,"minute",0,1439,t)) return 400;
        } else if (strcmp(mode,"keep")) return 400;
        if (!setZone(int(z)) || (!strcmp(mode,"phone") && !setHostTime(int64_t(t),int(z))) ||
            (!strcmp(mode,"manual") && !setLocalTime(int(t))) || !setFollow(cJSON_IsTrue(sync))) return 500;
        return 200;
    }
    return 400;
}

esp_err_t status(httpd_req_t *r,Portal &p) {
    auto *json=cJSON_CreateObject();
    if (!json) return ESP_ERR_NO_MEM;
    cJSON_AddNumberToObject(json,"volume",p.volume);
    cJSON_AddNumberToObject(json,"light",p.light);
    cJSON_AddNumberToObject(json,"style",tp_board_lcd_style());
    cJSON_AddNumberToObject(json,"zone",zoneMinutes());
    cJSON_AddNumberToObject(json,"local",localMs());
    cJSON_AddBoolToObject(json,"sync",syncEnabled());
    cJSON_AddStringToObject(json,"wifi",p.previous.wifi==Wifi::Off ? "已关闭" :
        p.previous.wifi==Wifi::Online ? p.previous.ssid : "已开启，未连接");
    auto *body=cJSON_PrintUnformatted(json);
    cJSON_Delete(json);
    esp_err_t result=body ? reply(r,body) : ESP_ERR_NO_MEM;
    cJSON_free(body);
    return result;
}

esp_err_t scan(httpd_req_t *r,Portal &p) {
    // Reuse the session's WiFi list and invalidate every previous selection,
    // including on scan failure. The browser never supplies the SSID or auth mode.
    p.scanId+=State::Limit;
    p.previous.count=0;
    int count=scanNearby(p.previous.list);
    p.found=count<0 ? 0 : count;
    if (count<0) return reply(r,"{}","503 Scan Failed");
    auto *list=cJSON_CreateArray();
    if (!list) return ESP_ERR_NO_MEM;
    for (int i=0;i<count;++i) {
        const auto &ap=p.previous.list[i];
        auto *item=cJSON_CreateObject();
        if (!item) { cJSON_Delete(list); return ESP_ERR_NO_MEM; }
        cJSON_AddItemToArray(list,item);
        cJSON_AddNumberToObject(item,"id",p.scanId+i);
        cJSON_AddStringToObject(item,"name",ap.name);
        cJSON_AddBoolToObject(item,"secure",ap.secure);
        cJSON_AddBoolToObject(item,"supported",ap.supported);
    }
    auto *body=cJSON_PrintUnformatted(list);
    cJSON_Delete(list);
    if (!body) return ESP_ERR_NO_MEM;
    p.previous.count=count;
    esp_err_t result=reply(r,body);
    cJSON_free(body);
    return result;
}

// Only flat objects are used. Bound JSON parser recursion on the HTTP task
// without forbidding punctuation in WiFi credentials.
bool flatObject(const char *text) {
    bool quoted=false,seen=false;
    for (const char *c=text;*c;++c) {
        if (quoted && *c=='\\') {
            if (!c[1] || !strncmp(c,"\\u0000",6)) return false;
            ++c;
        } else if (*c=='"') quoted=!quoted;
        else if (!quoted && *c=='[') return false;
        else if (!quoted && *c=='{') {
            if (seen) return false;
            seen=true;
        }
    }
    return seen && !quoted;
}

esp_err_t handle(httpd_req_t *r) {
    auto &p=*static_cast<Portal*>(r->user_ctx);
    httpd_resp_set_hdr(r,"Cache-Control","no-store");
    httpd_resp_set_hdr(r,"Referrer-Policy","no-referrer");
    httpd_resp_set_hdr(r,"X-Frame-Options","DENY");
    if (!header(r,"Host","192.168.4.1") || p.finish || !p.remaining())
        return reply(r,"{}","403 Forbidden");
    if (!strcmp(r->uri,"/")) {
        httpd_resp_set_type(r,"text/html; charset=utf-8");
        return httpd_resp_send(r,_binary_phone_html_start,_binary_phone_html_end-_binary_phone_html_start);
    }
    // The fragment in the second QR stays in the browser. Only same-origin JS
    // can present it in this custom header; never put it in a request URL.
    if (!header(r,"X-TamaPi",p.token)) return reply(r,"{}","403 Forbidden");
    if (!strcmp(r->uri,"/api/games")) {
        p.touched=nowMs();
        return games(r,p);
    }
    if (r->method==HTTP_GET) {
        p.touched=nowMs();
        if (!strcmp(r->uri,"/api/scan")) return scan(r,p);
        return status(r,p);
    }
    if (!header(r,"Content-Type","application/json") || !r->content_len || r->content_len>512)
        return reply(r,"{}","400 Bad Request");
    char data[513]{};
    size_t used=0;
    while (used<r->content_len) {
        int n=httpd_req_recv(r,data+used,r->content_len-used);
        if (n<=0) { explicit_bzero(data,sizeof data); return ESP_FAIL; }
        used+=size_t(n);
    }
    bool finish=false;
    int result=strlen(data)==used ? applyJson(p,data,finish) : 400;
    explicit_bzero(data,sizeof data);
    if (result!=200) return reply(r,"{}",result==400 ? "400 Bad Request" : "500 Save Failed");
    p.touched=nowMs();
    esp_err_t sent=reply(r,"{\"ok\":true}");
    if (finish) p.finish=true;
    return sent;
}
}

int applyJson(Portal &p,const char *data,bool &finish) {
    cJSON *obj=nullptr;
    if (flatObject(data))
        obj=cJSON_ParseWithLengthOpts(data,strlen(data)+1,nullptr,true);
    int result=obj ? apply(p,obj,finish) : 400;
    if (obj) {
        auto *pass=cJSON_GetObjectItemCaseSensitive(obj,"password");
        if (cJSON_IsString(pass)) explicit_bzero(pass->valuestring,strlen(pass->valuestring));
        cJSON_Delete(obj);
    }
    return result;
}

bool Portal::prepare() {
    char data[80];
    strcpy(name,"TamaPi3-");
    hex(name+8,4); hex(password,16); hex(token,24);
    snprintf(data,sizeof data,"WIFI:T:WPA;S:%s;P:%s;;",name,password);
    bool ok=encode(data,join);
    snprintf(data,sizeof data,"http://192.168.4.1/#%s",token);
    ok=ok && encode(data,browse);
    explicit_bzero(data,sizeof data);
    return ok;
}

bool Portal::start() {
    opened=nowMs(); touched=opened;
    volume=tp_board_volume(); light=tp_board_brightness();
    httpd_config_t cfg=HTTPD_DEFAULT_CONFIG();
    cfg.max_open_sockets=3;
    cfg.lru_purge_enable=true;
    cfg.stack_size=8192;
    cfg.recv_wait_timeout=3; cfg.send_wait_timeout=3;
    if (httpd_start(&server,&cfg)!=ESP_OK) { server=nullptr; return false; }
    for (int i=0;i<6;++i) {
        httpd_uri_t route{};
        route.uri=i>=4 ? "/api/games" : i==3 ? "/api/scan" : i ? "/api" : "/";
        route.method=i==2 || i==5 ? HTTP_POST : HTTP_GET;
        route.handler=handle;
        route.user_ctx=this;
        if (httpd_register_uri_handler(server,&route)!=ESP_OK) return false;
    }
    return true;
}

void Portal::stop() {
    if (server) { httpd_stop(server); server=nullptr; }
}

int Portal::remaining() const {
    uint32_t last=touched,now=nowMs();
    uint32_t idle=now-last,total=now-opened;
    if (idle>=IdleMs || total>=MaxMs) return 0;
    return int((std::min(IdleMs-idle,MaxMs-total)+999)/1000);
}
}

