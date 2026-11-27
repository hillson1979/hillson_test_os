/**
 * @file aic8800dc_ipc.c
 * @brief AIC8800DC post-boot handshake over the MM task, ported from the
 *        upstream aic8800_fdrv rwnx_cfg80211_init path.
 *
 * After the LMAC firmware starts, the host must complete the init
 * sequence the upstream driver issues:
 *
 *   MM_SET_STACK_START_REQ / CFM
 *   MM_GET_FW_VERSION_REQ / CFM
 *   rwnx_send_txpwr_lvl_req   (userconfig v2 levels + loss)
 *   rwnx_send_txpwr_ofst_req  (userconfig offsets)
 *   rwnx_send_rf_config_req x4 (TX/RX gain tables)
 *   rwnx_send_rf_calib_req    (RF calibration; CFM carries gain addresses)
 *   rwnx_send_get_macaddr_req (MAC address from efuse)
 *
 * All of these travel over the same config-frame channel (the msg pipe,
 * OUT 0x02 / IN 0x82) as the DBG requests, with dest_id TASK_MM.
 */
#include <kernel/aic8800dc_wifi.h>
#include <kernel/errno.h>
#include <kernel/hillsonos.h>
#include <usb_log.h>
#include <string.h>

#define AIC8800DC_TASK_MM 0u
#define AIC8800DC_DRV_TASK_ID 100u

/* MM message ids (TASK_MM base 0), offsets from the upstream MM enum. */
#define AIC8800DC_MM_SET_RF_CONFIG_REQ     102u
#define AIC8800DC_MM_SET_RF_CALIB_REQ      104u
#define AIC8800DC_MM_GET_MAC_ADDR_REQ      114u
#define AIC8800DC_MM_SET_TXPWR_IDX_LVL_REQ 118u
#define AIC8800DC_MM_SET_TXPWR_OFST_REQ    120u
#define AIC8800DC_MM_SET_STACK_START_REQ   122u
#define AIC8800DC_MM_GET_FW_VERSION_REQ    127u

/* RF gain tables (verbatim from upstream aicwf_compat_8800dc.c). */
extern const uint32_t aic8800dc_txgain_table[];
extern const uint32_t aic8800dc_txgain_table_1[];
extern const uint32_t aic8800dc_wifi_rxgain_24g_20m[];
extern const uint32_t aic8800dc_rxgain_24g_40m[];

static uint8_t aic8800dc_mac_addr[6];
static int aic8800dc_mac_addr_valid = 0;

/* One MM request/confirmation round trip. */
static int aic8800dc_mm_send(uint16_t id, const void *param,
                             uint32_t param_len, void *cfm,
                             uint32_t cfm_capacity, uint32_t *cfm_size)
{
    uint8_t frame[300];
    uint32_t frame_size;

    if (aic8800dc_build_msg_frame(id, AIC8800DC_TASK_MM,
                                  AIC8800DC_DRV_TASK_ID,
                                  param, param_len, frame, sizeof(frame),
                                  &frame_size) < 0)
        return -EINVAL;
    return aic8800dc_send_msg_request(frame, frame_size, id + 1u, cfm,
                                      cfm_capacity, cfm_size);
}

static int aic8800dc_mm_set_stack_start(void)
{
    uint8_t req[4];
    uint8_t cfm[2];
    uint32_t cfm_size;
    uint32_t attempt;
    int ret;

    /* is_stack_start=1, efuse_valid=0, set_vendor_info=CO_BIT(5)=0x20,
     * fwtrace_redir=0 (fwlog disabled). */
    req[0] = 1;
    req[1] = 0;
    req[2] = 0x20;
    req[3] = 0;
    /* The LMAC firmware needs several seconds after START_APP before its
     * MM task answers; poll like the boot-time debug reads. */
    for (attempt = 0; attempt < 10; attempt++) {
        ret = aic8800dc_mm_send(AIC8800DC_MM_SET_STACK_START_REQ, req,
                                sizeof(req), cfm, sizeof(cfm), &cfm_size);
        if (ret == 0 && cfm_size >= 2u) {
            usb_printk("aic8800dc: stack started, is_5g=%u "
                       "vendor_info=0x%02x (attempt %u)\n",
                       cfm[0], cfm[1], attempt);
            return 0;
        }
        usb_printk("aic8800dc: MM_SET_STACK_START attempt %u failed (%d)\n",
                   attempt, ret);
        tick_delay(500000);
    }
    /* Diagnostic: is the ROM debug task still alive, and are the fw and
     * the FMAC patch in place? */
    {
        uint32_t v;
        if (aic8800dc_mem_read(0x40500000u, &v) == 0)
            usb_printk("aic8800dc: post-start mem[0x40500000]=0x%08x\n", v);
        else
            usb_printk("aic8800dc: post-start mem read failed; ROM debug "
                       "task down\n");
        if (aic8800dc_mem_read(0x00150000u, &v) == 0)
            usb_printk("aic8800dc: post-start mem[0x00150000]=0x%08x\n", v);
        if (aic8800dc_mem_read(0x00180000u, &v) == 0)
            usb_printk("aic8800dc: post-start mem[0x00180000]=0x%08x\n", v);
    }
    return -EIO;
}

static int aic8800dc_mm_get_fw_version(void)
{
    uint8_t zero = 0;
    uint8_t cfm[64];
    uint32_t cfm_size, len;
    int ret;

    ret = aic8800dc_mm_send(AIC8800DC_MM_GET_FW_VERSION_REQ, &zero, 1u,
                            cfm, sizeof(cfm), &cfm_size);
    if (ret < 0 || cfm_size < 1u) {
        usb_printk("aic8800dc: MM_GET_FW_VERSION failed (%d)\n", ret);
        return ret < 0 ? ret : -EIO;
    }
    len = cfm[0];
    if (len > cfm_size - 1u || len > 63u)
        len = cfm_size > 1u ? cfm_size - 1u : 0u;
    cfm[1u + len] = 0;
    usb_printk("aic8800dc: fw version %s\n", (char *)&cfm[1]);
    return 0;
}

/* txpwr_lvl_conf_v2_t from the parsed userconfig, with the loss value
 * applied exactly like the upstream rwnx_send_txpwr_lvl_req. */
static int aic8800dc_mm_set_txpwr_lvl(void)
{
    const struct aic8800dc_userconfig *uc = aic8800dc_userconfig_get();
    struct {
        uint8_t enable;
        int8_t pwrlvl_11b_11ag_2g4[12];
        int8_t pwrlvl_11n_11ac_2g4[10];
        int8_t pwrlvl_11ax_2g4[12];
    } req;
    uint8_t cfm[8];
    uint32_t cfm_size;
    uint32_t i;
    int ret;

    if (!uc->txpwr_lvl_v2.enable)
        return 0;
    memset(&req, 0, sizeof(req));
    req.enable = uc->txpwr_lvl_v2.enable;
    for (i = 0; i < 12u; i++)
        req.pwrlvl_11b_11ag_2g4[i] =
            (int8_t)uc->txpwr_lvl_v2.pwrlvl_11b_11ag_2g4[i];
    for (i = 0; i < 10u; i++)
        req.pwrlvl_11n_11ac_2g4[i] =
            (int8_t)uc->txpwr_lvl_v2.pwrlvl_11n_11ac_2g4[i];
    for (i = 0; i < 12u; i++)
        req.pwrlvl_11ax_2g4[i] =
            (int8_t)uc->txpwr_lvl_v2.pwrlvl_11ax_2g4[i];
    if (uc->txpwr_loss.loss_enable) {
        for (i = 0; i < 12u; i++)
            req.pwrlvl_11b_11ag_2g4[i] +=
                (int8_t)uc->txpwr_loss.loss_value;
        for (i = 0; i < 10u; i++)
            req.pwrlvl_11n_11ac_2g4[i] +=
                (int8_t)uc->txpwr_loss.loss_value;
        for (i = 0; i < 12u; i++)
            req.pwrlvl_11ax_2g4[i] +=
                (int8_t)uc->txpwr_loss.loss_value;
    }
    ret = aic8800dc_mm_send(AIC8800DC_MM_SET_TXPWR_IDX_LVL_REQ, &req,
                            sizeof(req), cfm, sizeof(cfm), &cfm_size);
    if (ret < 0)
        usb_printk("aic8800dc: MM_SET_TXPWR_IDX_LVL failed (%d)\n", ret);
    else
        usb_printk("aic8800dc: txpwr level set (enable=%u)\n", req.enable);
    return ret;
}

/* txpwr_ofst_conf_t from the parsed userconfig; skipped when disabled,
 * like upstream. */
static int aic8800dc_mm_set_txpwr_ofst(void)
{
    const struct aic8800dc_userconfig *uc = aic8800dc_userconfig_get();
    struct {
        int8_t enable;
        int8_t chan_1_4;
        int8_t chan_5_9;
        int8_t chan_10_13;
        int8_t chan_36_64;
        int8_t chan_100_120;
        int8_t chan_122_140;
        int8_t chan_142_165;
    } req;
    uint8_t cfm[8];
    uint32_t cfm_size;
    int ret;

    if (!uc->txpwr_ofst.enable)
        return 0;
    memset(&req, 0, sizeof(req));
    req.enable = (int8_t)uc->txpwr_ofst.enable;
    req.chan_1_4 = (int8_t)uc->txpwr_ofst.chan_1_4;
    req.chan_5_9 = (int8_t)uc->txpwr_ofst.chan_5_9;
    req.chan_10_13 = (int8_t)uc->txpwr_ofst.chan_10_13;
    req.chan_36_64 = (int8_t)uc->txpwr_ofst.chan_36_64;
    req.chan_100_120 = (int8_t)uc->txpwr_ofst.chan_100_120;
    req.chan_122_140 = (int8_t)uc->txpwr_ofst.chan_122_140;
    req.chan_142_165 = (int8_t)uc->txpwr_ofst.chan_142_165;
    ret = aic8800dc_mm_send(AIC8800DC_MM_SET_TXPWR_OFST_REQ, &req,
                            sizeof(req), cfm, sizeof(cfm), &cfm_size);
    if (ret < 0)
        usb_printk("aic8800dc: MM_SET_TXPWR_OFST failed (%d)\n", ret);
    else
        usb_printk("aic8800dc: txpwr offset set\n");
    return ret;
}

/* mm_set_rf_config_req: {table_sel, table_ofst, table_num, deft_page,
 * data[64]}; the sender always allocates the full struct. */
static int aic8800dc_mm_set_rf_config(uint8_t ofst, uint8_t sel,
                                      const uint32_t *table, uint32_t len)
{
    struct {
        uint8_t table_sel;
        uint8_t table_ofst;
        uint8_t table_num;
        uint8_t deft_page;
        uint32_t data[64];
    } req;
    uint8_t cfm[8];
    uint32_t cfm_size;
    int ret;

    if (len > sizeof(req.data))
        return -EINVAL;
    memset(&req, 0, sizeof(req));
    req.table_sel = sel;
    req.table_ofst = ofst;
    req.table_num = 16;
    req.deft_page = 0;
    memcpy(req.data, table, len);
    ret = aic8800dc_mm_send(AIC8800DC_MM_SET_RF_CONFIG_REQ, &req,
                            sizeof(req), cfm, sizeof(cfm), &cfm_size);
    if (ret < 0)
        usb_printk("aic8800dc: MM_SET_RF_CONFIG sel=%u ofst=%u failed (%d)\n",
                   sel, ofst, ret);
    else
        usb_printk("aic8800dc: rf config sel=%u ofst=%u set (%u bytes)\n",
                   sel, ofst, len);
    return ret;
}

/* mm_set_rf_calib_req; the CFM carries the gain table addresses. */
static int aic8800dc_mm_set_rf_calib(void)
{
    const struct aic8800dc_userconfig *uc = aic8800dc_userconfig_get();
    struct {
        uint32_t cal_cfg_24g;
        uint32_t cal_cfg_5g;
        uint32_t param_alpha;
        uint32_t bt_calib_en;
        uint32_t bt_calib_param;
        uint8_t xtal_cap;
        uint8_t xtal_cap_fine;
        uint8_t pad[2];
    } req;
    uint32_t cfm_addr[4];
    uint32_t cfm_size;
    int ret;

    memset(&req, 0, sizeof(req));
    /* The DC/DW chip uses cal_cfg_24g = 0x0f8f (upstream checks
     * chipid != AIC8801). */
    req.cal_cfg_24g = 0x0f8f;
    req.cal_cfg_5g = 0x3f;
    req.param_alpha = 0x0c34c008;
    req.bt_calib_en = 0;
    req.bt_calib_param = 0x264203;
    if (uc->xtal_cap.enable) {
        req.xtal_cap = uc->xtal_cap.xtal_cap;
        req.xtal_cap_fine = uc->xtal_cap.xtal_cap_fine;
    }
    ret = aic8800dc_mm_send(AIC8800DC_MM_SET_RF_CALIB_REQ, &req,
                            sizeof(req), cfm_addr, sizeof(cfm_addr),
                            &cfm_size);
    if (ret < 0 || cfm_size < 16u) {
        usb_printk("aic8800dc: MM_SET_RF_CALIB failed (%d)\n", ret);
        return ret < 0 ? ret : -EIO;
    }
    usb_printk("aic8800dc: rf calib done rxgain24=0x%08x txgain24=0x%08x\n",
               cfm_addr[0], cfm_addr[2]);
    return 0;
}

static int aic8800dc_mm_get_mac_addr(void)
{
    uint32_t get = 1;
    uint8_t cfm[6];
    uint32_t cfm_size;
    int ret;

    ret = aic8800dc_mm_send(AIC8800DC_MM_GET_MAC_ADDR_REQ, &get,
                            sizeof(get), cfm, sizeof(cfm), &cfm_size);
    if (ret < 0 || cfm_size < 6u) {
        usb_printk("aic8800dc: MM_GET_MAC_ADDR failed (%d)\n", ret);
        return ret < 0 ? ret : -EIO;
    }
    memcpy(aic8800dc_mac_addr, cfm, 6u);
    aic8800dc_mac_addr_valid = 1;
    usb_printk("aic8800dc: mac %02x:%02x:%02x:%02x:%02x:%02x\n",
               cfm[0], cfm[1], cfm[2], cfm[3], cfm[4], cfm[5]);
    return 0;
}

int aic8800dc_mac_addr_get(uint8_t mac[6])
{
    if (!mac || !aic8800dc_mac_addr_valid)
        return -EIO;
    memcpy(mac, aic8800dc_mac_addr, 6u);
    return 0;
}

/* rwnx_ic_rf_init() equivalent: txpwr level/ofst, the four RF config
 * tables and RF calibration. */
static int aic8800dc_rf_init(void)
{
    int ret = 0;

    ret = aic8800dc_mm_set_txpwr_lvl();
    if (ret < 0)
        return ret;
    ret = aic8800dc_mm_set_txpwr_ofst();
    if (ret < 0)
        return ret;

    /* aicwf_set_rf_config_8800dc table order. */
    ret = aic8800dc_mm_set_rf_config(0, 1, aic8800dc_txgain_table, 128u);
    if (ret < 0)
        return ret;
    ret = aic8800dc_mm_set_rf_config(16, 1, aic8800dc_txgain_table_1, 128u);
    if (ret < 0)
        return ret;
    ret = aic8800dc_mm_set_rf_config(0, 0, aic8800dc_wifi_rxgain_24g_20m,
                                     256u);
    if (ret < 0)
        return ret;
    ret = aic8800dc_mm_set_rf_config(32, 0, aic8800dc_rxgain_24g_40m, 256u);
    if (ret < 0)
        return ret;

    return aic8800dc_mm_set_rf_calib();
}

int aic8800dc_post_boot_handshake(void)
{
    int ret;

    usb_printk("aic8800dc: post-boot handshake start\n");
    /* The ROM firmware needs a moment after START_APP before its MM
     * task answers. */
    tick_delay(1000000);

    ret = aic8800dc_mm_set_stack_start();
    if (ret < 0)
        return ret;

    ret = aic8800dc_mm_get_fw_version();
    if (ret < 0)
        usb_printk("aic8800dc: fw version read failed (%d)\n", ret);

    ret = aic8800dc_rf_init();
    if (ret < 0)
        return ret;

    ret = aic8800dc_mm_get_mac_addr();
    if (ret < 0)
        usb_printk("aic8800dc: mac address read failed (%d)\n", ret);

    usb_printk("aic8800dc: post-boot handshake complete\n");
    return 0;
}
