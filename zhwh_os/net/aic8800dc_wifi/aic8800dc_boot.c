/**
 * @file aic8800dc_boot.c
 * @brief AIC8800DC firmware boot sequence, ported from the upstream
 *        aic8800_fdrv 8800DC path.
 *
 * Mirrors, in order, the calls made by the upstream driver during
 * rwnx_ic_system_init() for PRODUCT_ID_AIC8800DC with the shipped
 * configuration (CONFIG_START_FROM_BOOTROM, CONFIG_ROM_PATCH_EN,
 * CONFIG_VRF_DCDC_MODE, normal mode):
 *
 *   aicwf_usb_config()        -> aic8800dc_usb_config()
 *   system_config_8800dc()    -> aic8800dc_system_config()
 *   rwnx_platform_on():
 *       rwnx_plat_patch_load / aicwf_plat_patch_load_8800dc
 *                             -> aic8800dc_patch_load()
 *       aicwf_patch_config_8800dc
 *                             -> aic8800dc_patch_config()
 *       rwnx_plat_userconfig_load_8800dc
 *                             -> aic8800dc_userconfig_load()
 *   wdt_config() (chip_sub_id < 2)
 *   start_from_bootrom()      -> read 0x150000, start app (DUMMY)
 *
 * Firmware binaries are delivered with the port's own loader
 * (aic8800dc_firmware_load); everything else follows the upstream logic.
 * The large config tables live in aic8800dc_boot_tables.c, generated
 * verbatim from upstream aicwf_compat_8800dc.c by
 * tools/extract_boot_tables.py.
 */
#include <kernel/aic8800dc_wifi.h>
#include <kernel/errno.h>
#include <kernel/hillsonos.h>
#include <usb_log.h>
#include <string.h>

#define AIC8800DC_CFG_BASE 0x10164u /* ROM boot config pointer block */
#define AIC8800DC_PATCH_TBL_U02 "fmacfw_patch_tbl_8800dc_u02.bin"
#define AIC8800DC_USERCONFIG_NAME "aic_userconfig_8800dc.txt"

static int aic8800dc_patch_table_load(void);

extern const uint32_t aic8800dc_ldpc_cfg_ram[];
extern const uint32_t aic8800dc_ldpc_cfg_ram_count;
extern const uint32_t aic8800dc_agc_cfg_ram[];
extern const uint32_t aic8800dc_agc_cfg_ram_count;
extern const uint32_t aic8800dc_txgain_map[];
extern const uint32_t aic8800dc_txgain_map_count;

/* Chip revision, filled by aic8800dc_system_config() (upstream
 * system_config_8800dc): chip_id = mem[0x40500000] >> 16, chip_sub_id =
 * mem[0x00000020], chip_mcu_id from mem[0x40500000] bit 25. */
static uint8_t chip_id;
static uint8_t chip_sub_id;
static uint8_t chip_mcu_id;

/* syscfg_tbl_8800dc */
static const uint32_t aic8800dc_syscfg_tbl[][2] = {
    {0x40500010, 0x00000004},
    {0x40500010, 0x00000006}, /* 160m clk */
};

/* syscfg_tbl_masked_8800dc with CONFIG_VRF_DCDC_MODE enabled, ending in
 * the upstream {0, 0, 0} sentinel. */
static const uint32_t aic8800dc_syscfg_tbl_masked[][3] = {
    {0x7000216C, (0x3 << 2), (0x1 << 2)},                 /* pmic_pmu_init */
    {0x700021BC, (0x3 << 2), (0x1 << 2)},
    {0x70002118, ((0x7 << 4) | (0x1 << 7)), ((0x2 << 4) | (0x1 << 7))},
    {0x70002104, ((0x3F << 0) | (0x1 << 6)), ((0x2 << 0) | (0x1 << 6))},
    {0x7000210C, ((0x3F << 0) | (0x1 << 6)), ((0x2 << 0) | (0x1 << 6))},
    {0x70002170, (0xF << 0), (0x1 << 0)},
    {0x70002190, (0x3F << 0), (24 << 0)},
    {0x700021CC, ((0x7 << 4) | (0x1 << 7)), ((0x0 << 4) | (0x0 << 7))},
    {0x700010A0, (0x1 << 11), (0x1 << 11)},
    {0x70001034, ((0x1 << 20) | (0x7 << 26)), ((0x0 << 20) | (0x2 << 26))},
    {0x70001038, (0x1 << 8), (0x1 << 8)},
    {0x70001094, (0x3 << 2), (0x0 << 2)},
    {0x700021D0, ((0x1 << 5) | (0x1 << 6)), ((0x1 << 5) | (0x1 << 6))},
    {0x70001000, ((0x1 << 0) | (0x1 << 20) | (0x1 << 22)),
                 ((0x1 << 0) | (0x1 << 20) | (0x0 << 22))},
    {0x70001028, (0xf << 2), (0x1 << 2)},
    {0x00000000, 0x00000000, 0x00000000}, /* sentinel */
};

/* syscfg_tbl_masked_8800dc_u01, applied when chip_sub_id == 0. */
static const uint32_t aic8800dc_syscfg_tbl_masked_u01[][3] = {
    {0x70001000, (0x1 << 16), (0x1 << 16)}, /* for low temperature */
    {0x70001028, (0x1 << 6), (0x1 << 6)},
    {0x70001000, (0x1 << 16), (0x0 << 16)},
};

/* patch_tbl_wifisetting, offsets from the wifisetting base the firmware
 * exposes at mem[0x10164]. USB_TX_AGGR entries are not included, matching
 * the shipped driver configuration. */
static const uint32_t aic8800dc_patch_tbl_wifisetting[][2] = {
    {0x0004, 0x00020010}, /* wdt_reboot_type, wdt_period_sec */
    {0x0090, 0x0013FC00}, /* rx_ringbuf_start2 */
    {0x00b0, 0xAD180100},
    {0x0084, 0x00000040},
};

/* jump_tbl (chip_sub_id == 0): {index, value} written to
 * mem[0x10168] + index * 4. */
static const uint32_t aic8800dc_jump_tbl[][2] = {
    {296, 0x180001},
    {137, 0x180011},
    {303, 0x1810f9},
    {168, 0x18186d},
    {308, 0x181bbd},
    {288, 0x1820c1},
};

/* patch_tbl_func (chip_sub_id == 0), absolute addresses. */
static const uint32_t aic8800dc_patch_tbl_func[][2] = {
    {0x00110054, 0x0018186D}, /* same as jump_tbl idx 168 */
    {0x0011005C, 0x0018186D}, /* same as jump_tbl idx 168 */
};

/* wdt_tbl_masked, applied when chip_sub_id < 2 before starting the app. */
static const uint32_t aic8800dc_wdt_tbl_masked[][3] = {
    {0x4010300c, 0x00000001, 0x00000001},
};

/* aicwf_usb_config(): apply the USB tuning registers when the boot ROM
 * reports the pre-configuration signature. */
static void aic8800dc_usb_config(void)
{
    static const uint32_t usbcfg_tbl[][2] = {
        {0x40200028, 0x0021047e},
        {0x40200024, 0x0000011d},
    };
    uint32_t data;
    uint32_t i;

    if (aic8800dc_mem_read(0x40200024u, &data) < 0) {
        usb_printk("aic8800dc: usb config read failed\n");
        return;
    }
    usb_printk("aic8800dc: usb config read 0x%08x\n", data);
    if ((data & 0xffffu) != 0x119u)
        return;
    for (i = 0; i < sizeof(usbcfg_tbl) / sizeof(usbcfg_tbl[0]); i++) {
        if (aic8800dc_mem_write32(usbcfg_tbl[i][0], usbcfg_tbl[i][1]) < 0)
            usb_printk("aic8800dc: usb config %x write fail\n",
                       usbcfg_tbl[i][0]);
    }
}

/* system_config_8800dc(): ROM/version identification and system
 * configuration registers. */
static int aic8800dc_system_config(void)
{
    uint32_t data;
    uint32_t mask, value;
    uint32_t i;
    int ret;

    ret = aic8800dc_mem_read(0x40500000u, &data);
    if (ret < 0) {
        usb_printk("aic8800dc: 0x40500000 rd fail: %d\n", ret);
        return ret;
    }
    chip_id = (uint8_t)(data >> 16);
    if (((data >> 25) & 0x01u) == 0x00u)
        chip_mcu_id = 1;

    if (chip_mcu_id) {
        ret = aic8800dc_mem_read(0x40100020u, &data);
        if (ret < 0) {
            usb_printk("aic8800dc: 0x40100020 rd fail: %d\n", ret);
            return ret;
        }
        ret = aic8800dc_mem_write32(0x40100020u, data | 0x01u);
        if (ret < 0) {
            usb_printk("aic8800dc: 0x40100020 write fail: %d\n", ret);
            return ret;
        }
    }

    ret = aic8800dc_mem_read(0x00000020u, &data);
    if (ret < 0) {
        usb_printk("aic8800dc: [0x00000020] rd fail: %d\n", ret);
        return ret;
    }
    chip_sub_id = (uint8_t)data;

    ret = aic8800dc_mem_read(0x40500010u, &data);
    if (ret == 0)
        usb_printk("aic8800dc: [0x40500010]=%x\n", data);
    else
        usb_printk("aic8800dc: [0x40500010] rd fail: %d\n", ret);
    usb_printk("aic8800dc: chip_id=%x, chip_sub_id=%x, chip_mcu_id=%x\n",
               chip_id, chip_sub_id, chip_mcu_id);

    for (i = 0; i < sizeof(aic8800dc_syscfg_tbl) / sizeof(aic8800dc_syscfg_tbl[0]);
         i++) {
        ret = aic8800dc_mem_write32(aic8800dc_syscfg_tbl[i][0],
                                    aic8800dc_syscfg_tbl[i][1]);
        if (ret < 0) {
            usb_printk("aic8800dc: %x write fail: %d\n",
                       aic8800dc_syscfg_tbl[i][0], ret);
            return ret;
        }
    }

    for (i = 0;
         i < sizeof(aic8800dc_syscfg_tbl_masked) / sizeof(aic8800dc_syscfg_tbl_masked[0]);
         i++) {
        if (aic8800dc_syscfg_tbl_masked[i][0] == 0x00000000u)
            break;
        mask = aic8800dc_syscfg_tbl_masked[i][1];
        value = aic8800dc_syscfg_tbl_masked[i][2];
        if (aic8800dc_syscfg_tbl_masked[i][0] == 0x70001000u &&
            chip_mcu_id == 0) {
            /* Upstream mutates the table entry here; keep it local. */
            mask |= ((0x1 << 8) | (0x1 << 15));
            value |= ((0x1 << 8) | (0x1 << 15));
        }
        ret = aic8800dc_mem_mask_write(aic8800dc_syscfg_tbl_masked[i][0],
                                       mask, value);
        if (ret < 0) {
            usb_printk("aic8800dc: %x mask write fail: %d\n",
                       aic8800dc_syscfg_tbl_masked[i][0], ret);
            return ret;
        }
    }

    if (chip_sub_id == 0) {
        for (i = 0; i < sizeof(aic8800dc_syscfg_tbl_masked_u01) /
                            sizeof(aic8800dc_syscfg_tbl_masked_u01[0]);
             i++) {
            ret = aic8800dc_mem_mask_write(
                aic8800dc_syscfg_tbl_masked_u01[i][0],
                aic8800dc_syscfg_tbl_masked_u01[i][1],
                aic8800dc_syscfg_tbl_masked_u01[i][2]);
            if (ret < 0) {
                usb_printk("aic8800dc: %x mask write fail: %d\n",
                           aic8800dc_syscfg_tbl_masked_u01[i][0], ret);
                return ret;
            }
        }
    }

    return 0;
}

/* aicwf_plat_patch_load_8800dc(), normal mode: upload the FMAC patch
 * selected by the ROM sub-version to ROM_FMAC_PATCH_ADDR. */
static int aic8800dc_patch_load(void)
{
    const char *name;

    if (chip_sub_id == 0)
        name = "fmacfw_patch_8800dc.bin";
    else if (chip_sub_id == 1)
        name = "fmacfw_patch_8800dc_u02.bin";
    else {
        usb_printk("aic8800dc: unsupported chip sub id: %d\n", chip_sub_id);
        return -ENODEV;
    }
    usb_printk("aic8800dc: selected FMAC patch %s\n", name);
    return aic8800dc_upload_firmware(name);
}

/* Upload one config table in 512-byte DBG_MEM_BLOCK_WRITE_REQ chunks,
 * mirroring the upstream upload loops in aicwf_patch_config_8800dc. */
static void aic8800dc_upload_config_table(uint32_t address,
                                          const uint32_t *table,
                                          uint32_t count)
{
    uint32_t size = count * 4u;
    uint32_t i = 0;
    int ret = 0;

    if (size > 512u) {
        for (i = 0; i < (size - 512u); i += 512u) {
            ret = aic8800dc_mem_block_write(address + i, table + i / 4u, 512u);
            if (ret < 0) {
                usb_printk("aic8800dc: upload fail: %x, err:%d\n",
                           address + i, ret);
                break;
            }
        }
    }
    if (!ret && (i < size)) {
        ret = aic8800dc_mem_block_write(address + i, table + i / 4u,
                                        size - i);
        if (ret < 0)
            usb_printk("aic8800dc: upload fail: %x, err:%d\n",
                       address + i, ret);
    }
}

/* aicwf_patch_config_8800dc(), normal mode: apply the wifisetting
 * patches and upload the LDPC/AGC/TX-gain config tables to the addresses
 * the firmware exposes at 0x10164. For chip_sub_id == 0 the jump table
 * and function patches are written; for chip_sub_id != 0 the U02 patch
 * table file is applied instead. */
static void aic8800dc_patch_config(void)
{
    uint32_t wifisetting_cfg_addr = 0;
    uint32_t jump_tbl_addr = 0;
    uint32_t ldpc_cfg_addr = 0;
    uint32_t agc_cfg_addr = 0;
    uint32_t txgain_cfg_addr = 0;
    int wifisetting_ok, jump_ok, ldpc_ok, agc_ok, txgain_ok;
    uint32_t i;
    int ret;

    wifisetting_ok = aic8800dc_mem_read(AIC8800DC_CFG_BASE, &wifisetting_cfg_addr);
    if (chip_sub_id == 0)
        jump_ok = aic8800dc_mem_read(AIC8800DC_CFG_BASE + 4u, &jump_tbl_addr);
    else
        jump_ok = -1;
    ldpc_ok = aic8800dc_mem_read(AIC8800DC_CFG_BASE + 8u, &ldpc_cfg_addr);
    agc_ok = aic8800dc_mem_read(AIC8800DC_CFG_BASE + 0xcu, &agc_cfg_addr);
    txgain_ok = aic8800dc_mem_read(AIC8800DC_CFG_BASE + 0x10u, &txgain_cfg_addr);

    usb_printk("aic8800dc: wifisetting_cfg_addr=%x, ldpc_cfg_addr=%x, "
               "agc_cfg_addr=%x, txgain_cfg_addr=%x\n",
               wifisetting_cfg_addr, ldpc_cfg_addr, agc_cfg_addr,
               txgain_cfg_addr);

    if (wifisetting_ok == 0) {
        for (i = 0; i < sizeof(aic8800dc_patch_tbl_wifisetting) /
                            sizeof(aic8800dc_patch_tbl_wifisetting[0]);
             i++) {
            ret = aic8800dc_mem_write32(
                wifisetting_cfg_addr + aic8800dc_patch_tbl_wifisetting[i][0],
                aic8800dc_patch_tbl_wifisetting[i][1]);
            if (ret < 0)
                usb_printk("aic8800dc: wifisetting %x write fail\n",
                           aic8800dc_patch_tbl_wifisetting[i][0]);
        }
    }

    if (ldpc_ok == 0)
        aic8800dc_upload_config_table(ldpc_cfg_addr, aic8800dc_ldpc_cfg_ram,
                                      aic8800dc_ldpc_cfg_ram_count);
    if (agc_ok == 0)
        aic8800dc_upload_config_table(agc_cfg_addr, aic8800dc_agc_cfg_ram,
                                      aic8800dc_agc_cfg_ram_count);
    if (txgain_ok == 0) {
        ret = aic8800dc_mem_block_write(txgain_cfg_addr, aic8800dc_txgain_map,
                                        aic8800dc_txgain_map_count * 4u);
        if (ret < 0)
            usb_printk("aic8800dc: txgain upload fail: %x, err:%d\n",
                       txgain_cfg_addr, ret);
    }

    if (chip_sub_id == 0) {
        if (jump_ok == 0) {
            for (i = 0; i < sizeof(aic8800dc_jump_tbl) /
                                sizeof(aic8800dc_jump_tbl[0]);
                 i++) {
                ret = aic8800dc_mem_write32(
                    aic8800dc_jump_tbl[i][0] * 4u + jump_tbl_addr,
                    aic8800dc_jump_tbl[i][1]);
                if (ret < 0)
                    usb_printk("aic8800dc: jump_tbl %x write fail\n",
                               aic8800dc_jump_tbl[i][0] * 4u + jump_tbl_addr);
            }
        }
        for (i = 0; i < sizeof(aic8800dc_patch_tbl_func) /
                            sizeof(aic8800dc_patch_tbl_func[0]);
             i++) {
            ret = aic8800dc_mem_write32(aic8800dc_patch_tbl_func[i][0],
                                        aic8800dc_patch_tbl_func[i][1]);
            if (ret < 0)
                usb_printk("aic8800dc: patch_tbl_func %x write fail\n",
                           aic8800dc_patch_tbl_func[i][0]);
        }
    } else {
        ret = aic8800dc_patch_table_load();
        if (ret < 0)
            usb_printk("aic8800dc: patch_tbl upload fail: err:%d\n", ret);
    }
}

/* wdt_config() from the upstream CONFIG_START_FROM_BOOTROM path. */
static int aic8800dc_wdt_config(void)
{
    int ret;

    ret = aic8800dc_mem_mask_write(aic8800dc_wdt_tbl_masked[0][0],
                                   aic8800dc_wdt_tbl_masked[0][1],
                                   aic8800dc_wdt_tbl_masked[0][2]);
    if (ret < 0)
        usb_printk("aic8800dc: wdt config %x write fail: %d\n",
                   aic8800dc_wdt_tbl_masked[0][0], ret);
    return ret;
}

/* aicwf_patch_table_load(): the U02 patch table file carries its
 * destination address in the first word, followed by a 124-byte
 * description and address/value pairs. */
static int aic8800dc_patch_table_load(void)
{
    uint32_t *table;
    void *data;
    uint32_t size, base;
    uint32_t i;
    int ret = 0;

    if (aic8800dc_firmware_load(AIC8800DC_PATCH_TBL_U02, &data, &size) < 0) {
        usb_printk("aic8800dc: patch table file load failed\n");
        return -EIO;
    }
    if (size < 128u) {
        aic8800dc_firmware_release(data);
        return -EINVAL;
    }
    table = (uint32_t *)data;
    base = table[0];
    usb_printk("aic8800dc: patch table %s size=%u base=0x%08x\n",
               AIC8800DC_PATCH_TBL_U02, size, base);

    /* 124-byte description plus the base word itself. */
    ret = aic8800dc_mem_block_write(base, table, 128u);
    if (ret < 0)
        goto out;

    for (i = 128u / 4u; i + 1u < size / 4u; i += 2u) {
        usb_printk("aic8800dc: patch_tbl: %x %x\n", table[i], table[i + 1u]);
        ret = aic8800dc_mem_write32(table[i], table[i + 1u]);
        if (ret < 0) {
            usb_printk("aic8800dc: patch_tbl %x write fail: %d\n",
                       table[i], ret);
            goto out;
        }
    }

out:
    aic8800dc_firmware_release(data);
    if (ret == 0)
        usb_printk("aic8800dc: patch table %s complete\n",
                   AIC8800DC_PATCH_TBL_U02);
    return ret;
}

/* Parsed aic_userconfig_8800dc.txt; consumed by the RF init IPC phase
 * later. Field names mirror the upstream userconfig_info_t. */
static struct aic8800dc_userconfig aic8800dc_userconfig;

static int aic8800dc_atoi(char *value)
{
    int result = 0;
    int flag = 1;

    if (value[0] == '-') {
        flag = -1;
        value++;
    }
    while (*value) {
        result = result * 10;
        if (*value >= '0' && *value <= '9')
            result += *value - '0';
        else {
            result = 0;
            break;
        }
        value++;
    }
    return result * flag;
}

static void aic8800dc_nvram_set_value(char *command, char *value)
{
    struct aic8800dc_userconfig *uc = &aic8800dc_userconfig;
    struct {
        const char *name;
        uint8_t *target;
    } fields[] = {
        {"enable", &uc->txpwr_lvl_v2.enable},
        {"lvl_11b_11ag_1m_2g4", &uc->txpwr_lvl_v2.pwrlvl_11b_11ag_2g4[0]},
        {"lvl_11b_11ag_2m_2g4", &uc->txpwr_lvl_v2.pwrlvl_11b_11ag_2g4[1]},
        {"lvl_11b_11ag_5m5_2g4", &uc->txpwr_lvl_v2.pwrlvl_11b_11ag_2g4[2]},
        {"lvl_11b_11ag_11m_2g4", &uc->txpwr_lvl_v2.pwrlvl_11b_11ag_2g4[3]},
        {"lvl_11b_11ag_6m_2g4", &uc->txpwr_lvl_v2.pwrlvl_11b_11ag_2g4[4]},
        {"lvl_11b_11ag_9m_2g4", &uc->txpwr_lvl_v2.pwrlvl_11b_11ag_2g4[5]},
        {"lvl_11b_11ag_12m_2g4", &uc->txpwr_lvl_v2.pwrlvl_11b_11ag_2g4[6]},
        {"lvl_11b_11ag_18m_2g4", &uc->txpwr_lvl_v2.pwrlvl_11b_11ag_2g4[7]},
        {"lvl_11b_11ag_24m_2g4", &uc->txpwr_lvl_v2.pwrlvl_11b_11ag_2g4[8]},
        {"lvl_11b_11ag_36m_2g4", &uc->txpwr_lvl_v2.pwrlvl_11b_11ag_2g4[9]},
        {"lvl_11b_11ag_48m_2g4", &uc->txpwr_lvl_v2.pwrlvl_11b_11ag_2g4[10]},
        {"lvl_11b_11ag_54m_2g4", &uc->txpwr_lvl_v2.pwrlvl_11b_11ag_2g4[11]},
        {"lvl_11n_11ac_mcs0_2g4", &uc->txpwr_lvl_v2.pwrlvl_11n_11ac_2g4[0]},
        {"lvl_11n_11ac_mcs1_2g4", &uc->txpwr_lvl_v2.pwrlvl_11n_11ac_2g4[1]},
        {"lvl_11n_11ac_mcs2_2g4", &uc->txpwr_lvl_v2.pwrlvl_11n_11ac_2g4[2]},
        {"lvl_11n_11ac_mcs3_2g4", &uc->txpwr_lvl_v2.pwrlvl_11n_11ac_2g4[3]},
        {"lvl_11n_11ac_mcs4_2g4", &uc->txpwr_lvl_v2.pwrlvl_11n_11ac_2g4[4]},
        {"lvl_11n_11ac_mcs5_2g4", &uc->txpwr_lvl_v2.pwrlvl_11n_11ac_2g4[5]},
        {"lvl_11n_11ac_mcs6_2g4", &uc->txpwr_lvl_v2.pwrlvl_11n_11ac_2g4[6]},
        {"lvl_11n_11ac_mcs7_2g4", &uc->txpwr_lvl_v2.pwrlvl_11n_11ac_2g4[7]},
        {"lvl_11n_11ac_mcs8_2g4", &uc->txpwr_lvl_v2.pwrlvl_11n_11ac_2g4[8]},
        {"lvl_11n_11ac_mcs9_2g4", &uc->txpwr_lvl_v2.pwrlvl_11n_11ac_2g4[9]},
        {"lvl_11ax_mcs0_2g4", &uc->txpwr_lvl_v2.pwrlvl_11ax_2g4[0]},
        {"lvl_11ax_mcs1_2g4", &uc->txpwr_lvl_v2.pwrlvl_11ax_2g4[1]},
        {"lvl_11ax_mcs2_2g4", &uc->txpwr_lvl_v2.pwrlvl_11ax_2g4[2]},
        {"lvl_11ax_mcs3_2g4", &uc->txpwr_lvl_v2.pwrlvl_11ax_2g4[3]},
        {"lvl_11ax_mcs4_2g4", &uc->txpwr_lvl_v2.pwrlvl_11ax_2g4[4]},
        {"lvl_11ax_mcs5_2g4", &uc->txpwr_lvl_v2.pwrlvl_11ax_2g4[5]},
        {"lvl_11ax_mcs6_2g4", &uc->txpwr_lvl_v2.pwrlvl_11ax_2g4[6]},
        {"lvl_11ax_mcs7_2g4", &uc->txpwr_lvl_v2.pwrlvl_11ax_2g4[7]},
        {"lvl_11ax_mcs8_2g4", &uc->txpwr_lvl_v2.pwrlvl_11ax_2g4[8]},
        {"lvl_11ax_mcs9_2g4", &uc->txpwr_lvl_v2.pwrlvl_11ax_2g4[9]},
        {"lvl_11ax_mcs10_2g4", &uc->txpwr_lvl_v2.pwrlvl_11ax_2g4[10]},
        {"lvl_11ax_mcs11_2g4", &uc->txpwr_lvl_v2.pwrlvl_11ax_2g4[11]},
        {"loss_enable", &uc->txpwr_loss.loss_enable},
        {"loss_value", &uc->txpwr_loss.loss_value},
        {"ofst_enable", &uc->txpwr_ofst.enable},
        {"ofst_chan_1_4", &uc->txpwr_ofst.chan_1_4},
        {"ofst_chan_5_9", &uc->txpwr_ofst.chan_5_9},
        {"ofst_chan_10_13", &uc->txpwr_ofst.chan_10_13},
        {"ofst_chan_36_64", &uc->txpwr_ofst.chan_36_64},
        {"ofst_chan_100_120", &uc->txpwr_ofst.chan_100_120},
        {"ofst_chan_122_140", &uc->txpwr_ofst.chan_122_140},
        {"ofst_chan_142_165", &uc->txpwr_ofst.chan_142_165},
        {"xtal_enable", &uc->xtal_cap.enable},
        {"xtal_cap", &uc->xtal_cap.xtal_cap},
        {"xtal_cap_fine", &uc->xtal_cap.xtal_cap_fine},
    };
    uint32_t i;
    int found = 0;

    for (i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
        if (!strcmp(command, fields[i].name)) {
            *fields[i].target = (uint8_t)aic8800dc_atoi(value);
            found = 1;
        }
    }
    if (!found)
        usb_printk("aic8800dc: invalid userconfig cmd: %s\n", command);
}

/* userconfig_parsing() from the upstream common/userconfig.c. */
static void aic8800dc_userconfig_parsing(char *buffer, int size,
                                         void (*set_value)(char *, char *))
{
    enum { INIT, CMD, PRINT, GET_VALUE } parse_state = INIT;
    char command[30];
    char value[100];
    int char_counter = 0;
    int i;

    memset(command, 0, sizeof(command));
    memset(value, 0, sizeof(value));

    for (i = 0; i < size; i++) {
        if (buffer[i] == 0x0a || buffer[i] == 0x0d) {
            if (command[0] != 0 && value[0] != 0) {
                if (parse_state == PRINT) {
                    usb_printk("aic8800dc: userconfig %s\n", value);
                } else if (parse_state == GET_VALUE) {
                    set_value(command, value);
                }
            }
            memset(command, 0, sizeof(command));
            memset(value, 0, sizeof(value));
            char_counter = 0;
            parse_state = INIT;
            continue;
        }

        if (parse_state == INIT) {
            if (buffer[i] == '#') {
                parse_state = PRINT;
                continue;
            } else if (buffer[i] == 0x0a || buffer[i] == 0x0d) {
                parse_state = INIT;
                continue;
            } else {
                parse_state = CMD;
            }
        }

        if (parse_state == PRINT) {
            command[0] = 0x01;
            value[char_counter] = buffer[i];
            char_counter++;
        } else if (parse_state == CMD) {
            if (command[0] != 0 && buffer[i] == '=') {
                parse_state = GET_VALUE;
                char_counter = 0;
                continue;
            }
            command[char_counter] = buffer[i];
            char_counter++;
        } else if (parse_state == GET_VALUE) {
            value[char_counter] = buffer[i];
            char_counter++;
        }
    }
}

/* rwnx_plat_userconfig_load_8800dc(): load and parse the userconfig.
 * The parsed values stay on the host side; upstream sends them to the
 * firmware through IPC during RF init, which is not ported yet. */
int aic8800dc_userconfig_load(void)
{
    void *data;
    uint32_t size;

    if (aic8800dc_firmware_load(AIC8800DC_USERCONFIG_NAME, &data, &size) < 0) {
        usb_printk("aic8800dc: userconfig file load failed\n");
        return -EIO;
    }
    aic8800dc_userconfig_parsing((char *)data, (int)size,
                                 aic8800dc_nvram_set_value);
    aic8800dc_firmware_release(data);
    usb_printk("aic8800dc: userconfig txpwr_lvl_v2 enable=%u, "
               "loss=%u/%u, ofst enable=%u, xtal=%u/%u/%u\n",
               aic8800dc_userconfig.txpwr_lvl_v2.enable,
               aic8800dc_userconfig.txpwr_loss.loss_enable,
               aic8800dc_userconfig.txpwr_loss.loss_value,
               aic8800dc_userconfig.txpwr_ofst.enable,
               aic8800dc_userconfig.xtal_cap.enable,
               aic8800dc_userconfig.xtal_cap.xtal_cap,
               aic8800dc_userconfig.xtal_cap.xtal_cap_fine);
    return 0;
}

/* start_from_bootrom(): verify the LMAC firmware image is readable and
 * start it. Normal mode boots the ROM firmware with HOST_START_APP_DUMMY;
 * the RF test firmware (lmacfw_rf_8800dc.bin) is only uploaded and
 * started with HOST_START_APP_AUTO in test mode, which is not ported. */
static int aic8800dc_start_from_bootrom(void)
{
    uint32_t data;
    int ret;

    ret = aic8800dc_mem_read(AIC8800DC_RAM_LMAC_FW_ADDR, &data);
    if (ret < 0) {
        usb_printk("aic8800dc: fw mem read failed: %d\n", ret);
        return ret;
    }
    usb_printk("aic8800dc: fw mem [0x%08x] = 0x%08x\n",
               AIC8800DC_RAM_LMAC_FW_ADDR, data);
    usb_printk("aic8800dc: starting app at 0x%08x (DUMMY)\n",
               AIC8800DC_RAM_LMAC_FW_ADDR);
    return aic8800dc_start_firmware(AIC8800DC_RAM_LMAC_FW_ADDR,
                                    AIC8800DC_HOST_START_APP_DUMMY);
}

/* rwnx_ic_system_init() for PRODUCT_ID_AIC8800DC, in upstream call
 * order. USB config and the patch/userconfig stages are non-fatal in the
 * upstream driver (errors are logged); the revision reads, patch upload,
 * WDT and app start are fatal. */
extern void xhci_beep(int count, int on_ms, int off_ms);
extern void xhci_fb_set_color(uint32_t color);

/* Boot-progress colours for the on-screen marker block. The default
 * colour is RED: it stays red until the probe runs, so a permanent red
 * block means the kernel hangs before the deferred Wi-Fi probe. */
#define AIC8800DC_MARK_RED     0x00FF2020u /* default: probe not started */
#define AIC8800DC_MARK_ORANGE  0x00FF9020u /* probe running (early boot) */
#define AIC8800DC_MARK_GREEN   0x0020FF20u /* system config done */
#define AIC8800DC_MARK_BLUE    0x002020FFu /* FMAC patch uploaded */
#define AIC8800DC_MARK_CYAN    0x0020FFFFu /* patch config done */
#define AIC8800DC_MARK_YELLOW  0x00FFFF20u /* app started */
#define AIC8800DC_MARK_WHITE   0x00F0F0F0u /* handshake done */
#define AIC8800DC_MARK_MAGENTA 0x00FF20FFu /* handshake failed */

int aic8800dc_boot_sequence(void)
{
    int ret;

    usb_printk("aic8800dc: boot sequence start\n");
    xhci_fb_set_color(AIC8800DC_MARK_ORANGE);
    xhci_beep(1, 80, 0);

    /* The chip re-enumerated as 88dc moments ago and its ROM firmware
     * needs time before it answers debug requests; the first bulk
     * request would otherwise NAK forever. */
    tick_delay(2000000);

    aic8800dc_usb_config();

    ret = aic8800dc_system_config();
    if (ret < 0)
        return ret;
    xhci_fb_set_color(AIC8800DC_MARK_GREEN);

    ret = aic8800dc_patch_load();
    if (ret < 0)
        return ret;
    xhci_fb_set_color(AIC8800DC_MARK_BLUE);

    aic8800dc_patch_config();
    aic8800dc_userconfig_load();
    xhci_fb_set_color(AIC8800DC_MARK_CYAN);

    /* NOTE: do NOT upload lmacfw_rf_8800dc.bin here. The 0x150000 region
     * is the ROM debug task's own RAM; overwriting it corrupts the chip's
     * USB state and freezes the whole xHCI controller (mouse included).
     * The upstream driver uploads this image only in RF test mode, after
     * the firmware has fully taken over USB. Normal mode boots the ROM
     * firmware. */

    if (chip_sub_id < 2u) {
        ret = aic8800dc_wdt_config();
        if (ret < 0)
            return ret;
    }

    ret = aic8800dc_start_from_bootrom();
    if (ret < 0)
        return ret;
    xhci_fb_set_color(AIC8800DC_MARK_YELLOW);
    xhci_beep(3, 80, 100);

    /* The firmware is running; finish the post-boot init over the MM
     * task (rwnx_cfg80211_init equivalent). Failures are reported here
     * but do not undo the successful boot. */
    ret = aic8800dc_post_boot_handshake();
    if (ret < 0) {
        usb_printk("aic8800dc: post-boot handshake failed (%d)\n", ret);
        xhci_fb_set_color(AIC8800DC_MARK_MAGENTA);
        xhci_beep(1, 500, 0);
    } else {
        xhci_fb_set_color(AIC8800DC_MARK_WHITE);
    }
    return 0;
}

int aic8800dc_chip_ids(uint8_t *id, uint8_t *sub_id, uint8_t *mcu_id)
{
    if (!id || !sub_id || !mcu_id)
        return -EINVAL;
    *id = chip_id;
    *sub_id = chip_sub_id;
    *mcu_id = chip_mcu_id;
    return 0;
}

const struct aic8800dc_userconfig *aic8800dc_userconfig_get(void)
{
    return &aic8800dc_userconfig;
}
