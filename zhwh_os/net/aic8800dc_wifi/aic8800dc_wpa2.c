/* WPA2-PSK/CCMP host supplicant for the AIC8800DC full-MAC port.
 * Message/data layouts follow upstream lmac_msg.h and ipc_shared.h.
 * WPA1/TKIP, enterprise authentication and SAE are not implemented. */
#include <kernel/aic8800dc_wifi.h>
#include <kernel/wpa2_crypto.h>
#include <kernel/errno.h>
#include <kernel/task.h>
#include <usb_log.h>
#include <string.h>

static struct {
    uint8_t pmk[32], ptk[64], snonce[32], anonce[32];
    uint8_t own[6], peer[6], rsn[22], replay[8];
    uint8_t ap_rsn[64], ap_rsn_len;
    int prepared, have_m1, installed;
} wpa;
/* USB RX aggregation can exceed one packet. Keep it off the kernel stack. */
static uint8_t wpa_rx[16384];

static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}
static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}
static void put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v;
}
static void wipe(void *p, uint32_t n)
{
    volatile uint8_t *v = p;
    while (n--) *v++ = 0;
}
void aic8800dc_wpa2_clear(void)
{
    wipe(&wpa, sizeof(wpa));
}

/* Never generate a predictable SNonce from ticks. Require CPU entropy
 * until the kernel supplies a general cryptographic random API. */
static int random_nonce(uint8_t nonce[32])
{
    uint32_t a = 1, b, c, d, i, attempt, value;
    uint8_t ok;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
    if (!(c & (1u << 30)))
        return -ENOTSUP;
    for (i = 0; i < 32; i += 4) {
        for (attempt = 0; attempt < 16; attempt++) {
            /* RDRAND EAX; SETC, works without compiler -mrdrnd. */
            __asm__ volatile(".byte 0x0f,0xc7,0xf0; setc %1"
                             : "=a"(value), "=m"(ok) : : "cc");
            if (ok) break;
        }
        if (!ok) return -EIO;
        memcpy(nonce + i, &value, 4);
    }
    return 0;
}

static int suite(const uint8_t *p, uint8_t type)
{
    return p[0] == 0 && p[1] == 0x0f && p[2] == 0xac && p[3] == type;
}

int aic8800dc_wpa2_prepare(const struct aic8800dc_scan_result *ap,
                           const char *password, uint8_t rsn_ie[22])
{
    const uint8_t *r = ap->rsn_ie;
    uint32_t n = ap->rsn_len, off, count, i, pwlen = 0;
    int ccmp = 0, psk = 0, ret;
    static const uint8_t rsn[22] = {
        0x30,20,1,0, 0,0x0f,0xac,4, 1,0,0,0x0f,0xac,4,
        1,0,0,0x0f,0xac,2, 0,0
    };
    aic8800dc_wpa2_clear();
    if (!password || !ap->rsn || n < 10 || n > sizeof(ap->rsn_ie) || r[0] != 0x30 ||
        (uint32_t)r[1] + 2u != n || le16(r + 2) != 1 || !suite(r + 4, 4))
        return -ENOTSUP;
    count = le16(r + 8); off = 10;
    if (count > (n - off) / 4u) return -EINVAL;
    for (i = 0; i < count; i++, off += 4)
        if (suite(r + off, 4)) ccmp = 1;
    if (off + 2 > n) return -EINVAL;
    count = le16(r + off); off += 2;
    if (count > (n - off) / 4u) return -EINVAL;
    for (i = 0; i < count; i++, off += 4)
        if (suite(r + off, 2)) psk = 1;
    /* MFPR requires protected management frames, not implemented here. */
    if (!ccmp || !psk || (off + 2 <= n && (le16(r + off) & 0x40u)))
        return -ENOTSUP;
    while (pwlen < 64 && password[pwlen]) pwlen++;
    if (pwlen < 8 || pwlen > 63) return -EINVAL;
    ret = aic8800dc_mac_addr_get(wpa.own);
    if (ret < 0) return ret;
    ret = random_nonce(wpa.snonce);
    if (ret < 0) {
        usb_printk("aic8800dc: secure SNonce generation failed (%d)\n", ret);
        aic8800dc_wpa2_clear();
        return ret;
    }
    usb_printk("aic8800dc: WPA2 PMK derivation begin\n");
    ret = wpa2_pbkdf2_sha1((const uint8_t *)password, pwlen,
            ap->ssid, ap->ssid_len, 4096, wpa.pmk, sizeof(wpa.pmk));
    if (ret < 0) { aic8800dc_wpa2_clear(); return ret; }
    memcpy(wpa.peer, ap->bssid, 6);
    memcpy(wpa.ap_rsn, ap->rsn_ie, ap->rsn_len);
    wpa.ap_rsn_len = ap->rsn_len;
    memcpy(wpa.rsn, rsn, sizeof(rsn));
    memcpy(rsn_ie, rsn, sizeof(rsn));
    wpa.prepared = 1;
    usb_printk("aic8800dc: WPA2-PSK/CCMP prepared (PMK ready)\n");
    return 0;
}

static int command(uint16_t id, uint16_t task, const void *req,
                   uint32_t size, uint8_t *cfm, uint32_t capacity,
                   uint32_t *cfm_size)
{
    uint8_t frame[128];
    uint32_t len;
    int ret = aic8800dc_build_msg_frame(id, task, 100, req, size,
                                        frame, sizeof(frame), &len);
    if (ret < 0) return ret;
    return aic8800dc_send_msg_request(frame, len, id + 1,
                                      cfm, capacity, cfm_size);
}

static int install_key(uint8_t vif, uint8_t sta, uint8_t index,
                       const uint8_t key[16], int pairwise)
{
    /* mm_key_add_req: key_idx@0 sta@1 key.length@4 key.array@8,
     * cipher@40 inst@41 spp@42 pairwise@43. */
    uint8_t req[44], cfm[8];
    uint32_t size = 0;
    int ret;
    memset(req, 0, sizeof(req));
    req[0] = index; req[1] = pairwise ? sta : 0xff;
    req[4] = 16; memcpy(req + 8, key, 16);
    req[40] = 2; req[41] = vif; req[43] = pairwise != 0;
    ret = command(36, 0, req, sizeof(req), cfm, sizeof(cfm), &size);
    if (ret < 0 || size < 2 || cfm[0]) {
        usb_printk("aic8800dc: %s install failed ret=%d\n",
                   pairwise ? "PTK" : "GTK", ret);
        return ret < 0 ? ret : -EIO;
    }
    usb_printk("aic8800dc: %s installed keyid=%u hw=%u\n",
               pairwise ? "PTK" : "GTK", index, cfm[1]);
    return 0;
}

static int authorize(uint8_t sta)
{
    uint8_t req[2] = {sta, 1}, cfm[8];
    uint32_t size;
    int ret = command(0x1404, 5, req, sizeof(req), cfm, sizeof(cfm), &size);
    if (ret < 0) return ret;
    /* me_set_control_port_cfm has a status byte on builds that return it. */
    if (size && cfm[0]) return -EIO;
    usb_printk("aic8800dc: controlled port authorized\n");
    return 0;
}

static int send_eapol(uint8_t vif, uint8_t sta, const uint8_t *e, uint32_t n)
{
    static uint8_t tx[640];
    uint32_t len = (32u + n + 3u) & ~3u;
    int ret;
    if (len > sizeof(tx)) return -EINVAL;
    memset(tx, 0, len);
    /* USB data header + 28-byte full-MAC hostdesc, then Ethernet payload.
     * status_desc_addr=0: no TX-CFM reservation; EAPOL retransmits handle loss. */
    tx[0] = (uint8_t)len; tx[1] = (uint8_t)(len >> 8); tx[2] = 1;
    tx[4] = (uint8_t)n; tx[5] = (uint8_t)(n >> 8);
    memcpy(tx + 12, wpa.peer, 6); memcpy(tx + 18, wpa.own, 6);
    tx[24] = 0x88; tx[25] = 0x8e; tx[26] = 1; tx[27] = 0xff;
    tx[28] = vif; tx[29] = sta;
    memcpy(tx + 32, e, n);
    ret = aic8800dc_usb_data_write(tx, len);
    return ret == (int)len ? 0 : (ret < 0 ? ret : -EIO);
}

static int derive_ptk(const uint8_t anonce[32])
{
    uint8_t data[76];
    const uint8_t *first, *second;
    int ret;
    first = memcmp(wpa.own, wpa.peer, 6) < 0 ? wpa.own : wpa.peer;
    second = first == wpa.own ? wpa.peer : wpa.own;
    memcpy(data, first, 6); memcpy(data + 6, second, 6);
    first = memcmp(wpa.snonce, anonce, 32) < 0 ? wpa.snonce : anonce;
    second = first == wpa.snonce ? anonce : wpa.snonce;
    memcpy(data + 12, first, 32); memcpy(data + 44, second, 32);
    ret = wpa2_prf512(wpa.pmk, 32, "Pairwise key expansion", data,
                       sizeof(data), wpa.ptk);
    wipe(data, sizeof(data));
    return ret;
}

static int mic_valid(const uint8_t *e, uint32_t n)
{
    static uint8_t copy[600];
    uint8_t mic[20], diff = 0;
    uint32_t i;
    if (n > sizeof(copy) || n < 99) return 0;
    memcpy(copy, e, n); memset(copy + 81, 0, 16);
    wpa2_hmac_sha1(wpa.ptk, 16, copy, n, mic);
    for (i = 0; i < 16; i++) diff |= mic[i] ^ e[81 + i];
    wipe(copy, sizeof(copy)); wipe(mic, sizeof(mic));
    return diff == 0;
}

static int reply(uint8_t vif, uint8_t sta, const uint8_t *in, int m2)
{
    uint8_t e[121], mic[20];
    uint32_t n = m2 ? 121 : 99;
    int ret;
    memset(e, 0, sizeof(e));
    e[0] = in[0]; e[1] = 3; put_be16(e + 2, (uint16_t)(n - 4));
    e[4] = 2; put_be16(e + 5, m2 ? 0x010au : 0x030au);
    memcpy(e + 7, in + 7, 2); memcpy(e + 9, in + 9, 8);
    if (m2) {
        memcpy(e + 17, wpa.snonce, 32);
        put_be16(e + 97, 22); memcpy(e + 99, wpa.rsn, 22);
    }
    wpa2_hmac_sha1(wpa.ptk, 16, e, n, mic);
    memcpy(e + 81, mic, 16);
    ret = send_eapol(vif, sta, e, n);
    wipe(mic, sizeof(mic)); wipe(e, sizeof(e));
    usb_printk("aic8800dc: EAPOL M%u sent ret=%d\n", m2 ? 2 : 4, ret);
    return ret;
}

/* Return 1 only after verified M3, keys installed, M4 sent and port opened. */
static int handle_key(uint8_t vif, uint8_t sta, const uint8_t *e, uint32_t n)
{
    uint16_t info, kd;
    static uint8_t plain[512];
    uint8_t gtk[16];
    size_t plain_len = 0;
    uint32_t off;
    uint8_t gtk_index = 0;
    int ret, have_gtk = 0, rsn_seen = 0;
    if (n < 99 || e[1] != 3 || be16(e + 2) + 4u > n) return 0;
    n = be16(e + 2) + 4u;
    info = be16(e + 5); kd = be16(e + 97);
    if (e[4] != 2 || be16(e + 7) != 16 || (info & 7) != 2 || !(info & 8) || !(info & 0x80) ||
        (info & (0x400u | 0x800u)) || kd > n - 99u)
        return 0;
    if (!(info & 0x100)) {
        /* M1: a retransmission must not reset an installed key. */
        if (wpa.installed || (wpa.have_m1 && memcmp(e + 9, wpa.replay, 8) < 0))
            return 0;
        if (wpa.have_m1 && memcmp(e + 17, wpa.anonce, 32)) return -EIO;
        memcpy(wpa.anonce, e + 17, 32); memcpy(wpa.replay, e + 9, 8);
        ret = derive_ptk(wpa.anonce);
        if (ret < 0) return ret;
        wpa.have_m1 = 1;
        usb_printk("aic8800dc: EAPOL M1 received, PTK derived\n");
        return reply(vif, sta, e, 1);
    }
    if (!wpa.have_m1 || memcmp(e + 17, wpa.anonce, 32) ||
        memcmp(e + 9, wpa.replay, 8) <= 0 || !mic_valid(e, n)) {
        usb_printk("aic8800dc: EAPOL M3 nonce/replay/MIC check failed\n");
        return -EIO;
    }
    if ((info & 0x03c0u) != 0x03c0u || !(info & 0x1000u) || kd < 24)
        return -ENOTSUP;
    ret = wpa2_aes128_unwrap(wpa.ptk + 16, e + 99, kd,
                              plain, sizeof(plain), &plain_len);
    if (ret < 0) { wipe(plain, sizeof(plain)); return ret; }
    for (off = 0; off + 2 <= plain_len;) {
        uint32_t len = plain[off + 1];
        const uint8_t *p = plain + off;
        if (off + 2u + len > plain_len) break;
        if (p[0] == 0x30 && len + 2u == wpa.ap_rsn_len &&
            !memcmp(p, wpa.ap_rsn, wpa.ap_rsn_len)) rsn_seen = 1;
        if (p[0] == 0xdd && len == 22 && suite(p + 2, 1)) {
            memcpy(gtk, p + 8, 16); have_gtk = 1;
            gtk_index = p[6] & 3;
        }
        off += len + 2u;
    }
    if (!have_gtk || !rsn_seen) {
        wipe(plain, sizeof(plain)); wipe(gtk, sizeof(gtk));
        return -EIO;
    }
    usb_printk("aic8800dc: EAPOL M3 verified, GTK unwrapped\n");
    ret = install_key(vif, sta, 0, wpa.ptk + 32, 1);
    if (ret == 0)
        ret = install_key(vif, sta, gtk_index, gtk, 0);
    wipe(gtk, sizeof(gtk)); wipe(plain, sizeof(plain));
    if (ret < 0) return ret;
    wpa.installed = 1;
    ret = reply(vif, sta, e, 0);
    if (ret < 0) return ret;
    ret = authorize(sta);
    return ret < 0 ? ret : 1;
}

static int receive_data(uint8_t vif, uint8_t sta, int n)
{
    uint32_t off = 0;
    while (off + 60u <= (uint32_t)n) {
        const uint8_t *p = wpa_rx + off, *f = p + 60;
        uint32_t len = le16(p), hdr = 24, skip = 0;
        int ret;
        if (!len || len > (uint32_t)n - off - 60u) break;
        /* Upstream USB RX has a 60-byte RX header; firmware may upload
         * Ethernet MSDUs or 802.11 data MPDUs requiring LLC removal. */
        if (len >= 14 && !memcmp(f, wpa.own, 6) &&
            !memcmp(f + 6, wpa.peer, 6) &&
            f[12] == 0x88 && f[13] == 0x8e) {
            ret = handle_key(vif, sta, f + 14, len - 14);
            if (ret) return ret;
        } else if (len >= 32 && (f[0] & 0x0c) == 8 &&
                   (f[1] & 3) == 2 && !memcmp(f + 4, wpa.own, 6) &&
                   !memcmp(f + 10, wpa.peer, 6)) {
            if (f[0] & 0x80) hdr += 2;
            if (f[1] & 0x80) hdr += 4;
            if (f[1] & 0x40) {
                uint32_t dec = (p[36] >> 2) & 7u;
                if (dec == 3) skip = 8;
                else { off += (len + 60u + 3u) & ~3u; continue; }
            }
            if (hdr + skip + 8 <= len &&
                !memcmp(f + hdr + skip, "\xaa\xaa\x03\x00\x00\x00\x88\x8e", 8)) {
                ret = handle_key(vif, sta, f + hdr + skip + 8,
                                   len - hdr - skip - 8);
                if (ret) return ret;
            }
        }
        /* Match upstream roundup(pkt_len + RX_HWHRD_LEN, RX_ALIGNMENT). */
        off += (len + 60u + 3u) & ~3u;
    }
    return 0;
}

int aic8800dc_wpa2_handshake(uint8_t vif, uint8_t sta)
{
    uint32_t start = ticks, attempts;
    int ret = -ETIMEDOUT;
    if (!wpa.prepared) return -EINVAL;
    usb_printk("aic8800dc: WPA2 handshake waiting for M1 on data IN\n");
    for (attempts = 0; attempts < 64 &&
         (uint32_t)(ticks - start) < 20u * PIT_FREQUENCY;
         attempts++) {
        int n = aic8800dc_usb_data_read(wpa_rx, sizeof(wpa_rx));
        if (n == -ENODEV) { ret = n; break; }
        if (n < 0) continue;
        if (attempts < 4)
            usb_printk("aic8800dc: WPA2 data RX bytes=%d first_len=%u type=%u\n",
                       n, n >= 2 ? le16(wpa_rx) : 0u,
                       n >= 3 ? wpa_rx[2] : 0u);
        ret = receive_data(vif, sta, n);
        if (ret == 1) {
            usb_printk("aic8800dc: WPA2 four-way handshake complete\n");
            ret = 0;
            break;
        }
        if (ret < 0) break;
        ret = -ETIMEDOUT;
    }
    if (ret < 0) usb_printk("aic8800dc: WPA2 handshake failed (%d)\n", ret);
    aic8800dc_wpa2_clear();
    return ret;
}
