/**
 * @file aic8800dc_scan.c
 * @brief AIC8800DC full-MAC Wi-Fi scan, ported from the upstream
 *        aic8800_fdrv wext scan path (aicwf_set_scan / rwnx_send_scanu_req).
 *
 * The 8800DC runs the full-MAC LMAC firmware, so the host never builds
 * Probe Requests.  A scan is a single SCANU_START_REQ on the msg pipe
 * (OUT 0x02 / IN 0x82); the firmware scans the requested channels itself
 * and streams back:
 *
 *   SCANU_START_CFM_ADDTIONAL (0x1009)   {vif_idx, status, result_cnt}
 *   SCANU_RESULT_IND (0x1003) x N        beacon/probe-response frames,
 *                                        each behind a 12-byte header
 *   SCANU_START_CFM (0x1001)             scan finished
 *
 * Before the first scan the STA VIF is brought up exactly like the
 * upstream rwnx_open() first-VIF path: MM_START_REQ (zeroed phy_cfg --
 * the upstream fork never populates rwnx_hw->phy.cfg) followed by
 * MM_ADD_IF_REQ (STA, efuse MAC address).
 *
 * The request structs below replicate the upstream host-side (non-packed)
 * structs byte for byte; the LMAC firmware parses those same natural
 * alignments, so the pad bytes are part of the wire format.
 */
#include <kernel/aic8800dc_wifi.h>
#include <kernel/errno.h>
#include <kernel/hillsonos.h>
#include <kernel/task.h>
#include <kernel/usb.h>
#include <net.h>
#include <usb_log.h>
#include <string.h>

/* LMAC task ids (upstream lmac_msg.h). */
#define AIC8800DC_TASK_MM 0u
#define AIC8800DC_TASK_SCANU 4u
#define AIC8800DC_DRV_TASK_ID 100u

/* MM messages, 0-based offsets from MM_RESET_REQ (upstream mm_msg_tag
 * enum: RESET, START, VERSION, ADD_IF ...). */
#define AIC8800DC_MM_START_REQ 2u
#define AIC8800DC_MM_START_CFM 3u
#define AIC8800DC_MM_ADD_IF_REQ 6u
#define AIC8800DC_MM_ADD_IF_CFM 7u

/* SCANU messages (TASK_SCANU << 10). */
#define AIC8800DC_SCANU_START_REQ 0x1000u
#define AIC8800DC_SCANU_START_CFM 0x1001u
#define AIC8800DC_SCANU_RESULT_IND 0x1004u
#define AIC8800DC_SCANU_START_CFM_ADDTIONAL 0x1009u

/* Firmware MM interface type (MM_STA=0), not nl80211 STATION=2. */
#define AIC8800DC_IF_TYPE_STA 0u
#define AIC8800DC_SCAN_CHANNEL_MAX 42u
#define AIC8800DC_SCAN_2G4_FIRST_FREQ 2412u
#define AIC8800DC_SCAN_2G4_CHANNELS 13u
#define AIC8800DC_SCAN_TX_POWER_DBM 20
/* The upstream wext scan waits 5 s for completion; allow a bit more for
 * the synchronous per-read timeouts of this port. */
#define AIC8800DC_SCAN_DEADLINE_MS 8000u
#define AIC8800DC_SCAN_RESULTS_MAX 32u

/* Upstream struct mm_start_req: phy_cfg_tag(16 u32) + uapsd_timeout +
 * lp_clk_accuracy, sizeof 72 with tail padding. */
struct aic8800dc_mm_start_req {
    uint32_t phy_cfg[16];
    uint32_t uapsd_timeout;
    uint16_t lp_clk_accuracy;
    uint8_t pad[2];
};

/* Upstream struct mm_add_if_req: {u8 type; mac_addr addr; bool p2p} --
 * the 2-aligned mac_addr leaves a pad byte after type, sizeof 10. */
struct aic8800dc_mm_add_if_req {
    uint8_t type;
    uint8_t pad;
    uint8_t addr[6];
    uint8_t p2p;
    uint8_t tail_pad;
};

/* Upstream struct scanu_start_req, natural alignment: chan[42] of
 * mac_chan_def ({u16 freq, u8 band, u8 flags, s8 tx_power}, padded to
 * 6 bytes), ssid[3] of mac_ssid (33 bytes), bssid 2-aligned, add_ies
 * 4-aligned; sizeof 372. */
struct aic8800dc_scanu_start_req {
    struct {
        uint16_t freq;
        uint8_t band;
        uint8_t flags;
        int8_t tx_power;
        uint8_t pad;
    } chan[AIC8800DC_SCAN_CHANNEL_MAX];
    struct {
        uint8_t length;
        uint8_t array[32];
    } ssid[3];
    uint8_t pad1; /* align mac_addr to 2 */
    uint8_t bssid[6];
    uint8_t pad2[2]; /* align add_ies to 4 */
    uint32_t add_ies;
    uint16_t add_ie_len;
    uint8_t vif_idx;
    uint8_t chan_cnt;
    uint8_t ssid_cnt;
    uint8_t no_cck;
    uint8_t pad3[2]; /* tail pad to 4 */
};

static struct aic8800dc_scan_result
    aic8800dc_scan_results[AIC8800DC_SCAN_RESULTS_MAX];
static uint32_t aic8800dc_scan_result_count;
static int aic8800dc_scan_vif_up;
static uint8_t aic8800dc_sta_vif;
static uint8_t aic8800dc_ap_sta = 0xffu;
static int aic8800dc_link_state = 2;
static net_device_t aic8800dc_netdev;
static int aic8800dc_netdev_registered;
static uint8_t aic8800dc_net_rx[16384];
static uint8_t aic8800dc_eth_rx[ETH_MAX_FRAME];
#define AIC8800DC_TX_QUEUE_SIZE 8u
#define AIC8800DC_TX_FRAME_MAX (32u + ETH_MAX_FRAME + 3u)
struct aic8800dc_tx_item {
    uint16_t length;
    uint8_t data[AIC8800DC_TX_FRAME_MAX];
};
static struct aic8800dc_tx_item
    aic8800dc_tx_queue[AIC8800DC_TX_QUEUE_SIZE];
static uint32_t aic8800dc_tx_head;
static uint32_t aic8800dc_tx_count;
static int aic8800dc_tx_active;
static int aic8800dc_tx_last_error;
static int aic8800dc_rx_busy;
static int aic8800dc_rx_started;
static uint32_t aic8800dc_rx_completions;
static uint32_t aic8800dc_dhcp_xid;
static uint8_t aic8800dc_dhcp_frame[ETH_MAX_FRAME];
static uint8_t aic8800dc_dhcp_reply[600];

static int aic8800dc_net_send(net_device_t *dev, uint8_t *data,
                              uint32_t length);

int aic8800dc_tx_queue_depth(void)
{
    return (int)aic8800dc_tx_count;
}

int aic8800dc_tx_error(void)
{
    return aic8800dc_tx_last_error;
}

/* Perform at most one completion check and one submission.  There is no wait
 * loop here: this routine is safe from the desktop's periodic receive step. */
static void aic8800dc_tx_poll(void)
{
    int ret;

    if (aic8800dc_tx_active) {
        ret = aic8800dc_usb_data_write_poll();
        if (ret == 0)
            return;
        aic8800dc_tx_active = 0;
        if (ret < 0)
            aic8800dc_tx_last_error = ret;
        if (aic8800dc_tx_count) {
            aic8800dc_tx_head = (aic8800dc_tx_head + 1u) %
                                AIC8800DC_TX_QUEUE_SIZE;
            --aic8800dc_tx_count;
        }
    }
    if (!aic8800dc_tx_count)
        return;
    ret = aic8800dc_usb_data_write_start(
        aic8800dc_tx_queue[aic8800dc_tx_head].data,
        aic8800dc_tx_queue[aic8800dc_tx_head].length);
    if (ret == 0) {
        aic8800dc_tx_active = 1;
    } else if (ret != -EAGAIN) {
        /* A submission failure cannot leave the queue permanently wedged.
         * Drop only this frame; a later poll can submit the following one. */
        aic8800dc_tx_last_error = ret;
        aic8800dc_tx_head = (aic8800dc_tx_head + 1u) %
                            AIC8800DC_TX_QUEUE_SIZE;
        --aic8800dc_tx_count;
    }
}

static void aic8800dc_put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

static uint32_t aic8800dc_get_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static uint32_t aic8800dc_dhcp_build(uint8_t type, uint32_t requested,
                                      uint32_t server)
{
    uint8_t *ip = aic8800dc_dhcp_frame + ETH_HDR_LEN;
    uint8_t *udp = ip + IP_HDR_LEN;
    uint8_t *bp = udp + UDP_HDR_LEN;
    uint32_t opt = 0, blen, iplen;
    memset(aic8800dc_dhcp_frame, 0, sizeof(aic8800dc_dhcp_frame));
    memset(aic8800dc_dhcp_frame, 0xff, ETH_ALEN);
    memcpy(aic8800dc_dhcp_frame + ETH_ALEN, aic8800dc_netdev.mac_addr,
           ETH_ALEN);
    aic8800dc_dhcp_frame[12] = 8;
    aic8800dc_dhcp_frame[13] = 0;
    bp[0] = 1; bp[1] = 1; bp[2] = 6;
    aic8800dc_put_be32(bp + 4, aic8800dc_dhcp_xid);
    bp[10] = 0x80;
    memcpy(bp + 28, aic8800dc_netdev.mac_addr, ETH_ALEN);
    aic8800dc_put_be32(bp + 236, 0x63825363u);
    bp[240 + opt++] = 53; bp[240 + opt++] = 1; bp[240 + opt++] = type;
    if (type == 3) {
        bp[240 + opt++] = 50; bp[240 + opt++] = 4;
        aic8800dc_put_be32(bp + 240 + opt, requested); opt += 4;
        bp[240 + opt++] = 54; bp[240 + opt++] = 4;
        aic8800dc_put_be32(bp + 240 + opt, server); opt += 4;
    }
    bp[240 + opt++] = 55; bp[240 + opt++] = 3;
    bp[240 + opt++] = 1; bp[240 + opt++] = 3; bp[240 + opt++] = 6;
    bp[240 + opt++] = 255;
    /* RFC 2131: pad the BOOTP message to at least 300 octets. */
    blen = 240 + opt;
    if (blen < 300u) blen = 300u;
    iplen = IP_HDR_LEN + UDP_HDR_LEN + blen;
    ip[0] = 0x45; ip[2] = (uint8_t)(iplen >> 8); ip[3] = (uint8_t)iplen;
    ip[8] = IP_TTL; ip[9] = IPPROTO_UDP;
    aic8800dc_put_be32(ip + 16, 0xffffffffu);
    *(uint16_t *)(ip + 10) = 0;
    *(uint16_t *)(ip + 10) = internet_checksum((uint16_t *)ip, IP_HDR_LEN);
    udp[1] = 68; udp[3] = 67;
    udp[4] = (uint8_t)((UDP_HDR_LEN + blen) >> 8);
    udp[5] = (uint8_t)(UDP_HDR_LEN + blen);
    return ETH_HDR_LEN + iplen;
}

static int aic8800dc_dhcp_option(const uint8_t *p, uint32_t n,
                                  uint8_t want, uint8_t *out)
{
    uint32_t pos = 240;
    if (n < 240 || aic8800dc_get_be32(p + 236) != 0x63825363u)
        return -EINVAL;
    while (pos < n) {
        uint8_t id = p[pos++], len;
        if (!id) continue;
        if (id == 255) break;
        if (pos >= n) return -EINVAL;
        len = p[pos++];
        if (pos + len > n) return -EINVAL;
        if (id == want) {
            if (want == 53 && len == 1) {
                out[0] = p[pos];
                return 0;
            }
            /* Router option may contain several IPv4 addresses. */
            if (len < 4 || (want != 3u && len != 4)) return -EINVAL;
            memcpy(out, p + pos, 4);
            return 0;
        }
        pos += len;
    }
    return -ENOENT;
}

static int aic8800dc_dhcp_wait(uint8_t wanted, uint32_t *yiaddr,
                                uint32_t *server, uint32_t *mask,
                                uint32_t *router)
{
    uint32_t poll, start = ticks;
    int port, n;
    uint8_t msg = 0, opt[4];
    for (poll = 0; (uint32_t)(ticks - start) < 4u * PIT_FREQUENCY; poll++) {
        usb_poll_interrupts();
        aic8800dc_wifi_poll();
        n = (poll % 100u) == 0 ?
            net_recv_udp_internal((char *)aic8800dc_dhcp_reply,
                                  sizeof(aic8800dc_dhcp_reply), &port) : -1;
        if (n >= 240 && port == 67 && aic8800dc_dhcp_reply[0] == 2 &&
            aic8800dc_get_be32(aic8800dc_dhcp_reply + 4) == aic8800dc_dhcp_xid &&
            aic8800dc_dhcp_reply[1] == 1 &&
            aic8800dc_dhcp_reply[2] == ETH_ALEN &&
            !memcmp(aic8800dc_dhcp_reply + 28,
                    aic8800dc_netdev.mac_addr, ETH_ALEN) &&
            !aic8800dc_dhcp_option(aic8800dc_dhcp_reply, (uint32_t)n,
                                   53, &msg)) {
            if (msg == 6u) {
                usb_printk("aic8800dc: DHCP NAK received\n");
                return -EIO;
            }
            if (msg != wanted) continue;
            *yiaddr = aic8800dc_get_be32(aic8800dc_dhcp_reply + 16);
            if (!aic8800dc_dhcp_option(aic8800dc_dhcp_reply, (uint32_t)n,
                                       54, opt)) *server = aic8800dc_get_be32(opt);
            if (!aic8800dc_dhcp_option(aic8800dc_dhcp_reply, (uint32_t)n,
                                       1, opt)) *mask = aic8800dc_get_be32(opt);
            if (!aic8800dc_dhcp_option(aic8800dc_dhcp_reply, (uint32_t)n,
                                       3, opt)) *router = aic8800dc_get_be32(opt);
            usb_printk("aic8800dc: DHCP %s received\n",
                       wanted == 2u ? "OFFER" : "ACK");
            return 0;
        }
        tick_delay(5000);
    }
    return -ETIMEDOUT;
}

static int aic8800dc_dhcp_configure(void)
{
    uint32_t ip = 0, server = 0, mask = 0, router = 0, n;
    int ret, attempt;
    if (!aic8800dc_netdev_registered) return -ENODEV;
    aic8800dc_rx_completions = 0;
    aic8800dc_dhcp_xid = ticks ^ 0xa1c880dcu;
    net_set_ipaddr(0); net_bind_udp_port(68);
    aic8800dc_netdev.ip_addr = 0;
    /* Arm RX before the first request so an immediate OFFER is not lost. */
    aic8800dc_wifi_poll();
    ret = -ETIMEDOUT;
    for (attempt = 1; attempt <= 3; attempt++) {
        n = aic8800dc_dhcp_build(1, 0, 0);
        usb_printk("aic8800dc: DHCP DISCOVER attempt=%d ap=%u bytes=%u\n",
                   attempt, aic8800dc_ap_sta, n);
        if (aic8800dc_net_send(&aic8800dc_netdev, aic8800dc_dhcp_frame, n) < 0)
            return -EIO;
        ret = aic8800dc_dhcp_wait(2, &ip, &server, &mask, &router);
        if (ret != -ETIMEDOUT) break;
    }
    if (ret < 0 || !ip || !server) {
        usb_printk("aic8800dc: DHCP OFFER failed ret=%d rx_completions=%u\n",
                   ret, aic8800dc_rx_completions);
        return ret < 0 ? ret : -EIO;
    }
    for (attempt = 1; attempt <= 3; attempt++) {
        n = aic8800dc_dhcp_build(3, ip, server);
        usb_printk("aic8800dc: DHCP REQUEST attempt=%d\n", attempt);
        if (aic8800dc_net_send(&aic8800dc_netdev, aic8800dc_dhcp_frame, n) < 0)
            return -EIO;
        ret = aic8800dc_dhcp_wait(5, &ip, &server, &mask, &router);
        if (ret != -ETIMEDOUT) break;
    }
    if (ret < 0 || !ip || !mask) {
        usb_printk("aic8800dc: DHCP ACK failed ret=%d rx_completions=%u\n",
                   ret, aic8800dc_rx_completions);
        return ret < 0 ? ret : -EIO;
    }
    net_set_ipaddr(ip); net_set_netmask(mask); net_set_gateway(router);
    aic8800dc_netdev.ip_addr = ip;
    usb_printk("aic8800dc: DHCP configured %u.%u.%u.%u\n",
               ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
    return 0;
}

static int aic8800dc_net_send(net_device_t *dev, uint8_t *data,
                              uint32_t length)
{
    uint32_t transfer_len, payload_len, tail;
    struct aic8800dc_tx_item *item;

    if (dev != &aic8800dc_netdev || !data ||
        length < ETH_HDR_LEN || length > ETH_MAX_FRAME)
        return -EINVAL;
    if (aic8800dc_link_state != 8)
        return -ENODEV;

    /* Reclaim a completed slot before testing queue capacity. */
    aic8800dc_tx_poll();
    if (aic8800dc_tx_count >= AIC8800DC_TX_QUEUE_SIZE)
        return -EAGAIN;

    /* Full-MAC hostdesc carries DA/SA/EtherType separately, as upstream
     * rwnx_start_xmit() does after skb_pull(ETH_HLEN). */
    payload_len = length - ETH_HDR_LEN;
    transfer_len = (32u + payload_len + 3u) & ~3u;
    tail = (aic8800dc_tx_head + aic8800dc_tx_count) %
           AIC8800DC_TX_QUEUE_SIZE;
    item = &aic8800dc_tx_queue[tail];
    memset(item->data, 0, transfer_len);
    item->data[0] = (uint8_t)transfer_len;
    item->data[1] = (uint8_t)(transfer_len >> 8);
    item->data[2] = 1u;
    item->data[4] = (uint8_t)payload_len;
    item->data[5] = (uint8_t)(payload_len >> 8);
    memcpy(item->data + 12u, data, 6u);
    memcpy(item->data + 18u, data + 6u, 6u);
    item->data[24] = data[12];
    item->data[25] = data[13];
    item->data[26] = 1u;
    item->data[27] = 0xffu;
    item->data[28] = aic8800dc_sta_vif;
    item->data[29] = aic8800dc_ap_sta;
    memcpy(item->data + 32u, data + ETH_HDR_LEN, payload_len);
    item->length = (uint16_t)transfer_len;
    ++aic8800dc_tx_count;
    aic8800dc_tx_last_error = 0;
    aic8800dc_tx_poll();
    if (aic8800dc_tx_last_error && !aic8800dc_tx_active)
        return aic8800dc_tx_last_error;
    return (int)length;
}

static int aic8800dc_register_netdev(void)
{
    uint8_t mac[ETH_ALEN];
    unsigned int i;
    int ret;

    if (aic8800dc_netdev_registered)
        return 0;
    ret = aic8800dc_mac_addr_get(mac);
    if (ret < 0)
        return ret;
    memset(&aic8800dc_netdev, 0, sizeof(aic8800dc_netdev));
    memcpy(aic8800dc_netdev.name, "wlan1", 6u);
    memcpy(aic8800dc_netdev.mac_addr, mac, ETH_ALEN);
    for (i = 0; i < ETH_ALEN; i++)
        local_mac[i] = mac[i];
    aic8800dc_netdev.mtu = ETH_MTU;
    aic8800dc_netdev.send = aic8800dc_net_send;
    ret = net_device_register(&aic8800dc_netdev);
    if (ret < 0) {
        usb_printk("aic8800dc: netdev registration failed ret=%d\n", ret);
        return ret;
    }
    aic8800dc_netdev_registered = 1;
    usb_printk("aic8800dc: netdev registered wlan1\n");
    return 0;
}

static void aic8800dc_deliver_rx(const uint8_t *f, uint32_t len,
                                 int is_80211, uint32_t decr_status)
{
    uint32_t hdr = 24u, skip = 0, payload;
    uint16_t type;

    if (!f || len < 14u)
        return;
    if (!is_80211) {
        if (len <= ETH_MAX_FRAME)
            net_rx_packet(&aic8800dc_netdev, (uint8_t *)f, len);
        return;
    }
    /* Otherwise this is an 802.11 data MPDU behind the 60-byte RX header. */
    if (len < 32u || (f[0] & 0x0cu) != 8u || (f[1] & 3u) != 2u)
        return;
    if (f[0] & 0x80u) hdr += 2u;
    if (f[1] & 0x80u) hdr += 4u;
    if (f[1] & 0x40u) {
        if (decr_status != 3u)
            return;
        skip = 8u;
    }
    if (hdr + skip + 8u > len || f[hdr + skip] != 0xaa ||
        f[hdr + skip + 1u] != 0xaa || f[hdr + skip + 2u] != 0x03 ||
        f[hdr + skip + 3u] || f[hdr + skip + 4u] || f[hdr + skip + 5u])
        return;
    type = (uint16_t)(f[hdr + skip + 6u] << 8 | f[hdr + skip + 7u]);
    payload = len - hdr - skip - 8u;
    if (payload + ETH_HDR_LEN > sizeof(aic8800dc_eth_rx))
        return;
    memcpy(aic8800dc_eth_rx, f + 4u, 6u);
    memcpy(aic8800dc_eth_rx + 6u, f + 16u, 6u);
    aic8800dc_eth_rx[12] = (uint8_t)(type >> 8);
    aic8800dc_eth_rx[13] = (uint8_t)type;
    memcpy(aic8800dc_eth_rx + ETH_HDR_LEN, f + hdr + skip + 8u, payload);
    net_rx_packet(&aic8800dc_netdev, aic8800dc_eth_rx,
                  ETH_HDR_LEN + payload);
}

void aic8800dc_wifi_poll(void)
{
    uint32_t off = 0, plen, step;
    int n, ret;

    /* TX completion is independent of RX state and must always be serviced
     * before an early return. */
    aic8800dc_tx_poll();
    if (!aic8800dc_netdev_registered || aic8800dc_link_state != 8 ||
        aic8800dc_rx_busy)
        return;
    aic8800dc_rx_busy = 1;
    if (!aic8800dc_rx_started) {
        ret = aic8800dc_usb_data_read_start(aic8800dc_net_rx,
                                             sizeof(aic8800dc_net_rx));
        if (ret == 0)
            aic8800dc_rx_started = 1;
        aic8800dc_rx_busy = 0;
        return;
    }
    n = aic8800dc_usb_data_read_poll();
    if (!n) {
        aic8800dc_rx_busy = 0;
        return;
    }
    aic8800dc_rx_started = 0;
    if (n < 0)
        usb_printk("aic8800dc: data RX failed ret=%d\n", n);
    else if (++aic8800dc_rx_completions <= 8u)
        usb_printk("aic8800dc: data RX bytes=%d first_len=%u type=%u\n",
                   n, (uint32_t)aic8800dc_net_rx[0] |
                   ((uint32_t)aic8800dc_net_rx[1] << 8),
                   aic8800dc_net_rx[2]);
    if (n > 3) {
        while (off + 4u <= (uint32_t)n) {
            plen = (uint32_t)aic8800dc_net_rx[off] |
                   ((uint32_t)aic8800dc_net_rx[off + 1u] << 8);
            if (!plen || plen > 1600u || off + 60u + plen > (uint32_t)n)
                break;
            if (aic8800dc_net_rx[off + 2u] == 0u) {
                const uint8_t *frame = aic8800dc_net_rx + off + 60u;
                int ethernet = plen >= ETH_HDR_LEN &&
                    ((frame[12] == 0x08u && frame[13] == 0x00u) ||
                     (frame[12] == 0x08u && frame[13] == 0x06u));
                int ieee80211 = !ethernet && plen >= 32u &&
                    (frame[0] & 0x0cu) == 8u && (frame[1] & 3u) == 2u;
                aic8800dc_deliver_rx(frame, plen, ieee80211,
                    (aic8800dc_net_rx[off + 36u] >> 2) & 7u);
            }
            step = (plen + 60u + 3u) & ~3u;
            off += step;
        }
    }
    /* Keep a receive queued while the caller handles DHCP or other work. */
    ret = aic8800dc_usb_data_read_start(aic8800dc_net_rx,
                                       sizeof(aic8800dc_net_rx));
    if (!ret) aic8800dc_rx_started = 1;
    aic8800dc_rx_busy = 0;
}

/* One request/confirmation round trip over the msg pipe, like
 * aic8800dc_mm_send() in aic8800dc_ipc.c. */
static int aic8800dc_scan_mm_send(uint16_t id, const void *param,
                                  uint32_t param_len, void *cfm,
                                  uint32_t cfm_capacity, uint32_t *cfm_size)
{
    uint8_t frame[400];
    uint32_t frame_size;

    if (aic8800dc_build_msg_frame(id, AIC8800DC_TASK_MM,
                                  AIC8800DC_DRV_TASK_ID,
                                  param, param_len, frame, sizeof(frame),
                                  &frame_size) < 0)
        return -EINVAL;
    return aic8800dc_send_msg_request(frame, frame_size, id + 1u, cfm,
                                      cfm_capacity, cfm_size);
}

/* Retried variant: the firmware stops answering MM requests for a few
 * seconds after MM_START_REQ while it brings the PHY up, exactly like
 * after MM_SET_STACK_START. */
static int aic8800dc_scan_mm_send_retry(uint16_t id, const void *param,
                                        uint32_t param_len, void *cfm,
                                        uint32_t cfm_capacity,
                                        uint32_t *cfm_size)
{
    uint32_t attempt;
    int ret;

    for (attempt = 0; attempt < 6; attempt++) {
        ret = aic8800dc_scan_mm_send(id, param, param_len, cfm, cfm_capacity,
                                     cfm_size);
        if (ret == 0)
            return 0;
        usb_printk("aic8800dc: scan MM id=%u attempt %u failed (%d)\n",
                   id, attempt, ret);
        tick_delay(500000);
    }
    return -EIO;
}

/* rwnx_send_start(): zeroed phy_cfg (the upstream fork never fills it),
 * uapsd_timeout=0, lp_clk_accuracy=0. */
static int aic8800dc_scan_mm_start(void)
{
    struct aic8800dc_mm_start_req req;
    uint8_t cfm[8];
    uint32_t cfm_size;
    int ret;

    memset(&req, 0, sizeof(req));
    ret = aic8800dc_scan_mm_send_retry(AIC8800DC_MM_START_REQ, &req,
                                       sizeof(req), cfm, sizeof(cfm),
                                       &cfm_size);
    if (ret < 0)
        usb_printk("aic8800dc: MM_START_REQ failed (%d)\n", ret);
    else
        usb_printk("aic8800dc: MM started (phy_cfg zeroed)\n");
    return ret;
}

/* rwnx_send_add_if(): STA VIF with the efuse MAC address. */
static int aic8800dc_scan_add_sta_vif(uint8_t *inst_nbr)
{
    struct aic8800dc_mm_add_if_req req;
    uint8_t cfm[2];
    uint32_t cfm_size;
    int ret;

    memset(&req, 0, sizeof(req));
    req.type = AIC8800DC_IF_TYPE_STA;
    req.p2p = 0;
    if (aic8800dc_mac_addr_get(req.addr) < 0) {
        /* Locally administered fallback so the scan can proceed even on
         * firmware builds without the efuse MAC request; a scan VIF
         * never transmits frames with this address. */
        req.addr[0] = 0x02;
        req.addr[1] = 0x00;
        req.addr[2] = 0x5e;
        req.addr[3] = 0x10;
        req.addr[4] = 0x88;
        req.addr[5] = 0xdc;
        usb_printk("aic8800dc: no efuse MAC; using locally administered "
                   "address for ADD_IF\n");
    }
    usb_printk("aic8800dc: ADD_IF type=%u size=%u p2p=%u\n",
               req.type, (uint32_t)sizeof(req), req.p2p);
    ret = aic8800dc_scan_mm_send_retry(AIC8800DC_MM_ADD_IF_REQ, &req,
                                       sizeof(req), cfm, sizeof(cfm),
                                       &cfm_size);
    if (ret < 0 || cfm_size < 2u) {
        usb_printk("aic8800dc: MM_ADD_IF_REQ failed (%d)\n", ret);
        return ret < 0 ? ret : -EIO;
    }
    if (cfm[0] != 0) {
        usb_printk("aic8800dc: MM_ADD_IF_REQ rejected status=%u\n", cfm[0]);
        return -EIO;
    }
    *inst_nbr = cfm[1];
    usb_printk("aic8800dc: STA VIF added inst_nbr=%u\n", cfm[1]);
    return 0;
}

/* rwnx_send_scanu_req() minus the Linux cfg80211 scaffolding: wildcard
 * SSID scan over the 2.4 GHz channels 1-13. */
static int aic8800dc_scan_send_start_req(uint8_t vif_idx)
{
    struct aic8800dc_scanu_start_req req;
    uint8_t frame[400];
    uint32_t frame_size;
    uint32_t i;
    int ret;

    memset(&req, 0, sizeof(req));
    for (i = 0; i < AIC8800DC_SCAN_2G4_CHANNELS; i++) {
        req.chan[i].freq = (uint16_t)(AIC8800DC_SCAN_2G4_FIRST_FREQ + 5u * i);
        req.chan[i].band = 0; /* PHY_BAND_2G4 */
        req.chan[i].flags = 0;
        req.chan[i].tx_power = AIC8800DC_SCAN_TX_POWER_DBM;
    }
    memset(req.bssid, 0xff, sizeof(req.bssid)); /* broadcast */
    req.add_ies = 0;
    req.add_ie_len = 0;
    req.vif_idx = vif_idx;
    req.chan_cnt = AIC8800DC_SCAN_2G4_CHANNELS;
    req.ssid_cnt = 0;
    req.no_cck = 0;

    if (aic8800dc_build_msg_frame(AIC8800DC_SCANU_START_REQ,
                                  AIC8800DC_TASK_SCANU,
                                  AIC8800DC_DRV_TASK_ID,
                                  &req, sizeof(req), frame, sizeof(frame),
                                  &frame_size) < 0)
        return -EINVAL;
    ret = aic8800dc_usb_send_config_frame(frame, frame_size);
    if (ret < 0)
        usb_printk("aic8800dc: SCANU_START_REQ send failed (%d)\n", ret);
    else
        usb_printk("aic8800dc: scan requested on %u channels\n",
                   AIC8800DC_SCAN_2G4_CHANNELS);
    return ret;
}

/* Extract SSID/RSN from one beacon or probe response.  The frame starts
 * after the 24-byte mgmt header and the 12-byte fixed body. */
static void aic8800dc_scan_parse_frame(const uint8_t *frame, uint32_t len,
                                       int8_t rssi, uint16_t center_freq)
{
    struct aic8800dc_scan_result *result;
    uint16_t fc, cap;
    uint32_t type, subtype, off, i;

    if (len < 36u)
        return;
    fc = (uint16_t)(frame[0] | (frame[1] << 8));
    type = (fc >> 2) & 0x3u;
    subtype = (fc >> 4) & 0xfu;
    /* Management, beacon (8) or probe response (5). */
    if (type != 0u || (subtype != 8u && subtype != 5u))
        return;

    /* One entry per BSSID; every AP answers on several channels. */
    for (i = 0; i < aic8800dc_scan_result_count; i++)
        if (!memcmp(aic8800dc_scan_results[i].bssid, frame + 10u, 6u))
            return;
    if (aic8800dc_scan_result_count >= AIC8800DC_SCAN_RESULTS_MAX)
        return;

    result = &aic8800dc_scan_results[aic8800dc_scan_result_count];
    memset(result, 0, sizeof(*result));
    memcpy(result->bssid, frame + 10u, 6u);
    result->freq = center_freq;
    result->rssi = rssi;
    cap = (uint16_t)(frame[34] | (frame[35] << 8));
    result->privacy = (cap & 0x10u) ? 1u : 0u;

    /* IEs: tag(1) len(1) data(len). */
    off = 36u;
    while (off + 2u <= len) {
        uint32_t ielen = frame[off + 1u];
        if (off + 2u + ielen > len)
            break;
        if (frame[off] == 0u && ielen <= 32u) { /* SSID */
            result->ssid_len = (uint8_t)ielen;
            memcpy(result->ssid, frame + off + 2u, ielen);
        } else if (frame[off] == 0x30u) { /* RSN */
            result->rsn = 1u;
            if (ielen + 2u <= sizeof(result->rsn_ie)) {
                result->rsn_len = (uint8_t)(ielen + 2u);
                memcpy(result->rsn_ie, frame + off, ielen + 2u);
            }
        }
        off += 2u + ielen;
    }
    if (!result->ssid_len)
        return; /* hidden network; nothing to show */

    aic8800dc_scan_result_count++;
}

/* Read and classify one msg-pipe frame.  Returns 1 when the firmware
 * signals scan completion (SCANU_START_CFM). */
static int aic8800dc_scan_collect_one(int *result_cnt_seen)
{
    uint8_t buf[1024];
    const void *payload;
    uint32_t payload_size;
    const uint8_t *param;
    uint16_t id;
    uint32_t param_len;
    int len;

    len = aic8800dc_usb_bulk_read(buf, sizeof(buf));
    if (len < 0)
        return 0; /* read timeout; scan may still be running */
    if (aic8800dc_parse_config_frame(buf, (uint32_t)len,
                                     AIC8800DC_USB_TYPE_CFG_CFM,
                                     &payload, &payload_size) < 0 &&
        aic8800dc_parse_config_frame(buf, (uint32_t)len,
                                     AIC8800DC_USB_TYPE_CFG_DATA_CFM,
                                     &payload, &payload_size) < 0)
        return 0;
    if (payload_size < 12u)
        return 0;
    id = (uint16_t)(((const uint8_t *)payload)[0] |
                    (((const uint8_t *)payload)[1] << 8));
    param_len = (uint32_t)((const uint8_t *)payload)[6] |
                (((uint32_t)((const uint8_t *)payload)[7]) << 8);
    if (param_len > payload_size - 12u)
        param_len = payload_size - 12u;
    /* e2a messages carry a 4-byte pattern word before the parameters. */
    param = (const uint8_t *)payload + 12u;

    switch (id) {
    case AIC8800DC_SCANU_START_CFM_ADDTIONAL:
        if (param_len >= 3u) {
            usb_printk("aic8800dc: scan start cfm vif=%u status=%u "
                       "results=%u\n", param[0], param[1], param[2]);
            *result_cnt_seen = (int)param[2];
        }
        return 0;

    case AIC8800DC_SCANU_RESULT_IND: {
        uint32_t frame_len;
        int8_t rssi;
        uint16_t center_freq;

        if (param_len < 12u)
            return 0;
        frame_len = (uint32_t)param[0] | ((uint32_t)param[1] << 8);
        center_freq = (uint16_t)(param[4] | (param[5] << 8));
        rssi = (int8_t)param[9];
        if (frame_len > param_len - 12u)
            frame_len = param_len - 12u;
        usb_printk("aic8800dc: scan result frame len=%u freq=%u "
                   "rssi=%d\n", frame_len, center_freq, rssi);
        aic8800dc_scan_parse_frame(param + 12u, frame_len, rssi,
                                   center_freq);
        return 0;
    }

    case AIC8800DC_SCANU_START_CFM:
        usb_printk("aic8800dc: scan complete cfm vif=%u status=%u "
                   "results=%u\n", param_len >= 1u ? param[0] : 0,
                   param_len >= 2u ? param[1] : 0,
                   param_len >= 3u ? param[2] : 0);
        return 1;

    default:
        usb_printk("aic8800dc: scan ignored frame id=0x%04x\n", id);
        return 0;
    }
}

static void aic8800dc_scan_print_results(void)
{
    uint32_t i;

    usb_printk("aic8800dc: ===== WiFi scan SSID results (%u) =====\n",
               aic8800dc_scan_result_count);
    if (!aic8800dc_scan_result_count)
        usb_printk("aic8800dc: SSID results: <none>\n");
    for (i = 0; i < aic8800dc_scan_result_count; i++) {
        const struct aic8800dc_scan_result *result =
            &aic8800dc_scan_results[i];
        uint32_t byte;

        usb_printk("aic8800dc: SSID[%u]=\"", i);
        for (byte = 0; byte < result->ssid_len; byte++) {
            uint8_t c = result->ssid[byte];
            usb_printk("%c", c >= 0x20 && c <= 0x7e ? c : '.');
        }
        usb_printk("\" channel=%u security=%s rssi=%d BSSID="
                   "%02x:%02x:%02x:%02x:%02x:%02x\n",
                   (result->freq - 2407u) / 5u,
                   result->rsn ? "WPA2/RSN" :
                   (result->privacy ? "protected" : "open"),
                   result->rssi,
                   result->bssid[0], result->bssid[1], result->bssid[2],
                   result->bssid[3], result->bssid[4], result->bssid[5]);
    }
    usb_printk("aic8800dc: ===== end WiFi scan SSID results =====\n");
}

int aic8800dc_wifi_scan(void)
{
    uint8_t inst_nbr = aic8800dc_sta_vif;
    uint32_t start, timeouts;
    int result_cnt_seen = 0;
    int ret;

    if (aic8800dc_wifi_status() != AIC8800DC_DETECTED ||
        !aic8800dc_wifi_ready())
        return -ENODEV;

    aic8800dc_scan_result_count = 0;

    /* Bring the STA VIF up once, like the first rwnx_open() upstream. */
    if (!aic8800dc_scan_vif_up) {
        ret = aic8800dc_scan_mm_start();
        if (ret < 0)
            return -EIO;
        /* MM_START kicks off the PHY bring-up; let the busy window
         * pass before ADD_IF (the retry loop covers stragglers). */
        tick_delay(1500000);
        ret = aic8800dc_scan_add_sta_vif(&inst_nbr);
        if (ret < 0)
            return ret;
        aic8800dc_scan_vif_up = 1;
        aic8800dc_sta_vif = inst_nbr;
    }

    ret = aic8800dc_scan_send_start_req(inst_nbr);
    if (ret < 0)
        return -EIO;

    /* Collect results until the firmware sends SCANU_START_CFM or the
     * deadline passes.  Each msg-pipe read blocks up to ~1 s. */
    start = ticks;
    timeouts = 0;
    for (;;) {
        if (aic8800dc_scan_collect_one(&result_cnt_seen))
            break;
        if ((uint32_t)(ticks - start) >=
            (AIC8800DC_SCAN_DEADLINE_MS * PIT_FREQUENCY) / 1000u)
            break;
        /* The ack already told us how many results to expect; once they
         * are all in, one quiet poll is enough to confirm the end. */
        if (result_cnt_seen &&
            (int)aic8800dc_scan_result_count >= result_cnt_seen &&
            ++timeouts > 1)
            break;
        tick_delay(5000);
    }

    aic8800dc_scan_print_results();
    return (int)aic8800dc_scan_result_count;
}

/* Natural layout of upstream sm_connect_req (TASK_SM=6). */
struct aic8800dc_sm_connect {
    uint8_t ssid_len, ssid[32], pad0;
    uint8_t bssid[6];
    uint16_t freq;
    uint8_t band, channel_flags;
    int8_t tx_power;
    uint8_t pad1[3];
    uint32_t flags;
    uint16_t ctrl_port_ethertype, ie_len, listen_interval;
    uint8_t dont_wait_bcmc, auth_type, uapsd_queues, vif_idx;
    uint8_t pad2[2];
    uint32_t ie_buf[64];
};
typedef char aic_sm_connect_size_check[
    sizeof(struct aic8800dc_sm_connect) == 320 ? 1 : -1];
typedef char aic_sm_connect_offsets_check[
    __builtin_offsetof(struct aic8800dc_sm_connect, bssid) == 34 &&
    __builtin_offsetof(struct aic8800dc_sm_connect, freq) == 40 &&
    __builtin_offsetof(struct aic8800dc_sm_connect, flags) == 48 &&
    __builtin_offsetof(struct aic8800dc_sm_connect, vif_idx) == 61 &&
    __builtin_offsetof(struct aic8800dc_sm_connect, ie_buf) == 64 ? 1 : -1];

void aic8800dc_connection_reset(void)
{
    aic8800dc_usb_events_clear();
    aic8800dc_scan_vif_up = 0;
    aic8800dc_sta_vif = 0;
    aic8800dc_ap_sta = 0xffu;
    aic8800dc_scan_result_count = 0;
    aic8800dc_link_state = 2;
    aic8800dc_wpa2_clear();
}

int aic8800dc_connection_status(void)
{
    if (aic8800dc_wifi_status() == AIC8800DC_ABSENT)
        return 0;
    if (aic8800dc_wifi_status() == AIC8800DC_UNSUPPORTED)
        return 9;
    return aic8800dc_wifi_ready() ? aic8800dc_link_state : 1;
}

int aic8800dc_wifi_disconnect(void)
{
    uint8_t req[4] = { 3, 0, 0, 0 };
    uint8_t frame[32], cfm[8];
    uint32_t frame_size, cfm_size;
    int ret;

    if (!aic8800dc_wifi_ready())
        return -ENODEV;
    if (aic8800dc_link_state == 2)
        return 0;
    ret = aic8800dc_usb_data_read_stop();
    if (ret < 0)
        return ret;
    aic8800dc_rx_started = 0;
    req[2] = aic8800dc_sta_vif;
    ret = aic8800dc_build_msg_frame(0x1803u, 6u, 100u,
            req, sizeof(req), frame, sizeof(frame), &frame_size);
    if (ret < 0)
        return ret;
    ret = aic8800dc_send_msg_request(frame, frame_size, 0x1804u,
                                     cfm, sizeof(cfm), &cfm_size);
    if (ret == 0) {
        aic8800dc_link_state = 2;
        aic8800dc_wpa2_clear();
        usb_printk("aic8800dc: disconnect confirmed\n");
    }
    return ret;
}

static int aic8800dc_connect_impl(const char *ssid, const char *password)
{
    /* connect calls scan and the supplicant on a one-page kernel stack.
     * The public entry serializes access to these persistent work buffers. */
    static struct aic8800dc_sm_connect req;
    static struct aic8800dc_scan_result target;
    static uint8_t frame[1024];
    uint8_t cfm[8];
    uint32_t ssid_len = 0, i, frame_size, cfm_size, start, reads;
    int found = 0, ret;

    if (!ssid || !password)
        return -EINVAL;
    while (ssid_len < 33u && ssid[ssid_len])
        ssid_len++;
    if (!ssid_len || ssid_len > 32u)
        return -EINVAL;
    ret = aic8800dc_wifi_start();
    if (ret < 0)
        return ret;
    if (aic8800dc_link_state == 6 || aic8800dc_link_state == 7)
        return -EBUSY;
    if (aic8800dc_link_state == 8) {
        ret = aic8800dc_wifi_disconnect();
        if (ret < 0)
            return ret;
    }
    /* Refresh the scan cache: choose the strongest matching BSSID and
     * obtain the channel/security information from the AP itself. */
    usb_printk("aic8800dc: connect stage scan\n");
    ret = aic8800dc_wifi_scan();
    if (ret < 0)
        return ret;
    for (i = 0; i < aic8800dc_scan_result_count; i++) {
        const struct aic8800dc_scan_result *r = &aic8800dc_scan_results[i];
        if (r->ssid_len != ssid_len || memcmp(r->ssid, ssid, ssid_len))
            continue;
        if (!found || r->rssi > target.rssi) {
            target = *r;
            found = 1;
        }
    }
    if (!found) {
        usb_printk("aic8800dc: connect target not found\n");
        return -ENODEV;
    }
    aic8800dc_usb_events_clear();
    memset(&req, 0, sizeof(req));
    if (target.privacy || target.rsn) {
        usb_printk("aic8800dc: connect stage WPA2 prepare\n");
        ret = aic8800dc_wpa2_prepare(&target, password, (uint8_t *)req.ie_buf);
        if (ret < 0)
            return ret;
        req.ie_len = 22;
        req.flags = 1u | 2u | 8u; /* host control port, unencrypted EAPOL, WPA2 */
    } else if (password[0]) {
        return -EINVAL;
    }
    req.ssid_len = (uint8_t)ssid_len;
    memcpy(req.ssid, ssid, ssid_len);
    memcpy(req.bssid, target.bssid, 6u);
    req.freq = target.freq;
    req.tx_power = 20;
    req.ctrl_port_ethertype = 0x8e88u;
    req.listen_interval = 10;
    req.vif_idx = aic8800dc_sta_vif;
    ret = aic8800dc_build_msg_frame(0x1800u, 6u, 100u,
            &req, sizeof(req), frame, sizeof(frame), &frame_size);
    if (ret < 0) {
        aic8800dc_wpa2_clear();
        return ret;
    }
    aic8800dc_link_state = 6;
    usb_printk("aic8800dc: SM_CONNECT vif=%u freq=%u size=%u secure=%u\n",
               req.vif_idx, req.freq, (uint32_t)sizeof(req), req.ie_len != 0);
    ret = aic8800dc_send_msg_request(frame, frame_size, 0x1801u,
                                     cfm, sizeof(cfm), &cfm_size);
    if (ret < 0 || cfm_size < 1u || cfm[0]) {
        usb_printk("aic8800dc: SM_CONNECT rejected ret=%d size=%u\n",
                   ret, ret < 0 ? 0u : cfm_size);
        aic8800dc_link_state = 9;
        aic8800dc_wpa2_clear();
        return ret < 0 ? ret : -EIO;
    }
    /* CFM only accepts the request. Wait for SM_CONNECT_IND before
     * changing state to connected; bound both elapsed time and reads. */
    start = ticks;
    for (reads = 0; reads < 64u &&
         (uint32_t)(ticks - start) < 15u * PIT_FREQUENCY; reads++) {
        const void *payload;
        const uint8_t *msg, *param;
        uint32_t payload_size, param_size;
        uint16_t id;
        ret = aic8800dc_usb_event_read(frame, sizeof(frame));
        if (ret < 0)
            continue;
        if (aic8800dc_parse_config_frame(frame, (uint32_t)ret,
                AIC8800DC_USB_TYPE_CFG_CFM, &payload, &payload_size) < 0 &&
            aic8800dc_parse_config_frame(frame, (uint32_t)ret,
                AIC8800DC_USB_TYPE_CFG_DATA_CFM, &payload, &payload_size) < 0)
            continue;
        if (payload_size < 12u)
            continue;
        msg = payload;
        id = (uint16_t)(msg[0] | (msg[1] << 8));
        param_size = (uint32_t)msg[6] | ((uint32_t)msg[7] << 8);
        if (param_size > payload_size - 12u)
            continue;
        param = msg + 12u;
        if (id == 0x1802u && param_size >= 12u &&
            param[9] == req.vif_idx) {
            uint16_t status = (uint16_t)(param[0] | (param[1] << 8));
            /* Failed indications may omit the BSSID. A successful
             * indication must still match the selected AP. */
            if (!status && memcmp(param + 2u, req.bssid, 6u))
                continue;
            usb_printk("aic8800dc: SM_CONNECT_IND status=%u vif=%u ap=%u\n",
                       status, param[9], param[10]);
            if (status) {
                aic8800dc_link_state = 9;
                aic8800dc_wpa2_clear();
                return -EIO;
            }
            aic8800dc_ap_sta = param[10];
            if (req.ie_len) {
                aic8800dc_link_state = 7;
                ret = aic8800dc_wpa2_handshake(req.vif_idx, param[10]);
                if (ret < 0) {
                    (void)aic8800dc_wifi_disconnect();
                    aic8800dc_link_state = 9;
                    return ret;
                }
            }
            aic8800dc_link_state = 8;
            usb_printk("aic8800dc: connected (layer 2 ready)\n");
            ret = aic8800dc_register_netdev();
            if (ret < 0) {
                usb_printk("aic8800dc: connected but netdev unavailable ret=%d\n",
                           ret);
                return ret;
            }
            ret = aic8800dc_dhcp_configure();
            if (ret < 0) {
                /* Do not report a usable Wi-Fi connection without an IPv4
                 * configuration.  The old code returned success here while
                 * leaving link_state=8, so the terminal said "connected" but
                 * every network command subsequently failed. */
                usb_printk("aic8800dc: DHCP failed ret=%d; connection is not usable\n",
                           ret);
                aic8800dc_netdev.ip_addr = 0;
                net_set_ipaddr(0);
                aic8800dc_link_state = 9;
                return ret;
            }
            return 0;
        }
        if (id == 0x1805u && param_size >= 3u && param[2] == req.vif_idx) {
            usb_printk("aic8800dc: disconnected during connect reason=%u\n",
                       (uint32_t)param[0] | ((uint32_t)param[1] << 8));
            aic8800dc_link_state = 9;
            aic8800dc_wpa2_clear();
            return -EIO;
        }
    }
    /* Cancel the pending association before allowing another attempt. */
    (void)aic8800dc_wifi_disconnect();
    aic8800dc_link_state = 9;
    aic8800dc_wpa2_clear();
    return -ETIMEDOUT;
}

int aic8800dc_wifi_connect(const char *ssid, const char *password)
{
    static volatile int busy;
    int ret;
    if (__sync_lock_test_and_set(&busy, 1))
        return -EBUSY;
    usb_printk("aic8800dc: connect begin\n");
    ret = aic8800dc_connect_impl(ssid, password);
    usb_printk("aic8800dc: connect end ret=%d\n", ret);
    __sync_lock_release(&busy);
    return ret;
}

const struct aic8800dc_scan_result *
aic8800dc_scan_result_get(uint32_t *count)
{
    if (count)
        *count = aic8800dc_scan_result_count;
    return aic8800dc_scan_results;
}
