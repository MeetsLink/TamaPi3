#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "mbedtls/sha256.h"
#include "module_loader.h"
#include "fast_memory.h"

static esp_elf_symbol_table_t host_symbols[] = {
    ESP_ELFSYM_EXPORT(mem_read8), ESP_ELFSYM_EXPORT(mem_read16), ESP_ELFSYM_EXPORT(mem_read32),
    ESP_ELFSYM_EXPORT(mem_write8), ESP_ELFSYM_EXPORT(mem_write16), ESP_ELFSYM_EXPORT(mem_write32),
    ESP_ELFSYM_EXPORT(tp_prepare), ESP_ELFSYM_EXPORT(tp_fail),
    ESP_ELFSYM_EXPORT(tc_ovl_evict), ESP_ELFSYM_EXPORT(tc_big_erase),
    ESP_ELFSYM_EXPORT(memcpy), ESP_ELFSYM_EXPORT(memset), ESP_ELFSYM_EXPORT(memcmp), ESP_ELFSYM_END
};

esp_err_t tp_module_loader_begin(void) { return esp_elf_register_symbol(host_symbols); }

bool tp_package_retired(const char *identity, size_t length)
{
    static const char *const retired[] = {
#include "retired_roms.inc"
    };
    if (length != 16 && length != 64) return false;
    for (size_t i = 0; i < sizeof retired / sizeof *retired; ++i)
        if (!strncasecmp(identity, retired[i], length)) return true;
    return false;
}

static bool get_text(const cJSON *object, const char *key, char *output, size_t capacity)
{
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!cJSON_IsString(value) || !value->valuestring || strlen(value->valuestring) >= capacity) return false;
    strcpy(output, value->valuestring);
    return true;
}

static bool is_hash(const char *value)
{
    if (strlen(value) != 64) return false;
    for (unsigned i = 0; i < 64; ++i)
        if (!((value[i] >= '0' && value[i] <= '9') || (value[i] >= 'a' && value[i] <= 'f'))) return false;
    return true;
}

static bool get_u32(const cJSON *object, const char *key, uint32_t *output)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!cJSON_IsNumber(item) || item->valuedouble < 0 || item->valuedouble > UINT32_MAX) return false;
    *output = (uint32_t)item->valuedouble;
    return (double)*output == item->valuedouble;
}

esp_err_t tp_package_read(const char *directory, TpPackage *package)
{
    if (strlen(directory) >= sizeof package->directory) return ESP_ERR_INVALID_SIZE;
    char path[224];
    snprintf(path, sizeof path, "%s/manifest.json", directory);
    FILE *file = fopen(path, "rb");
    if (!file) {
        char previous[224];
        snprintf(previous, sizeof previous, "%s/manifest.rename.bak", directory);
        if (!rename(previous, path)) file = fopen(path, "rb");
    }
    if (!file) return ESP_ERR_NOT_FOUND;
    char *bytes = malloc(8193);
    if (!bytes) { fclose(file); return ESP_ERR_NO_MEM; }
    size_t length = fread(bytes, 1, 8193, file);
    bool valid = !ferror(file) && length <= 8192;
    fclose(file);
    if (!valid) { free(bytes); return ESP_ERR_INVALID_SIZE; }
    bytes[length] = 0;
    cJSON *root = cJSON_Parse(bytes);
    free(bytes);
    if (!root) return ESP_ERR_INVALID_ARG;
    memset(package, 0, sizeof *package);
    strcpy(package->directory, directory);
    uint32_t abi = 0, format = 0;
    char target[24], profile[24];
    valid = get_u32(root, "format", &format) && (format == 1 || format == 2 || format == 3)
        && get_u32(root, "module_abi", &abi) && abi == TP_MODULE_ABI
        && get_text(root, "target", target, sizeof target) && !strcmp(target, "esp32s3")
        && get_text(root, "profile", profile, sizeof profile) && tp_machine_profile_parse(profile, &package->profile)
        && get_text(root, "name", package->name, sizeof package->name)
        && get_text(root, "rom_sha256", package->identity, sizeof package->identity)
        && is_hash(package->identity);
    const cJSON *probe = cJSON_GetObjectItemCaseSensitive(root, "experimental");
    if (format == 3) {
        uint32_t version, milliseconds;
        valid = valid && cJSON_IsObject(probe)
            && cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(root, "release_validated"))
            && get_u32(probe, "format", &version) && version == 1
            && get_text(probe, "frame_sha256", package->probe.frame, sizeof package->probe.frame)
            && is_hash(package->probe.frame);
        if (package->profile != TP_MACHINE_TAMAGO) {
            valid = valid && get_u32(probe, "milliseconds", &milliseconds)
                && milliseconds == tp_boot_frame_ms(package->profile)
                && get_u32(probe, "cycles", &package->probe.cycles) && package->probe.cycles
                && get_u32(probe, "pc", &package->probe.pc)
                && get_u32(probe, "lcd_writes", &package->probe.writes) && package->probe.writes
                && get_u32(probe, "gram_hash", &package->probe.gram)
                && get_u32(probe, "pcm_hash", &package->probe.pcm);
        }
    } else {
        valid = valid && !probe && !tp_package_retired(package->identity, 64);
    }
    const cJSON *files = cJSON_GetObjectItemCaseSensitive(root, "files");
    const cJSON *module = cJSON_GetObjectItemCaseSensitive(files, "game.app.elf");
    const cJSON *rom = cJSON_GetObjectItemCaseSensitive(files, "rom.dat");
    char rom_hash[65];
    bool tamago = package->profile == TP_MACHINE_TAMAGO;
    DeviceProfile device;
    tp_machine_profile_init(&device, package->profile);
    valid = valid && get_text(module, "sha256", package->module_hash, sizeof package->module_hash)
        && is_hash(package->module_hash) && get_u32(module, "size", &package->module_bytes)
        && package->module_bytes > 0
        && get_text(rom, "sha256", rom_hash, sizeof rom_hash) && !strcmp(rom_hash, package->identity)
        && get_u32(rom, "size", &package->rom_bytes)
        && package->rom_bytes == device.rom_size
        && (format >= 2 || (!tamago && package->profile != TP_MACHINE_PLUS_COLOR));
    package->format = format;
    if (format >= 2) {
        const cJSON *rom_index = cJSON_GetObjectItemCaseSensitive(files, "rom.dat.pages");
        const cJSON *module_index = cJSON_GetObjectItemCaseSensitive(files, "game.app.elf.pages");
        valid = valid && get_text(rom_index, "sha256", package->rom_index_hash, sizeof package->rom_index_hash)
            && is_hash(package->rom_index_hash)
            && get_text(module_index, "sha256", package->module_index_hash, sizeof package->module_index_hash)
            && is_hash(package->module_index_hash);
    }
    const cJSON *figures = cJSON_GetObjectItemCaseSensitive(files, "figures.dat");
    if (figures) {
        char figure_hash[65];
        valid = valid && tamago && format >= 2
            && get_u32(figures, "size", &package->figure_bytes)
            && package->figure_bytes > 72 && package->figure_bytes <= 16u * 1024u * 1024u
            && get_text(figures, "sha256", figure_hash, sizeof figure_hash) && is_hash(figure_hash)
            && get_text(figures, "catalog_sha256", package->figure_catalog_hash, sizeof package->figure_catalog_hash)
            && is_hash(package->figure_catalog_hash);
    }
    get_u32(root, "module_memory_bytes", &package->memory_bytes);
    cJSON_Delete(root);
    return valid ? ESP_OK : ESP_ERR_INVALID_ARG;
}

static esp_err_t verify_file(const char *path, uint32_t expected_size, const char *expected_hash)
{
    FILE *file = fopen(path, "rb");
    if (!file) return ESP_ERR_NOT_FOUND;
    size_t buffer_size = 65536;
    uint8_t *bytes = heap_caps_malloc(buffer_size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!bytes) { buffer_size = 16384; bytes = heap_caps_malloc(buffer_size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); }
    if (!bytes) { fclose(file); return ESP_ERR_NO_MEM; }
    mbedtls_sha256_context context;
    mbedtls_sha256_init(&context);
    int result = mbedtls_sha256_starts(&context, 0);
    uint8_t digest[32];
    uint32_t total = 0;
    while (!result) {
        size_t count = fread(bytes, 1, buffer_size, file);
        if (count > expected_size - total) { result = -1; break; }
        total += (uint32_t)count;
        result = mbedtls_sha256_update(&context, bytes, count);
        if (count < buffer_size) break;
    }
    if (ferror(file) || total != expected_size) result = -1;
    if (!result) result = mbedtls_sha256_finish(&context, digest);
    mbedtls_sha256_free(&context);
    fclose(file);
    heap_caps_free(bytes);
    if (result) return ESP_ERR_INVALID_SIZE;
    char hex[65];
    for (unsigned i = 0; i < 32; ++i) snprintf(hex + i * 2, 3, "%02x", digest[i]);
    return strcmp(hex, expected_hash) ? ESP_ERR_INVALID_CRC : ESP_OK;
}

typedef struct FileSource {
    FILE *file;
    size_t bytes, position;
    TpPageIndex *index;
    uint8_t *cache;
    uint32_t cache_page;
} FileSource;
static size_t source_size(void *context) { return ((FileSource *)context)->bytes; }
static int source_read_exact(FileSource *source, size_t offset, void *bytes, size_t count)
{
    if (source->position != offset && fseek(source->file, (long)offset, SEEK_SET)) return -EIO;
    if (fread(bytes, 1, count, source->file) != count) return -EIO;
    source->position = offset + count;
    return 0;
}
static int source_read(void *context, size_t offset, void *bytes, size_t count)
{
    FileSource *source = context;
    if (offset > source->bytes || count > source->bytes - offset || offset > LONG_MAX) return -EOVERFLOW;
    if (!source->index) return source_read_exact(source, offset, bytes, count);
    uint8_t *output = bytes;
    while (count) {
        uint32_t page = offset / TP_FILE_PAGE_BYTES;
        size_t base = (size_t)page * TP_FILE_PAGE_BYTES;
        size_t page_bytes = source->bytes - base;
        if (page_bytes > TP_FILE_PAGE_BYTES) page_bytes = TP_FILE_PAGE_BYTES;
        size_t within = offset - base;
        size_t chunk = page_bytes - within;
        if (chunk > count) chunk = count;
        if (!within && chunk == page_bytes) {
            if (source_read_exact(source, base, output, page_bytes)) return -EIO;
            if (tp_page_index_verify(source->index, page, output, page_bytes) != ESP_OK) return -EILSEQ;
        } else {
            if (source->cache_page != page) {
                if (source_read_exact(source, base, source->cache, page_bytes)) return -EIO;
                if (tp_page_index_verify(source->index, page, source->cache, page_bytes) != ESP_OK) return -EILSEQ;
                source->cache_page = page;
            }
            memcpy(output, source->cache + within, chunk);
        }
        output += chunk;
        offset += chunk;
        count -= chunk;
    }
    return 0;
}
static void source_close(void *context)
{
    FileSource *source = context;
    if (source->file) fclose(source->file);
    source->file = NULL;
    tp_fast_free(source->cache);
    source->cache = NULL;
    tp_page_index_free(source->index);
    source->index = NULL;
}

static bool file_size_matches(const char *path, uint32_t expected)
{
    struct stat attributes;
    return !stat(path, &attributes) && attributes.st_size >= 0 && (uint64_t)attributes.st_size == expected;
}

esp_err_t tp_module_load(const TpPackage *package, TpLoadedModule *module)
{
    int64_t started = esp_timer_get_time();
    memset(module, 0, sizeof *module);
    char path[224];
    esp_err_t result;
    TpPageIndex *module_index = NULL;
    if (package->format >= 2) {
        snprintf(path, sizeof path, "%s/rom.dat", package->directory);
        if (!file_size_matches(path, package->rom_bytes)) return ESP_ERR_INVALID_SIZE;
        snprintf(path, sizeof path, "%s/rom.dat.pages", package->directory);
        result = tp_page_index_load(path, package->rom_bytes, package->identity, package->rom_index_hash, &module->rom_index);
        if (result != ESP_OK) return result;
        snprintf(path, sizeof path, "%s/game.app.elf.pages", package->directory);
        result = tp_page_index_load(path, package->module_bytes, package->module_hash, package->module_index_hash, &module_index);
        if (result != ESP_OK) { tp_module_unload(module); return result; }
        printf("LOAD_PHASE integrity_index_us=%" PRId64 "\n", esp_timer_get_time() - started);
    } else {
        snprintf(path, sizeof path, "%s/rom.dat", package->directory);
        result = verify_file(path, package->rom_bytes, package->identity);
        printf("LOAD_PHASE rom_hash_us=%" PRId64 "\n", esp_timer_get_time() - started);
        if (result != ESP_OK) return result;
        snprintf(path, sizeof path, "%s/game.app.elf", package->directory);
        started = esp_timer_get_time();
        result = verify_file(path, package->module_bytes, package->module_hash);
        printf("LOAD_PHASE module_hash_us=%" PRId64 "\n", esp_timer_get_time() - started);
        if (result != ESP_OK) return result;
    }
    snprintf(path, sizeof path, "%s/game.app.elf", package->directory);
    if (!file_size_matches(path, package->module_bytes)) {
        tp_page_index_free(module_index); tp_module_unload(module); return ESP_ERR_INVALID_SIZE;
    }
    FileSource file = {.file = fopen(path, "rb"), .bytes = package->module_bytes, .position = 0,
        .index = module_index, .cache_page = UINT32_MAX};
    if (!file.file) { source_close(&file); tp_module_unload(module); return ESP_ERR_NOT_FOUND; }
    if (module_index) {
        file.cache = tp_fast_alloc(TP_FILE_PAGE_BYTES);
        if (!file.cache) { source_close(&file); tp_module_unload(module); return ESP_ERR_NO_MEM; }
    }
    setvbuf(file.file, NULL, _IOFBF, 4096);
    elf_source_t source = {.size = source_size, .read = source_read, .close = source_close, .ctx = &file};
    result = esp_elf_init(&module->elf);
    if (result != ESP_OK) { source_close(&file); tp_module_unload(module); return result; }
    module->initialized = true;
    started = esp_timer_get_time();
    result = esp_elf_relocate_source(&module->elf, &source);
    printf("LOAD_PHASE relocate_us=%" PRId64 "\n", esp_timer_get_time() - started);
    if (result != ESP_OK) { tp_module_unload(module); return result; }
    module->api = (TpModuleLoad){.magic = TP_MODULE_MAGIC, .abi = TP_MODULE_ABI,
        .size = sizeof(TpModuleLoad), .machine_size = sizeof(Emu)};
    TpModuleOptions options = {.size = sizeof options, .ram_wait = tp_ram_wait_core};
    TpProfileLoad profiling = {.size = sizeof profiling};
    TpIrLoad ir = {.size = sizeof ir};
    TpTamaGoLoad tamago = {.size = sizeof tamago};
    char *arguments[] = {(char *)(void *)&module->api, (char *)(void *)&options,
        (char *)(void *)&profiling, (char *)(void *)&ir, (char *)(void *)&tamago};
    /* esp_elf_request reports invocation status and discards app_main's result. */
    if (package->profile == TP_MACHINE_TAMAGO) {
        result = esp_elf_request(&module->elf, 0, 5, arguments);
        if (!result && !tamago.run) {
            tamago.size = offsetof(TpTamaGoLoad, bind_figure);
            result = esp_elf_request(&module->elf, 0, 5, arguments);
        }
        if (result || !tamago.run || (package->figure_bytes && !tamago.bind_figure)) {
            tp_module_unload(module); return ESP_ERR_INVALID_STATE;
        }
        module->tamago_run = tamago.run;
        module->tamago_figure = tamago.bind_figure;
        return ESP_OK;
    }
    result = ESP_OK;
    for (int count = 4; count > 0 && !result && !module->api.run; --count)
        result = esp_elf_request(&module->elf, 0, count, arguments);
    if (!result && !module->api.run && package->profile == TP_MACHINE_IDL) {
        /* The original ABI-1 layout ends before the 4U NFC state. */
        size_t alignment = _Alignof(Emu);
        module->api.machine_size = (offsetof(Emu, pn512) + alignment - 1) / alignment * alignment;
        for (int count = 4; count > 0 && !result && !module->api.run; --count)
            result = esp_elf_request(&module->elf, 0, count, arguments);
    }
    if (result || !module->api.run) { tp_module_unload(module); return ESP_ERR_INVALID_STATE; }
    module->set_profile = profiling.set;
    if (ir.supported) module->bind_ir = ir.bind ? ir.bind : tp_ir_bind;
    return ESP_OK;
}

void tp_module_unload(TpLoadedModule *module)
{
    if (module->initialized) esp_elf_deinit(&module->elf);
    tp_page_index_free(module->rom_index);
    memset(module, 0, sizeof *module);
}
