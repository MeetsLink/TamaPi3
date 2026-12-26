#include <algorithm>
#include <cstdio>
#include <cstdarg>
#include "ble_management.h"
#include <cstdlib>
#include <cstring>
#include <cinttypes>
#include <cctype>
#include <cerrno>
#include <initializer_list>
#include <unistd.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_app_desc.h"
#include "esp_flash.h"
#include "esp_mac.h"
#include "esp_psram.h"
#include "esp_vfs_fat.h"
#include "cJSON.h"
#include "nvs_flash.h"
#include "esp_rom_crc.h"
#include "mbedtls/sha256.h"
#include "mbedtls/base64.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#include "miniz.h"
extern "C" {
#include "board.h"
#include "ble_ir.h"
#include "fast_memory.h"
#include "module_loader.h"
}
#include "settings_controls.h"
#include "game_standby.h"
#include "system_settings.h"
#include "phone_setup.h"
#include "audio_cue.h"
#include "switcher.h"
#include "first_play.h"
#include "save_store.h"
#include "boot_preview.h"
#include "tamago_figures.h"

namespace {
constexpr unsigned MaxPackages = 64;
TpPackage *packages;
unsigned packageCount, selected;
TpSession *session;
TpLoadedModule module;
TamagoFigures figures;
char activeIdentity[65];
bool menuOpen = true;
bool stagedSession;
BootPreview *bootPreview;
unsigned bootRemaining;
bool menuWaitRelease = true;
bool packageTransfer;
bool rawTransfer;
bool firmwareTransfer;
int64_t transferDeadline;
SettingsControls controls;
char menuStatus[96] = "请插入游戏存储卡";
uint64_t gameMilliseconds;
uint64_t nativeMicroseconds;
uint8_t replayButtons;
unsigned replayMilliseconds;
int64_t nextMillisecond, lastDisplay, lastSave;
GameStandby standby;
bool powerReady;
unsigned standbyEntries;
int64_t nextClockCheck;

void syncGameClock(int64_t now) {
    if (now<nextClockCheck) return;
    nextClockCheck=now+1000000;
    if (module.tamago_run || !systemSettings::syncEnabled()) return;
    int local=systemSettings::localMs();
    Emu *e=tp_session_machine(session);
    // Updating an RTC during the game's own clock adjustment can tear a
    // multi-byte date or time. Wait until the registers have been released.
    uint32_t seconds=e ? periph_rtc_get(e) : 0;
    if (local<0 || !seconds) return;
    int guest=int(seconds%86400)*1000+int(e->rtc_cyc);
    // Account for slices which are about to run after light sleep.
    int lag=int(std::clamp<int64_t>((now-nextMillisecond)/1000,0,60000));
    int expected=(local+systemSettings::Day-lag)%systemSettings::Day;
    if (std::abs(systemSettings::distance(expected,guest))>1000)
        systemSettings::setDigits(e->ioram,e->rtc_cyc,expected);
}

void leaveStandby()
{
    if (standby.active()) {
        tp_board_audio_standby(false);
        switcher::standby(false);
    }
    standby.reset();
}

void gameAudio(bool running, uint8_t buttons)
{
    const auto *pcm=tp_session_pcm(session);
    const auto *machine=tp_session_machine(session);
    bool dark=powerReady && running && !module.tamago_run &&
        (!machine->lcd.sleep_out || !machine->lcd.disp_on);
    bool busy=dark && (buttons || replayMilliseconds || usb_serial_jtag_is_connected() ||
        !tp_ble_idle() || !switcher::allowStandby());
    bool wasActive=standby.active();
    standby.update(dark,busy,pcm,TpAudioBlock);
    if (wasActive!=standby.active()) {
        if (standby.active()) ++standbyEntries;
        switcher::standby(standby.active());
        tp_board_audio_standby(standby.active());
    }
    // Restore the output before submitting the first audible guest millisecond.
    if (!standby.active()) tp_board_audio(pcm,buttons);
}

void *allocate(size_t bytes, bool fast)
{
    if (fast) {
        void *p = tp_fast_alloc(bytes);
        if (p) return p;
        printf("SESSION_MEMORY psram_fallback=%u internal_largest=%u\n", unsigned(bytes),
            unsigned(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
    }
    return heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

TpSession *openGameSession(const char *rom, const char *save, const TpPackage &package)
{
    TpSession *opened = tp_session_open_profile(rom, save, package.identity, package.profile, {allocate, tp_fast_free});
    // UI buffers, module and session are already allocated. Leave room for the
    // saved-frame preview, Bluetooth and temporary allocations during play.
    constexpr size_t reserve = 256u * 1024u;
    size_t available = heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (available > reserve) tp_session_expand_rom_cache(opened, available - reserve);
    return opened;
}

bool runGameMillisecond(TpSession *running, uint8_t buttons)
{
    if (running == session && figures.tick(gameMilliseconds))
        switcher::figureState(figures.inserted, figures.pending);
    if (module.tamago_run) return tp_session_tamago_millisecond(running, module.tamago_run, buttons);
    return tp_session_millisecond(running, module.api.run, buttons);
}

void closeGameModule()
{
    free(bootPreview);
    bootPreview=nullptr;
    bootRemaining=0;
    figures.close();
    switcher::figureCatalog(figures);
    tp_module_unload(&module);
}

int activeIndex()
{
    if (session) for (unsigned i=0; i<packageCount; ++i)
        if (!strcmp(activeIdentity,packages[i].identity)) return int(i);
    return -1;
}

void redrawMenu()
{
    switcher::status(menuStatus);
}

void scanPackages()
{
    packageCount = 0;
    DIR *directory = opendir("/sdcard/games");
    if (!directory) { selected=0; switcher::catalog(packages,0,0); return; }
    while (dirent *entry = readdir(directory)) {
        if (entry->d_name[0] == '.') continue;
        char path[192];
        int bytes = snprintf(path, sizeof path, "/sdcard/games/%s", entry->d_name);
        if (bytes <= 0 || static_cast<size_t>(bytes) >= sizeof path) continue;
        TpPackage candidate;
        if (tp_package_read(path, &candidate) != ESP_OK) continue;
        bool duplicate = false;
        for (unsigned i = 0; i < packageCount; ++i)
            duplicate |= !strcmp(candidate.identity, packages[i].identity);
        if (!duplicate && packageCount < MaxPackages) packages[packageCount++] = candidate;
    }
    closedir(directory);
    // Probe once per scan, on the loader core, outside the display lock.
    unsigned ready=0;
    for (unsigned i=0;i<packageCount;++i) {
        saveStore::Directory dir;
        if (!dir.init("/sdcard/saves",packages[i].identity) || !dir.recover()) {
            printf("SAVE recovery needed %s\n",packages[i].identity);
            continue;
        }
        packages[i].unopened=firstPlay::unopened("/sdcard/saves",packages[i].identity);
        if (ready!=i) packages[ready]=packages[i];
        ++ready;
    }
    packageCount=ready;
    if (selected >= packageCount) selected = 0;
    int playing=activeIndex();
    if (playing>=0) selected=unsigned(playing);
    switcher::catalog(packages,packageCount,selected);
    if (menuOpen && playing>=0) switcher::show(playing,session,false);
}

void pauseForMenu()
{
    leaveStandby();
    bool animate = !menuOpen;
    tp_ble_pause();
    menuOpen = true;
    menuWaitRelease = true;
    tp_board_audio_reset();
    figures.cancel();
    switcher::show(activeIndex(),session,animate);
    strcpy(menuStatus, "");
    redrawMenu();
}

void resumeGame()
{
    int index=activeIndex();
    switcher::hide(session,index);
    if (index>=0 && packages[index].unopened) {
        packages[index].unopened=false;
        if (!firstPlay::record("/sdcard/saves",activeIdentity)) puts("FIRST_PLAY marker write failed");
    }
    stagedSession=false;
    replayMilliseconds = 0;
    Emu *machine = tp_session_machine(session);
    if (machine && machine->stopped && (machine->stop_code == TP_STOP_UNKNOWN_PC || machine->stop_code == TP_STOP_CODE_CHANGED)) {
        printf("RETRY_TRANSLATED_PC pc=%08" PRIx32 " reason=%08" PRIx32 " native_pending=%u\n",
            machine->pc, machine->stop_code, unsigned(machine->ext_count));
        machine->stopped = false;
        machine->stop_pc = machine->stop_code = 0;
    }
    menuWaitRelease = true;
    controls.closeConfirmed();
    menuOpen = false;
    if (machine && (tp_session_profile(session) == TP_MACHINE_IDL ||
                    tp_session_profile(session) == TP_MACHINE_PLUS_COLOR))
        tp_ble_play(machine, module.bind_ir);
    tp_board_audio_reset();
    bootRemaining=0;
    if (bootPreview) {
        bootRemaining=tp_boot_frame_ms(tp_session_profile(session))-bootPreview->elapsed;
        for (unsigned i=0;i<bootPreview->blocks;++i) tp_board_audio(bootPreview->audio[i],0);
        free(bootPreview);
        bootPreview=nullptr;
    }
    nextMillisecond = esp_timer_get_time();
    nextClockCheck = 0;
    lastDisplay = lastSave = nextMillisecond;
    if (!bootRemaining) switcher::presentGame(session, true);
}

bool stageBoot(const TpPackage &game)
{
    bootPreview=static_cast<BootPreview*>(heap_caps_malloc(sizeof(BootPreview),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    if (!bootPreview) return true; // A low-memory device can still play the game.
    bool cached=bootPreview->read(game.directory,game.identity,
        [](const uint8_t *data,size_t size,const uint8_t *expected) {
            uint8_t digest[32];
            return !mbedtls_sha256(data,size,digest,0) && !memcmp(expected,digest,32);
        });
    int64_t start=esp_timer_get_time(),yielded=start;
    bool ok=bootPreview->prepare(session,cached,[&] {
        // The staged module is not connected to IR, buttons, or a save worker.
        bool running=module.tamago_run ? tp_session_tamago_millisecond(session,module.tamago_run,0)
                                       : tp_session_millisecond(session,module.api.run,0);
        int64_t now=esp_timer_get_time();
        if (now-yielded>=12000) { vTaskDelay(1); yielded=now; }
        return running;
    },[&] { return esp_timer_get_time()-start<200000; });
    printf("BOOT_FRAME cached=%d elapsed_ms=%u pcm_ms=%u time_us=%" PRId64 "\n",
        cached,bootPreview->elapsed,bootPreview->blocks,esp_timer_get_time()-start);
    return ok;
}

// Compare the actual loaded module to the browser's independently captured
// cold boot. Use a disposable session, never the player's working directory.
bool verifyExperimental(const TpPackage &game, const char *romPath)
{
    const char *temporary="/sdcard/.tp-rom-check";
    TpSession *probe=openGameSession(romPath,temporary,game);
    bool ok=probe && module.rom_index &&
        tp_session_set_rom_verifier(probe,tp_page_index_rom_verify,module.rom_index) &&
        tp_compare_boot(probe,&game.probe,runGameMillisecond,[] { vTaskDelay(1); },
            [](TpSession *s,uint8_t *digest) {
                constexpr size_t bytes=128*128*sizeof(uint16_t);
                auto *pixels=static_cast<uint16_t*>(heap_caps_malloc(bytes,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
                bool matched=pixels && tp_session_preview(s,pixels) &&
                    !mbedtls_sha256(reinterpret_cast<uint8_t*>(pixels),bytes,digest,0);
                free(pixels);
                return matched;
            });
    tp_session_close(probe);
    rmdir(temporary);
    printf("ROM_CHECK %.16s result=%s\n",game.identity,ok?"ok":"failed");
    return ok;
}

bool activate(unsigned index, bool inspect = false, bool fromSwitcher = false)
{
    if (index >= packageCount) return false;
    if (session && !strcmp(activeIdentity, packages[index].identity)) {
        if (inspect) { pauseForMenu(); puts("INSPECTING"); return true; }
        if (!tp_session_machine(session)->stopped) { if (!fromSwitcher) resumeGame(); return true; }
    }
    if (!menuOpen) pauseForMenu();
    if (session && !stagedSession && !tp_session_save(session)) {
        strcpy(menuStatus, "保存失败");
        if (!fromSwitcher) redrawMenu();
        return false;
    }
    if (session) switcher::invalidate(activeIdentity);
    tp_ble_pause();
    tp_board_audio_reset();
    tp_session_close(session);
    session = nullptr;
    stagedSession=false;
    activeIdentity[0] = 0;
    closeGameModule();
    strcpy(menuStatus, "正在加载");
    if (!fromSwitcher) redrawMenu();
    esp_err_t result = tp_module_load(packages + index, &module);
    if (result != ESP_OK) {
        snprintf(menuStatus, sizeof menuStatus, "加载失败 %s", esp_err_to_name(result));
        if (!fromSwitcher) redrawMenu();
        return false;
    }
    char romPath[224], savePath[192];
    snprintf(romPath, sizeof romPath, "%s/rom.dat", packages[index].directory);
    mkdir("/sdcard/saves", 0755);
    snprintf(savePath, sizeof savePath, "/sdcard/saves/%s", packages[index].identity);
    if (packages[index].format == 3 && !verifyExperimental(packages[index],romPath)) {
        strcpy(menuStatus, "游戏启动失败");
        closeGameModule();
        if (!fromSwitcher) redrawMenu();
        return false;
    }
    strcpy(menuStatus, "正在准备存储");
    if (!fromSwitcher) redrawMenu();
    int64_t storageStarted = esp_timer_get_time();
    session = openGameSession(romPath, savePath, packages[index]);
    printf("LOAD_PHASE storage_open_us=%" PRId64 "\n", esp_timer_get_time() - storageStarted);
    if (!session) {
        strcpy(menuStatus, "游戏内存不足");
        closeGameModule();
        if (!fromSwitcher) redrawMenu();
        return false;
    }
    if (module.rom_index && !tp_session_set_rom_verifier(session, tp_page_index_rom_verify, module.rom_index)) {
        strcpy(menuStatus, "游戏文件校验失败");
        tp_session_close(session);
        session = nullptr;
        closeGameModule();
        if (!fromSwitcher) redrawMenu();
        return false;
    }
    strcpy(menuStatus, "正在恢复进度");
    if (!fromSwitcher) redrawMenu();
    storageStarted = esp_timer_get_time();
    bool restored=tp_session_restore(session);
    bool cold=fromSwitcher && packages[index].unopened && !restored;
    bool ok=!tp_session_error(session) && (!cold || stageBoot(packages[index]));
    printf("LOAD_PHASE restore_us=%" PRId64 "\n", esp_timer_get_time() - storageStarted);
    if (!ok) {
        strcpy(menuStatus, cold ? "游戏启动失败" : "进度恢复失败");
        tp_session_close(session);
        session = nullptr;
        closeGameModule();
        if (!fromSwitcher) redrawMenu();
        return false;
    }
    if (!figures.open(packages[index], module.tamago_figure))
        printf("FIGURES_INVALID %s\n", packages[index].identity);
    switcher::figureCatalog(figures);
    strcpy(activeIdentity, packages[index].identity);
    nativeMicroseconds = 0;
    selected = index;
    if (fromSwitcher) { stagedSession=true; return true; }
    if (inspect) { pauseForMenu(); puts("INSPECTING"); return true; }
    resumeGame();
    printf("RUNNING %u %s executable=%p psram_free=%u\n", index, packages[index].name,
        module.tamago_run ? reinterpret_cast<void *>(module.tamago_run) : reinterpret_cast<void *>(module.api.run),
        unsigned(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
    return true;
}

void importOriginalFlash(unsigned index)
{
    if (index < packageCount && packages[index].profile == TP_MACHINE_TAMAGO) {
        puts("ERROR original Flash import requires an S1C33 package");
        return;
    }
    if (packageTransfer || index >= packageCount || !activate(index, true)) { puts("ERROR open original game for import"); return; }
    if (!tp_session_save(session)) { puts("ERROR save current progress before import"); return; }
    char romPath[224], archive[224], savePath[192], candidatePath[192], backupPath[192];
    uint64_t stamp = uint64_t(esp_timer_get_time());
    snprintf(romPath, sizeof romPath, "%s/rom.dat", packages[index].directory);
    snprintf(archive, sizeof archive, "%s/original-flash-seed.dat", packages[index].directory);
    snprintf(savePath, sizeof savePath, "/sdcard/saves/%s", activeIdentity);
    snprintf(candidatePath, sizeof candidatePath, "/sdcard/saves/%s.import-%" PRIx64, activeIdentity, stamp);
    snprintf(backupPath, sizeof backupPath, "/sdcard/saves/%s.before-import-%" PRIx64, activeIdentity, stamp);
    tp_board_audio_reset();
    tp_session_close(session); session = nullptr;
    strcpy(menuStatus, "正在导入存档"); redrawMenu();
    TpSession *candidate = tp_session_open_profile(romPath, candidatePath, activeIdentity,
        packages[index].profile, {allocate, tp_fast_free});
    bool ok = candidate && (!module.rom_index || tp_session_set_rom_verifier(candidate, tp_page_index_rom_verify, module.rom_index))
        && tp_session_import_flash(candidate, archive)
        && tp_session_commit_import(candidate, savePath, backupPath);
    tp_session_close(candidate);
    rmdir(candidatePath);
    session = openGameSession(romPath, savePath, packages[index]);
    bool restored = session && (!module.rom_index || tp_session_set_rom_verifier(session, tp_page_index_rom_verify, module.rom_index))
        && tp_session_restore(session) && !tp_session_error(session);
    if (!restored) {
        if (session) switcher::invalidate(activeIdentity);
        tp_session_close(session); session = nullptr;
        activeIdentity[0] = 0; closeGameModule();
        strcpy(menuStatus, "存档需要恢复"); redrawMenu();
        puts("ERROR restoring after original Flash import"); return;
    }
    nativeMicroseconds = 0;
    resumeGame();
    if (ok) printf("IMPORTED %u backup=%s\n", index, backupPath);
    else puts("ERROR import failed; previous progress restored");
}

void printFrameRows(const Emu *machine, unsigned first, unsigned count)
{
    for (unsigned y = first; y < first + count; ++y) {
        char row[513];
        for (unsigned x = 0; x < 128; ++x) snprintf(row + x * 4, 5, "%04x", machine->lcd.gram[y][x]);
        puts(row);
    }
}

void printFrame()
{
    if (!session) { puts("ERROR no game session"); return; }
    Emu *machine = tp_session_machine(session);
    printf("FRAME 128 128 %u %u %u\n", machine->lcd.sleep_out && machine->lcd.disp_on,
        machine->lcd.inverted, !!(machine->lcd.madctl & 8));
    printFrameRows(machine, 0, 128);
    puts("END-FRAME");
}

void dumpOriginalRam(unsigned start, unsigned count)
{
    Emu *machine = tp_session_machine(session);
    unsigned size = module.tamago_run ? TP_TAMAGO_WRAM_BYTES : A0RAM_MAX;
    if (!machine || start >= size || !count || count > size - start) {
        puts("ERROR invalid original RAM range"); return;
    }
    printf("RAM %u %u\n", start, count);
    for (unsigned offset = 0; offset < count; offset += 64) {
        unsigned bytes = count - offset < 64 ? count - offset : 64;
        char row[129];
        for (unsigned i = 0; i < bytes; ++i) snprintf(row + i * 2, 3, "%02x", machine->a0ram[start + offset + i]);
        puts(row);
    }
    printf("END-RAM %08" PRIx32 "\n", esp_rom_crc32_le(0, machine->a0ram + start, count));
}

void dumpOriginalSave(unsigned slot)
{
    if (!session || slot > 1) { puts("ERROR invalid original save slot"); return; }
    char path[192];
    snprintf(path, sizeof path, "/sdcard/saves/%s/session-%u.dat", activeIdentity, slot);
    FILE *file = fopen(path, "rb");
    if (!file) { puts("ERROR original save missing"); return; }
    if (fseek(file, 0, SEEK_END)) { fclose(file); puts("ERROR original save seek"); return; }
    long bytes = ftell(file);
    if (bytes < 92 || bytes > 9 * 1024 * 1024 || fseek(file, 0, SEEK_SET)) {
        fclose(file); puts("ERROR original save size"); return;
    }
    printf("SAVEFILE %u %ld\n", slot, bytes);
    uint8_t buffer[128]; char row[257];
    uint32_t crc = 0;
    size_t count;
    while ((count = fread(buffer, 1, sizeof buffer, file))) {
        crc = esp_rom_crc32_le(crc, buffer, count);
        for (size_t i = 0; i < count; ++i) snprintf(row + i * 2, 3, "%02x", buffer[i]);
        puts(row);
    }
    bool ok = !ferror(file);
    fclose(file);
    if (ok) printf("END-SAVEFILE %08" PRIx32 "\n", crc);
    else puts("ERROR original save read");
}

// Only the launcher task sets this flag. Do not redirect stdout: diagnostics
// and messages from other tasks must never enter a management response.
bool wirelessReply=false, wirelessOwner=false;
void replyLine(const char *s)
{
    if (!wirelessReply) { puts(s); return; }
    if (tp_mgr_write(s,strlen(s))) tp_mgr_write("\n",1);
}
void replyf(const char *format,...) __attribute__((format(printf,1,2)));
void replyf(const char *format,...)
{
    va_list args;
    va_start(args,format);
    if (!wirelessReply) vprintf(format,args);
    else {
        char small[192];
        int n=vsnprintf(small,sizeof small,format,args);
        if (n>=0 && n<int(sizeof small)) tp_mgr_write(small,n);
        else tp_mgr_close();
    }
    va_end(args);
}
void replyJson(const char *prefix,const char *json)
{
    if (wirelessReply) {
        if (tp_mgr_write(prefix,strlen(prefix))) replyLine(json);
    } else printf("%s%s\n",prefix,json);
}

bool readBytes(void *output, size_t bytes)
{
    auto destination = static_cast<unsigned char *>(output);
    int64_t deadline = esp_timer_get_time() + 20000000;
    size_t used = 0;
    while (used < bytes && esp_timer_get_time() < deadline) {
        if (wirelessReply) {
            if (!tp_secure_flush()) return false;
            if (tp_mgr_state(nullptr)!=TP_MGR_ONLINE) return false;
            unsigned n=tp_mgr_read(destination+used,bytes-used);
            if (!n) vTaskDelay(1);
            used+=n;
            continue;
        }
        size_t count = fread(destination + used, 1, bytes - used, stdin);
        used += count;
        if (!count) { clearerr(stdin); vTaskDelay(pdMS_TO_TICKS(1)); }
    }
    return used == bytes;
}

void checkOriginalBoot(unsigned milliseconds)
{
    if (!session || !milliseconds || milliseconds > 10000 || packageTransfer) {
        puts("ERROR open an original game before BOOTCHECK 1..10000"); return;
    }
    if (!tp_session_save(session)) { puts("ERROR save before original boot check"); return; }
    const bool wasPaused = menuOpen;
    char romPath[224], savePath[192], probePath[192];
    snprintf(romPath, sizeof romPath, "%s/rom.dat", packages[selected].directory);
    snprintf(savePath, sizeof savePath, "/sdcard/saves/%s", activeIdentity);
    snprintf(probePath, sizeof probePath, "/sdcard/.bootcheck-%s", activeIdentity);
    figures.suspend();
    tp_ble_pause();
    menuOpen = true;
    tp_board_audio_reset();
    tp_session_close(session); session = nullptr;
    strcpy(menuStatus, "正在检查启动"); redrawMenu();
    TpSession *probe = openGameSession(romPath, probePath, packages[selected]);
    bool valid = probe && (!module.rom_index || tp_session_set_rom_verifier(probe, tp_page_index_rom_verify, module.rom_index));
    uint32_t pcm = 2166136261u;
    uint64_t elapsed = 0;
    unsigned completed = 0;
    for (; valid && completed < milliseconds; ++completed) {
        int64_t began = esp_timer_get_time();
        valid = runGameMillisecond(probe, 0);
        elapsed += uint64_t(esp_timer_get_time() - began);
        pcm = tp_boot_hash(pcm, tp_session_pcm(probe), 48 * sizeof(int16_t));
        if ((completed & 15u) == 15u) vTaskDelay(pdMS_TO_TICKS(1));
    }
    Emu *machine = tp_session_machine(probe);
    const TpSessionStats *stats = tp_session_stats(probe);
    uint32_t gram = probe ? tp_boot_hash(2166136261u, tp_session_pixels(probe), 128 * 128 * sizeof(uint16_t)) : 0;
    printf("BOOTCHECK original=%s valid=%u milliseconds=%u cycles=%" PRIu64
        " pc=%08" PRIx32 " gram_hash=%" PRIu32 " pcm_hash=%" PRIu32
        " lcd_writes=%" PRIu64 " native_us=%" PRIu64 " reads=%" PRIu64 " io_us=%" PRIu64
        " rom_cache_slots=%u stop=%08" PRIx32 "\n",
        activeIdentity, valid, completed, machine ? machine->cycles : 0, machine ? machine->pc : 0,
        gram, pcm, machine ? machine->lcd_writes : 0, elapsed, stats ? stats->reads : 0,
        stats ? stats->io_microseconds : 0, tp_session_rom_cache_slots(probe), machine ? machine->stop_code : 0);
    tp_session_close(probe);
    rmdir(probePath);
    session = openGameSession(romPath, savePath, packages[selected]);
    valid = session && (!module.rom_index || tp_session_set_rom_verifier(session, tp_page_index_rom_verify, module.rom_index));
    valid = valid && tp_session_restore(session) && !tp_session_error(session);
    if (valid) {
        figures.resume();
        nativeMicroseconds = 0;
        if (wasPaused) pauseForMenu();
        else resumeGame();
        puts("BOOTCHECK RESTORED");
    } else {
        if (session) switcher::invalidate(activeIdentity);
        tp_session_close(session); session = nullptr;
        activeIdentity[0] = 0;
        closeGameModule();
        strcpy(menuStatus, "检查后恢复失败"); redrawMenu();
        puts("ERROR restoring original game after boot check");
    }
}

bool validGamePath(const char *relative)
{
    if (strncmp(relative, "games/", 6) || strstr(relative, "..")) return false;
    for (const char *p = relative; *p; ++p)
        if (!(isalnum(static_cast<unsigned char>(*p)) || *p == '/' || *p == '.' || *p == '-' || *p == '_')) return false;
    return true;
}

void fileHash(const char *relative)
{
    if (strlen(relative) >= 160 || !validGamePath(relative)) { replyLine("ERROR invalid hash path"); return; }
    char path[192];
    snprintf(path, sizeof path, "/sdcard/%s", relative);
    FILE *file = fopen(path, "rb");
    if (!file) { replyLine("HASH MISSING"); return; }
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    bool ok = !mbedtls_sha256_starts(&sha, 0);
    uint8_t buffer[4096], digest[32];
    size_t total = 0, count;
    while (ok && (count = fread(buffer, 1, sizeof buffer, file))) {
        total += count;
        ok = total <= 16u * 1024u * 1024u && !mbedtls_sha256_update(&sha, buffer, count);
    }
    ok = ok && !ferror(file) && !mbedtls_sha256_finish(&sha, digest);
    mbedtls_sha256_free(&sha);
    fclose(file);
    if (!ok) { replyLine("ERROR hash read failed"); return; }
    char hash[65];
    for (unsigned i = 0; i < 32; ++i) snprintf(hash + i * 2, 3, "%02x", digest[i]);
    replyf("HASH %u %s\n", unsigned(total), hash);
}

struct UploadInflater {
    tinfl_decompressor decoder;
    uint8_t dictionary[32768];
    size_t position;
    uint32_t written, expected;
    bool done;
};

bool inflateUpload(UploadInflater *state, const uint8_t *input, size_t bytes, bool more,
                   FILE *file, mbedtls_sha256_context *sha)
{
    size_t used = 0;
    tinfl_status status;
    do {
        size_t consumed = bytes - used, produced = sizeof state->dictionary - state->position;
        status = tinfl_decompress(&state->decoder, input + used, &consumed,
            state->dictionary, state->dictionary + state->position, &produced,
            TINFL_FLAG_PARSE_ZLIB_HEADER | (more ? TINFL_FLAG_HAS_MORE_INPUT : 0));
        if (status < TINFL_STATUS_DONE || produced > state->expected - state->written
            || fwrite(state->dictionary + state->position, 1, produced, file) != produced
            || mbedtls_sha256_update(sha, state->dictionary + state->position, produced)) return false;
        used += consumed;
        state->written += produced;
        state->position = (state->position + produced) % sizeof state->dictionary;
        if (status == TINFL_STATUS_DONE) {
            state->done = true;
            return !more && used == bytes && state->written == state->expected;
        }
        if (!consumed && !produced) return false;
    } while (used < bytes || status == TINFL_STATUS_HAS_MORE_OUTPUT);
    return more || state->done;
}

bool uploadFile(const char *arguments, bool compressed = false, const char *staged=nullptr)
{
    char relative[160], hash[65], extra;
    unsigned size = 0, rawSize = 0;
    bool parsed = compressed ? sscanf(arguments, "%159s %u %u %64s %c", relative, &rawSize, &size, hash, &extra) == 4
        : sscanf(arguments, "%159s %u %64s %c", relative, &size, hash, &extra) == 3;
    if (!compressed) rawSize = size;
    if (!parsed || (!staged && !validGamePath(relative)) || strlen(hash) != 64
        || !size || size > 16u * 1024u * 1024u || !rawSize || rawSize > 16u * 1024u * 1024u || session) {
        replyLine("ERROR invalid upload or open session"); return false;
    }
    // The manifest is uploaded last. tp_package_read accepts retired identities
    // only with the format 3 cold-boot comparison, including SD and phone installs.
    char path[192], temporary[200];
    if (staged) snprintf(path,sizeof path,"%s",staged);
    else snprintf(path, sizeof path, "/sdcard/%s", relative);
    for (char *p = path + strlen("/sdcard/"); *p; ++p) {
        if (*p == '/') {
            *p = 0;
            int result = mkdir(path, 0755);
            *p = '/';
            if (result && errno != EEXIST) { replyLine("ERROR create upload directory"); return false; }
        }
    }
    snprintf(temporary, sizeof temporary, "%s.tmp", path);
    FILE *file = fopen(temporary, "wb");
    if (!file) { replyLine("ERROR open upload"); return false; }
    setvbuf(file, nullptr, _IOFBF, 8192);
    auto inflater = compressed ? static_cast<UploadInflater *>(heap_caps_calloc(1, sizeof(UploadInflater), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)) : nullptr;
    if (compressed && !inflater) { fclose(file); replyLine("ERROR upload allocation failed"); return false; }
    if (inflater) { tinfl_init(&inflater->decoder); inflater->expected = rawSize; }
    if (!packageTransfer) {
        rawTransfer=packageTransfer=true;
        transferDeadline=esp_timer_get_time()+30000000;
        switcher::receiving(true);
    }
    unsigned progress=0;
    switcher::receiveProgress(0);
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    bool ok = !mbedtls_sha256_starts(&sha, 0);
    replyLine("UPLOAD READY"); fflush(stdout);
    uint32_t received = 0;
    uint8_t buffer[1024];
    while (ok && received < size) {
        uint32_t header[3];
        if (!readBytes(header, sizeof header) || header[0] != received || !header[1]
            || header[1] > sizeof buffer || header[1] > size - received
            || !readBytes(buffer, header[1])
            || esp_rom_crc32_le(0, buffer, header[1]) != header[2]) { ok = false; break; }
        if (inflater) ok = inflateUpload(inflater, buffer, header[1], received + header[1] < size, file, &sha);
        else ok = fwrite(buffer, 1, header[1], file) == header[1]
            && !mbedtls_sha256_update(&sha, buffer, header[1]);
        received += header[1];
        unsigned percent=100u*received/size;
        if (ok && percent!=progress && percent<100) {
            progress=percent;
            switcher::receiveProgress(int(progress));
        }
        if (packageTransfer) transferDeadline = esp_timer_get_time() + 30000000;
        replyf("ACK %" PRIu32 "\n", received); fflush(stdout);
    }
    uint8_t digest[32];
    if (inflater) ok = ok && inflater->done && inflater->written == rawSize;
    if (ok) ok = !mbedtls_sha256_finish(&sha, digest);
    mbedtls_sha256_free(&sha);
    heap_caps_free(inflater);
    char actual[65];
    if (ok) {
        for (unsigned i = 0; i < 32; ++i) snprintf(actual + i * 2, 3, "%02x", digest[i]);
        ok = !strcmp(actual, hash) && !fflush(file) && !fsync(fileno(file));
    }
    if (fclose(file)) ok = false;
    if (ok && remove(path) && errno != ENOENT) ok = false;
    if (ok) ok = !rename(temporary, path);
    if (!ok) {
        unlink(temporary);
        if (wirelessReply && received<size) tp_mgr_close();
    }
    switcher::receiveProgress(ok ? 100 : -1);
    replyLine(ok ? "UPLOAD SAVED" : "ERROR upload failed");
    fflush(stdout);
    return ok;
}

#include "manager_control.h"
#include "care_check.h"

bool beginMaintenance(bool lock,bool saves=false)
{
    if (session && !tp_session_save(session)) { replyLine("ERROR save failed"); return false; }
    packageTransfer=lock;
    rawTransfer=false;
    if (lock) switcher::receiving(true,saves);
    tp_ble_pause();
    tp_board_audio_reset();
    if (session) switcher::invalidate(activeIdentity);
    tp_session_close(session); session=nullptr;
    activeIdentity[0]=0;
    closeGameModule();
    transferDeadline=esp_timer_get_time()+30000000;
    pauseForMenu();
    return true;
}

constexpr const char *saveRoot="/sdcard/saves";
#include "save_control.h"

/* Serial bench fixture. Exercise both UART register aliases on a separate
 * machine while the player's session stays paused in memory. */
void checkIrLink()
{
    if (!menuOpen || packageTransfer) { puts("ERROR pause before IRLINK CHECK"); return; }
    Emu *probe = static_cast<Emu *>(heap_caps_calloc(1, sizeof(Emu), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!probe) { puts("ERROR IR test allocation"); return; }
    tc_profile_idl(&probe->dev);
    tp_ble_play(probe, tp_ir_bind);
    mem_write8(probe, 0x300b15, 1);
    puts("IRLINK CHECK READY"); fflush(stdout);
    unsigned bytes = 0;
    int64_t end = esp_timer_get_time() + 30000000;
    while (esp_timer_get_time() < end) {
        tp_ble_exchange();
        for (unsigned i = 0; i < 48; ++i) {
            probe->cycles += 512;
            periph_tick(probe, 512);
            if (mem_read8(probe, 0x300b12) & 1) {
                uint8_t value = bytes & 1 ? mem_read8(probe, 0x300b11) : uint8_t(mem_read32(probe, 0x301700));
                if (bytes & 1) mem_write8(probe, 0x300b10, value ^ 0xa5);
                else mem_write32(probe, 0x301704, value ^ 0xa5);
                ++bytes;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    tp_ble_status();
    tp_ble_pause();
    heap_caps_free(probe);
    printf("IRLINK CHECK END bytes=%u\n", bytes);
}

void command(const char *line)
{
    if (systemSettings::phoneActive() && strcmp(line,"STATUS") && strcmp(line,"INFO") &&
        strcmp(line,"LIST") && strcmp(line,"SWITCHER") && strncmp(line,"SWITCHER ",9)) {
        replyLine("ERROR finish phone setup first");
        return;
    }
    bool wasActive=standby.active();
    leaveStandby();
    if (firmwareTransfer) {
        if (!strcmp(line,"UPDATE ABORT")) {
            firmwareTransfer=packageTransfer=false;
            switcher::receiving(false);
            replyLine("UPDATE CANCELED");
        } else if (!strncmp(line,"SAVEFILE ",9)) {
            unsigned slot; char extra;
            if (sscanf(line+9,"%u %c",&slot,&extra)==1) dumpOriginalSave(slot);
            else replyLine("ERROR invalid save slot");
            transferDeadline=esp_timer_get_time()+45000000;
        } else if (!strcmp(line,"SWITCHER")) switcher::diagnostic("",false);
        else if (!strcmp(line,"INFO")) printManagerInfo();
        else replyLine("ERROR firmware update active");
        return;
    }
    if (!strcmp(line,"POWER")) {
        tp_board_power_status(powerReady,wasActive,standbyEntries);
        return;
    }
    if (!strcmp(line,"BATTERY") || !strcmp(line,"BATTERY LOG")) {
        switcher::batteryReport(line[7]!=0);
        return;
    }
    if (!strcmp(line,"CLOCK") || !strncmp(line,"CLOCK SET ",10)) {
        if (line[5]) {
            int64_t epoch; int zone; char extra;
            if (packageTransfer || sscanf(line+10,"%" SCNd64 " %d %c",&epoch,&zone,&extra)!=2 ||
                !systemSettings::setHostTime(epoch,zone)) {
                replyLine("ERROR clock"); return;
            }
        }
        Emu *e=session && !module.tamago_run ? tp_session_machine(session) : nullptr;
        uint32_t t=e ? periph_rtc_get(e) : 0;
        replyf("CLOCK local_ms=%d zone=%d sync=%u rtc_ms=%d guest_ms=%" PRIu64 "\n",
            systemSettings::localMs(),systemSettings::zoneMinutes(),unsigned(systemSettings::syncEnabled()),
            t ? int(t%86400)*1000+int(e->rtc_cyc) : -1,gameMilliseconds);
        return;
    }
    if (!strcmp(line,"UPDATE BEGIN")) {
        if (careCheck.active || packageTransfer || stagedSession) { replyLine("ERROR device busy"); return; }
        switcher::receiving(true,false,true);
        pauseForMenu();
        bool saved=!session || tp_session_save(session);
        int64_t until=esp_timer_get_time()+2000000;
        while (saved && !switcher::upgradeVisible() && esp_timer_get_time()<until) vTaskDelay(1);
        if (!saved || !switcher::upgradeVisible()) {
            switcher::receiving(false);
            replyLine(saved ? "ERROR upgrade display failed" : "ERROR save failed");
            return;
        }
        firmwareTransfer=packageTransfer=true;
        transferDeadline=esp_timer_get_time()+45000000;
        replyLine("UPDATE READY");
        return;
    }
    if (saveTransfer.id[0] || !strncmp(line,"SAVES ",6)) {
        if (careCheck.active || (packageTransfer && !saveTransfer.id[0])) {
            replyLine("ERROR device busy"); return;
        }
        saveCommand(line);
        if (saveTransfer.id[0]) transferDeadline=esp_timer_get_time()+30000000;
        return;
    }
    if (packageTransfer) {
        // Only the installer and read-only status queries may own the board.
        if (!strcmp(line,"INSTALL BEGIN")) {
            rawTransfer=false;
            transferDeadline=esp_timer_get_time()+30000000;
            replyLine("INSTALL READY"); return;
        }
        bool status=!strcmp(line,"INFO") || !strcmp(line,"LIST") || !strcmp(line,"GAMES")
                    || !strcmp(line,"STATUS") || !strcmp(line,"SWITCHER");
        bool install=!strcmp(line,"INSTALL END") || (rawTransfer && !strcmp(line,"RESCAN"))
                     || !strncmp(line,"HASH ",5) || !strncmp(line,"UPLOAD ",7) || !strncmp(line,"UPLOADZ ",8)
                     || !strncmp(line,"REMOVE ",7) || !strncmp(line,"RENAME ",7);
        if (!status && !install) { replyLine("ERROR game transfer active"); return; }
        if (install) transferDeadline=esp_timer_get_time()+30000000;
    }
    if (!strncmp(line, "CARECHECK ", 10)) { careCommand(line + 10); return; }
    if (!strcmp(line, "SWITCHER") || !strncmp(line, "SWITCHER ", 9)) {
        switcher::diagnostic(line[8] ? line+9 : "", !careCheck.active && !packageTransfer); return;
    }
    if (!strcmp(line, "IRLINK")) { tp_ble_status(); return; }
    if (careCheck.active) { replyLine("ERROR care check is active"); return; }
    if (!strcmp(line, "IRLINK CHECK")) { checkIrLink(); return; }
    if (!strcmp(line, "INFO")) { printManagerInfo(); return; }
    if (!strcmp(line, "LIST")) { printManagerGames(); return; }
    if (!strcmp(line, "WRAP ALL")) {
        // Only the USB owner of an idle launcher may reset the presentation.
        // Never activate a game, write a checkpoint or include Settings.
        if (!menuOpen || session || !packageCount) { replyLine("ERROR need idle game list"); return; }
        for (unsigned i=0;i<packageCount;++i) {
            if (!firstPlay::rewrap("/sdcard/saves",packages[i].identity)) {
                scanPackages();
                replyf("ERROR wrapping game %u\n",i);
                return;
            }
        }
        scanPackages();
        unsigned wrapped=0;
        for (unsigned i=0;i<packageCount;++i) wrapped+=packages[i].unopened;
        replyf("WRAPPED %u\n",wrapped);
        return;
    }
    if (!strncmp(line, "PREVIEW ", 8)) { printGamePreview(line + 8, false); return; }
    if (!strncmp(line, "PREVIEWZ ", 9)) { printGamePreview(line + 9, true); return; }
    if (!strcmp(line, "FIGURES")) {
        replyf("FIGURES count=%u inserted=%u pending=%u menu=%u\n",
            figures.count, figures.inserted, figures.pending, unsigned(switcher::figuresOpen()));
        return;
    }
    if (!strncmp(line, "REMOVE ", 7)) { removeManagerGame(line + 7); return; }
    if (!strncmp(line, "RENAME ", 7)) { renameManagerGame(line + 7); return; }
    if (!strcmp(line, "STATUS")) {
        Emu *e = tp_session_machine(session);
        const TpSessionStats *stats = tp_session_stats(session);
        replyf("STATUS menu=%u games=%u pc=%08" PRIx32 " cycles=%" PRIu64
            " guest_ms=%" PRIu64 " native_us=%" PRIu64 " reads=%" PRIu64 " writes=%" PRIu64 " io_us=%" PRIu64 " rom_cache_slots=%u"
            " saves=%" PRIu32 " save_us=%" PRIu64 " lcd_on=%u tone_starts=%" PRIu32
            " snapshots=%" PRIu32 " autosaves=%" PRIu32 " snapshot_us=%" PRIu64
            " stop=%08" PRIx32 " underruns=%u dropped=%u audio_errors=%u queued=%u psram_free=%u psram_largest=%u internal_free=%u upload_window=6144\n",
            menuOpen, packageCount, e ? e->pc : 0, e ? e->cycles : 0, gameMilliseconds,
            nativeMicroseconds, stats ? stats->reads : 0, stats ? stats->writes : 0, stats ? stats->io_microseconds : 0,
            tp_session_rom_cache_slots(session),
            stats ? stats->saves : 0, stats ? stats->save_microseconds : 0,
            unsigned(e && e->lcd.sleep_out && e->lcd.disp_on), stats ? stats->tone_starts : 0,
            stats ? stats->snapshots : 0, stats ? stats->autosaves : 0, stats ? stats->snapshot_microseconds : 0,
            e ? e->stop_code : 0, unsigned(tp_board_underruns()), unsigned(tp_board_dropped()),
            unsigned(tp_board_audio_errors()), unsigned(tp_board_audio_queued()), unsigned(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
            unsigned(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)), unsigned(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));
    } else if (!strcmp(line, "GAMES")) {
        for (unsigned i = 0; i < packageCount; ++i) replyf("GAME %u %s %s\n", i, packages[i].identity, packages[i].name);
        replyLine("END-GAMES");
    } else if (!strcmp(line, "STATEHASH")) {
        uint32_t crc, bytes;
        if (tp_session_fingerprint(session, &crc, &bytes)) replyf("STATEHASH %08" PRIx32 " bytes=%" PRIu32 "\n", crc, bytes);
        else replyLine("ERROR original state fingerprint failed");
    } else if (!strcmp(line, "MENU")) {
        pauseForMenu(); replyLine("MENU OPEN");
    } else if (!strcmp(line, "SAVE")) {
        replyLine(session && tp_session_save(session) ? "SAVED" : "ERROR save failed");
    } else if (!strcmp(line, "UNLOAD") || !strcmp(line, "INSTALL BEGIN")) {
        if (!beginMaintenance(!strcmp(line,"INSTALL BEGIN"))) return;
        replyLine(packageTransfer ? "INSTALL READY" : "UNLOADED");
    } else if (!strcmp(line, "INSTALL END") || (rawTransfer && !strcmp(line,"RESCAN"))) {
        rawTransfer=packageTransfer=false;
        scanPackages();
        strcpy(menuStatus, "");
        redrawMenu();
        switcher::receiving(false);
        replyf("%s %u\n", !strcmp(line,"RESCAN") ? "GAMES" : "INSTALLED", packageCount);
    } else if (!strncmp(line, "UPLOAD ", 7)) {
        uploadFile(line + 7);
    } else if (!strncmp(line, "UPLOADZ ", 8)) {
        uploadFile(line + 8, true);
    } else if (!strncmp(line, "HASH ", 5)) {
        fileHash(line + 5);
    } else if (!strcmp(line, "FRAME")) {
        printFrame();
    } else if (!strncmp(line, "RAMDUMP ", 8)) {
        unsigned start, count; char extra;
        if (sscanf(line + 8, "%u %u %c", &start, &count, &extra) == 2) dumpOriginalRam(start, count);
        else replyLine("ERROR invalid RAMDUMP range");
    } else if (!strncmp(line, "SAVEFILE ", 9)) {
        unsigned slot; char extra;
        if (sscanf(line + 9, "%u %c", &slot, &extra) == 1) dumpOriginalSave(slot);
        else replyLine("ERROR invalid original save slot");
    } else if (!strncmp(line, "INSPECT ", 8)) {
        char *end; unsigned long index = strtoul(line + 8, &end, 10);
        if (end == line + 8 || *end || index >= packageCount || !activate(unsigned(index), true)) replyLine("ERROR inspect failed");
    } else if (!strncmp(line, "BOOTCHECK ", 10)) {
        char *end;
        unsigned long milliseconds = strtoul(line + 10, &end, 10);
        if (end == line + 10 || *end || milliseconds > 10000) replyLine("ERROR invalid original boot duration");
        else checkOriginalBoot(unsigned(milliseconds));
    } else if (!strncmp(line, "IMPORT ", 7)) {
        char *end; unsigned long index = strtoul(line + 7, &end, 10);
        if (end == line + 7 || *end || index >= packageCount) replyLine("ERROR invalid original import game");
        else importOriginalFlash(unsigned(index));
    } else if (!strncmp(line, "INPUT ", 6)) {
        unsigned buttons, milliseconds; char extra;
        if (menuOpen || !session || switcher::figuresOpen() || sscanf(line + 6, "%u %u %c", &buttons, &milliseconds, &extra) != 2
            || buttons > 7 || !milliseconds || milliseconds > 10000) replyLine("ERROR invalid original game input");
        else { replayButtons = uint8_t(buttons); replayMilliseconds = milliseconds; replyLine("INPUT ACCEPTED"); }
    } else if (!strcmp(line, "RESCAN")) {
        if (!menuOpen) { replyLine("ERROR open menu before rescan"); return; }
        scanPackages(); redrawMenu(); replyf("GAMES %u\n", packageCount);
    } else if (!strncmp(line, "RUN ", 4)) {
        char *end;
        unsigned long index = strtoul(line + 4, &end, 10);
        if (end == line + 4 || *end || index >= packageCount || !activate(unsigned(index))) replyLine("ERROR run failed");
    } else replyLine("ERROR unknown command");
}

// Only these paths and management commands are reachable over the air.
// Debug commands, raw SD writes and the USB flash loader stay local.
bool wirelessPath(const char *line)
{
    if (strncmp(line,"games/",6) || strspn(line+6,"0123456789abcdef")!=16 || line[22]!='/') return false;
    const char *name=line+23;
    size_t n=strcspn(name," ");
    for (const char *known:{"rom.dat","rom.dat.pages","game.app.elf","game.app.elf.pages",
                            "figures.dat","boot.rgb","manifest.json"})
        if (n==strlen(known) && !memcmp(name,known,n)) return true;
    return false;
}
bool wirelessAllowed(const char *line)
{
    if (!strcmp(line,"INFO") || !strcmp(line,"LIST") || !strncmp(line,"PREVIEW ",8) ||
        !strncmp(line,"PREVIEWZ ",9) || !strncmp(line,"SAVES ",6) || !strcmp(line,"INSTALL BEGIN")) return true;
    if (!strncmp(line,"HASH ",5)) return wirelessPath(line+5);
    if (!packageTransfer || saveTransfer.id[0]) return false;
    return !strcmp(line,"INSTALL END") || !strncmp(line,"REMOVE ",7) || !strncmp(line,"RENAME ",7) ||
        (!strncmp(line,"UPLOAD ",7) && wirelessPath(line+7)) ||
        (!strncmp(line,"UPLOADZ ",8) && wirelessPath(line+8));
}

void wirelessInput()
{
    static char line[512];
    static unsigned used;
    bool open=switcher::serviceBluetooth();
    if (!open) {
        if (wirelessOwner) {
            tp_secure_clear();
            explicit_bzero(line,sizeof line);
            used=0;
            if (saveTransfer.id[0]) finishSaves();
            else if (packageTransfer) {
                packageTransfer=false;
                scanPackages();
                switcher::receiving(false);
            }
        }
        wirelessOwner=false;
        return;
    }
    wirelessOwner=true;
    if (!tp_secure_ready()) return;
    char c;
    while (tp_mgr_read(&c,1)) {
        if (c=='\n') {
            line[used]=0;
            wirelessReply=true;
            if (!packageTransfer && (!strcmp(line,"SETTINGS") || !strncmp(line,"SETTINGS ",9))) {
                char *json=switcher::remoteSettings(line[8] ? line+9 : "");
                if (json) { replyJson("SETTINGS ",json); cJSON_free(json); }
                else replyLine("ERROR settings");
            } else if (wirelessAllowed(line)) command(line);
            else replyLine("ERROR unsupported management request");
            tp_secure_flush();
            wirelessReply=false;
            explicit_bzero(line,sizeof line);
            used=0;
            return;
        }
        if (used>=sizeof line-1 || static_cast<unsigned char>(c)<32) { tp_mgr_close(); return; }
        line[used++]=c;
    }
}

void serialInput()
{
    static char line[512];
    static size_t used;
    static bool overflow;
    for (unsigned i = 0; i < sizeof line; ++i) {
        int value = getchar();
        if (value == EOF) { clearerr(stdin); break; }
        if (value == '\n') {
            if (overflow) puts("ERROR command too long");
            else if (wirelessOwner) puts("ERROR close Bluetooth management first");
            else { line[used] = 0; command(line); }
            used = 0;
            overflow = false;
        }
        else if (value != '\r') {
            if (!overflow && used + 1 < sizeof line) line[used++] = char(value);
            else overflow = true;
        }
    }
}
}

extern "C" void tp_native_run(Emu *machine, uint64_t until)
{
    if (module.api.run) module.api.run(machine, until);
    else tp_fail(machine, machine->pc, TP_STOP_UNKNOWN_PC);
}

extern "C" void app_main()
{
    ESP_ERROR_CHECK(tp_board_enable_battery_hold());
    usb_serial_jtag_driver_config_t serial = {.tx_buffer_size = 4096, .rx_buffer_size = 8192};
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&serial));
    usb_serial_jtag_vfs_use_driver();
    usb_serial_jtag_vfs_set_rx_line_endings(ESP_LINE_ENDINGS_LF);
    setvbuf(stdin, nullptr, _IONBF, 0);
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(tp_board_begin());
    esp_err_t powerResult=tp_board_power_begin();
    powerReady=powerResult==ESP_OK;
    ESP_ERROR_CHECK_WITHOUT_ABORT(powerResult);
    packages=static_cast<TpPackage *>(heap_caps_calloc(MaxPackages,sizeof *packages,MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    ESP_ERROR_CHECK(packages ? ESP_OK : ESP_ERR_NO_MEM);
    // Reserve the CPU and LCD working sets before the menu workers and BLE
    // partition the remaining internal heap into smaller allocations.
    tp_reserve_game_memory();
    switcher::begin(figures);
    ESP_ERROR_CHECK(tp_module_loader_begin());
    fcntl(fileno(stdin), F_SETFL, O_NONBLOCK);
    if (tp_board_mount_sd() == ESP_OK) {
        phoneSetup::recoverGames();
        scanPackages();
        strcpy(menuStatus, packageCount ? "" : "未找到游戏");
    } else {
        switcher::catalog(packages,0,0);
        strcpy(menuStatus, "存储卡读取失败");
    }
    switcher::show(-1,nullptr,false);
    redrawMenu();
    puts("TAMAPI3 READY");
    tp_ble_begin();
    int64_t lastYield = esp_timer_get_time();
    for (;;) {
        if (wirelessOwner || (menuOpen && !packageTransfer && !systemSettings::phoneActive() && !careCheck.active))
            wirelessInput();
        serialInput();
        int64_t now = esp_timer_get_time();
        if (!firmwareTransfer && (menuOpen || systemSettings::phoneActive() || systemSettings::eventsPending())) {
            if (!systemSettings::phoneActive()) phoneSetup::protectGame(activeIdentity);
            switcher::serviceSettings(session);
            if (!systemSettings::phoneActive() && phoneSetup::catalogChanged()) {
                scanPackages();
                redrawMenu();
            }
        }
        if (systemSettings::phoneActive()) {
            vTaskDelay(pdMS_TO_TICKS(2));
            continue;
        }
        if (careCheck.active) {
            if (now >= careCheck.deadline) endCareCheck();
            vTaskDelay(pdMS_TO_TICKS(1));
            continue;
        }
        if (packageTransfer) {
            if (now >= transferDeadline) {
                if (wirelessOwner) tp_mgr_close();
                if (saveTransfer.id[0]) finishSaves();
                firmwareTransfer=rawTransfer=packageTransfer=false;
                strcpy(menuStatus, "传输超时");
                redrawMenu();
                switcher::receiving(false);
            }
            vTaskDelay(pdMS_TO_TICKS(1));
            continue;
        }
        if (menuOpen) {
            int index; unsigned ticket;
            if (!wirelessOwner && switcher::claim(index,ticket)) {
                bool ok=activate(unsigned(index),false,true);
                switcher::loaded(index,ticket,ok ? session : nullptr,menuStatus,
                                 ok && bootPreview ? bootPreview->pixels : nullptr);
            }
            if (switcher::takeGame(index) && index==activeIndex()) resumeGame();
        } else {
            uint8_t raw=tp_board_buttons();
            uint8_t buttons=raw;
            unsigned figure;
            if (switcher::takeFigure(figure) && !figures.request(figure))
                switcher::figureResult(figures.inserted,figures.pending,false);
            if (figures.ready()) {
                bool ok=figures.commit(gameMilliseconds);
                switcher::figureResult(figures.inserted,figures.pending,ok);
            }
            bool open=switcher::wantsMenu();
            if (switcher::controlsTakeKeys(raw)) {
                menuWaitRelease=true;
                buttons=0;
            } else if (!tp_board_touch_id()) {
                SettingsInput fallback=controls.update(raw,uint32_t(now/1000));
                open |= fallback.opened; buttons=fallback.gameButtons;
            } else if (menuWaitRelease) {
                if (!raw) menuWaitRelease=false;
                buttons=0;
            }
            if (open) pauseForMenu();
            else if (now >= nextMillisecond) {
                syncGameClock(now);
                int64_t nativeStarted = esp_timer_get_time();
                uint8_t gameButtons = replayMilliseconds ? (--replayMilliseconds, replayButtons) : buttons;
                unsigned turnaround = tp_ble_exchange();
                bool running = runGameMillisecond(session, gameButtons);
                nativeMicroseconds += uint64_t(esp_timer_get_time() - nativeStarted);
                ++gameMilliseconds;
                if (turnaround) nextMillisecond = now + int64_t(turnaround) * 1000;
                else nextMillisecond += 1000;
                gameAudio(running,gameButtons);
                if (!running) {
                    Emu *e = tp_session_machine(session);
                    printf("STOP pc=%08" PRIx32 " reason=%08" PRIx32 "\n", e->stop_pc, e->stop_code);
                    pauseForMenu();
                    snprintf(menuStatus, sizeof menuStatus, "停机 %04" PRIx32 " @%08" PRIx32, e->stop_code, e->stop_pc);
                    redrawMenu();
                } else {
                    // Keep the full-size opening picture over the guest's initial
                    // LCD clear. Hand off as soon as its real display catches up.
                    bool handoff=bootRemaining && (--bootRemaining==0 || switcher::controlsOpen());
                    if (handoff) bootRemaining=0;
                    if (handoff || (!bootRemaining && switcher::gameFrameDue(now,lastDisplay))) {
                        switcher::presentGame(session,handoff);
                        lastDisplay=now;
                    }
                    if (now - lastSave >= 5000000) {
                        tp_session_autosave(session);
                        lastSave = esp_timer_get_time();
                    }
                }
            }
        }
        int64_t finished = esp_timer_get_time();
        if (standby.canWait(finished,nextMillisecond)) {
            if (!tp_board_standby_wait(GameStandby::BatchMs)) leaveStandby();
            lastYield=esp_timer_get_time();
            continue;
        }
        if (menuOpen || finished < nextMillisecond || finished - lastYield >= 20000) {
            vTaskDelay(pdMS_TO_TICKS(1));
            lastYield = esp_timer_get_time();
        }
    }
}
