/* Removing a game never removes its saves. Save replacement is a separate transaction. */
void printManagerInfo()
{
    cJSON *root = cJSON_CreateObject();
    if (!root) { replyLine("ERROR manager allocation failed"); return; }
    uint32_t flashBytes = 0;
    esp_flash_get_size(nullptr, &flashBytes);
    uint64_t total = 0, available = 0;
    bool sd = esp_vfs_fat_info("/sdcard", &total, &available) == ESP_OK;
    uint8_t mac[6] = {};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    char address[18];
    snprintf(address, sizeof address, "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    cJSON_AddStringToObject(root, "product", "TamaPi3");
    cJSON_AddStringToObject(root, "board", "waveshare-esp32-s3-touch-lcd-1.54");
    cJSON_AddStringToObject(root, "version", esp_app_get_description()->version);
    cJSON_AddStringToObject(root, "mac", address);
    cJSON_AddNumberToObject(root, "protocol", 2);
    cJSON_AddNumberToObject(root, "module_abi", TP_MODULE_ABI);
    cJSON_AddNumberToObject(root, "partition_layout", 1);
    cJSON_AddNumberToObject(root, "flash_bytes", flashBytes);
    cJSON_AddNumberToObject(root, "psram_bytes", esp_psram_get_size());
    cJSON_AddBoolToObject(root, "sd_ready", sd);
    cJSON_AddBoolToObject(root, "battery_hold_high", tp_board_battery_hold_high());
    cJSON_AddNumberToObject(root, "uptime_ms", esp_timer_get_time() / 1000);
    cJSON_AddNumberToObject(root, "sd_free_bytes", available);
    cJSON_AddStringToObject(root, "active_identity", activeIdentity);
    cJSON_AddNumberToObject(root, "selected_index", selected);
    cJSON *capabilities = cJSON_AddArrayToObject(root, "capabilities");
    for (const char *capability : {"status", "games", "list", "uploadz", "save_export", "rename", "remove", "models-4u", "models-tama-go", "tama-go-figures", "models-plus-color", "clock", "boot-frame"})
        cJSON_AddItemToArray(capabilities, cJSON_CreateString(capability));
    cJSON_AddItemToArray(capabilities, cJSON_CreateString("phone-games"));
    cJSON_AddItemToArray(capabilities, cJSON_CreateString("ble-manager-v1"));
    cJSON_AddItemToArray(capabilities, cJSON_CreateString("preview-rgb565"));
    cJSON_AddItemToArray(capabilities, cJSON_CreateString("preview-deflate-v1"));
    cJSON_AddItemToArray(capabilities, cJSON_CreateString("save-manager-v1"));
    cJSON_AddItemToArray(capabilities, cJSON_CreateString("upgrade-lock"));
    cJSON_AddItemToArray(capabilities, cJSON_CreateString("experimental-rom-v1"));
    char *json = cJSON_PrintUnformatted(root);
    if (json) { replyJson("INFO ",json); cJSON_free(json); }
    else replyLine("ERROR manager response failed");
    cJSON_Delete(root);
}

void printManagerGames()
{
    cJSON *root = cJSON_CreateObject();
    if (!root) { replyLine("ERROR manager allocation failed"); return; }
    cJSON *games = cJSON_AddArrayToObject(root, "games");
    for (unsigned i = 0; i < packageCount; ++i) {
        const TpPackage &package = packages[i];
        cJSON *game = cJSON_CreateObject();
        cJSON_AddNumberToObject(game, "index", i);
        cJSON_AddStringToObject(game, "identity", package.identity);
        cJSON_AddStringToObject(game, "name", package.name);
        cJSON_AddNumberToObject(game, "module_bytes", package.module_bytes);
        cJSON_AddNumberToObject(game, "memory_bytes", package.memory_bytes);
        char path[192]; struct stat attributes;
        bool saved = false;
        for (unsigned slot = 0; slot < 2; ++slot) {
            snprintf(path, sizeof path, "/sdcard/saves/%s/session-%u.dat", package.identity, slot);
            saved |= !stat(path, &attributes) && attributes.st_size >= 92;
        }
        cJSON_AddBoolToObject(game, "has_save", saved);
        cJSON_AddBoolToObject(game, "wrapped", package.unopened);
        cJSON_AddBoolToObject(game, "active", !strcmp(activeIdentity, package.identity));
        cJSON_AddItemToArray(games, game);
    }
    char *json = cJSON_PrintUnformatted(root);
    if (json) { replyJson("LIST ",json); cJSON_free(json); }
    else replyLine("ERROR manager response failed");
    cJSON_Delete(root);
}

// Keep the shared console line-safe. The BLE stream uses the same framing
// inside its encrypted transport. Use raw RGB565 if PSRAM is tight or the
// frame would grow. Never allocate miniz's dictionary on the task stack.
void printPackedPreview(const char *identity, const char *source, const uint8_t *data, size_t size)
{
    constexpr unsigned caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    auto *state = static_cast<tdefl_compressor *>(heap_caps_malloc(sizeof(tdefl_compressor), caps));
    auto *packed = state ? static_cast<uint8_t *>(heap_caps_malloc(size, caps)) : nullptr;
    size_t used = size, bytes = size;
    bool compressed = packed && tdefl_init(state, nullptr, nullptr, TDEFL_GREEDY_PARSING_FLAG | 8) == TDEFL_STATUS_OKAY &&
        tdefl_compress(state, data, &used, packed, &bytes, TDEFL_FINISH) == TDEFL_STATUS_DONE &&
        used == size && bytes > 0 && bytes < size;
    heap_caps_free(state);
    if (!compressed) bytes = size;
    replyf("PREVIEWZ %s %s %s %u\n", identity, source, compressed ? "deflate" : "raw", unsigned(bytes));
    constexpr size_t chunk = 384;
    unsigned char row[chunk / 3 * 4 + 1];
    for (size_t i = 0; i < bytes; i += chunk) {
        size_t n = 0;
        if (mbedtls_base64_encode(row, sizeof row, &n, (compressed ? packed : data) + i,
                                  std::min(chunk, bytes - i)) != 0) {
            heap_caps_free(packed);
            replyLine("ERROR preview encoding");
            return;
        }
        row[n] = 0;
        replyLine(reinterpret_cast<const char *>(row));
    }
    heap_caps_free(packed);
    replyf("END-PREVIEW %08" PRIx32 "\n", esp_rom_crc32_le(0, data, size));
}

// Read the same last visible image as the switcher. The client supplies
// an identity, never a file path or a mutable catalog position.
void printGamePreview(const char *identity, bool packed)
{
    if (strlen(identity) != 64 || strspn(identity, "0123456789abcdef") != 64) {
        replyLine("ERROR invalid game identity"); return;
    }
    unsigned index = 0;
    while (index < packageCount && strcmp(identity, packages[index].identity)) ++index;
    if (index == packageCount) { replyLine("ERROR game not found"); return; }

    constexpr size_t count = 128 * 128;
    auto *pixels = static_cast<uint16_t *>(heap_caps_malloc(count * sizeof(uint16_t),
                                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!pixels) { replyLine("ERROR preview allocation failed"); return; }
    const char *source = nullptr;
    if (session && !strcmp(identity, activeIdentity) && tp_session_preview(session, pixels)) {
        source = "active";
    } else {
        char dir[96];
        snprintf(dir, sizeof dir, "/sdcard/saves/%.64s", identity);
        if (tp_session_saved_preview(dir, identity, pixels)) source = "save";
    }
    if (!source) replyf("%s %s none\n", packed ? "PREVIEWZ" : "PREVIEW", identity);
    else if (packed) printPackedPreview(identity, source, reinterpret_cast<const uint8_t *>(pixels), count * sizeof(uint16_t));
    else {
        replyf("PREVIEW %s %s\n", identity, source);
        // 128 RGB565 little-endian pixels per line. No raw binary on the
        // shared console, and no call to SAVE, MENU or activate().
        constexpr char hex[] = "0123456789abcdef";
        const auto *data = reinterpret_cast<const uint8_t *>(pixels);
        char row[513];
        row[512] = 0;
        for (unsigned y = 0; y < 128; ++y) {
            for (unsigned i = 0; i < 256; ++i) {
                uint8_t b = data[y * 256 + i];
                row[2*i] = hex[b >> 4];
                row[2*i+1] = hex[b & 15];
            }
            replyLine(row);
        }
        replyf("END-PREVIEW %08" PRIx32 "\n", esp_rom_crc32_le(0, data, count * sizeof(uint16_t)));
    }
    heap_caps_free(pixels);
}

TpPackage *managerPackage(const char *identity)
{
    if (!packageTransfer || session || strlen(identity) != 64) return nullptr;
    for (unsigned i = 0; i < 64; ++i)
        if (!((identity[i] >= '0' && identity[i] <= '9') || (identity[i] >= 'a' && identity[i] <= 'f'))) return nullptr;
    for (unsigned i = 0; i < packageCount; ++i)
        if (!strcmp(packages[i].identity, identity)) return packages + i;
    return nullptr;
}

void removeManagerGame(const char *identity)
{
    TpPackage *package = managerPackage(identity);
    if (!package) { replyLine("ERROR game not found or maintenance window required"); return; }
    const char *files[] = {"game.app.elf", "game.app.elf.pages", "rom.dat", "rom.dat.pages", "figures.dat",
        "original-flash-seed.dat", "boot.rgb", "manifest.rename.tmp", "manifest.rename.bak", "manifest.json"};
    char path[256];
    for (const char *file : files) {
        snprintf(path, sizeof path, "%s/%s", package->directory, file);
        if (unlink(path) && errno != ENOENT) { replyLine("ERROR remove game file failed"); return; }
    }
    rmdir(package->directory);
    replyf("REMOVED %s\n", identity);
}

void renameManagerGame(const char *arguments)
{
    char identity[65], encoded[191], extra;
    if (sscanf(arguments, "%64s %190s %c", identity, encoded, &extra) != 2) {
        replyLine("ERROR invalid rename"); return;
    }
    TpPackage *package = managerPackage(identity);
    size_t hexBytes = strlen(encoded);
    if (!package || !hexBytes || (hexBytes & 1u) || hexBytes / 2 >= sizeof package->name) {
        replyLine("ERROR invalid game name or maintenance window"); return;
    }
    char name[96] = {};
    for (size_t i = 0; i < hexBytes; i += 2) {
        unsigned byte = 0;
        for (unsigned j = 0; j < 2; ++j) {
            char c = encoded[i + j];
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) { replyLine("ERROR invalid name encoding"); return; }
            byte = byte * 16u + (c <= '9' ? unsigned(c - '0') : unsigned(c - 'a' + 10));
        }
        if (byte < 32u || byte == 127u) { replyLine("ERROR invalid name character"); return; }
        name[i / 2] = char(byte);
    }
    char path[256], temporary[256], previous[256];
    snprintf(path, sizeof path, "%s/manifest.json", package->directory);
    snprintf(temporary, sizeof temporary, "%s/manifest.rename.tmp", package->directory);
    snprintf(previous, sizeof previous, "%s/manifest.rename.bak", package->directory);
    FILE *file = fopen(path, "rb");
    char raw[8193];
    if (!file) { replyLine("ERROR manifest missing"); return; }
    size_t bytes = fread(raw, 1, sizeof raw, file);
    bool ok = !ferror(file) && bytes < sizeof raw;
    fclose(file);
    if (!ok) { replyLine("ERROR manifest read failed"); return; }
    raw[bytes] = 0;
    cJSON *root = cJSON_Parse(raw);
    if (!root || !cJSON_ReplaceItemInObjectCaseSensitive(root, "name", cJSON_CreateString(name))) {
        cJSON_Delete(root); replyLine("ERROR manifest name failed"); return;
    }
    char *json = cJSON_PrintUnformatted(root);
    file = json ? fopen(temporary, "wb") : nullptr;
    ok = file && fwrite(json, 1, strlen(json), file) == strlen(json);
    if (file) { ok = ok && !fflush(file) && !fsync(fileno(file)); ok = !fclose(file) && ok; }
    if (ok) {
        unlink(previous);
        ok = !rename(path, previous);
        if (ok && rename(temporary, path)) { rename(previous, path); ok = false; }
        if (ok) unlink(previous);
    }
    if (!ok) unlink(temporary);
    cJSON_free(json); cJSON_Delete(root);
    if (ok) replyf("RENAMED %s\n", identity);
    else replyLine("ERROR save renamed manifest failed");
}
