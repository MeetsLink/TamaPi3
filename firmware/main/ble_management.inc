/* Part of ble_ir.c. Both profiles share a single NimBLE host and its poll
 * timer. Only the host accesses the ACL handle or changes advertising. */
static const ble_uuid128_t mgr_service = TP_UUID(0x30), mgr_stream = TP_UUID(0x31);
static uint16_t mgr_handle = BLE_HS_CONN_HANDLE_NONE, mgr_value;
static bool mgr_host, mgr_subscribed;
// Shared with the launcher, protected by lock. Never use the IR queues:
// a game UART reset must not discard an installer acknowledgement.
static ByteQueue mgr_rx, mgr_tx;
static int mgr_state;
static unsigned mgr_code, mgr_generation, mgr_host_generation;
static int64_t mgr_limit;

static void mgr_clear(void)
{
    mgr_state = TP_MGR_OFF;
    mgr_code = 0;
    memset(&mgr_rx, 0, sizeof mgr_rx);
    memset(&mgr_tx, 0, sizeof mgr_tx);
}

void tp_mgr_open(void)
{
    portENTER_CRITICAL(&lock);
    mgr_clear();
    ++mgr_generation;
    mgr_state = TP_MGR_WAIT;
    mgr_limit = esp_timer_get_time() + 120000000;
    portEXIT_CRITICAL(&lock);
}

void tp_mgr_close(void)
{
    portENTER_CRITICAL(&lock);
    mgr_clear();
    portEXIT_CRITICAL(&lock);
}

int tp_mgr_state(unsigned *code)
{
    portENTER_CRITICAL(&lock);
    if (mgr_state && esp_timer_get_time() >= mgr_limit) mgr_clear();
    int result = mgr_state;
    if (code) *code = mgr_code;
    portEXIT_CRITICAL(&lock);
    return result;
}

bool tp_mgr_compare(unsigned number)
{
    portENTER_CRITICAL(&lock);
    bool ok = mgr_state == TP_MGR_WAIT && mgr_subscribed;
    if (ok) {
        mgr_code = number;
        mgr_state = TP_MGR_PAIR;
        mgr_limit = esp_timer_get_time() + 90000000;
    }
    portEXIT_CRITICAL(&lock);
    return ok;
}

void tp_mgr_confirm(void)
{
    portENTER_CRITICAL(&lock);
    if (mgr_state == TP_MGR_PAIR && mgr_subscribed && esp_timer_get_time() < mgr_limit) {
        mgr_state = TP_MGR_ONLINE;
        mgr_code = 0;
        mgr_limit = esp_timer_get_time() + 900000000;
    }
    portEXIT_CRITICAL(&lock);
}

unsigned tp_link_read(void *dst, unsigned capacity)
{
    portENTER_CRITICAL(&lock);
    unsigned n = peek(&mgr_rx, dst, capacity);
    consume(&mgr_rx, n);
    portEXIT_CRITICAL(&lock);
    return n;
}

bool tp_link_write(const void *src, unsigned size)
{
    const uint8_t *p = src;
    int64_t limit = esp_timer_get_time() + 10000000;
    while (size) {
        portENTER_CRITICAL(&lock);
        bool online = mgr_state != TP_MGR_OFF && mgr_subscribed;
        unsigned n = QueueBytes - mgr_tx.count;
        if (n > size) n = size;
        if (online && n) enqueue(&mgr_tx, p, n);
        portEXIT_CRITICAL(&lock);
        if (!online) return false;
        if (!n) {
            if (esp_timer_get_time() >= limit) { tp_mgr_close(); return false; }
            vTaskDelay(1);
        } else {
            size -= n;
            p += n;
            limit = esp_timer_get_time() + 10000000;
        }
    }
    return true;
}

static bool mgr_current(void) /* under lock */
{
    return mgr_state && mgr_host_generation == mgr_generation;
}

static void mgr_abort(void)
{
    portENTER_CRITICAL(&lock);
    if (mgr_current()) mgr_clear();
    portEXIT_CRITICAL(&lock);
}

static int mgr_access(uint16_t handle, uint16_t attr, struct ble_gatt_access_ctxt *ctx, void *arg)
{
    if (handle != mgr_handle || handle == BLE_HS_CONN_HANDLE_NONE) return BLE_ATT_ERR_UNLIKELY;
    if (ctx->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        portENTER_CRITICAL(&lock);
        bool valid = mgr_current();
        portEXIT_CRITICAL(&lock);
        if (!valid) return BLE_ATT_ERR_UNLIKELY;
        // Negotiate the actual ATT payload, including 23-byte MTU clients.
        unsigned mtu = ble_att_mtu(handle);
        if (mtu < 23) return BLE_ATT_ERR_UNLIKELY;
        uint8_t hello[] = {2, mtu-3 < PacketBytes ? mtu-3 : PacketBytes};
        return os_mbuf_append(ctx->om, hello, sizeof hello) ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
    }
    uint8_t bytes[PacketBytes];
    uint16_t len = 0;
    if (ctx->op != BLE_GATT_ACCESS_OP_WRITE_CHR ||
        ble_hs_mbuf_to_flat(ctx->om, bytes, sizeof bytes, &len) || !len)
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    portENTER_CRITICAL(&lock);
    bool ok = mgr_current() && mgr_subscribed && mgr_state != TP_MGR_PAIR && enqueue(&mgr_rx, bytes, len);
    if (ok && mgr_state == TP_MGR_ONLINE) mgr_limit = esp_timer_get_time() + 900000000;
    portEXIT_CRITICAL(&lock);
    explicit_bzero(bytes, sizeof bytes);
    // A write without response cannot report overflow. Terminate instead of
    // treating a suffix of an incomplete binary block as a new command.
    if (!ok) { mgr_abort(); return BLE_ATT_ERR_INSUFFICIENT_RES; }
    return 0;
}

static const struct ble_gatt_chr_def mgr_chars[] = {
    {.uuid = &mgr_stream.u, .access_cb = mgr_access, .val_handle = &mgr_value,
     .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_NOTIFY}, {0}
};

static int mgr_event(struct ble_gap_event *e, void *arg)
{
    switch (e->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (e->connect.status) return 0;
        mgr_handle = e->connect.conn_handle;
        portENTER_CRITICAL(&lock);
        mgr_subscribed = false;
        portEXIT_CRITICAL(&lock);
        break;
    case BLE_GAP_EVENT_SUBSCRIBE:
        if (e->subscribe.conn_handle != mgr_handle || e->subscribe.attr_handle != mgr_value) return 0;
        portENTER_CRITICAL(&lock);
        mgr_subscribed = e->subscribe.cur_notify;
        portEXIT_CRITICAL(&lock);
        if (!mgr_subscribed) mgr_abort();
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        if (e->disconnect.conn.conn_handle == mgr_handle) {
            mgr_handle = BLE_HS_CONN_HANDLE_NONE;
            portENTER_CRITICAL(&lock);
            mgr_subscribed = false;
            if (mgr_current()) mgr_clear();
            portEXIT_CRITICAL(&lock);
        }
        break;
    default: return 0;
    }
    return 0;
}

static void mgr_stop_host(void)
{
    mgr_host = false;
}

static bool mgr_poll(void)
{
    int state = tp_mgr_state(NULL);
    portENTER_CRITICAL(&lock);
    unsigned id = mgr_generation;
    portEXIT_CRITICAL(&lock);
    if (mgr_host && (!state || id != mgr_host_generation)) {
        if (mgr_handle != BLE_HS_CONN_HANDLE_NONE)
            ble_gap_terminate(mgr_handle, BLE_ERR_REM_USER_CONN_TERM);
        else {
            if (ble_gap_adv_active()) ble_gap_adv_stop();
            mgr_stop_host();
        }
        return true;
    }
    if (!state) return false;
    if (!mgr_host) {
        if (conn != BLE_HS_CONN_HANDLE_NONE) { terminate(); return true; }
        if (ble_gap_conn_active()) { ble_gap_conn_cancel(); return true; }
        if (ble_gap_disc_active()) ble_gap_disc_cancel();
        if (ble_gap_adv_active()) ble_gap_adv_stop();
        mgr_host_generation = id;
        mgr_host = true;
    }
    if (mgr_handle == BLE_HS_CONN_HANDLE_NONE) {
        if (ble_gap_adv_active()) return true;
        static const char name[] = "TamaPi3";
        struct ble_hs_adv_fields fields = {.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP,
            .uuids128 = (ble_uuid128_t *)&mgr_service, .num_uuids128 = 1, .uuids128_is_complete = 1,
            .name = (uint8_t *)name, .name_len = sizeof name-1, .name_is_complete = 1};
        struct ble_gap_adv_params params = {.conn_mode = BLE_GAP_CONN_MODE_UND, .disc_mode = BLE_GAP_DISC_MODE_GEN,
            .itvl_min = 64, .itvl_max = 96};
        if (!ble_gap_adv_set_fields(&fields))
            ble_gap_adv_start(addr_type, NULL, BLE_HS_FOREVER, &params, mgr_event, NULL);
    } else if (mgr_subscribed) {
        unsigned mtu = ble_att_mtu(mgr_handle);
        if (mtu < 23) { mgr_abort(); return true; }
        for (int i = 0; i < 4; ++i) {
            uint8_t bytes[PacketBytes];
            portENTER_CRITICAL(&lock);
            unsigned n = mgr_current() ? peek(&mgr_tx, bytes, mtu-3 < PacketBytes ? mtu-3 : PacketBytes) : 0;
            portEXIT_CRITICAL(&lock);
            if (!n) break;
            struct os_mbuf *om = ble_hs_mbuf_from_flat(bytes, n);
            if (!om) break;
            int rc = ble_gatts_notify_custom(mgr_handle, mgr_value, om);
            if (rc == BLE_HS_ENOMEM || rc == BLE_HS_EBUSY || rc == BLE_HS_EAGAIN) break;
            if (rc) { mgr_abort(); break; }
            portENTER_CRITICAL(&lock);
            if (mgr_current()) consume(&mgr_tx, n);
            portEXIT_CRITICAL(&lock);
        }
    }
    return true;
}
