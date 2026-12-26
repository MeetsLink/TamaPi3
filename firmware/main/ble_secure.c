/* Management v2. The browser commits to its fresh P-256 public key before
 * learning the device public key. Both endpoints derive the comparison
 * number and two independent record keys from the same transcript. No
 * requests reach the launcher until the physical comparison is accepted.
 * Only the launcher task owns this state; NimBLE only handles raw bytes. */
#include "ble_management.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "mbedtls/ecdh.h"
#include "mbedtls/gcm.h"
#include "mbedtls/hkdf.h"
#include "mbedtls/sha256.h"
#include <string.h>

enum { MaxRecord=1036, Tag=16, Pub=65, Header=2 };
enum Phase { Commit, Reveal, Compare, Ready };
struct Channel {
    enum Phase phase;
    mbedtls_ecp_group group;
    mbedtls_mpi secret;
    mbedtls_gcm_context tx,rx;
    uint32_t send,recv;
    uint8_t commitment[32], transcript[Pub*2];
    uint8_t frame[Header+MaxRecord+Tag],decoded[MaxRecord],pending[MaxRecord];
    unsigned fill,offset,available,queued;
};
static struct Channel *channel;
static int random_bytes(void *ctx,unsigned char *dst,size_t len)
{
    esp_fill_random(dst,len);
    return 0;
}
static bool stop(void)
{
    tp_mgr_close();
    return false;
}
void tp_secure_clear(void)
{
    if (!channel) return;
    mbedtls_ecp_group_free(&channel->group);
    mbedtls_mpi_free(&channel->secret);
    mbedtls_gcm_free(&channel->tx);
    mbedtls_gcm_free(&channel->rx);
    explicit_bzero(channel,sizeof *channel);
    heap_caps_free(channel);
    channel=NULL;
}
static bool generate(struct Channel *s)
{
    mbedtls_ecp_point local;
    mbedtls_ecp_point_init(&local);
    size_t used=0;
    bool ok=!mbedtls_ecp_group_load(&s->group,MBEDTLS_ECP_DP_SECP256R1) &&
        !mbedtls_ecdh_gen_public(&s->group,&s->secret,&local,random_bytes,NULL) &&
        !mbedtls_ecp_point_write_binary(&s->group,&local,MBEDTLS_ECP_PF_UNCOMPRESSED,
                                        &used,s->transcript+Pub,Pub) && used==Pub;
    mbedtls_ecp_point_free(&local);
    return ok;
}
static bool derive(struct Channel *s)
{
    static const uint8_t info[]="TamaPi3 BLE management v2";
    uint8_t hash[32],shared[32],keys[68];
    mbedtls_ecp_point peer;
    mbedtls_mpi secret;
    mbedtls_ecp_point_init(&peer);
    mbedtls_mpi_init(&secret);
    const mbedtls_md_info_t *md=mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    bool ok=md && s->transcript[0]==4 &&
        !mbedtls_sha256(s->transcript,Pub,hash,0) && !memcmp(hash,s->commitment,sizeof hash) &&
        !mbedtls_ecp_point_read_binary(&s->group,&peer,s->transcript,Pub) &&
        !mbedtls_ecp_check_pubkey(&s->group,&peer) &&
        !mbedtls_ecdh_compute_shared(&s->group,&secret,&peer,&s->secret,random_bytes,NULL) &&
        !mbedtls_mpi_write_binary(&secret,shared,sizeof shared) &&
        !mbedtls_sha256(s->transcript,sizeof s->transcript,hash,0) &&
        !mbedtls_hkdf(md,hash,sizeof hash,shared,sizeof shared,info,sizeof info-1,keys,sizeof keys) &&
        !mbedtls_gcm_setkey(&s->rx,MBEDTLS_CIPHER_ID_AES,keys,256) &&
        !mbedtls_gcm_setkey(&s->tx,MBEDTLS_CIPHER_ID_AES,keys+32,256);
    if (ok) {
        uint32_t code;
        memcpy(&code,keys+64,sizeof code);
        ok=tp_mgr_compare(code%1000000);
    }
    explicit_bzero(shared,sizeof shared);
    explicit_bzero(keys,sizeof keys);
    mbedtls_mpi_free(&secret);
    mbedtls_ecp_point_free(&peer);
    mbedtls_mpi_free(&s->secret);
    mbedtls_ecp_group_free(&s->group);
    return ok;
}
static bool collect(struct Channel *s,uint8_t *buffer,unsigned need)
{
    if (s->fill<need) s->fill+=tp_link_read(buffer+s->fill,need-s->fill);
    return s->fill>=need;
}
bool tp_secure_ready(void)
{
    if (!channel) {
        channel=heap_caps_calloc(1,sizeof *channel,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        if (!channel) return stop();
        mbedtls_ecp_group_init(&channel->group);
        mbedtls_mpi_init(&channel->secret);
        mbedtls_gcm_init(&channel->tx);
        mbedtls_gcm_init(&channel->rx);
    }
    struct Channel *s=channel;
    switch (s->phase) {
    case Commit:
        if (!collect(s,s->commitment,sizeof s->commitment)) return false;
        if (!generate(s) || !tp_link_write(s->transcript+Pub,Pub)) return stop();
        s->fill=0;
        s->phase=Reveal;
        return false;
    case Reveal:
        if (!collect(s,s->transcript,Pub)) return false;
        if (!derive(s)) return stop();
        s->fill=0;
        s->phase=Compare;
        return false;
    case Compare:
        if (tp_mgr_state(NULL)!=TP_MGR_ONLINE) return false;
        s->phase=Ready;
        return tp_mgr_write("READY\n",6) && tp_secure_flush();
    case Ready:
        return tp_mgr_state(NULL)==TP_MGR_ONLINE;
    }
    return stop();
}

// The uint16 LE plaintext size is authenticated as additional data.
// Each direction has its own key and strictly increasing implicit counter.
bool tp_secure_flush(void)
{
    struct Channel *s=channel;
    if (!s || s->phase!=Ready || tp_mgr_state(NULL)!=TP_MGR_ONLINE) return false;
    unsigned n=s->queued;
    if (!n) return true;
    if (s->send==UINT32_MAX) return stop();
    uint8_t iv[12]={0};
    memcpy(iv+8,&s->send,4);
    ++s->send;
    uint8_t frame[Header+MaxRecord+Tag];
    frame[0]=(uint8_t)n;
    frame[1]=(uint8_t)(n>>8);
    int rc=mbedtls_gcm_crypt_and_tag(&s->tx,MBEDTLS_GCM_ENCRYPT,n,iv,sizeof iv,frame,Header,
                                     s->pending,frame+Header,Tag,frame+Header+n);
    explicit_bzero(s->pending,n);
    s->queued=0;
    if (rc || !tp_link_write(frame,Header+n+Tag)) return stop();
    return true;
}
bool tp_mgr_write(const void *src,unsigned size)
{
    struct Channel *s=channel;
    if (!s || s->phase!=Ready || tp_mgr_state(NULL)!=TP_MGR_ONLINE) return false;
    const uint8_t *p=src;
    while (size) {
        unsigned n=MaxRecord-s->queued;
        if (n>size) n=size;
        memcpy(s->pending+s->queued,p,n);
        s->queued+=n;
        p+=n;
        size-=n;
        if (s->queued==MaxRecord && !tp_secure_flush()) return false;
    }
    return true;
}
unsigned tp_mgr_read(void *dst,unsigned capacity)
{
    struct Channel *s=channel;
    if (!s || s->phase!=Ready || tp_mgr_state(NULL)!=TP_MGR_ONLINE) return 0;
    if (!s->available) {
        if (!collect(s,s->frame,Header)) return 0;
        unsigned n=s->frame[0]+256u*s->frame[1];
        if (!n || n>MaxRecord || s->recv==UINT32_MAX) { stop(); return 0; }
        if (!collect(s,s->frame,Header+n+Tag)) return 0;
        uint8_t iv[12]={0};
        memcpy(iv+8,&s->recv,4);
        if (mbedtls_gcm_auth_decrypt(&s->rx,n,iv,sizeof iv,s->frame,Header,
            s->frame+Header+n,Tag,s->frame+Header,s->decoded)) { stop(); return 0; }
        ++s->recv;
        s->offset=s->fill=0;
        s->available=n;
    }
    unsigned n=capacity<s->available ? capacity : s->available;
    memcpy(dst,s->decoded+s->offset,n);
    explicit_bzero(s->decoded+s->offset,n);
    s->offset+=n;
    s->available-=n;
    return n;
}
