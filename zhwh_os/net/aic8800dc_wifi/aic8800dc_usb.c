#include <kernel/aic8800dc_wifi.h>
#include <kernel/errno.h>
#include <kernel/hillsonos.h>
#include <kernel/usb.h>
#include <kernel/usb_xhci.h>
#include <usb_log.h>
#include <string.h>

static struct usb_dev_t *aic8800dc_usb;
static struct usb_interface_t *aic8800dc_iface;
static enum aic8800dc_state aic8800dc_state = AIC8800DC_ABSENT;
static int aic8800dc_boot_complete;
static struct usb_transfer_t aic8800dc_data_rx_transfer;
static int aic8800dc_data_rx_armed;
static struct usb_transfer_t aic8800dc_data_tx_transfer;
static int aic8800dc_data_tx_armed;

static const struct aic8800dc_firmware_part aic8800dc_fw_parts[] = {
    { "fmacfw_patch_8800dc.bin",          AIC8800DC_ROM_FMAC_PATCH_ADDR },
    { "fmacfw_patch_8800dc_u02.bin",      AIC8800DC_ROM_FMAC_PATCH_ADDR },
    { "fmacfw_patch_8800dc_ipc.bin",      AIC8800DC_ROM_FMAC_PATCH_ADDR },
    { "fmacfw_patch_8800dc_ipc_u02.bin",  AIC8800DC_ROM_FMAC_PATCH_ADDR },
    /* Patch tables carry their destination address in the first word. */
    { "fmacfw_patch_tbl_8800dc_u02.bin",  0 },
    { "fmacfw_patch_tbl_8800dc_ipc_u02.bin", 0 },
    { "fmacfw_rf_patch_8800dc.bin",       AIC8800DC_ROM_FMAC_PATCH_ADDR },
    { "lmacfw_rf_8800dc.bin",             AIC8800DC_RAM_LMAC_FW_ADDR },
    { "aic_userconfig_8800dc.txt",        0 },
};

/* USB frame type constants live in <kernel/aic8800dc_wifi.h>.  Host->FW
 * config frames carry a 4-byte dummy word between the USB header and the
 * lmac_msg header (see upstream aicwf_set_cmd_tx); RX frames have none. */
#define AIC8800DC_USB_HDR_TX_SIZE 8u
#define AIC8800DC_TASK_DBG 1u
#define AIC8800DC_DRV_TASK_ID 100u
#define AIC8800DC_DBG_MEM_READ_REQ (AIC8800DC_TASK_DBG * 1024u)
#define AIC8800DC_DBG_MEM_WRITE_REQ (AIC8800DC_TASK_DBG * 1024u + 2u)
#define AIC8800DC_DBG_MEM_BLOCK_WRITE_REQ (AIC8800DC_TASK_DBG * 1024u + 11u)
#define AIC8800DC_DBG_MEM_MASK_WRITE_REQ (AIC8800DC_TASK_DBG * 1024u + 17u)
#define AIC8800DC_DBG_START_APP_REQ (AIC8800DC_TASK_DBG * 1024u + 13u)

struct aic8800dc_lmac_msg {
    uint16_t id;
    uint16_t dest_id;
    uint16_t src_id;
    uint16_t param_len;
    uint8_t param[520];
} __attribute__((packed));

int aic8800dc_build_mem_write_frame(uint32_t address, const void *data,
                                    uint32_t length, void *frame,
                                    uint32_t frame_capacity, uint32_t *frame_size)
{
    uint8_t *out = (uint8_t *)frame;
    struct aic8800dc_lmac_msg *msg;
    uint32_t payload_size;
    uint32_t padded_size;

    if (!data || !frame || !frame_size || !length || length > 512u)
        return -EINVAL;
    /* dummy(4) + lmac_msg header(8) + param(8 + length) */
    payload_size = 12u + 8u + length;
    padded_size = (payload_size + 3u) & ~3u;
    if (frame_capacity < 4u + padded_size)
        return -EINVAL;
    memset(out, 0, 4u + padded_size);
    out[0] = (uint8_t)(payload_size & 0xffu);
    out[1] = (uint8_t)((payload_size >> 8) & 0x0fu);
    out[2] = AIC8800DC_USB_TYPE_CFG_TX;
    msg = (struct aic8800dc_lmac_msg *)(out + AIC8800DC_USB_HDR_TX_SIZE);
    msg->id = AIC8800DC_DBG_MEM_BLOCK_WRITE_REQ;
    msg->dest_id = AIC8800DC_TASK_DBG;
    msg->src_id = AIC8800DC_DRV_TASK_ID;
    msg->param_len = (uint16_t)(8u + length);
    memcpy(msg->param, &address, sizeof(address));
    memcpy(msg->param + 4u, &length, sizeof(length));
    memcpy(msg->param + 8u, data, length);
    *frame_size = 4u + padded_size;
    return 0;
}

int aic8800dc_build_start_app_frame(uint32_t boot_address, uint32_t boot_type,
                                    void *frame, uint32_t frame_capacity,
                                    uint32_t *frame_size)
{
    uint8_t *out = (uint8_t *)frame;
    struct aic8800dc_lmac_msg *msg;

    if (!frame || !frame_size || frame_capacity < 24u)
        return -EINVAL;
    memset(out, 0, 24u);
    out[0] = 20u;
    out[2] = AIC8800DC_USB_TYPE_CFG_TX;
    msg = (struct aic8800dc_lmac_msg *)(out + AIC8800DC_USB_HDR_TX_SIZE);
    msg->id = AIC8800DC_DBG_START_APP_REQ;
    msg->dest_id = AIC8800DC_TASK_DBG;
    msg->src_id = AIC8800DC_DRV_TASK_ID;
    msg->param_len = 8u;
    memcpy(msg->param, &boot_address, sizeof(boot_address));
    memcpy(msg->param + 4u, &boot_type, sizeof(boot_type));
    *frame_size = 24u;
    return 0;
}

int aic8800dc_build_mem_write32_frame(uint32_t address, uint32_t value,
                                      void *frame, uint32_t frame_capacity,
                                      uint32_t *frame_size)
{
    uint8_t *out = (uint8_t *)frame;
    struct aic8800dc_lmac_msg *msg;

    if (!out || !frame_size || frame_capacity < 24u)
        return -EINVAL;
    memset(out, 0, 24u);
    out[0] = 20u;
    out[2] = AIC8800DC_USB_TYPE_CFG_TX;
    msg = (struct aic8800dc_lmac_msg *)(out + AIC8800DC_USB_HDR_TX_SIZE);
    msg->id = AIC8800DC_DBG_MEM_WRITE_REQ;
    msg->dest_id = AIC8800DC_TASK_DBG;
    msg->src_id = AIC8800DC_DRV_TASK_ID;
    msg->param_len = 8u;
    memcpy(msg->param, &address, sizeof(address));
    memcpy(msg->param + 4u, &value, sizeof(value));
    *frame_size = 24u;
    return 0;
}

int aic8800dc_build_mem_mask_write_frame(uint32_t address, uint32_t mask,
                                         uint32_t value, void *frame,
                                         uint32_t frame_capacity,
                                         uint32_t *frame_size)
{
    uint8_t *out = (uint8_t *)frame;
    struct aic8800dc_lmac_msg *msg;

    if (!out || !frame_size || frame_capacity < 28u)
        return -EINVAL;
    memset(out, 0, 28u);
    out[0] = 24u;
    out[2] = AIC8800DC_USB_TYPE_CFG_TX;
    msg = (struct aic8800dc_lmac_msg *)(out + AIC8800DC_USB_HDR_TX_SIZE);
    msg->id = AIC8800DC_DBG_MEM_MASK_WRITE_REQ;
    msg->dest_id = AIC8800DC_TASK_DBG;
    msg->src_id = AIC8800DC_DRV_TASK_ID;
    msg->param_len = 12u;
    memcpy(msg->param, &address, sizeof(address));
    memcpy(msg->param + 4u, &mask, sizeof(mask));
    memcpy(msg->param + 8u, &value, sizeof(value));
    *frame_size = 28u;
    return 0;
}

static int aic8800dc_build_mem_read_frame(uint32_t address, void *frame,
                                          uint32_t frame_capacity,
                                          uint32_t *frame_size)
{
    uint8_t *out = (uint8_t *)frame;
    struct aic8800dc_lmac_msg *msg;

    if (!out || !frame_size || frame_capacity < 20u)
        return -EINVAL;
    memset(out, 0, 20u);
    out[0] = 16u;
    out[2] = AIC8800DC_USB_TYPE_CFG_TX;
    msg = (struct aic8800dc_lmac_msg *)(out + AIC8800DC_USB_HDR_TX_SIZE);
    msg->id = AIC8800DC_DBG_MEM_READ_REQ;
    msg->dest_id = AIC8800DC_TASK_DBG;
    msg->src_id = AIC8800DC_DRV_TASK_ID;
    msg->param_len = 4u;
    memcpy(msg->param, &address, sizeof(address));
    *frame_size = 20u;
    return 0;
}

int aic8800dc_parse_config_frame(const void *frame, uint32_t frame_size,
                                 uint8_t expected_type, const void **payload,
                                 uint32_t *payload_size)
{
    const uint8_t *in = (const uint8_t *)frame;
    uint32_t length;

    if (!in || !payload || !payload_size || frame_size < 4u)
        return -EINVAL;
    if (expected_type != AIC8800DC_USB_TYPE_CFG_CFM &&
        expected_type != AIC8800DC_USB_TYPE_CFG_DATA_CFM)
        return -EINVAL;
    length = (uint32_t)in[0] | ((uint32_t)(in[1] & 0x0fu) << 8);
    if ((in[2] & 0x7fu) != expected_type || length > frame_size - 4u)
        return -EINVAL;
    *payload = in + 4u;
    *payload_size = length;
    return 0;
}

int aic8800dc_usb_send_config_frame(const void *frame, uint32_t frame_size)
{
    const uint8_t *in = (const uint8_t *)frame;
    uint32_t payload_size;

    if (!in || frame_size < 4u ||
        (in[2] != AIC8800DC_USB_TYPE_CFG &&
         in[2] != AIC8800DC_USB_TYPE_CFG_TX))
        return -EINVAL;
    payload_size = (uint32_t)in[0] |
                   ((uint32_t)(in[1] & 0x0fu) << 8);
    /* Normal LMAC messages use their exact wire length. The existing
     * debug block-write builder may append up to three alignment bytes;
     * accept either representation, but reject truncated/oversized frames. */
    if (!payload_size || payload_size > frame_size - 4u ||
        (frame_size != 4u + payload_size &&
         frame_size != 4u + ((payload_size + 3u) & ~3u)))
        return -EINVAL;
    {
        int ret = aic8800dc_usb_bulk_write(frame, frame_size);
        return ret == (int)frame_size ? 0 : -EIO;
    }
}

int aic8800dc_parse_debug_confirmation(const void *frame, uint32_t frame_size,
                                       uint16_t expected_id, uint32_t *status)
{
    const uint8_t *payload;
    const void *parsed;
    uint32_t payload_size;

    if (!status || !expected_id)
        return -EINVAL;
    if (aic8800dc_parse_config_frame(frame, frame_size,
                                     AIC8800DC_USB_TYPE_CFG_CFM,
                                     &parsed, &payload_size) < 0 &&
        aic8800dc_parse_config_frame(frame, frame_size,
                                     AIC8800DC_USB_TYPE_CFG_DATA_CFM,
                                     &parsed, &payload_size) < 0)
        return -EINVAL;
    if (payload_size < 12u)
        return -EINVAL;
    payload = (const uint8_t *)parsed;
    if (payload[0] != (uint8_t)(expected_id & 0xffu) ||
        payload[1] != (uint8_t)(expected_id >> 8))
        return -EINVAL;
    if (((uint32_t)payload[6] | ((uint32_t)payload[7] << 8)) < 4u ||
        ((uint32_t)payload[6] | ((uint32_t)payload[7] << 8)) > payload_size - 12u)
        return -EINVAL;
    /* Skip the 4-byte e2a pattern word (struct ipc_e2a_msg). */
    memcpy(status, payload + 12u, sizeof(*status));
    return 0;
}

int aic8800dc_build_msg_frame(uint16_t id, uint16_t dest_id, uint16_t src_id,
                              const void *param, uint32_t param_len,
                              void *frame, uint32_t frame_capacity,
                              uint32_t *frame_size)
{
    uint8_t *out = (uint8_t *)frame;
    struct aic8800dc_lmac_msg *msg;
    uint32_t payload_size;

    if (!frame || !frame_size || param_len > 512u || (param_len && !param))
        return -EINVAL;
    /* dummy(4) + lmac_msg header(8) + param */
    payload_size = 12u + param_len;
    /* Upstream aicwf_set_cmd_tx sends len + 8 exactly, including the
     * USB header and dummy word. Extra alignment bytes are not part of
     * the command: ADD_IF and ME_CHAN_CONFIG have 2-byte-aligned params. */
    if (frame_capacity < 4u + payload_size)
        return -EINVAL;
    memset(out, 0, 4u + payload_size);
    out[0] = (uint8_t)(payload_size & 0xffu);
    out[1] = (uint8_t)((payload_size >> 8) & 0x0fu);
    out[2] = AIC8800DC_USB_TYPE_CFG_TX;
    msg = (struct aic8800dc_lmac_msg *)(out + AIC8800DC_USB_HDR_TX_SIZE);
    msg->id = id;
    msg->dest_id = dest_id;
    msg->src_id = src_id;
    msg->param_len = (uint16_t)param_len;
    if (param_len)
        memcpy(msg->param, param, param_len);
    *frame_size = 4u + payload_size;
    return 0;
}

/* Preserve connection indications arriving before their command CFM. */
static uint8_t connection_events[4][1024];
static uint16_t connection_event_sizes[4];
static uint32_t connection_event_head, connection_event_count;

void aic8800dc_usb_events_clear(void)
{
    connection_event_head = connection_event_count = 0;
}

int aic8800dc_usb_event_read(void *buffer, uint32_t length)
{
    uint32_t size;
    if (!connection_event_count)
        return aic8800dc_usb_bulk_read(buffer, length);
    size = connection_event_sizes[connection_event_head];
    if (size > length) return -EINVAL;
    memcpy(buffer, connection_events[connection_event_head], size);
    connection_event_head = (connection_event_head + 1u) % 4u;
    connection_event_count--;
    return (int)size;
}

int aic8800dc_send_msg_request(const void *frame, uint32_t frame_size,
                               uint16_t confirmation_id,
                               void *confirmation,
                               uint32_t confirmation_capacity,
                               uint32_t *confirmation_size)
{
    uint8_t response[1024];
    const void *payload;
    uint32_t payload_size;
    uint16_t response_capacity;
    uint32_t unrelated = 0;
    int ret;

    ret = aic8800dc_usb_send_config_frame(frame, frame_size);
    if (ret < 0) {
        usb_printk("aic8800dc: bulk OUT request id=0x%04x failed (%d)\n",
                   confirmation_id - 1u, ret);
        return ret;
    }
    response_capacity = aic8800dc_iface->endpoint_in->mps;
    if (!response_capacity || response_capacity > sizeof(response))
        return -EINVAL;
read_confirmation:
    ret = aic8800dc_usb_bulk_read(response, response_capacity);
    if (ret < 0) {
        usb_printk("aic8800dc: bulk IN confirmation id=0x%04x failed (%d)\n",
                   confirmation_id, ret);
        return ret;
    }
    if (aic8800dc_parse_config_frame(response, (uint32_t)ret,
                                     AIC8800DC_USB_TYPE_CFG_CFM,
                                     &payload, &payload_size) < 0 &&
        aic8800dc_parse_config_frame(response, (uint32_t)ret,
                                     AIC8800DC_USB_TYPE_CFG_DATA_CFM,
                                     &payload, &payload_size) < 0)
    {
        usb_printk("aic8800dc: invalid confirmation frame id=0x%04x len=%d\n",
                   confirmation_id, ret);
        return -EIO;
    }
    if (payload_size < 12u)
        return -EIO;
    if (((const uint8_t *)payload)[0] != (uint8_t)confirmation_id ||
        ((const uint8_t *)payload)[1] != (uint8_t)(confirmation_id >> 8))
    {
        const uint8_t *msg = payload;
        uint16_t id = (uint16_t)(msg[0] | (msg[1] << 8));
        if (id == 0x1802u || id == 0x1805u) {
            uint32_t slot;
            if (connection_event_count == 4u) {
                usb_printk("aic8800dc: connection event queue full\n");
                return -EIO;
            }
            slot = (connection_event_head + connection_event_count) % 4u;
            memcpy(connection_events[slot], response, (uint32_t)ret);
            connection_event_sizes[slot] = (uint16_t)ret;
            connection_event_count++;
        }
        usb_printk("aic8800dc: waiting cfm=0x%04x skipped event=0x%04x\n",
                   confirmation_id, (uint32_t)msg[0] | ((uint32_t)msg[1] << 8));
        /* Channel notifications can precede KEY_ADD/control-port CFMs.
         * Keep waiting for this command, without transmitting it twice. */
        if (++unrelated < 16u)
            goto read_confirmation;
        return -EIO;
    }
    {
        const uint8_t *msg = (const uint8_t *)payload;
        uint32_t param_size = (uint32_t)msg[6] | ((uint32_t)msg[7] << 8);
        /* e2a messages carry a 4-byte pattern word between the message
         * header and the parameters (struct ipc_e2a_msg). */
        if (param_size > payload_size - 12u ||
            param_size > confirmation_capacity)
        {
            usb_printk("aic8800dc: invalid confirmation payload id=0x%04x\n",
                       confirmation_id);
            return -EINVAL;
        }
        if (param_size)
            memcpy(confirmation, msg + 12u, param_size);
        *confirmation_size = param_size;
    }
    return 0;
}

static int aic8800dc_send_debug_request(const void *frame, uint32_t frame_size,
                                       uint16_t confirmation_id,
                                       uint8_t *confirmation,
                                       uint32_t confirmation_capacity,
                                       uint32_t *confirmation_size)
{
    return aic8800dc_send_msg_request(frame, frame_size, confirmation_id,
                                      confirmation, confirmation_capacity,
                                      confirmation_size);
}

static int aic8800dc_send_status_request(const void *frame, uint32_t frame_size,
                                         uint16_t confirmation_id)
{
    uint8_t confirmation[8];
    uint32_t confirmation_size;
    int ret;

    ret = aic8800dc_send_debug_request(frame, frame_size, confirmation_id,
                                       confirmation, sizeof(confirmation),
                                       &confirmation_size);
    if (ret < 0)
        return -EIO;
    if (confirmation_size < sizeof(uint32_t)) {
        usb_printk("aic8800dc: short status confirmation id=0x%04x size=%u\n",
                   confirmation_id, confirmation_size);
        return -EIO;
    }
    if (*(uint32_t *)confirmation) {
        usb_printk("aic8800dc: device rejected request id=0x%04x status=0x%08x\n",
                   confirmation_id, *(uint32_t *)confirmation);
        return -EIO;
    }
    return 0;
}

int aic8800dc_mem_read(uint32_t address, uint32_t *value)
{
    uint8_t frame[20];
    uint8_t confirmation[8];
    uint32_t frame_size, confirmation_size, returned_address;
    uint32_t attempt;
    int ret;

    if (!value)
        return -EINVAL;
    ret = aic8800dc_build_mem_read_frame(address, frame, sizeof(frame),
                                         &frame_size);
    if (ret < 0)
        return ret;
    /* The chip may still be bringing its ROM firmware up when the first
     * requests arrive; retry with a pause between attempts. */
    for (attempt = 0; attempt < 8; attempt++) {
        ret = aic8800dc_send_debug_request(frame, frame_size,
                                           AIC8800DC_DBG_MEM_READ_REQ + 1u,
                                           confirmation, sizeof(confirmation),
                                           &confirmation_size);
        if (ret < 0 || confirmation_size < 8u) {
            usb_printk("aic8800dc: mem read 0x%08x attempt %u failed (%d)\n",
                       address, attempt, ret);
            tick_delay(500000);
            continue;
        }
        memcpy(&returned_address, confirmation, sizeof(returned_address));
        if (returned_address != address) {
            usb_printk("aic8800dc: mem read 0x%08x address mismatch "
                       "(got 0x%08x)\n", address, returned_address);
            tick_delay(500000);
            continue;
        }
        memcpy(value, confirmation + 4u, sizeof(*value));
        return 0;
    }
    return -EIO;
}

int aic8800dc_mem_write32(uint32_t address, uint32_t value)
{
    uint8_t frame[24];
    uint8_t confirmation[8];
    uint32_t frame_size, confirmation_size, returned_address;
    int ret;

    if (aic8800dc_build_mem_write32_frame(address, value, frame,
                                          sizeof(frame), &frame_size) < 0)
        return -EINVAL;
    /* The write CFM echoes {memaddr, memdata} rather than a status word;
     * verify the echoed address like the upstream driver, which ignores
     * the confirmation content entirely (cfm=NULL). */
    ret = aic8800dc_send_debug_request(frame, frame_size,
                                       AIC8800DC_DBG_MEM_WRITE_REQ + 1u,
                                       confirmation, sizeof(confirmation),
                                       &confirmation_size);
    if (ret < 0 || confirmation_size < 8u)
        return -EIO;
    memcpy(&returned_address, confirmation, sizeof(returned_address));
    if (returned_address != address) {
        usb_printk("aic8800dc: mem write 0x%08x echo mismatch "
                   "(got 0x%08x)\n", address, returned_address);
        return -EIO;
    }
    return 0;
}

int aic8800dc_mem_mask_write(uint32_t address, uint32_t mask, uint32_t value)
{
    uint8_t frame[28];
    uint8_t confirmation[8];
    uint32_t frame_size, confirmation_size, returned_address;
    int ret;

    if (aic8800dc_build_mem_mask_write_frame(address, mask, value, frame,
                                             sizeof(frame), &frame_size) < 0)
        return -EINVAL;
    /* The mask-write CFM echoes {memaddr, memdata}; verify the echoed
     * address only. */
    ret = aic8800dc_send_debug_request(frame, frame_size,
                                       AIC8800DC_DBG_MEM_MASK_WRITE_REQ + 1u,
                                       confirmation, sizeof(confirmation),
                                       &confirmation_size);
    if (ret < 0 || confirmation_size < 8u)
        return -EIO;
    memcpy(&returned_address, confirmation, sizeof(returned_address));
    if (returned_address != address) {
        usb_printk("aic8800dc: mem mask write 0x%08x echo mismatch "
                   "(got 0x%08x)\n", address, returned_address);
        return -EIO;
    }
    return 0;
}

int aic8800dc_mem_block_write(uint32_t address, const void *data,
                              uint32_t length)
{
    uint8_t frame[536];
    uint32_t frame_size;

    if (!data || !length || length > 512u)
        return -EINVAL;
    if (aic8800dc_build_mem_write_frame(address, data, length, frame,
                                        sizeof(frame), &frame_size) < 0)
        return -EINVAL;
    return aic8800dc_send_status_request(
        frame, frame_size, AIC8800DC_DBG_MEM_BLOCK_WRITE_REQ + 1u);
}

int aic8800dc_upload_firmware(const char *name)
{
    const struct aic8800dc_firmware_part *parts;
    void *data;
    uint32_t count, size, i, offset, chunk, frame_size, address;
    int ret;
    uint8_t frame[536];

    if (aic8800dc_state != AIC8800DC_DETECTED || !name)
        return -ENODEV;
    parts = aic8800dc_firmware_parts(&count);
    for (i = 0; i < count; i++)
        if (!strcmp(parts[i].name, name))
            break;
    if (i == count || !parts[i].load_address)
        return -EINVAL;
    if (aic8800dc_firmware_load(name, &data, &size) < 0) {
        usb_printk("aic8800dc: firmware file load failed: %s\n", name);
        return -EIO;
    }
    address = parts[i].load_address;
    usb_printk("aic8800dc: uploading %s size=%u address=0x%08x\n",
               name, size, address);
    for (offset = 0; offset < size; offset += chunk) {
        uint8_t tail[512];
        const uint8_t *src;
        uint32_t src_len;

        chunk = size - offset;
        if (chunk > 512u)
            chunk = 512u;
        src = (const uint8_t *)data + offset;
        src_len = chunk;
        /* The ROM rejects block writes whose length is not a multiple
         * of 4; pad the final chunk with zeros. */
        if (chunk & 3u) {
            memcpy(tail, src, chunk);
            memset(tail + chunk, 0, 4u - (chunk & 3u));
            src = tail;
            src_len = (chunk + 3u) & ~3u;
        }
        if (aic8800dc_build_mem_write_frame(address + offset,
                                            src, src_len,
                                            frame, sizeof(frame),
                                            &frame_size) < 0) {
            aic8800dc_firmware_release(data);
            return -EINVAL;
        }
        ret = aic8800dc_send_status_request(
            frame, frame_size, AIC8800DC_DBG_MEM_BLOCK_WRITE_REQ + 1u);
        if (ret < 0) {
            usb_printk("aic8800dc: upload %s failed at offset=%u (%d)\n",
                       name, offset, ret);
            aic8800dc_firmware_release(data);
            return ret;
        }
        if (((offset + chunk) % (32u * 512u) == 0u) ||
            offset + chunk == size)
            usb_printk("aic8800dc: upload %s %u/%u bytes\n",
                       name, offset + chunk, size);
    }
    aic8800dc_firmware_release(data);
    usb_printk("aic8800dc: upload %s complete\n", name);
    return 0;
}

int aic8800dc_start_firmware(uint32_t boot_address, uint32_t boot_type)
{
    uint8_t frame[24];
    uint32_t frame_size;

    if (aic8800dc_state != AIC8800DC_DETECTED)
        return -ENODEV;
    if (aic8800dc_build_start_app_frame(boot_address, boot_type,
                                        frame, sizeof(frame), &frame_size) < 0)
        return -EINVAL;
    {
        int ret = aic8800dc_send_status_request(
            frame, frame_size, AIC8800DC_DBG_START_APP_REQ + 1u);
        if (ret == 0)
            usb_printk("aic8800dc: firmware start confirmed\n");
        else
            usb_printk("aic8800dc: firmware start confirmation failed (%d)\n",
                       ret);
        return ret;
    }
}

const struct aic8800dc_firmware_part *aic8800dc_firmware_parts(uint32_t *count)
{
    if (count)
        *count = (uint32_t)(sizeof(aic8800dc_fw_parts) /
                            sizeof(aic8800dc_fw_parts[0]));
    return aic8800dc_fw_parts;
}

static int aic8800dc_bulk_transfer(struct usb_endpoint_t *endpoint,
                                  void *buffer, uint32_t length, int input)
{
    struct usb_transfer_t transfer;

    if (!aic8800dc_usb || !endpoint || !buffer || !length)
        return -EINVAL;
    if (endpoint->type != USB_ENDPOINT_BULK ||
        endpoint->direction != (input ? USB_ENDPOINT_IN : USB_ENDPOINT_OUT))
        return -EINVAL;

    usb_setup_transfer(aic8800dc_usb, endpoint, &transfer, USB_TRANSFER_BULK);
    if (input)
        usb_in_transaction(&transfer, 0, buffer, length);
    else
        usb_out_transaction(&transfer, 0, buffer, length);
    usb_schedule_transfer(&transfer);
    usb_wait_transfer(&transfer);

    if (!transfer.success) {
        usb_delete_transfer(&transfer);
        return -EIO;
    }

    length = transfer.actual_length;
    usb_delete_transfer(&transfer);
    return (int)length;
}

int aic8800dc_usb_match(const struct usb_dev_t *usb)
{
    return usb && usb->vendor == AIC8800DC_USB_VENDOR_ID &&
           usb->product == AIC8800DC_USB_PRODUCT_ID;
}

int aic8800dc_usb_register(struct usb_interface_t *iface)
{
    if (!iface || !iface->usb || !aic8800dc_usb_match(iface->usb))
        return -ENODEV;
    aic8800dc_usb = iface->usb;
    aic8800dc_iface = iface;
    aic8800dc_state = AIC8800DC_DETECTED;
    return 0;
}

int aic8800dc_usb_probe(struct usb_interface_t *iface)
{
    struct usb_dev_t *usb;

    if (!iface || !iface->usb)
        return -EINVAL;
    usb = iface->usb;
    if (!aic8800dc_usb_match(usb))
        return -ENODEV;
    if (aic8800dc_usb == usb && aic8800dc_boot_complete)
        return 0;
    if (iface->desc.class != 0xff || !iface->endpoint_in ||
        !iface->endpoint_out ||
        iface->endpoint_in->type != USB_ENDPOINT_BULK ||
        iface->endpoint_in->direction != USB_ENDPOINT_IN ||
        iface->endpoint_out->type != USB_ENDPOINT_BULK ||
        iface->endpoint_out->direction != USB_ENDPOINT_OUT) {
        usb_printk("aic8800dc: unsupported interface layout\n");
        aic8800dc_state = AIC8800DC_UNSUPPORTED;
        return -ENODEV;
    }

    aic8800dc_usb = usb;
    aic8800dc_iface = iface;
    aic8800dc_state = AIC8800DC_DETECTED;
    usb_printk("aic8800dc: bulk transport ready for %04x:%04x, interface=%u bulk-in=0x%02x/%u bulk-out=0x%02x/%u bulk-out2=0x%02x/%u\n",
               usb->vendor, usb->product, iface->desc.interfacenum,
               iface->endpoint_in->addr |
                   (iface->endpoint_in->direction == USB_ENDPOINT_IN ? 0x80 : 0),
               iface->endpoint_in->mps,
               iface->endpoint_out->addr |
                   (iface->endpoint_out->direction == USB_ENDPOINT_IN ? 0x80 : 0),
               iface->endpoint_out->mps,
               iface->endpoint_out2 ?
                   (iface->endpoint_out2->addr |
                    (iface->endpoint_out2->direction == USB_ENDPOINT_IN ? 0x80 : 0)) : 0,
               iface->endpoint_out2 ? iface->endpoint_out2->mps : 0);
    if (aic8800dc_boot_sequence() < 0) {
        usb_printk("aic8800dc: firmware boot sequence failed\n");
        aic8800dc_state = AIC8800DC_UNSUPPORTED;
        return -EIO;
    }
    aic8800dc_boot_complete = 1;
    usb_printk("aic8800dc: LMAC firmware boot sequence complete\n");
    return 0;
}

int aic8800dc_usb_bulk_read(void *buffer, uint32_t length)
{
    struct usb_endpoint_t *endpoint;

    if (aic8800dc_state != AIC8800DC_DETECTED || !aic8800dc_iface)
        return -ENODEV;
    /* Config confirmations arrive on the second bulk IN endpoint
     * (the upstream "msg pipe"); fall back to the first pair when the
     * device exposes only one. */
    endpoint = aic8800dc_iface->endpoint_in2
                   ? aic8800dc_iface->endpoint_in2
                   : aic8800dc_iface->endpoint_in;
    return aic8800dc_bulk_transfer(endpoint, buffer, length, 1);
}

int aic8800dc_usb_bulk_write(const void *buffer, uint32_t length)
{
    struct usb_endpoint_t *endpoint;

    if (aic8800dc_state != AIC8800DC_DETECTED || !aic8800dc_iface)
        return -ENODEV;
    /* The config/debug channel lives on the second bulk OUT endpoint
     * (the upstream "msg pipe"); fall back to the first pair when the
     * device exposes only one. */
    endpoint = aic8800dc_iface->endpoint_out2
                   ? aic8800dc_iface->endpoint_out2
                   : aic8800dc_iface->endpoint_out;
    return aic8800dc_bulk_transfer(endpoint, (void *)buffer, length, 0);
}

int aic8800dc_usb_data_read(void *buffer, uint32_t length)
{
    if (!aic8800dc_wifi_ready() || !aic8800dc_iface)
        return -ENODEV;
    return aic8800dc_bulk_transfer(aic8800dc_iface->endpoint_in,
                                   buffer, length, 1);
}

int aic8800dc_usb_data_read_start(void *buffer, uint32_t length)
{
    int ret;
    if (!aic8800dc_wifi_ready() || !aic8800dc_iface || !buffer || !length)
        return -ENODEV;
    if (aic8800dc_data_rx_armed)
        return 0;
    usb_setup_transfer(aic8800dc_usb, aic8800dc_iface->endpoint_in,
                       &aic8800dc_data_rx_transfer, USB_TRANSFER_BULK);
    ret = usb_in_transaction(&aic8800dc_data_rx_transfer, 0, buffer, length);
    if (ret < 0) {
        usb_delete_transfer(&aic8800dc_data_rx_transfer);
        return ret;
    }
    usb_schedule_transfer(&aic8800dc_data_rx_transfer);
    aic8800dc_data_rx_armed = 1;
    return 0;
}

int aic8800dc_usb_data_read_poll(void)
{
    int length;
    if (!aic8800dc_data_rx_armed)
        return -EAGAIN;
    if (!usb_poll_transfer(&aic8800dc_data_rx_transfer))
        return 0;
    length = aic8800dc_data_rx_transfer.success ?
             aic8800dc_data_rx_transfer.actual_length : -EIO;
    usb_delete_transfer(&aic8800dc_data_rx_transfer);
    aic8800dc_data_rx_armed = 0;
    return length > 0 ? length : (length == 0 ? -EIO : length);
}

int aic8800dc_usb_data_read_stop(void)
{
    unsigned int wait;
    extern void usb_poll_hid_interrupts(void);

    if (!aic8800dc_data_rx_armed)
        return 0;
    if (!aic8800dc_data_rx_transfer.trb_released) {
        if (aic8800dc_data_rx_transfer.dev &&
            aic8800dc_data_rx_transfer.dev->type == USB_TYPE_XHCI) {
            if (xhci_cancel_transfer(&aic8800dc_data_rx_transfer) < 0)
                return -EIO;
        } else {
            usb_wait_transfer(&aic8800dc_data_rx_transfer);
        }
    }
    for (wait = 0; wait < 200 &&
         !aic8800dc_data_rx_transfer.trb_released; wait++) {
        usb_poll_interrupts();
        usb_poll_hid_interrupts();
        tick_delay(1000);
    }
    if (!aic8800dc_data_rx_transfer.trb_released)
        return -EIO;
    usb_delete_transfer(&aic8800dc_data_rx_transfer);
    aic8800dc_data_rx_armed = 0;
    return 0;
}

int aic8800dc_usb_data_write(const void *buffer, uint32_t length)
{
    if (!aic8800dc_wifi_ready() || !aic8800dc_iface)
        return -ENODEV;
    return aic8800dc_bulk_transfer(aic8800dc_iface->endpoint_out,
                                   (void *)buffer, length, 0);
}

/* Submit one runtime data frame without entering usb_wait_transfer().  The
 * caller owns the source buffer until aic8800dc_usb_data_write_poll() reports
 * completion.  This API is deliberately separate from data_write(): firmware
 * boot and WPA control exchanges still require synchronous ordering. */
int aic8800dc_usb_data_write_start(const void *buffer, uint32_t length)
{
    int ret;

    if (!aic8800dc_wifi_ready() || !aic8800dc_iface || !buffer || !length)
        return -ENODEV;
    if (aic8800dc_data_tx_armed)
        return -EAGAIN;
    usb_setup_transfer(aic8800dc_usb, aic8800dc_iface->endpoint_out,
                       &aic8800dc_data_tx_transfer, USB_TRANSFER_BULK);
    ret = usb_out_transaction(&aic8800dc_data_tx_transfer, 0,
                              (void *)buffer, length);
    if (ret < 0) {
        usb_delete_transfer(&aic8800dc_data_tx_transfer);
        return ret;
    }
    usb_schedule_transfer(&aic8800dc_data_tx_transfer);
    aic8800dc_data_tx_armed = 1;
    return 0;
}

/* Non-blocking completion check: 0 means pending, 1 means completed, and a
 * negative value means the controller completed the transfer with an error. */
int aic8800dc_usb_data_write_poll(void)
{
    int result;

    if (!aic8800dc_data_tx_armed)
        return 1;
    if (!usb_poll_transfer(&aic8800dc_data_tx_transfer))
        return 0;
    result = aic8800dc_data_tx_transfer.success ? 1 : -EIO;
    usb_delete_transfer(&aic8800dc_data_tx_transfer);
    aic8800dc_data_tx_armed = 0;
    return result;
}

void aic8800dc_usb_remove(struct usb_dev_t *usb)
{
    if (aic8800dc_usb != usb)
        return;
    aic8800dc_connection_reset();
    if (aic8800dc_data_rx_armed &&
        aic8800dc_usb_data_read_stop() < 0)
        usb_printk("aic8800dc: RX transfer did not stop cleanly on removal\n");
    /* A removed device owns no usable TX completion.  Do not synchronously
     * wait here: removal must remain recoverable even after a dead endpoint. */
    aic8800dc_data_tx_armed = 0;
    aic8800dc_usb = 0;
    aic8800dc_iface = 0;
    aic8800dc_state = AIC8800DC_ABSENT;
    aic8800dc_boot_complete = 0;
}

int aic8800dc_wifi_start(void)
{
    if (!aic8800dc_iface)
        return -ENODEV;
    return aic8800dc_usb_probe(aic8800dc_iface);
}

int aic8800dc_wifi_status(void)
{
    return aic8800dc_state;
}

/* True once the LMAC firmware boot sequence (including the post-boot
 * handshake) has completed; the SCANU/MM task interface is up then. */
int aic8800dc_wifi_ready(void)
{
    return aic8800dc_state == AIC8800DC_DETECTED && aic8800dc_boot_complete;
}
