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
    uint8_t inst_nbr = 0;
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
        if ((uint32_t)(ticks - start) >= AIC8800DC_SCAN_DEADLINE_MS)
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

const struct aic8800dc_scan_result *
aic8800dc_scan_result_get(uint32_t *count)
{
    if (count)
        *count = aic8800dc_scan_result_count;
    return aic8800dc_scan_results;
}
