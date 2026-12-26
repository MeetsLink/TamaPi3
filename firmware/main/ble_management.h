#pragma once
#include <stdint.h>
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif

// The launcher owns one session at a time. A closed session never reconnects
// until the user explicitly reopens the settings page.
enum { TP_MGR_OFF, TP_MGR_WAIT, TP_MGR_PAIR, TP_MGR_ONLINE };
void tp_mgr_open(void);
void tp_mgr_close(void);
int tp_mgr_state(unsigned *code);
// Raw bytes are consumed exclusively by the application security layer.
// No management request is accepted until the user approves on the board.
unsigned tp_link_read(void *dst, unsigned capacity);
bool tp_link_write(const void *src, unsigned size);
bool tp_mgr_compare(unsigned number);
void tp_mgr_confirm(void);
void tp_secure_clear(void);
bool tp_secure_ready(void);
bool tp_secure_flush(void);
unsigned tp_mgr_read(void *dst, unsigned capacity);
bool tp_mgr_write(const void *src, unsigned size);

#ifdef __cplusplus
}
#endif
