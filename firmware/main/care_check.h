/* Included in the launcher's private namespace. A care check runs a
 * disposable session restored from the same on-card checkpoint as play. */
constexpr unsigned CareBinUs = 50;
constexpr unsigned CareBins = 400;
struct CareCheck {
    bool active, wasPaused, display, link;
    unsigned stride, milliseconds, samples;
    uint64_t nativeUs, sampledUs, lcdStart, ioStart, readsStart;
    uint32_t pcm, bins[CareBins + 1], maxUs;
    uint64_t displayUs, displayPixels;
    unsigned displayFrames, displayBins[101], maxDisplayUs;
    uint32_t toneStarts, darkToneStarts, firstDarkToneMs;
    int64_t deadline;
    TpNativeProfile profile;
};
CareCheck careCheck;

bool openCareCheckpoint()
{
    char rom[224], save[192];
    snprintf(rom, sizeof rom, "%s/rom.dat", packages[selected].directory);
    snprintf(save, sizeof save, "/sdcard/saves/%s", activeIdentity);
    session = openGameSession(rom, save, packages[selected]);
    return session && (!module.rom_index || tp_session_set_rom_verifier(session, tp_page_index_rom_verify, module.rom_index))
        && tp_session_restore(session) && !tp_session_error(session);
}

void endCareCheck()
{
    if (careCheck.link) tp_ble_pause();
    tp_session_close(session);
    session = nullptr;
    careCheck.active = false;
    if (openCareCheckpoint()) {
        if (careCheck.wasPaused) pauseForMenu();
        else resumeGame();
        puts("CARECHECK RESTORED");
    } else {
        tp_session_close(session);
        session = nullptr;
        activeIdentity[0] = 0;
        closeGameModule();
        puts("ERROR restoring care checkpoint");
    }
}

void startCareCheck(unsigned stride, bool display, bool link)
{
    if (!session || packageTransfer || stride > 1000 || (stride && !module.set_profile) || (link && !module.bind_ir)) {
        puts("ERROR care check unavailable"); return;
    }
    if (!tp_session_save(session)) { puts("ERROR save before care check"); return; }
    careCheck = {};
    careCheck.wasPaused = menuOpen;
    pauseForMenu();
    switcher::hide(nullptr);
    tp_session_close(session);
    session = nullptr;
    if (!openCareCheckpoint()) { endCareCheck(); puts("ERROR open isolated care session"); return; }
    careCheck.active = true;
    careCheck.stride = stride;
    careCheck.display = display;
    careCheck.link = link;
    if (link) tp_ble_play(tp_session_machine(session), module.bind_ir);
    careCheck.lcdStart = tp_session_machine(session)->lcd_writes;
    careCheck.ioStart = tp_session_stats(session)->io_microseconds;
    careCheck.readsStart = tp_session_stats(session)->reads;
    careCheck.toneStarts = tp_session_stats(session)->tone_starts;
    careCheck.pcm = 2166136261u;
    careCheck.deadline = esp_timer_get_time() + 60000000;
    puts("CARECHECK READY");
}

unsigned carePercentile(unsigned percent)
{
    if (!careCheck.milliseconds) return 0;
    unsigned target = unsigned((uint64_t(careCheck.milliseconds) * percent + 99) / 100);
    for (unsigned bin = 0; bin < CareBins; ++bin) {
        if (target <= careCheck.bins[bin]) return (bin + 1) * CareBinUs;
        target -= careCheck.bins[bin];
    }
    return careCheck.maxUs;
}

void printCareResults()
{
    Emu *e = tp_session_machine(session);
    const TpSessionStats stats = *tp_session_stats(session);
    uint32_t crc, bytes;
    bool fingerprint = tp_session_fingerprint(session, &crc, &bytes);
    printf("CARECHECK RESULT milliseconds=%u native_us=%" PRIu64 " median_us_bound=%u p95_us_bound=%u"
        " cycles=%" PRIu64 " pc=%08" PRIx32 " lcd_writes=%" PRIu64 " pcm_hash=%" PRIu32
        " fingerprint=%u state_crc=%08" PRIx32 " samples=%u sampled_us=%" PRIu64
        " reads=%" PRIu64 " io_us=%" PRIu64 " rom_cache_slots=%u stop=%08" PRIx32,
        careCheck.milliseconds, careCheck.nativeUs, carePercentile(50), carePercentile(95),
        e->cycles, e->pc, e->lcd_writes - careCheck.lcdStart, careCheck.pcm, fingerprint,
        fingerprint ? crc : 0, careCheck.samples, careCheck.sampledUs,
        stats.reads - careCheck.readsStart, stats.io_microseconds - careCheck.ioStart,
        tp_session_rom_cache_slots(session), e->stop_code);
    printf(" tone_starts=%" PRIu32 " dark_tone_starts=%" PRIu32 " first_dark_tone_ms=%" PRIu32,
        careCheck.toneStarts, careCheck.darkToneStarts, careCheck.firstDarkToneMs);
    if (careCheck.display) {
        unsigned count = 0, p95 = 0;
        for (unsigned bin = 0; bin <= 100 && careCheck.displayFrames; ++bin) {
            count += careCheck.displayBins[bin];
            if (count * 100 >= careCheck.displayFrames * 95) {
                p95 = bin == 100 ? careCheck.maxDisplayUs : (bin + 1) * 1000;
                break;
            }
        }
        printf(" display_frames=%u display_pixels=%" PRIu64 " display_us=%" PRIu64
            " display_p95_us_bound=%u display_max_us=%u", careCheck.displayFrames,
            careCheck.displayPixels, careCheck.displayUs, p95, careCheck.maxDisplayUs);
    }
    putchar('\n');
    for (unsigned region = 0; careCheck.samples && region < TP_PROF_REGIONS; ++region) {
        const uint64_t *c = careCheck.profile.cycles[region];
        const uint32_t *n = careCheck.profile.calls[region];
        printf("CARECHECK PROFILE region=%u group=%" PRIu64 " sync=%" PRIu64 " tick=%" PRIu64
            " mmio=%" PRIu64 " bus=%" PRIu64 " groups=%" PRIu32 " syncs=%" PRIu32
            " ticks=%" PRIu32 " mmios=%" PRIu32 " accesses=%" PRIu32 "\n",
            region, c[TP_PROF_GROUP], c[TP_PROF_SYNC], c[TP_PROF_TICK], c[TP_PROF_MMIO], c[TP_PROF_BUS],
            n[TP_PROF_GROUP], n[TP_PROF_SYNC], n[TP_PROF_TICK], n[TP_PROF_MMIO], n[TP_PROF_BUS]);
    }
}

void careStep(unsigned milliseconds, uint8_t buttons)
{
    TickType_t next = xTaskGetTickCount();
    for (unsigned i = 0; i < milliseconds; ++i) {
        if (careCheck.link) {
            vTaskDelayUntil(&next, pdMS_TO_TICKS(1));
            unsigned turnaround = tp_ble_exchange();
            if (turnaround) {
                vTaskDelay(pdMS_TO_TICKS(turnaround));
                next = xTaskGetTickCount();
            }
        }
        bool sample = careCheck.stride && careCheck.milliseconds % careCheck.stride == 0;
        if (sample) module.set_profile(&careCheck.profile);
        int64_t started = esp_timer_get_time();
        bool running = tp_session_millisecond(session, module.api.run, buttons);
        uint32_t elapsed = uint32_t(esp_timer_get_time() - started);
        if (sample) {
            module.set_profile(nullptr);
            careCheck.sampledUs += elapsed;
            ++careCheck.samples;
        }
        ++careCheck.milliseconds;
        uint32_t starts = tp_session_stats(session)->tone_starts;
        if (starts != careCheck.toneStarts) {
            const Lcd &lcd = tp_session_machine(session)->lcd;
            if (!lcd.sleep_out || !lcd.disp_on) {
                careCheck.darkToneStarts += starts - careCheck.toneStarts;
                if (!careCheck.firstDarkToneMs) careCheck.firstDarkToneMs = careCheck.milliseconds;
            }
            careCheck.toneStarts = starts;
        }
        careCheck.nativeUs += elapsed;
        unsigned bin = elapsed / CareBinUs;
        ++careCheck.bins[bin < CareBins ? bin : CareBins];
        if (elapsed > careCheck.maxUs) careCheck.maxUs = elapsed;
        careCheck.pcm = tp_boot_hash(careCheck.pcm, tp_session_pcm(session), 48 * sizeof(int16_t));
        if (!running) {
            Emu *e = tp_session_machine(session);
            printf("ERROR care session stopped pc=%08" PRIx32 " code=%08" PRIx32 "\n", e->stop_pc, e->stop_code);
            return;
        }
        if (careCheck.display && careCheck.milliseconds % 20 == 0) {
            uint32_t before = tp_board_display_pixels();
            int64_t start = esp_timer_get_time();
            tp_board_present(session, careCheck.milliseconds == 20);
            unsigned us = unsigned(esp_timer_get_time() - start);
            unsigned pixels = tp_board_display_pixels() - before;
            if (pixels) {
                ++careCheck.displayFrames;
                careCheck.displayPixels += pixels;
                careCheck.displayUs += us;
                ++careCheck.displayBins[us < 100000 ? us / 1000 : 100];
                if (us > careCheck.maxDisplayUs) careCheck.maxDisplayUs = us;
            }
        }
        if (!careCheck.link && (i & 15u) == 15u) vTaskDelay(pdMS_TO_TICKS(1));
    }
    printf("CARECHECK STEP milliseconds=%u\n", careCheck.milliseconds);
}

void careCommand(const char *command)
{
    unsigned first, second;
    char extra;
    if (!careCheck.active) {
        char option[9] = {};
        int fields = sscanf(command, "BEGIN %u %8s %c", &first, option, &extra);
        bool display = !strcmp(option, "DISPLAY"), link = !strcmp(option, "LINK");
        if (fields == 1 || (fields == 2 && (display || link))) startCareCheck(first, display, link);
        else puts("ERROR expected CARECHECK BEGIN stride [DISPLAY|LINK]");
        return;
    }
    careCheck.deadline = esp_timer_get_time() + 60000000;
    if (!strcmp(command, "END")) {
        printCareResults();
        endCareCheck();
    } else if (!strcmp(command, "ABORT")) {
        endCareCheck();
    } else if (!strcmp(command, "SAMPLE")) {
        // Cumulative counters let a replay measure one scene without saving
        // or reloading the session between actions.
        const TpSessionStats *stats = tp_session_stats(session);
        const Emu *e = tp_session_machine(session);
        printf("CARECHECK SAMPLE ms=%u native_us=%" PRIu64 " display_us=%" PRIu64
            " frames=%u pixels=%" PRIu64 " io_us=%" PRIu64 " reads=%" PRIu64
            " pc=%08" PRIx32 " cycles=%" PRIu64 " lcd_writes=%" PRIu64 " tones=%" PRIu32 "\n",
            careCheck.milliseconds, careCheck.nativeUs, careCheck.displayUs,
            careCheck.displayFrames, careCheck.displayPixels,
            uint64_t(stats->io_microseconds) - careCheck.ioStart, uint64_t(stats->reads) - careCheck.readsStart,
            e->pc, e->cycles, e->lcd_writes - careCheck.lcdStart, stats->tone_starts);
    } else if (!strcmp(command, "FRAME")) {
        printFrame();
    } else if (sscanf(command, "STEP %u %u %c", &first, &second, &extra) == 2 && first > 0 && first <= 1000 && second <= 7) {
        careStep(first, uint8_t(second));
    } else if (sscanf(command, "FRAME %u %c", &first, &extra) == 1 && first < 128 && first % 4 == 0) {
        Emu *e = tp_session_machine(session);
        printf("CARECHECK FRAME %u %u %u %u\n", first, e->lcd.sleep_out && e->lcd.disp_on,
            e->lcd.inverted, !!(e->lcd.madctl & 8));
        printFrameRows(e, first, 4);
        puts("CARECHECK FRAME END");
    } else if (!strcmp(command, "CLOCK")) {
        uint32_t seconds = periph_rtc_get(tp_session_machine(session));
        printf("CLOCK valid=%u epoch=%" PRIu32 " hour=%u minute=%u second=%u\n",
            seconds != 0, seconds, unsigned(seconds / 3600 % 24), unsigned(seconds / 60 % 60), unsigned(seconds % 60));
    } else if (sscanf(command, "CLOCK SET-HOUR %u %c", &first, &extra) == 1 && first <= 23) {
        Emu *e = tp_session_machine(session);
        uint32_t before = periph_rtc_get(e);
        if (!before) { puts("ERROR guest clock is unavailable"); return; }
        periph_rtc_set(e, before - before % 86400 + first * 3600);
        printf("CLOCK CHANGED old=%" PRIu32 " new=%" PRIu32 " hour=%u date-preserved=1\n",
            before, periph_rtc_get(e), first);
    } else {
        puts("ERROR invalid care check command");
    }
}
