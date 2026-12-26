#include "ble_ir.h"
#include "ble_management.h"
#include "esp_random.h"
#include <stdio.h>
#include <string.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

/* TamaPi3 UART protocol v1. One characteristic, writes to the peripheral,
 * notifications to the central. ATT payloads concatenate into one byte stream. */
#define TP_UUID(id) BLE_UUID128_INIT(0xa1,0x5f,0xc8,0x27,0x51,0xb0,0x22,0x91,0xac,0x4c,0xe4,0xbf,id,0x49,0x30,0xc8)
static const ble_uuid128_t service_uuid = TP_UUID(0x10), stream_uuid = TP_UUID(0x11);
/* Distinct discovery tokens keep the GPIO envelopes away from iD L UART
 * peers. Both modes use the same bidirectional GATT transport. */
static const ble_uuid128_t color_uuid = TP_UUID(0x12);
enum { QueueBytes = 2048, PacketBytes = 182, PendingTimeoutUs = 2000000 };
typedef struct { uint8_t data[QueueBytes]; unsigned head, count; } ByteQueue;
static ByteQueue tx, rx;
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
/* Protected by lock. A session change invalidates even a still-live ACL link. */
static unsigned session_id, generation, sent, received, errors;
static bool playing, seeking, ready, broken, gpio_mode;
static int64_t first_pending;

/* Game task only. */
static TpIrWire wire;
static Emu *owner;
static TpIrBind binder;
static unsigned wire_generation;
static int64_t last_activity;
static bool initialized; /* protected by lock */
/* Game task only. Recognize on-wire IrLAP XID commands across guest slices. */
static struct {
    uint8_t header[13], used, retries;
    bool in_frame, escaped;
} sir;

static unsigned discovery_turnaround(const uint8_t *bytes, unsigned count)
{
    unsigned delay_ms = 0;
    while (count--) {
        uint8_t b = *bytes++;
        if (b == 0xc0) {
            sir.in_frame = true;
            sir.used = 0;
            sir.escaped = false;
        } else if (sir.in_frame && b == 0xc1) {
            /* XID command, format 1, broadcast destination, numbered slot.
             * The peer sends its real XID response during this slot. Leave
             * time for both BLE hops before the ROM closes its receive window.
             * Slot 0xff is the final announcement and takes no response. */
            if (sir.used == sizeof sir.header && sir.header[0] == 0xff &&
                sir.header[1] == 0x3f && sir.header[2] == 1 &&
                !memcmp(sir.header + 7, "\xff\xff\xff\xff", 4)) {
                if (sir.header[12] != 0xff) {
                    delay_ms = 80 + 40 * sir.retries;
                    if (sir.retries < 2) ++sir.retries;
                }
            } else sir.retries = 0;
            sir.in_frame = false;
        } else if (sir.in_frame && sir.used < sizeof sir.header) {
            if (b == 0x7d && !sir.escaped) sir.escaped = true;
            else {
                sir.header[sir.used++] = sir.escaped ? b ^ 0x20 : b;
                sir.escaped = false;
            }
        }
    }
    return delay_ms;
}

/* NimBLE host task only. */
static uint16_t conn = BLE_HS_CONN_HANDLE_NONE, local_value, remote_value, service_end, remote_cccd;
static uint16_t service_start;
static uint8_t addr_type, own_addr[6];
static ble_addr_t waiting_peer;
static int64_t first_seen, last_seen;
static unsigned host_session;
static const ble_uuid128_t *discovery_uuid = &service_uuid;
static bool central, write_pending;
static int64_t handshake_deadline;
static struct ble_npl_callout timer;

static bool enqueue(ByteQueue *q, const uint8_t *data, unsigned len)
{
    if (len > QueueBytes - q->count) return false;
    unsigned tail = (q->head + q->count) % QueueBytes;
    unsigned first = QueueBytes - tail;
    if (first > len) first = len;
    memcpy(q->data + tail, data, first);
    memcpy(q->data, data + first, len - first);
    q->count += len;
    return true;
}

static unsigned peek(const ByteQueue *q, uint8_t *data, unsigned max)
{
    unsigned len = q->count < max ? q->count : max;
    unsigned first = QueueBytes - q->head;
    if (first > len) first = len;
    memcpy(data, q->data + q->head, first);
    memcpy(data + first, q->data, len - first);
    return len;
}

static void consume(ByteQueue *q, unsigned len)
{
    q->head = (q->head + len) % QueueBytes;
    q->count -= len;
}

static void clear_link(void) /* under lock */
{
    tx.count = rx.count = 0;
    first_pending = 0;
    ready = broken = false;
    ++generation;
}

static void terminate(void)
{
    if (conn != BLE_HS_CONN_HANDLE_NONE)
        ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
}

static bool same_session(void)
{
    portENTER_CRITICAL(&lock);
    bool valid = seeking && host_session == session_id && !broken;
    portEXIT_CRITICAL(&lock);
    return valid;
}

static void connected(void)
{
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&lock);
    if (playing && host_session == session_id && !broken) {
        if (first_pending && now - first_pending > PendingTimeoutUs) tx.count = 0;
        first_pending = 0;
        ready = true;
    }
    portEXIT_CRITICAL(&lock);
    handshake_deadline = 0;
}

static int receive_packet(const struct os_mbuf *om)
{
    uint8_t data[PacketBytes];
    unsigned n = OS_MBUF_PKTLEN(om);
    if (n > sizeof data || os_mbuf_copydata(om, 0, n, data)) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    portENTER_CRITICAL(&lock);
    bool valid = playing && host_session == session_id && !broken;
    if (valid && !enqueue(&rx, data, n)) { broken = true; ++errors; valid = false; }
    if (valid) received += n;
    portEXIT_CRITICAL(&lock);
    return valid ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

#include "ble_management.inc"

static int access_value(uint16_t handle, uint16_t attr, struct ble_gatt_access_ctxt *ctx, void *arg)
{
    if (handle != conn || central || handshake_deadline || ctx->op != BLE_GATT_ACCESS_OP_WRITE_CHR)
        return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
    return receive_packet(ctx->om);
}

static const struct ble_gatt_chr_def characteristics[] = {
    {.uuid = &stream_uuid.u, .access_cb = access_value, .val_handle = &local_value,
     .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_NOTIFY}, {0}
};
static const struct ble_gatt_svc_def services[] = {
    {.type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &service_uuid.u, .characteristics = characteristics},
    {.type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &mgr_service.u, .characteristics = mgr_chars}, {0}
};

static int subscribed(uint16_t handle, const struct ble_gatt_error *error, struct ble_gatt_attr *attr, void *arg)
{
    if (handle == conn) {
        if (error->status || !same_session()) terminate();
        else connected();
    }
    return 0;
}

static int descriptor(uint16_t handle, const struct ble_gatt_error *error, uint16_t value,
                      const struct ble_gatt_dsc *dsc, void *arg)
{
    if (handle != conn) return 0;
    if (!error->status) {
        if (value == remote_value && ble_uuid_u16(&dsc->uuid.u) == 0x2902) remote_cccd = dsc->handle;
        return 0;
    }
    const uint8_t notify[2] = {1, 0};
    if (error->status != BLE_HS_EDONE || !remote_cccd ||
        ble_gattc_write_flat(conn, remote_cccd, notify, sizeof notify, subscribed, NULL)) terminate();
    return 0;
}

static int characteristic(uint16_t handle, const struct ble_gatt_error *error,
                          const struct ble_gatt_chr *chr, void *arg)
{
    if (handle != conn) return 0;
    if (!error->status) {
        unsigned required = BLE_GATT_CHR_PROP_WRITE | BLE_GATT_CHR_PROP_NOTIFY;
        if ((chr->properties & required) == required) remote_value = chr->val_handle;
        return 0;
    }
    if (error->status != BLE_HS_EDONE || !remote_value ||
        ble_gattc_disc_all_dscs(conn, remote_value, service_end, descriptor, NULL)) terminate();
    return 0;
}

static int service(uint16_t handle, const struct ble_gatt_error *error, const struct ble_gatt_svc *svc, void *arg)
{
    if (handle != conn) return 0;
    if (!error->status) { service_start = svc->start_handle; service_end = svc->end_handle; return 0; }
    if (error->status != BLE_HS_EDONE || !service_start ||
        ble_gattc_disc_chrs_by_uuid(conn, service_start, service_end, &stream_uuid.u, characteristic, NULL)) terminate();
    return 0;
}

static int gap_event(struct ble_gap_event *event, void *arg);
static void consider(const struct ble_gap_disc_desc *adv)
{
    if (conn != BLE_HS_CONN_HANDLE_NONE || !same_session() || ble_gap_conn_active() ||
        adv->event_type != BLE_HCI_ADV_RPT_EVTYPE_ADV_IND) return;
    struct ble_hs_adv_fields fields;
    if (ble_hs_adv_parse_fields(&fields, adv->data, adv->length_data)) return;
    for (unsigned i = 0; i < fields.num_uuids128; ++i) {
        if (ble_uuid_cmp(&fields.uuids128[i].u, &discovery_uuid->u)) continue;
        /* Break simultaneous starts by address. If only one side can hear
         * advertisements, the listener takes over after a short grace period. */
        if (memcmp(own_addr, adv->addr.val, sizeof own_addr) <= 0) {
            int64_t now = esp_timer_get_time();
            if (now - last_seen > 1500000 || ble_addr_cmp(&waiting_peer, &adv->addr)) {
                waiting_peer = adv->addr;
                first_seen = now;
            }
            last_seen = now;
            if (now - first_seen < 1000000) return;
        }
        last_seen = 0;
        struct ble_gap_conn_params params = {.scan_itvl = 0x30, .scan_window = 0x30,
            .itvl_min = 6, .itvl_max = 12, .supervision_timeout = 200, .max_ce_len = 0x10};
        ble_gap_disc_cancel();
        ble_gap_adv_stop();
        ble_gap_connect(addr_type, &adv->addr, 1500, &params, gap_event, NULL);
        return;
    }
}

static int gap_event(struct ble_gap_event *event, void *arg)
{
    switch (event->type) {
    case BLE_GAP_EVENT_DISC:
        consider(&event->disc);
        break;
    case BLE_GAP_EVENT_CONNECT: {
        if (event->connect.status) break;
        conn = event->connect.conn_handle;
        ble_gap_disc_cancel();
        struct ble_gap_conn_desc desc;
        if (!same_session() || ble_gap_conn_find(conn, &desc)) { terminate(); break; }
        central = desc.role == BLE_GAP_ROLE_MASTER;
        handshake_deadline = esp_timer_get_time() + 5000000;
        if (central) {
            service_start = service_end = remote_value = remote_cccd = 0;
            ble_gattc_exchange_mtu(conn, NULL, NULL);
            if (ble_gattc_disc_svc_by_uuid(conn, &service_uuid.u, service, NULL)) terminate();
        }
        break;
    }
    case BLE_GAP_EVENT_SUBSCRIBE:
        if (event->subscribe.conn_handle == conn && !central && event->subscribe.attr_handle == local_value) {
            if (event->subscribe.cur_notify && same_session()) connected();
            else terminate();
        }
        break;
    case BLE_GAP_EVENT_NOTIFY_RX:
        if (event->notify_rx.conn_handle == conn && central && event->notify_rx.attr_handle == remote_value &&
            receive_packet(event->notify_rx.om)) terminate();
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        if (event->disconnect.conn.conn_handle == conn) {
            conn = BLE_HS_CONN_HANDLE_NONE;
            write_pending = false;
            portENTER_CRITICAL(&lock);
            clear_link();
            portEXIT_CRITICAL(&lock);
        }
        break;
    }
    return 0;
}

static void discover(void)
{
    if (ble_gap_conn_active()) return;
    if (!ble_gap_adv_active()) {
        struct ble_hs_adv_fields fields = {.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP,
            .uuids128 = (ble_uuid128_t *)discovery_uuid, .num_uuids128 = 1, .uuids128_is_complete = 1};
        struct ble_gap_adv_params params = {.conn_mode = BLE_GAP_CONN_MODE_UND, .disc_mode = BLE_GAP_DISC_MODE_GEN,
            .itvl_min = 48, .itvl_max = 64};
        if (!ble_gap_adv_set_fields(&fields))
            ble_gap_adv_start(addr_type, NULL, BLE_HS_FOREVER, &params, gap_event, NULL);
    }
    if (!ble_gap_disc_active()) {
        struct ble_gap_disc_params params = {.itvl = 96, .window = 32, .passive = 1};
        ble_gap_disc(addr_type, BLE_HS_FOREVER, &params, gap_event, NULL);
    }
}

static int write_done(uint16_t handle, const struct ble_gatt_error *error, struct ble_gatt_attr *attr, void *arg)
{
    if (handle == conn) {
        write_pending = false;
        if (error->status) terminate();
    }
    return 0;
}

static void transmit(void)
{
    if (write_pending) return;
    uint8_t data[PacketBytes];
    unsigned capacity = ble_att_mtu(conn) - 3;
    if (capacity > sizeof data) capacity = sizeof data;
    portENTER_CRITICAL(&lock);
    unsigned n = playing && ready && !broken && host_session == session_id ? peek(&tx, data, capacity) : 0;
    portEXIT_CRITICAL(&lock);
    if (!n) return;
    int rc;
    if (central) {
        rc = ble_gattc_write_flat(conn, remote_value, data, n, write_done, NULL);
        if (!rc) write_pending = true;
    } else {
        struct os_mbuf *om = ble_hs_mbuf_from_flat(data, n);
        if (!om) return;
        rc = ble_gatts_notify_custom(conn, local_value, om);
    }
    if (rc == BLE_HS_ENOMEM || rc == BLE_HS_EBUSY || rc == BLE_HS_EAGAIN) return;
    if (rc) { terminate(); return; }
    portENTER_CRITICAL(&lock);
    if (playing && ready && !broken && host_session == session_id) { consume(&tx, n); sent += n; }
    portEXIT_CRITICAL(&lock);
}

static void poll(struct ble_npl_event *event)
{
    portENTER_CRITICAL(&lock);
    bool active = seeking, fault = broken;
    bool gpio = gpio_mode;
    unsigned id = session_id;
    portEXIT_CRITICAL(&lock);
    if (mgr_poll()) {
        ble_npl_callout_reset(&timer, ble_npl_time_ms_to_ticks32(mgr_handle == BLE_HS_CONN_HANDLE_NONE ? 100 : 3));
        return;
    }
    if (conn != BLE_HS_CONN_HANDLE_NONE) {
        if (!active || fault || host_session != id ||
            (handshake_deadline && esp_timer_get_time() >= handshake_deadline)) terminate();
        else transmit();
    } else if (!active || host_session != id) {
        last_seen = 0;
        if (ble_gap_disc_active()) ble_gap_disc_cancel();
        if (ble_gap_adv_active()) ble_gap_adv_stop();
        if (ble_gap_conn_active()) ble_gap_conn_cancel();
        else {
            discovery_uuid = gpio ? &color_uuid : &service_uuid;
            host_session = id;
        }
    } else discover();
    ble_npl_callout_reset(&timer, ble_npl_time_ms_to_ticks32(conn != BLE_HS_CONN_HANDLE_NONE ? 2 : 100));
}

static void synced(void)
{
    if (ble_hs_util_ensure_addr(0) || ble_hs_id_infer_auto(0, &addr_type) ||
        ble_hs_id_copy_addr(addr_type, own_addr, NULL)) return;
    ble_npl_callout_reset(&timer, 1);
}

static void reset(int reason)
{
    ble_npl_callout_stop(&timer);
    tp_mgr_close();
    mgr_handle = BLE_HS_CONN_HANDLE_NONE;
    if (mgr_host) mgr_stop_host();
    conn = BLE_HS_CONN_HANDLE_NONE;
    write_pending = false;
    portENTER_CRITICAL(&lock);
    clear_link();
    portEXIT_CRITICAL(&lock);
}

static void host_task(void *arg) { nimble_port_run(); nimble_port_freertos_deinit(); }

static bool start(void)
{
    if (nimble_port_init() != ESP_OK) return false;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_svc_gap_device_name_set("TamaPi3");
    if (ble_gatts_count_cfg(services) || ble_gatts_add_svcs(services)) {
        nimble_port_deinit();
        return false;
    }
    ble_hs_cfg.sync_cb = synced;
    ble_hs_cfg.reset_cb = reset;
    ble_npl_callout_init(&timer, nimble_port_get_dflt_eventq(), poll, NULL);
    nimble_port_freertos_init(host_task);
    return true;
}

static void initialize_radio(void *arg)
{
    while (!start()) vTaskDelay(pdMS_TO_TICKS(5000));
    portENTER_CRITICAL(&lock);
    initialized = true;
    portEXIT_CRITICAL(&lock);
    vTaskDelete(NULL);
}

void tp_ble_begin(void)
{
    /* PHY calibration and controller startup can take seconds on first boot.
     * Run on CPU0 while the launcher and the game remain responsive on CPU1. */
    xTaskCreatePinnedToCore(initialize_radio, "ir_init", 6144, NULL, 2, NULL, 0);
}

void tp_ble_pause(void)
{
    if (!binder) return;
    binder(NULL, NULL);
    binder = NULL;
    owner = NULL;
    portENTER_CRITICAL(&lock);
    playing = seeking = false;
    ++session_id;
    clear_link();
    portEXIT_CRITICAL(&lock);
}

void tp_ble_play(Emu *machine, TpIrBind bind)
{
    if (owner == machine && binder == bind) return;
    tp_ble_pause();
    if (!bind || !machine) return;
    owner = machine;
    binder = bind;
    last_activity = 0;
    memset(&sir, 0, sizeof sir);
    memset(&wire, 0, sizeof wire);
    portENTER_CRITICAL(&lock);
    clear_link();
    wire_generation = generation;
    ++session_id;
    gpio_mode = machine->dev.ir_gpio;
    playing = true;
    portEXIT_CRITICAL(&lock);
    binder(owner, &wire);
}

static bool guest_wants_peer(void)
{
    /* Plus Color arms the T16 channel 5 interrupt in both the waiting and
     * active states. The only output level changing on P0 is the IR LED. */
    if (owner->dev.ir_gpio)
        return wire.tx_end || ((owner->ioram[0x274] & 0x80u) && !(owner->ioram[0x380] & 0xf7u));
    /* The iD L enables peer-detect while waiting in the original IR menu.
     * The receiver and visit state also cover the listener and inter-packet gaps. */
    if (wire.tx_end || owner->ioram[0xb15] || (owner->ioram[0x277] & 8)) return true;
    uint32_t ctx = mem_read32(owner, 0x84350u);
    if (!ctx || (ctx >= owner->dev.a0ram_size &&
        ctx - owner->dev.ivram_base >= owner->dev.ivram_size &&
        ctx - owner->dev.dstram_base >= owner->dev.dstram_size)) return false;
    return mem_read8(owner, ctx + 0x4e4u) == 2;
}

unsigned tp_ble_exchange(void)
{
    if (!binder) return 0;
    int64_t now = esp_timer_get_time();
    if (guest_wants_peer()) last_activity = now;
    bool want = last_activity && now - last_activity < 5000000;
    unsigned turnaround = 0;
    if (!owner->dev.ir_gpio && wire.online && wire.tx_end)
        turnaround = discovery_turnaround(wire.tx, wire.tx_end);
    portENTER_CRITICAL(&lock);
    if (seeking && !want) { ++session_id; clear_link(); }
    seeking = want;
    bool changed = wire_generation != generation;
    if (changed) {
        wire_generation = generation;
        memset(&wire, 0, sizeof wire);
    }
    if (!ready && first_pending && now - first_pending > PendingTimeoutUs) { tx.count = 0; first_pending = 0; }
    if (wire.tx_end || wire.overflow) {
        if (!first_pending && !ready) first_pending = now;
        if (wire.overflow || !enqueue(&tx, wire.tx, wire.tx_end)) {
            if (ready) broken = true;
            tx.count = 0;
            ++errors;
        }
        wire.overflow = false;
        wire.tx_end = 0;
    }
    wire.online = ready && !broken;
    if (wire.online && wire.rx_pos == wire.rx_end && rx.count) {
        wire.rx_pos = 0;
        wire.rx_end = peek(&rx, wire.rx, sizeof wire.rx);
        consume(&rx, wire.rx_end);
    }
    portEXIT_CRITICAL(&lock);
    if (changed) {
        memset(&sir, 0, sizeof sir);
        binder(owner, &wire); /* reset guest UART deadlines between peers */
    }
    return wire.online && !changed ? turnaround : 0;
}

bool tp_ble_idle(void)
{
    portENTER_CRITICAL(&lock);
    bool idle = initialized && !seeking && !ready && !tx.count && !rx.count;
    portEXIT_CRITICAL(&lock);
    return idle;
}

bool tp_ble_linked(void)
{
    portENTER_CRITICAL(&lock);
    bool linked = ready && !broken;
    portEXIT_CRITICAL(&lock);
    return linked;
}

void tp_ble_status(void)
{
    portENTER_CRITICAL(&lock);
    bool active = playing, searching = seeking, radio = initialized, linked = ready && !broken;
    unsigned out = sent, in = received, faults = errors;
    portEXIT_CRITICAL(&lock);
    printf("IRLINK active=%u radio=%u seeking=%u connected=%u tx=%u rx=%u errors=%u\n",
           active, radio, searching, linked, out, in, faults);
}
