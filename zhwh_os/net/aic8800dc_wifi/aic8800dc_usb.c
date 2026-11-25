#include <kernel/aic8800dc_wifi.h>
#include <kernel/errno.h>
#include <kernel/usb.h>
#include <usb_log.h>
#include <string.h>

static struct usb_dev_t *aic8800dc_usb;
static struct usb_interface_t *aic8800dc_iface;
static enum aic8800dc_state aic8800dc_state = AIC8800DC_ABSENT;

/* Addresses used by the upstream 8800DC firmware IPC loader. */
#define AIC8800DC_ROM_FMAC_PATCH_ADDR 0x00180000u
#define AIC8800DC_RAM_LMAC_FW_ADDR    0x00150000u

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

#define AIC8800DC_USB_TYPE_CFG 0x10u
#define AIC8800DC_USB_TYPE_CFG_CFM 0x11u
#define AIC8800DC_USB_TYPE_CFG_DATA_CFM 0x12u
#define AIC8800DC_TASK_DBG 1u
#define AIC8800DC_DRV_TASK_ID 100u
#define AIC8800DC_DBG_MEM_READ_REQ (AIC8800DC_TASK_DBG * 1024u)
#define AIC8800DC_DBG_MEM_BLOCK_WRITE_REQ (AIC8800DC_TASK_DBG * 1024u + 11u)
#define AIC8800DC_DBG_START_APP_REQ (AIC8800DC_TASK_DBG * 1024u + 13u)
#define AIC8800DC_HOST_START_APP_AUTO 1u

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
    payload_size = (uint32_t)sizeof(*msg) - sizeof(msg->param) + 8u + length;
    padded_size = (payload_size + 3u) & ~3u;
    if (frame_capacity < 4u + padded_size)
        return -EINVAL;
    memset(out, 0, 4u + padded_size);
    out[0] = (uint8_t)(payload_size & 0xffu);
    out[1] = (uint8_t)((payload_size >> 8) & 0x0fu);
    out[2] = AIC8800DC_USB_TYPE_CFG;
    msg = (struct aic8800dc_lmac_msg *)(out + 4u);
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

    if (!frame || !frame_size || frame_capacity < 20u)
        return -EINVAL;
    memset(out, 0, 20u);
    out[0] = 16u;
    out[2] = AIC8800DC_USB_TYPE_CFG;
    msg = (struct aic8800dc_lmac_msg *)(out + 4u);
    msg->id = AIC8800DC_DBG_START_APP_REQ;
    msg->dest_id = AIC8800DC_TASK_DBG;
    msg->src_id = AIC8800DC_DRV_TASK_ID;
    msg->param_len = 8u;
    memcpy(msg->param, &boot_address, sizeof(boot_address));
    memcpy(msg->param + 4u, &boot_type, sizeof(boot_type));
    *frame_size = 20u;
    return 0;
}

static int aic8800dc_build_mem_read_frame(uint32_t address, void *frame,
                                          uint32_t frame_capacity,
                                          uint32_t *frame_size)
{
    uint8_t *out = (uint8_t *)frame;
    struct aic8800dc_lmac_msg *msg;

    if (!out || !frame_size || frame_capacity < 16u)
        return -EINVAL;
    memset(out, 0, 16u);
    out[0] = 12u;
    out[2] = AIC8800DC_USB_TYPE_CFG;
    msg = (struct aic8800dc_lmac_msg *)(out + 4u);
    msg->id = AIC8800DC_DBG_MEM_READ_REQ;
    msg->dest_id = AIC8800DC_TASK_DBG;
    msg->src_id = AIC8800DC_DRV_TASK_ID;
    msg->param_len = 4u;
    memcpy(msg->param, &address, sizeof(address));
    *frame_size = 16u;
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

    if (!in || frame_size < 4u || in[2] != AIC8800DC_USB_TYPE_CFG)
        return -EINVAL;
    payload_size = (uint32_t)in[0] |
                   ((uint32_t)(in[1] & 0x0fu) << 8);
    if (!payload_size || payload_size > frame_size - 4u ||
        frame_size != 4u + ((payload_size + 3u) & ~3u))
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
        ((uint32_t)payload[6] | ((uint32_t)payload[7] << 8)) > payload_size - 8u)
        return -EINVAL;
    memcpy(status, payload + 8u, sizeof(*status));
    return 0;
}

static int aic8800dc_send_debug_request(const void *frame, uint32_t frame_size,
                                       uint16_t confirmation_id,
                                       uint8_t *confirmation,
                                       uint32_t confirmation_capacity,
                                       uint32_t *confirmation_size)
{
    uint8_t response[1024];
    const void *payload;
    uint32_t payload_size;
    uint16_t response_capacity;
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
    if (payload_size < 8u ||
        ((const uint8_t *)payload)[0] != (uint8_t)confirmation_id ||
        ((const uint8_t *)payload)[1] != (uint8_t)(confirmation_id >> 8))
    {
        usb_printk("aic8800dc: confirmation mismatch expected=0x%04x len=%d\n",
                   confirmation_id, payload_size);
        return -EIO;
    }
    {
        const uint8_t *msg = (const uint8_t *)payload;
        uint32_t param_size = (uint32_t)msg[6] | ((uint32_t)msg[7] << 8);
        if (param_size > payload_size - 8u ||
            param_size > confirmation_capacity)
        {
            usb_printk("aic8800dc: invalid confirmation payload id=0x%04x\n",
                       confirmation_id);
            return -EINVAL;
        }
        if (param_size)
            memcpy(confirmation, msg + 8u, param_size);
        *confirmation_size = param_size;
    }
    return 0;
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

static int aic8800dc_read_memory(uint32_t address, uint32_t *value)
{
    uint8_t frame[16];
    uint8_t confirmation[8];
    uint32_t frame_size, confirmation_size, returned_address;
    int ret;

    ret = aic8800dc_build_mem_read_frame(address, frame, sizeof(frame),
                                         &frame_size);
    if (ret < 0)
        return ret;
    ret = aic8800dc_send_debug_request(frame, frame_size,
                                       AIC8800DC_DBG_MEM_READ_REQ + 1u,
                                       confirmation, sizeof(confirmation),
                                       &confirmation_size);
    if (ret < 0 || confirmation_size < 8u)
        return -EIO;
    memcpy(&returned_address, confirmation, sizeof(returned_address));
    if (returned_address != address)
        return -EIO;
    memcpy(value, confirmation + 4u, sizeof(*value));
    return 0;
}

int aic8800dc_upload_firmware(const char *name)
{
    const struct aic8800dc_firmware_part *parts;
    void *data;
    uint32_t count, size, i, offset, chunk, frame_size, address;
    int ret;
    uint8_t frame[532];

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
        chunk = size - offset;
        if (chunk > 512u)
            chunk = 512u;
        if (aic8800dc_build_mem_write_frame(address + offset,
                                            (uint8_t *)data + offset,
                                            chunk, frame, sizeof(frame),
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

static int aic8800dc_upload_patch_table(const char *name)
{
    void *data;
    uint32_t size, base, offset, address, value, frame_size;
    uint8_t frame[532];
    int ret;

    if (aic8800dc_firmware_load(name, &data, &size) < 0)
        return -EIO;
    if (size < 128u || (size & 3u)) {
        aic8800dc_firmware_release(data);
        return -EINVAL;
    }
    memcpy(&base, data, sizeof(base));
    usb_printk("aic8800dc: applying patch table %s size=%u base=0x%08x\n",
               name, size, base);
    ret = aic8800dc_build_mem_write_frame(base, data, 128u,
                                          frame, sizeof(frame), &frame_size);
    if (ret < 0)
        goto out;
    ret = aic8800dc_send_status_request(
        frame, frame_size, AIC8800DC_DBG_MEM_BLOCK_WRITE_REQ + 1u);
    if (ret < 0)
        goto out;
    for (offset = 128u; offset + 8u <= size; offset += 8u) {
        memcpy(&address, (uint8_t *)data + offset, sizeof(address));
        memcpy(&value, (uint8_t *)data + offset + 4u, sizeof(value));
        ret = aic8800dc_build_mem_write_frame(address, &value, 4u,
                                              frame, sizeof(frame),
                                              &frame_size);
        if (ret < 0)
            goto out;
        ret = aic8800dc_send_status_request(
            frame, frame_size, AIC8800DC_DBG_MEM_BLOCK_WRITE_REQ + 1u);
        if (ret < 0)
            goto out;
    }
out:
    aic8800dc_firmware_release(data);
    if (ret == 0)
        usb_printk("aic8800dc: patch table %s complete\n", name);
    else
        usb_printk("aic8800dc: patch table %s failed (%d)\n", name, ret);
    return ret;
}

int aic8800dc_start_firmware(uint32_t boot_address, uint32_t boot_type)
{
    uint8_t frame[20];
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

static int aic8800dc_boot_default_firmware(void)
{
    uint32_t rom_id;
    const char *patch_name;
    int ret;

    ret = aic8800dc_read_memory(0x00000004u, &rom_id);
    if (ret < 0) {
        usb_printk("aic8800dc: ROM ID read failed (%d)\n", ret);
        return ret;
    }
    rom_id >>= 4;
    usb_printk("aic8800dc: ROM revision=%u\n", rom_id);
    if (rom_id == 0u)
        patch_name = "fmacfw_patch_8800dc_ipc.bin";
    else if (rom_id == 1u)
        patch_name = "fmacfw_patch_8800dc_ipc_u02.bin";
    else {
        usb_printk("aic8800dc: unsupported ROM revision=%u\n", rom_id);
        return -ENODEV;
    }
    usb_printk("aic8800dc: selected FMAC patch %s\n", patch_name);

    ret = aic8800dc_upload_firmware(patch_name);
    if (ret < 0)
        return ret;
    if (rom_id == 1u) {
        ret = aic8800dc_upload_patch_table(
            "fmacfw_patch_tbl_8800dc_ipc_u02.bin");
        if (ret < 0)
            return ret;
    }
    ret = aic8800dc_upload_firmware("lmacfw_rf_8800dc.bin");
    if (ret < 0)
        return ret;
    usb_printk("aic8800dc: starting LMAC at 0x%08x\n",
               AIC8800DC_RAM_LMAC_FW_ADDR);
    return aic8800dc_start_firmware(AIC8800DC_RAM_LMAC_FW_ADDR,
                                    AIC8800DC_HOST_START_APP_AUTO);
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

int aic8800dc_usb_probe(struct usb_interface_t *iface)
{
    struct usb_dev_t *usb;

    if (!iface || !iface->usb)
        return -EINVAL;
    usb = iface->usb;
    if (!aic8800dc_usb_match(usb))
        return -ENODEV;
    if (aic8800dc_usb == usb) {
        return aic8800dc_state == AIC8800DC_DETECTED ? 0 : -EIO;
    }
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
    if (aic8800dc_boot_default_firmware() < 0) {
        usb_printk("aic8800dc: firmware upload/start failed\n");
        aic8800dc_state = AIC8800DC_UNSUPPORTED;
        return -EIO;
    }
    usb_printk("aic8800dc: default LMAC firmware uploaded and started\n");
    return 0;
}

int aic8800dc_usb_bulk_read(void *buffer, uint32_t length)
{
    if (aic8800dc_state != AIC8800DC_DETECTED || !aic8800dc_iface)
        return -ENODEV;
    return aic8800dc_bulk_transfer(aic8800dc_iface->endpoint_in,
                                   buffer, length, 1);
}

int aic8800dc_usb_bulk_write(const void *buffer, uint32_t length)
{
    if (aic8800dc_state != AIC8800DC_DETECTED || !aic8800dc_iface)
        return -ENODEV;
    return aic8800dc_bulk_transfer(aic8800dc_iface->endpoint_out,
                                   (void *)buffer, length, 0);
}

void aic8800dc_usb_remove(struct usb_dev_t *usb)
{
    if (aic8800dc_usb != usb)
        return;
    aic8800dc_usb = 0;
    aic8800dc_iface = 0;
    aic8800dc_state = AIC8800DC_ABSENT;
}

int aic8800dc_wifi_status(void)
{
    return aic8800dc_state;
}

int aic8800dc_wifi_scan(void)
{
    return aic8800dc_state == AIC8800DC_ABSENT ? -ENODEV : -ENOSYS;
}

int aic8800dc_wifi_connect(const char *ssid, const char *password)
{
    (void)ssid;
    (void)password;
    return aic8800dc_state == AIC8800DC_ABSENT ? -ENODEV : -ENOSYS;
}

int aic8800dc_wifi_disconnect(void)
{
    return aic8800dc_state == AIC8800DC_ABSENT ? -ENODEV : -ENOSYS;
}
