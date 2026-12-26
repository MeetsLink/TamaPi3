// All operations run on the authenticated portal's single HTTP worker.
// The emulator and catalogue are held until httpd_stop joins this worker.
#include "phone_setup.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "mbedtls/sha256.h"
#include "cJSON.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
extern "C" {
#include "module_loader.h"
}

namespace phoneSetup {
namespace {
constexpr const char *files[]={"manifest.json","rom.dat","rom.dat.pages",
                               "game.app.elf","game.app.elf.pages","figures.dat","boot.rgb"};
constexpr const char *stage="/sdcard/.tp-incoming", *previous="/sdcard/.tp-previous";
char active[65]{};
bool changed=false;

void pathFor(char *out,const char *id) {
    snprintf(out,48,"/sdcard/games/%.16s",id);
}
bool exists(const char *path) {
    struct stat s;
    return !stat(path,&s);
}
// Never traverse subdirectories or delete arbitrary files on a user's SD.
bool cleanup(const char *dir) {
    if (!exists(dir)) return true;
    char path[96];
    for (auto name: files) {
        snprintf(path,sizeof path,"%s/%s",dir,name);
        unlink(path);
    }
    return !rmdir(dir);
}
esp_err_t respond(httpd_req_t *r,const char *body,const char *status="200 OK") {
    httpd_resp_set_type(r,"application/json; charset=utf-8");
    httpd_resp_set_status(r,status);
    return httpd_resp_sendstr(r,body);
}
esp_err_t reject(httpd_req_t *r,const char *why) {
    char msg[192];
    snprintf(msg,sizeof msg,"{\"error\":\"%s\"}",why);
    return respond(r,msg,"400 Bad Request");
}

esp_err_t list(httpd_req_t *r) {
    DIR *dir=opendir("/sdcard/games");
    if (!dir) return reject(r,"存储卡不可用");
    httpd_resp_set_type(r,"application/json; charset=utf-8");
    esp_err_t ok=httpd_resp_sendstr_chunk(r,"[");
    unsigned count=0;
    while (ok==ESP_OK) {
        dirent *e=readdir(dir);
        if (!e) break;
        if (strlen(e->d_name)!=16) continue;
        char path[48]; pathFor(path,e->d_name);
        TpPackage game;
        if (tp_package_read(path,&game)!=ESP_OK || strncasecmp(e->d_name,game.identity,16)) continue;
        cJSON *row=cJSON_CreateObject();
        if (!row) { ok=ESP_FAIL; break; }
        cJSON_AddStringToObject(row,"id",game.identity);
        cJSON_AddStringToObject(row,"name",game.name);
        cJSON_AddBoolToObject(row,"active",!strcmp(active,game.identity));
        char *text=cJSON_PrintUnformatted(row);
        cJSON_Delete(row);
        if (count++) ok=httpd_resp_sendstr_chunk(r,",");
        if (ok==ESP_OK) ok=text ? httpd_resp_sendstr_chunk(r,text) : ESP_FAIL;
        cJSON_free(text);
    }
    closedir(dir);
    if (ok==ESP_OK) ok=httpd_resp_sendstr_chunk(r,"]");
    return ok==ESP_OK ? httpd_resp_send_chunk(r,nullptr,0) : ok;
}
bool readExact(httpd_req_t *r,Portal &p,void *out,size_t size) {
    auto *data=static_cast<char*>(out);
    while (size) {
        if (p.finish || !p.remaining()) return false;
        int n=httpd_req_recv(r,data,size);
        if (n<=0) return false;
        data+=n;
        size-=size_t(n);
        p.touched=uint32_t(esp_timer_get_time()/1000);
    }
    return true;
}
bool receiveFile(httpd_req_t *r,Portal &p,unsigned index,uint32_t bytes,char *buf,char hash[65]) {
    char path[96];
    snprintf(path,sizeof path,"%s/%s",stage,files[index]);
    FILE *file=fopen(path,"wb");
    if (!file) return false;
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    bool ok=!mbedtls_sha256_starts(&ctx,0);
    while (ok && bytes) {
        size_t chunk=std::min<uint32_t>(bytes,8192);
        ok=readExact(r,p,buf,chunk) && !mbedtls_sha256_update(&ctx,(uint8_t*)buf,chunk)
            && fwrite(buf,1,chunk,file)==chunk;
        bytes-=chunk;
    }
    ok=ok && !fflush(file) && !fsync(fileno(file));
    ok=!fclose(file) && ok;
    uint8_t digest[32];
    ok=ok && !mbedtls_sha256_finish(&ctx,digest);
    mbedtls_sha256_free(&ctx);
    if (ok) for (int i=0;i<32;++i) snprintf(hash+i*2,3,"%02x",digest[i]);
    return ok;
}
const char *install(httpd_req_t *r,Portal &p,char *buf) {
    uint32_t sizes[6];
    if (r->content_len<28 || !readExact(r,p,sizes,sizeof sizes)) return "文件头不完整";
    uint64_t total=28;
    for (unsigned i=0;i<6;++i) {
        if ((!sizes[i] && i!=5) || sizes[i]>(16u<<20)) return "文件大小错误";
        total+=sizes[i];
    }
    if (sizes[0]>8192 || sizes[2]>8240 || sizes[4]>8240 || total!=r->content_len)
        return "包长度错误";
    if (!cleanup(stage) || mkdir(stage,0755)) return "存储卡不可写";
    char digest[65];
    if (!receiveFile(r,p,0,sizes[0],buf,digest)) return "无法保存清单";
    buf[sizes[0]]=0;
    int depth=0;
    for (unsigned j=0;j<sizes[0];++j) {
        if ((buf[j]=='{' || buf[j]=='[') && ++depth>8) return "清单嵌套过深";
        if ((buf[j]=='}' || buf[j]==']') && --depth<0) return "清单错误";
    }
    TpPackage game;
    if (tp_package_read(stage,&game)!=ESP_OK || game.format<2 || game.rom_bytes!=sizes[1] ||
        game.module_bytes!=sizes[3] || game.figure_bytes!=sizes[5]) return "游戏清单不兼容";
    if (!strcmp(active,game.identity)) return "请先切换到其他游戏";
    char target[48]; pathFor(target,game.identity);
    bool update=exists(target);
    if (update) {
        TpPackage old;
        if (tp_package_read(target,&old)!=ESP_OK || strcmp(game.identity,old.identity))
            return "游戏目录冲突";
    }
    char figures[65]{};
    if (sizes[5]) {
        auto *root=cJSON_Parse(buf);
        auto *value=cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(
            cJSON_GetObjectItemCaseSensitive(root,"files"),files[5]),"sha256");
        if (cJSON_IsString(value) && strlen(value->valuestring)==64) strcpy(figures,value->valuestring);
        cJSON_Delete(root);
    }
    const char *expected[]={nullptr,game.identity,game.rom_index_hash,game.module_hash,game.module_index_hash,figures};
    for (unsigned i=1;i<6;++i) {
        if (!sizes[i]) continue;
        if (!receiveFile(r,p,i,sizes[i],buf,digest)) return "写入失败，请检查卡空间和连接";
        if (strcmp(digest,expected[i])) return "文件校验失败";
    }
    if (exists(previous) || (update && rename(target,previous))) return "无法暂存旧版本";
    if (rename(stage,target)) {
        if (update) rename(previous,target);
        return "安装失败";
    }
    changed=true;
    if (update) cleanup(previous);
    return nullptr;
}
}
void protectGame(const char *identity) { strcpy(active,identity); }
bool catalogChanged() { bool result=changed; changed=false; return result; }

void recoverGames() {
    mkdir("/sdcard/games",0755);
    cleanup(stage);
    if (!exists(previous)) return;
    TpPackage game;
    if (tp_package_read(previous,&game)==ESP_OK) {
        char path[48]; pathFor(path,game.identity);
        if (!exists(path)) { rename(previous,path); return; }
    }
    cleanup(previous);
}
esp_err_t games(httpd_req_t *r,Portal &p) {
    if (r->method==HTTP_GET) return list(r);
    char magic[4];
    if (r->content_len<4 || !readExact(r,p,magic,4)) return reject(r,"文件不完整");
    if (!memcmp(magic,"TPD1",4) && r->content_len==68) {
        char id[65]{},path[48];
        if (!readExact(r,p,id,64) || strspn(id,"0123456789abcdef")!=64 || !strcmp(id,active))
            return reject(r,"当前游戏无法移除");
        pathFor(path,id);
        TpPackage game;
        if (tp_package_read(path,&game)!=ESP_OK || strcmp(id,game.identity) ||
            exists(previous) || rename(path,previous)) return reject(r,"无法移除游戏");
        changed=true;
        cleanup(previous);
    } else if (!memcmp(magic,"TPG1",4)) {
        char *buf=(char*)heap_caps_malloc(8193,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        if (!buf) return reject(r,"可用内存不足");
        const char *error=install(r,p,buf);
        free(buf);
        if (error) { cleanup(stage); return reject(r,error); }
    } else return reject(r,"请选择 .tpgame 文件");
    return respond(r,"{\"ok\":true}");
}
}

