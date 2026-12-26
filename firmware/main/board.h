#ifndef TAMAPI_BOARD_H
#define TAMAPI_BOARD_H
#include "esp_err.h"
#include "session.h"

esp_err_t tp_board_enable_battery_hold(void);
bool tp_board_battery_hold_high(void);
bool tp_board_usb_host(void);
int tp_board_battery_mv(bool *charging);
int tp_board_wifi_rssi(void);
esp_err_t tp_board_begin(void);
esp_err_t tp_board_power_begin(void);
void tp_board_power_status(bool ready, bool active, unsigned entries);
bool tp_board_standby_wait(unsigned milliseconds);
void tp_board_audio_standby(bool enabled);
esp_err_t tp_board_mount_sd(void);
uint8_t tp_board_buttons(void);
void tp_board_present(TpSession *session, bool force);
uint32_t tp_board_display_pixels(void);
typedef void (*TpDrawRows)(void *context, unsigned y, unsigned rows, uint16_t *wire);
bool tp_board_present_controls(TpSession *session, bool force, unsigned height, unsigned repaint,
                               TpDrawRows controls, void *context);
void tp_board_screen_off(void);
unsigned tp_board_volume(void);
unsigned tp_board_brightness(void);
unsigned tp_board_lcd_style(void);
esp_err_t tp_board_set_lcd_style(unsigned style);
unsigned tp_board_backlight_duty(void);
void tp_board_set_volume(unsigned percent);
void tp_board_set_brightness(unsigned percent);
esp_err_t tp_board_save_levels(unsigned volume, unsigned brightness);
bool tp_board_menu_frame(unsigned top, unsigned bottom, TpDrawRows compose, void *context);
void tp_board_menu_counters(unsigned *frames, uint64_t *time, unsigned *max);
unsigned tp_board_touch_id(void);
int tp_board_menu_period(void);
unsigned tp_board_lcd_power(void);
unsigned tp_board_scan_peak(void);
unsigned tp_board_menu_aligned(void);
unsigned tp_board_menu_timeouts(void);
bool tp_board_menu_ready(int64_t now, bool requested);
bool tp_board_touch(bool *down, int *x, int *y);
void tp_board_audio(const int16_t *mono, unsigned buttons);
void tp_board_audio_reset(void);
uint32_t tp_board_underruns(void);
uint32_t tp_board_dropped(void);
uint32_t tp_board_audio_errors(void);
uint32_t tp_board_audio_queued(void);
#endif
