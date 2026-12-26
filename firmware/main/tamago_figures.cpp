#include "tamago_figures.h"
#include <cstdio>
#include <cstring>
#include <sys/stat.h>
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"
#include "nvs.h"

namespace {
constexpr unsigned HeaderSize = 8, EntrySize = 64, MaxRom = 512 * 1024;
constexpr unsigned RemoveMilliseconds = 2500;

uint32_t little32(const uint8_t *bytes)
{
    return uint32_t(bytes[0]) | (uint32_t(bytes[1]) << 8) | (uint32_t(bytes[2]) << 16)
        | (uint32_t(bytes[3]) << 24);
}

bool catalogHash(const uint8_t *data, size_t bytes, const char *expected)
{
    uint8_t digest[32];
    if (mbedtls_sha256(data, bytes, digest, 0)) return false;
    static const char hex[] = "0123456789abcdef";
    for (unsigned i = 0; i < sizeof digest; ++i)
        if (expected[2*i] != hex[digest[i] >> 4] || expected[2*i+1] != hex[digest[i] & 15]) return false;
    return true;
}

constexpr char FigureNamespace[] = "tamapi3", FigureKey[] = "tamago_figure";

uint8_t storedFigure()
{
    nvs_handle_t handle;
    uint8_t id = 0;
    if (nvs_open(FigureNamespace, NVS_READONLY, &handle) == ESP_OK) {
        nvs_get_u8(handle, FigureKey, &id);
        nvs_close(handle);
    }
    return id;
}

void storeFigure(uint8_t id)
{
    nvs_handle_t handle;
    if (nvs_open(FigureNamespace, NVS_READWRITE, &handle) == ESP_OK) {
        if (nvs_set_u8(handle, FigureKey, id) == ESP_OK) nvs_commit(handle);
        nvs_close(handle);
    }
}
}

bool TamagoFigures::open(const TpPackage &package, TpTamaGoFigureBind callback)
{
    close();
    if (!package.figure_bytes) return true;
    if (!callback) return false;
    snprintf(path, sizeof path, "%s/figures.dat", package.directory);
    struct stat attrs;
    if (stat(path, &attrs) || attrs.st_size != package.figure_bytes) return false;
    FILE *file = fopen(path, "rb");
    if (!file) return false;
    uint8_t catalog[HeaderSize + Capacity * EntrySize];
    bool ok = fread(catalog, 1, HeaderSize, file) == HeaderSize && !memcmp(catalog, "TPF1", 4);
    unsigned total = ok ? little32(catalog + 4) : 0;
    size_t catalogBytes = total <= Capacity ? total * EntrySize : 0;
    ok = ok && catalogBytes && fread(catalog + HeaderSize, 1, catalogBytes, file) == catalogBytes
        && catalogHash(catalog, HeaderSize + catalogBytes, package.figure_catalog_hash);
    fclose(file);
    if (!ok) return false;

    unsigned offset = HeaderSize + catalogBytes, previous = 0;
    for (unsigned i = 0; i < total; ++i) {
        const uint8_t *item = catalog + HeaderSize + i * EntrySize;
        auto &entry = entries[i];
        entry.id = little32(item);
        entry.bytes = little32(item + 4);
        entry.offset = offset;
        if (entry.id <= previous || entry.id > UINT8_MAX || entry.bytes < 0x40 || entry.bytes > MaxRom
            || offset > package.figure_bytes || entry.bytes > package.figure_bytes - offset) return false;
        memcpy(entry.name, item + 8, sizeof entry.name);
        if (!entry.name[0] || entry.name[sizeof entry.name - 1]) return false;
        memcpy(entry.sha256, item + 32, sizeof entry.sha256);
        previous = entry.id;
        offset += entry.bytes;
    }
    if (offset != package.figure_bytes) return false;
    count = total;
    bind = callback;
    unsigned id = storedFigure();
    // No running session yet. Restore synchronously before the first tick.
    if (id) {
        for (unsigned i = 0; i < count; ++i) {
            if (entries[i].id != id) continue;
            rom = read(entries[i]);
            if (rom) {
                romBytes = entries[i].bytes;
                inserted = id;
                resume();
            }
            break;
        }
        if (!inserted) printf("FIGURE_RESTORE_FAILED id=%u\n", id);
    }
    return true;
}

void TamagoFigures::readIcons(FigureIcon *icons) const
{
    if (!count) return;
    FILE *file = fopen(path, "rb");
    for (unsigned i = 0; i < count; ++i) {
        const auto &entry = entries[i];
        icons[i].load(file, entry.offset, entry.bytes, entry.id);
    }
    if (file) fclose(file);
}

uint8_t *TamagoFigures::read(const FigureEntry &entry) const
{
    FILE *file = fopen(path, "rb");
    if (!file) return nullptr;
    auto *bytes = static_cast<uint8_t *>(heap_caps_malloc(entry.bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    bool ok = bytes && !fseek(file, entry.offset, SEEK_SET) && fread(bytes, 1, entry.bytes, file) == entry.bytes;
    fclose(file);
    uint8_t digest[32];
    if (ok && bytes[1] == 0xaa && bytes[2] == 0x55 && bytes[0x11] == 0xaa && bytes[0x12] == 0x55
        && bytes[0x14] == entry.id
        && !mbedtls_sha256(bytes, entry.bytes, digest, 0) && !memcmp(digest, entry.sha256, sizeof digest))
        return bytes;
    heap_caps_free(bytes);
    return nullptr;
}

void TamagoFigures::close()
{
    cancel();
    suspend();
    heap_caps_free(rom);
    rom = nullptr;
    bind = nullptr;
    romBytes = count = inserted = pending = 0;
    insertAt = 0;
}

bool TamagoFigures::request(unsigned id)
{
    if (!bind || state.load(std::memory_order_acquire) != Idle) return false;
    wanted = nullptr;
    if (id) {
        for (unsigned i = 0; i < count; ++i)
            if (entries[i].id == id) { wanted = &entries[i]; break; }
        if (!wanted) return false;
    }
    state.store(wanted ? Requested : Ready, std::memory_order_release);
    return true;
}

// Single consumer on CPU 0. No switcher lock is held during SD access.
void TamagoFigures::serviceRead()
{
    if (state.load(std::memory_order_acquire) != Requested) return;
    staged = read(*wanted);
    state.store(Ready, std::memory_order_release);
}

void TamagoFigures::cancel()
{
    // Only called on pause or unload. The worker must release the catalog
    // and path before a new game can overwrite them.
    while (state.load(std::memory_order_acquire) == Requested) vTaskDelay(1);
    heap_caps_free(staged);
    staged = nullptr;
    wanted = nullptr;
    state.store(Idle, std::memory_order_release);
}

bool TamagoFigures::commit(uint64_t milliseconds)
{
    if (!ready()) return false;
    const FigureEntry *entry = wanted;
    wanted = nullptr;
    state.store(Idle, std::memory_order_release);
    if (entry && !staged) return false;
    unsigned id = entry ? entry->id : 0;
    if (inserted) insertAt = milliseconds + RemoveMilliseconds;
    suspend();
    heap_caps_free(rom);
    rom = staged;
    staged = nullptr;
    romBytes = entry ? entry->bytes : 0;
    inserted = 0;
    pending = id;
    storeFigure(id);
    tick(milliseconds);
    return true;
}

bool TamagoFigures::tick(uint64_t milliseconds)
{
    if (!pending || milliseconds < insertAt) return false;
    inserted = pending;
    pending = 0;
    resume();
    return true;
}

void TamagoFigures::suspend() const
{
    if (bind) bind(nullptr, 0);
}

void TamagoFigures::resume() const
{
    if (bind && inserted) bind(rom, romBytes);
}
