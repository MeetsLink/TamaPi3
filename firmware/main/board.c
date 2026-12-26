#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_rom_gpio.h"
#include "soc/spi_periph.h"
#include "soc/gpio_sig_map.h"
#include "driver/i2c.h"
#include "driver/i2s_std.h"
#include "driver/sdmmc_host.h"
#include "sdmmc_cmd.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_pm.h"
#include "esp_sleep.h"
#include "driver/usb_serial_jtag.h"
#include "hal/usb_serial_jtag_ll.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_wifi.h"
#include "esp_vfs_fat.h"
#include "nvs.h"
#include "es8311.h"
#include "board.h"
#include "audio_cue.h"
#include "lcd_scale.h"

static esp_lcd_panel_handle_t panel;
static esp_lcd_panel_io_handle_t read_io;
static struct {
    int64_t sampled, wrapped, presented, next_probe;
    int last, peak, increasing, decreasing, period, periods, prep_us;
    unsigned aligned, timeouts;
} raster;
static SemaphoreHandle_t display_done;
static TaskHandle_t display_fence;
enum { DisplayChunkPixels = TP_PANEL_SIZE * 16 };
static uint16_t (*display_rows)[DisplayChunkPixels];
static unsigned write_buffer, pending_pixels;
static uint32_t display_pixels_sent;
static unsigned menu_frames_written, menu_max_write_us;
static uint64_t menu_write_us;
static uint8_t touch_id;
static bool display_visible;
static SemaphoreHandle_t audio_mutex, audio_space;
static TpAudioCue audio_cue;
static i2s_chan_handle_t audio_output;
static bool audio_reset;
static bool audio_standby;
static TaskHandle_t audio_worker;
static atomic_uint audio_underruns;
static atomic_uint audio_dropped;
static atomic_uint audio_errors;
static atomic_uint volume = 50;
static atomic_uint lcd_style = TP_LCD_ORIGINAL;
static unsigned brightness = 100;
static const gpio_num_t keys[3] = {GPIO_NUM_0, GPIO_NUM_5, GPIO_NUM_4};
static const gpio_num_t battery_hold = GPIO_NUM_2;
static const gpio_num_t touch_irq = GPIO_NUM_48;
static esp_pm_lock_handle_t awake;
static SemaphoreHandle_t wake_event;
static unsigned sleep_count, input_wakes;
static uint64_t sleep_us;
static unsigned last_panel_sleep, panel_restores;
static adc_oneshot_unit_handle_t battery_adc;
static adc_cali_handle_t battery_cal;

unsigned tp_board_volume(void) { return atomic_load_explicit(&volume, memory_order_relaxed); }
unsigned tp_board_brightness(void) { return brightness; }
unsigned tp_board_lcd_style(void) { return atomic_load_explicit(&lcd_style, memory_order_relaxed); }
unsigned tp_board_backlight_duty(void) { return ledc_get_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0); }
void tp_board_set_volume(unsigned percent) { atomic_store_explicit(&volume, percent, memory_order_relaxed); }

static void backlight(unsigned percent)
{
    ESP_ERROR_CHECK(ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, (percent * 1023 + 50) / 100));
    ESP_ERROR_CHECK(ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0));
}

void tp_board_set_brightness(unsigned percent)
{
    if (brightness == percent) return;
    brightness = percent;
    if (display_visible) backlight(percent);
}

esp_err_t tp_board_save_levels(unsigned sound, unsigned light)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("tamapi_audio", NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_set_u8(handle, "volume", sound);
    if (err == ESP_OK) err = nvs_set_u8(handle, "brightness", light);
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}

esp_err_t tp_board_set_lcd_style(unsigned style)
{
    if (style >= TP_LCD_STYLES) return ESP_ERR_INVALID_ARG;
    if (style == tp_board_lcd_style()) return ESP_OK;
    nvs_handle_t handle;
    esp_err_t err = nvs_open("tamapi3", NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_set_u8(handle, "tamago_lcd", style);
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    if (err == ESP_OK) atomic_store_explicit(&lcd_style, style, memory_order_relaxed);
    return err;
}

void tp_board_screen_off(void)
{
    if (!display_visible) return;
    backlight(0);
    esp_lcd_panel_disp_on_off(panel, false);
    display_visible = false;
    raster.period = raster.periods = 0;
    raster.sampled = raster.wrapped = raster.presented = 0;
}

static void screen_on(void)
{
    if (display_visible) return;
    esp_lcd_panel_disp_on_off(panel, true);
    display_visible = true;
    backlight(brightness);
}

esp_err_t tp_board_enable_battery_hold(void)
{
    // Preload the high output before connecting the pad to the battery switch.
    esp_err_t result = gpio_set_level(battery_hold, 1);
    if (result != ESP_OK) return result;
    const gpio_config_t config = {
        .pin_bit_mask = 1ULL << battery_hold,
        .mode = GPIO_MODE_INPUT_OUTPUT, // Keep the pad readable for INFO.
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    result = gpio_config(&config);
    if (result != ESP_OK) return result;
    return gpio_set_level(battery_hold, 1);
}

bool tp_board_battery_hold_high(void)
{
    return gpio_get_level(battery_hold) != 0;
}

// Waveshare ESP32-S3-Touch-LCD-1.54. GPIO1 measures VBAT through R27/R32
// (200k / 100k). GPIO3 is the active-low charger status, independent of BAT_EN.
static esp_err_t begin_battery_meter(void)
{
    const gpio_config_t pin = {.pin_bit_mask = 1ULL << GPIO_NUM_3, .mode = GPIO_MODE_INPUT,
                               .pull_up_en = GPIO_PULLUP_ENABLE};
    esp_err_t err = gpio_config(&pin);
    if (err != ESP_OK) return err;
    const adc_oneshot_unit_init_cfg_t unit = {.unit_id = ADC_UNIT_1};
    err = adc_oneshot_new_unit(&unit, &battery_adc);
    if (err != ESP_OK) return err;
    const adc_oneshot_chan_cfg_t channel = {.atten = ADC_ATTEN_DB_6, .bitwidth = ADC_BITWIDTH_DEFAULT};
    err = adc_oneshot_config_channel(battery_adc, ADC_CHANNEL_0, &channel);
    if (err == ESP_OK) {
        const adc_cali_curve_fitting_config_t cal = {.unit_id = ADC_UNIT_1, .chan = ADC_CHANNEL_0,
            .atten = channel.atten, .bitwidth = channel.bitwidth};
        err = adc_cali_create_scheme_curve_fitting(&cal, &battery_cal);
    }
    if (err != ESP_OK) {
        adc_oneshot_del_unit(battery_adc);
        battery_adc = NULL;
    }
    return err;
}

bool tp_board_usb_host(void)
{
    return usb_serial_jtag_is_connected();
}

int tp_board_battery_mv(bool *charging)
{
    *charging = !gpio_get_level(GPIO_NUM_3);
    if (!battery_adc || !battery_cal) return 0;
    int raw, sum = 0, mv;
    for (int i = 0; i < 16; ++i) {
        if (adc_oneshot_read(battery_adc, ADC_CHANNEL_0, &raw) != ESP_OK) return 0;
        sum += raw;
    }
    if (adc_cali_raw_to_voltage(battery_cal, (sum + 8) / 16, &mv) != ESP_OK) return 0;
    return mv * 3;
}

int tp_board_wifi_rssi(void)
{
    // Read an existing station connection only. Opening the panel must not
    // start the radio, scan for networks or interfere with BLE game traffic.
    wifi_mode_t mode;
    if (esp_wifi_get_mode(&mode) != ESP_OK || (mode != WIFI_MODE_STA && mode != WIFI_MODE_APSTA))
        return 0;
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK || ap.rssi >= 0 || ap.rssi == INT8_MIN) return 0;
    return ap.rssi;
}

// esp_lcd calls on_color_trans_done from inside the SPI ISR, before the
// driver finishes releasing the bus. Waking the other core directly lets
// its next CASET race that release and strand the bus lock. Deliver the
// semaphore from a task on the interrupt's own core, after the ISR returns.
static void display_fence_task(void *context)
{
    (void)context;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        xSemaphoreGive(display_done);
    }
}

static bool IRAM_ATTR display_complete(esp_lcd_panel_io_handle_t io,
    esp_lcd_panel_io_event_data_t *event, void *context)
{
    (void)io; (void)event; (void)context;
    BaseType_t wake = pdFALSE;
    vTaskNotifyGiveFromISR(display_fence, &wake);
    if (wake) portYIELD_FROM_ISR();
    return wake == pdTRUE;
}

static esp_err_t finish_draw(void)
{
    if (!pending_pixels) return ESP_OK;
    if (xSemaphoreTake(display_done, pdMS_TO_TICKS(1000)) != pdTRUE) return ESP_ERR_TIMEOUT;
    display_pixels_sent += pending_pixels;
    pending_pixels = 0;
    return ESP_OK;
}

static esp_err_t init_panel(void)
{
    esp_err_t err = esp_lcd_panel_reset(panel);
    if (err == ESP_OK) err = esp_lcd_panel_init(panel);
    if (err == ESP_OK) err = esp_lcd_panel_invert_color(panel, true);
    return err;
}

static esp_err_t draw(int x0, int y0, int x1, int y1)
{
    esp_err_t result = finish_draw();
    if (result != ESP_OK) return result;
    // After a battery sleep the external controller may have lost its GRAM
    // or reset to Sleep In. Reinitialize only once, before the first full
    // repaint. Keep the backlight dark until the final DMA transfer finishes.
    if (last_panel_sleep != sleep_count) {
        backlight(0);
        display_visible = false;
        result = init_panel();
        if (result != ESP_OK) return result;
        last_panel_sleep = sleep_count;
        ++panel_restores;
    }
    result = esp_lcd_panel_draw_bitmap(panel, x0, y0, x1, y1, display_rows[write_buffer]);
    if (result == ESP_OK) {
        pending_pixels = (x1 - x0) * (y1 - y0);
        write_buffer ^= 1;
    }
    return result;
}

uint32_t tp_board_display_pixels(void) { return display_pixels_sent; }

/* Keep the normal panel driver and its hardware CS unchanged. During a
 * read only, select the same panel with GPIO and clock SDA bidirectionally. */
static uint32_t read_panel(unsigned command)
{
    if (!read_io) {
        esp_lcd_panel_io_spi_config_t slow = {.dc_gpio_num=45, .cs_gpio_num=-1, .pclk_hz=2000000,
            .trans_queue_depth=1, .lcd_cmd_bits=8, .lcd_param_bits=8, .flags.sio_mode=1};
        if (esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST,&slow,&read_io)!=ESP_OK) return UINT32_MAX;
    }
    uint8_t data[4] = {0};
    gpio_set_level(GPIO_NUM_21, 1);
    esp_rom_gpio_connect_out_signal(21, SIG_GPIO_OUT_IDX, false, false);
    gpio_set_level(GPIO_NUM_21, 0);
    esp_err_t ok = esp_lcd_panel_io_rx_param(read_io, command, data, sizeof data);
    gpio_set_level(GPIO_NUM_21, 1);
    esp_rom_gpio_connect_out_signal(21, spi_periph_signal[SPI2_HOST].spics_out[0], false, false);
    return ok == ESP_OK ? ((uint32_t)data[0]<<24 | (uint32_t)data[1]<<16 | data[2]<<8 | data[3]) : UINT32_MAX;
}

int tp_board_menu_period(void) { return raster.period; }
unsigned tp_board_scan_peak(void) { return raster.peak; }
unsigned tp_board_lcd_power(void) { return read_panel(0x0a) >> 24; }

static int scan_sample(int64_t now)
{
    int line=(read_panel(0x45)>>15)&0xffff;
    if (line>400) return -1;
    int delta=line-raster.last;
    if (now-raster.sampled<3500) {
        if (delta>0 && delta<100) ++raster.increasing;
        if (delta<0 && delta>-100) ++raster.decreasing;
        bool wrap=raster.increasing>=raster.decreasing ? delta < -140 : delta > 140;
        if (wrap) {
            int interval=(int)(now-raster.wrapped);
            if (interval>=11000 && interval<=24000) {
                raster.period = raster.period ? (3*raster.period+interval)/4 : interval;
                ++raster.periods;
            }
            raster.wrapped=now;
        }
    }
    raster.last=line;
    if (line>raster.peak) raster.peak=line;
    raster.sampled=now;
    return raster.decreasing>raster.increasing ? raster.peak-line : line;
}

bool tp_board_menu_ready(int64_t now, bool requested)
{
    if (!display_visible) return true;
    if (raster.periods<4 && now>=raster.next_probe && now-raster.sampled>=800) {
        scan_sample(now);
        // Continue sampling after startup or a wake up. A sleeping panel
        // can legitimately return a constant line for several refreshes.
        if (raster.peak<120 && now>1000000) raster.next_probe=now+1000;
    }
    if (!requested || !raster.period || !raster.presented) return true;
    return now >= raster.presented+raster.period-raster.prep_us-2600;
}

static void align_menu_write(void)
{
    if (!raster.period || raster.peak<200) return;
    int64_t start=esp_timer_get_time();
    while (esp_timer_get_time()-start<28000) {
        int64_t now=esp_timer_get_time();
        int line=scan_sample(now);
        if (line>=raster.peak-52 && line<=raster.peak-10 && now-raster.presented>raster.period*2/3) {
            raster.presented=now;
            ++raster.aligned;
            return;
        }
        vTaskDelay(1);
    }
    ++raster.timeouts;
    raster.period=raster.periods=0;
    raster.presented=0;
}
unsigned tp_board_menu_aligned(void) { return raster.aligned; }
unsigned tp_board_menu_timeouts(void) { return raster.timeouts; }

void tp_board_menu_counters(unsigned *frames, uint64_t *time, unsigned *max)
{
    *frames = menu_frames_written; *time = menu_write_us; *max = menu_max_write_us;
}

bool tp_board_menu_frame(unsigned top, unsigned bottom, TpDrawRows compose, void *context)
{
    // The inactive DMA buffer can be drawn while the panel consumes the other.
    // A full-screen blur changes almost every tile during a horizontal swipe.
    int64_t prepare=esp_timer_get_time(), start=prepare;
    for (unsigned y=top; y<bottom; y+=16) {
        unsigned rows=bottom-y<16 ? bottom-y : 16;
        compose(context,y,rows,display_rows[write_buffer]);
        if (y==top) {
            raster.prep_us=(int)(esp_timer_get_time()-prepare);
            align_menu_write();
            start=esp_timer_get_time();
        }
        if (draw(0,y,240,y+rows)!=ESP_OK) return false;
    }
    if (finish_draw()!=ESP_OK) return false;
    unsigned elapsed=(unsigned)(esp_timer_get_time()-start);
    ++menu_frames_written;
    menu_write_us+=elapsed;
    if (elapsed>menu_max_write_us) menu_max_write_us=elapsed;
    screen_on();
    return true;
}

static bool touch_read(uint8_t reg, uint8_t *data, size_t length)
{
    return i2c_master_write_read_device(I2C_NUM_0, 0x15, &reg, 1, data, length, pdMS_TO_TICKS(4)) == ESP_OK;
}

static void begin_touch(void)
{
    gpio_set_direction(GPIO_NUM_47, GPIO_MODE_OUTPUT);
    gpio_set_level(GPIO_NUM_47, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(GPIO_NUM_47, 1);
    vTaskDelay(pdMS_TO_TICKS(60));
    if (!touch_read(0xa7, &touch_id, 1)) { touch_id = 0; return; }
    const uint8_t awake[] = {0xfe, 1}; /* CST816: keep contact reports readable while stationary. */
    i2c_master_write_to_device(I2C_NUM_0, 0x15, awake, sizeof awake, pdMS_TO_TICKS(10));
}

unsigned tp_board_touch_id(void) { return touch_id; }

bool tp_board_touch(bool *down, int *x, int *y)
{
    uint8_t data[5];
    if (!touch_id || !touch_read(0x02, data, sizeof data)) return false;
    *down = (data[0] & 15) == 1 && (data[1] >> 6) != 1;
    if (*down) {
        *x = ((data[1] & 15) << 8) | data[2];
        *y = ((data[3] & 15) << 8) | data[4];
        if (*x >= 240 || *y >= 240) return false;
    }
    return true;
}

struct GameBand {
    const Lcd *lcd;
    unsigned height;
    TpDrawRows controls;
    void *context;
    unsigned style;
};

/* Both the uncovered strip under a moving panel and the normal frame must
 * use the same renderer, including when the guest hasn't written new dots. */
static void game_row(const struct GameBand *band, TpPanelRect rect, unsigned y, uint16_t *wire)
{
    if (band->style < TP_LCD_STYLES) tp_tamago_lcd_row(band->lcd, band->style, y, wire);
    else tp_lcd_scale_row(band->lcd, rect, y, wire);
}

static void game_band_rows(void *ptr, unsigned y, unsigned rows, uint16_t *wire)
{
    struct GameBand *band = ptr;
    unsigned end = y + rows;
    if (y < band->height) {
        unsigned covered = (end < band->height ? end : band->height) - y;
        band->controls(band->context, y, covered, wire);
        y += covered;
        wire += covered * TP_PANEL_SIZE;
    }
    for (; y < end; ++y, wire += TP_PANEL_SIZE) {
        if (band->lcd) game_row(band, (TpPanelRect){0,0,TP_PANEL_SIZE,TP_PANEL_SIZE}, y, wire);
        else memset(wire, 0, TP_PANEL_SIZE * sizeof(*wire));
    }
}

bool tp_board_present_controls(TpSession *session, bool force, unsigned height, unsigned repaint,
                               TpDrawRows controls, void *context)
{
    static bool guest_was_on;
    static unsigned last_style = TP_LCD_STYLES;
    Emu *machine = tp_session_machine(session);
    if (!machine) return false;
    Lcd *lcd = &machine->lcd;
    bool on = lcd->disp_on && lcd->sleep_out;
    bool tamago = tp_session_profile(session) == TP_MACHINE_TAMAGO;
    unsigned style = tamago ? tp_board_lcd_style() : TP_LCD_STYLES;
    struct GameBand band = {on ? lcd : NULL, height, controls, context, style};
    force |= !display_visible || on != guest_was_on || style != last_style;
    if (!on && !height) {
        tp_board_screen_off();
        guest_was_on = false;
        return true;
    }
    if (height && force) repaint = TP_PANEL_SIZE;
    if (repaint) {
        if (!tamago) tp_lcd_scale_begin(lcd, true);
        if (!tp_board_menu_frame(0, repaint, game_band_rows, &band)) return false;
    }
    if (on) {
        TpPanelRect rect;
        if (tamago) {
            /* The module dirties the entire thumbnail on a DRAM change. */
            bool dirty = lcd->dx0 <= lcd->dx1 && lcd->dy0 <= lcd->dy1;
            rect = force || dirty ? (TpPanelRect){0,0,TP_PANEL_SIZE,TP_PANEL_SIZE} : (TpPanelRect){0};
        } else rect = tp_lcd_scale_begin(lcd, force);
        unsigned width = rect.x1 - rect.x0;
        if (width) {
            tp_session_note_frame(session);
            if (rect.y0 < repaint) rect.y0 = repaint;
            if (rect.y0 < height) rect.y0 = height;
            unsigned per_chunk = DisplayChunkPixels / width;
            for (unsigned y = rect.y0; y < rect.y1; ) {
                unsigned rows = rect.y1 - y < per_chunk ? rect.y1 - y : per_chunk;
                for (unsigned row = 0; row < rows; ++row)
                    game_row(&band, rect, y + row, display_rows[write_buffer] + row * width);
                if (draw(rect.x0, y, rect.x1, y + rows) != ESP_OK) return false;
                y += rows;
            }
            if (finish_draw() != ESP_OK) return false;
            lcd->dx0 = lcd->dy0 = 128;
            lcd->dx1 = lcd->dy1 = -1;
        }
    }
    guest_was_on = on;
    last_style = style;
    screen_on();
    return true;
}

void tp_board_present(TpSession *session, bool force)
{
    tp_board_present_controls(session, force, 0, 0, NULL, NULL);
}

uint8_t tp_board_buttons(void)
{
    static uint8_t candidate, stable;
    static int64_t changed;
    uint8_t raw = 0;
    for (unsigned i = 0; i < 3; ++i) if (!gpio_get_level(keys[i])) raw |= 1u << i;
    int64_t now = esp_timer_get_time();
    if (raw != candidate) { candidate = raw; changed = now; }
    if (now - changed >= 12000) stable = candidate;
    return stable;
}

// Lock the normal CPU clock outside the short waits explicitly granted by
// the game task. FreeRTOS also respects USB, SD, I2S and radio driver locks.
static esp_err_t IRAM_ATTR slept(int64_t elapsed, void *unused)
{
    (void)unused;
    if (elapsed >= 1000) {
        ++sleep_count;
        sleep_us += elapsed;
    }
    return ESP_OK;
}

static void wake_input(void *arg)
{
    // Level-triggered. Keep a held button from continuously retriggering.
    gpio_intr_disable((gpio_num_t)(uintptr_t)arg);
    BaseType_t wake = pdFALSE;
    xSemaphoreGiveFromISR(wake_event, &wake);
    if (wake) portYIELD_FROM_ISR();
}

static gpio_num_t wake_pin(unsigned index) { return index < 3 ? keys[index] : touch_irq; }

esp_err_t tp_board_power_begin(void)
{
    esp_err_t err;
    if ((err = esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "game", &awake)) != ESP_OK) return err;
    if ((err = esp_pm_lock_acquire(awake)) != ESP_OK) return err;
    wake_event = xSemaphoreCreateBinary();
    if (!wake_event) return ESP_ERR_NO_MEM;
    // IDF isolates GPIOs by default in automatic light sleep. In particular,
    // a floating LCD_RST or CS can leave the ST7789 black after wake.
    const gpio_num_t retained[] = {
        battery_hold, GPIO_NUM_7, GPIO_NUM_46,             // BAT_EN, PA, backlight
        GPIO_NUM_40, GPIO_NUM_21, GPIO_NUM_45,             // LCD reset, CS, D/C
        GPIO_NUM_38, GPIO_NUM_39,                          // SPI clock and data
        GPIO_NUM_47, GPIO_NUM_41, GPIO_NUM_42,             // touch reset, shared I2C
        GPIO_NUM_19, GPIO_NUM_20,                          // USB D- and D+
        GPIO_NUM_13, GPIO_NUM_14, GPIO_NUM_15, GPIO_NUM_16, GPIO_NUM_17, GPIO_NUM_18 // SD
    };
    for (unsigned i=0; i<sizeof retained/sizeof retained[0]; ++i)
        if ((err = gpio_sleep_sel_dis(retained[i])) != ESP_OK) return err;
    if (touch_id) {
        gpio_set_direction(touch_irq, GPIO_MODE_INPUT);
        gpio_set_pull_mode(touch_irq, GPIO_PULLUP_ONLY);
    }
    err = gpio_install_isr_service(0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
    for (unsigned i=0; i<(touch_id ? 4 : 3); ++i) {
        gpio_num_t pin = wake_pin(i);
        if ((err = gpio_isr_handler_add(pin, wake_input, (void *)(uintptr_t)pin)) != ESP_OK) return err;
        gpio_intr_disable(pin);
        if ((err = gpio_wakeup_enable(pin, GPIO_INTR_LOW_LEVEL)) != ESP_OK) return err;
    }
    if ((err = esp_sleep_enable_gpio_wakeup()) != ESP_OK) return err;
    esp_pm_sleep_cbs_register_config_t callbacks = {.exit_cb = slept};
    if ((err = esp_pm_light_sleep_register_cbs(&callbacks)) != ESP_OK) return err;
    const esp_pm_config_t config = {.max_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
        .min_freq_mhz = 80, .light_sleep_enable = true};
    return esp_pm_configure(&config);
}

bool tp_board_standby_wait(unsigned milliseconds)
{
    if (usb_serial_jtag_is_connected()) return false;
    unsigned count = touch_id ? 4 : 3;
    for (unsigned i=0; i<count; ++i) gpio_intr_enable(wake_pin(i));
    esp_pm_lock_release(awake);
    bool input = xSemaphoreTake(wake_event, pdMS_TO_TICKS(milliseconds)) == pdTRUE;
    esp_pm_lock_acquire(awake);
    for (unsigned i=0; i<count; ++i) gpio_intr_disable(wake_pin(i));
    // The S3 gates the USB Serial/JTAG peripheral clock in light sleep.
    // Restore the driver's receive interrupt if the peripheral lost it.
    if (!(usb_serial_jtag_ll_get_intr_ena_status() & USB_SERIAL_JTAG_INTR_SERIAL_OUT_RECV_PKT))
        usb_serial_jtag_ll_ena_intr_mask(USB_SERIAL_JTAG_INTR_SERIAL_OUT_RECV_PKT);
    if (input) ++input_wakes;
    return !input && !usb_serial_jtag_is_connected();
}

void tp_board_power_status(bool ready, bool active, unsigned entries)
{
    // Called on the game task while the CPU lock is held.
    printf("POWER ready=%u active=%u usb=%u entries=%u sleeps=%u sleep_us=%llu inputs=%u hold=%u panel_restores=%u\n",
           ready, active, usb_serial_jtag_is_connected(), entries, sleep_count, (unsigned long long)sleep_us,
           input_wakes, tp_board_battery_hold_high(), panel_restores);
}

void tp_board_audio_standby(bool enabled)
{
    xSemaphoreTake(audio_mutex, portMAX_DELAY);
    audio_standby = enabled;
    if (enabled) {
        tp_audio_reset(&audio_cue);
        audio_reset = true;
    }
    xSemaphoreGive(audio_mutex);
    if (!enabled) xTaskNotifyGive(audio_worker);
}

static void audio_task(void *context)
{
    (void)context;
    int16_t mono[240], stereo[480];
    bool playing = false;
    unsigned preroll = 120 * TpAudioBlock;
    for (;;) {
        xSemaphoreTake(audio_mutex, portMAX_DELAY);
        if (audio_standby) {
            xSemaphoreGive(audio_mutex);
            // Only the writer changes I2S state, after any in-flight write.
            gpio_set_level(GPIO_NUM_7, 0);
            bool off = i2s_channel_disable(audio_output) == ESP_OK;
            if (!off) atomic_fetch_add(&audio_errors, 1);
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            while (off && i2s_channel_enable(audio_output) != ESP_OK) {
                atomic_fetch_add(&audio_errors, 1);
                vTaskDelay(pdMS_TO_TICKS(10));
            }
            gpio_set_level(GPIO_NUM_7, 1);
            continue;
        }
        if (audio_reset) {
            playing = false;
            preroll = 120 * TpAudioBlock;
            audio_reset = false;
        }
        unsigned queued = tp_audio_count(&audio_cue);
        if (!playing && queued >= preroll) playing = true;
        size_t received = playing ? tp_audio_take(&audio_cue, mono, 240) * sizeof mono[0] : 0;
        if (queued > TpAudioCapacity - TpAudioBlock && received)
            xSemaphoreGive(audio_space);
        xSemaphoreGive(audio_mutex);
        if (playing && received < sizeof mono) {
            atomic_fetch_add(&audio_underruns, 1);
            /* A slow guest scene can stall the producer again immediately. */
            preroll = 180 * TpAudioBlock;
            playing = false;
        }
        int gain = (int)tp_board_volume();
        for (unsigned i = 0; i < 240; ++i) {
            int16_t sample = i * sizeof(int16_t) < received ? (int16_t)((int32_t)mono[i] * gain / 100) : 0;
            stereo[i * 2] = stereo[i * 2 + 1] = sample;
        }
        size_t written = 0;
        if (i2s_channel_write(audio_output, stereo, sizeof stereo, &written, 1000) != ESP_OK || written != sizeof stereo) {
            atomic_fetch_add(&audio_errors, 1);
            vTaskDelay(pdMS_TO_TICKS(1));
        }
    }
}

void tp_board_audio(const int16_t *mono, unsigned buttons)
{
    if (!mono) return;
    xSemaphoreTake(audio_mutex, portMAX_DELAY);
    TickType_t started = xTaskGetTickCount(), timeout = pdMS_TO_TICKS(1000);
    while (tp_audio_count(&audio_cue) > TpAudioCapacity - TpAudioBlock) {
        TickType_t elapsed = xTaskGetTickCount() - started;
        if (elapsed >= timeout) break;
        xSemaphoreGive(audio_mutex);
        xSemaphoreTake(audio_space, timeout - elapsed);
        xSemaphoreTake(audio_mutex, portMAX_DELAY);
    }
    unsigned sent = tp_audio_append(&audio_cue, mono, TpAudioBlock, buttons);
    xSemaphoreGive(audio_mutex);
    if (sent < TpAudioBlock) atomic_fetch_add(&audio_dropped, TpAudioBlock - sent);
}

void tp_board_audio_reset(void)
{
    xSemaphoreTake(audio_mutex, portMAX_DELAY);
    tp_audio_reset(&audio_cue);
    audio_reset = true;
    xSemaphoreGive(audio_mutex);
}
uint32_t tp_board_underruns(void) { return atomic_load(&audio_underruns); }
uint32_t tp_board_dropped(void) { return atomic_load(&audio_dropped); }
uint32_t tp_board_audio_errors(void) { return atomic_load(&audio_errors); }
uint32_t tp_board_audio_queued(void)
{
    xSemaphoreTake(audio_mutex, portMAX_DELAY);
    unsigned count = tp_audio_count(&audio_cue);
    xSemaphoreGive(audio_mutex);
    return count;
}

static esp_err_t begin_audio(void)
{
    gpio_set_direction(GPIO_NUM_7, GPIO_MODE_OUTPUT);
    gpio_set_level(GPIO_NUM_7, 0);
    i2c_config_t i2c = {.mode = I2C_MODE_MASTER, .sda_io_num = 42, .scl_io_num = 41,
        .sda_pullup_en = true, .scl_pullup_en = true, .master.clk_speed = 400000};
    esp_err_t result = i2c_param_config(I2C_NUM_0, &i2c);
    if (result != ESP_OK) return result;
    result = i2c_driver_install(I2C_NUM_0, I2C_MODE_MASTER, 0, 0, 0);
    if (result != ESP_OK) return result;
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
    channel.dma_desc_num = 3;
    channel.dma_frame_num = 240;
    channel.auto_clear_after_cb = true;
    result = i2s_new_channel(&channel, &audio_output, NULL);
    if (result != ESP_OK) return result;
    i2s_std_config_t format = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(48000),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {.mclk = 8, .bclk = 9, .ws = 10, .dout = 12, .din = I2S_GPIO_UNUSED}};
    result = i2s_channel_init_std_mode(audio_output, &format);
    if (result != ESP_OK) return result;
    result = i2s_channel_enable(audio_output);
    if (result != ESP_OK) return result;
    es8311_handle_t codec = es8311_create(I2C_NUM_0, ES8311_ADDRESS_0);
    if (!codec) return ESP_ERR_NO_MEM;
    es8311_clock_config_t clock = {.mclk_from_mclk_pin = true, .mclk_frequency = 48000 * 256, .sample_frequency = 48000};
    result = es8311_init(codec, &clock, ES8311_RESOLUTION_16, ES8311_RESOLUTION_16);
    if (result == ESP_OK) result = es8311_voice_volume_set(codec, 75, NULL);
    if (result == ESP_OK) result = es8311_microphone_config(codec, false);
    es8311_delete(codec);
    if (result != ESP_OK) return result;
    nvs_handle_t settings;
    if (nvs_open("tamapi3", NVS_READONLY, &settings) == ESP_OK) {
        uint8_t saved;
        if (nvs_get_u8(settings, "tamago_lcd", &saved) == ESP_OK && saved < TP_LCD_STYLES)
            atomic_store_explicit(&lcd_style, saved, memory_order_relaxed);
        nvs_close(settings);
    }
    if (nvs_open("tamapi_audio", NVS_READONLY, &settings) == ESP_OK) {
        uint8_t saved;
        if (nvs_get_u8(settings, "volume", &saved) == ESP_OK && saved <= 100) tp_board_set_volume(saved);
        if (nvs_get_u8(settings, "brightness", &saved) == ESP_OK && saved >= 5 && saved <= 100) brightness = saved;
        nvs_close(settings);
    }
    audio_cue.samples = heap_caps_malloc(TpAudioCapacity * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    audio_mutex = xSemaphoreCreateMutex();
    audio_space = xSemaphoreCreateBinary();
    if (!audio_cue.samples || !audio_mutex || !audio_space) return ESP_ERR_NO_MEM;
    if (xTaskCreatePinnedToCore(audio_task, "audio", 4096, NULL, 4, &audio_worker, 0) != pdPASS) return ESP_ERR_NO_MEM;
    gpio_set_level(GPIO_NUM_7, 1);
    return ESP_OK;
}

esp_err_t tp_board_mount_sd(void)
{
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.max_freq_khz = SDMMC_FREQ_HIGHSPEED;
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 4;
    slot.clk = 16; slot.cmd = 15;
    slot.d0 = 17; slot.d1 = 18; slot.d2 = 13; slot.d3 = 14;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    esp_vfs_fat_sdmmc_mount_config_t config = {.format_if_mount_failed = false, .max_files = 12, .allocation_unit_size = 16384};
    sdmmc_card_t *card = NULL;
    esp_err_t result = esp_vfs_fat_sdmmc_mount("/sdcard", &host, &slot, &config, &card);
    if (result == ESP_OK) sdmmc_card_print_info(stdout, card);
    return result;
}

esp_err_t tp_board_begin(void)
{
    ESP_ERROR_CHECK_WITHOUT_ABORT(begin_battery_meter());
    for (unsigned i = 0; i < 3; ++i) {
        gpio_set_direction(keys[i], GPIO_MODE_INPUT);
        gpio_set_pull_mode(keys[i], GPIO_PULLUP_ONLY);
    }
    ledc_timer_config_t timer = {.speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = LEDC_TIMER_0, .freq_hz = 10000, .clk_cfg = LEDC_AUTO_CLK};
    esp_err_t result = ledc_timer_config(&timer);
    if (result != ESP_OK) return result;
    ledc_channel_config_t bl = {.gpio_num = GPIO_NUM_46, .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0, .timer_sel = LEDC_TIMER_0, .duty = 0};
    if ((result = ledc_channel_config(&bl)) != ESP_OK) return result;
    display_done = xSemaphoreCreateBinary();
    tp_lcd_scale_init();
    display_rows = heap_caps_malloc(2 * sizeof *display_rows, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!display_done || !display_rows) return ESP_ERR_NO_MEM;
    // The default SPI interrupt affinity is the core initializing the bus.
    // app_main is pinned, so the completion fence always runs on that core.
    if (xTaskCreatePinnedToCore(display_fence_task, "lcd_done", 1536, NULL, 6,
                                &display_fence, xPortGetCoreID()) != pdPASS) return ESP_ERR_NO_MEM;
    spi_bus_config_t bus = {.mosi_io_num = 39, .miso_io_num = -1, .sclk_io_num = 38,
        .quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = sizeof *display_rows};
    result = spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO);
    if (result != ESP_OK) return result;
    // The LCD is the only SPI2 peripheral. Both device handles share its chip
    // select so reads can use the controller's slower bidirectional SDA timing.
    esp_lcd_panel_io_spi_config_t io_config = {.dc_gpio_num = 45, .cs_gpio_num = 21,
        .pclk_hz = 80000000, .spi_mode = 0, .trans_queue_depth = 2,
        .on_color_trans_done = display_complete, .lcd_cmd_bits = 8, .lcd_param_bits = 8};
    esp_lcd_panel_io_handle_t io;
    result = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &io_config, &io);
    if (result != ESP_OK) return result;
    esp_lcd_panel_dev_config_t lcd = {.reset_gpio_num = 40, .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB, .bits_per_pixel = 16};
    result = esp_lcd_new_panel_st7789(io, &lcd, &panel);
    if (result != ESP_OK) return result;
    if ((result = init_panel()) != ESP_OK) return result;
    result = begin_audio();
    if (result == ESP_OK) begin_touch();
    return result;
}
