#include <fs.h>
#include <kernel/aic8800dc_wifi.h>
#include <kernel/errno.h>
#include <string.h>

extern void *kmalloc(uint32_t size);
extern void kfree(void *ptr);

#define AIC8800DC_FW_DIR "/boot/aic8800dc/fw/"
#define AIC8800DC_FW_MAX_SIZE (2u * 1024u * 1024u)

extern const uint8_t aic8800dc_fw_userconfig[];
extern const uint32_t aic8800dc_fw_userconfig_size;
extern const uint8_t aic8800dc_fw_patch[];
extern const uint32_t aic8800dc_fw_patch_size;
extern const uint8_t aic8800dc_fw_patch_u02[];
extern const uint32_t aic8800dc_fw_patch_u02_size;
extern const uint8_t aic8800dc_fw_tbl_u02[];
extern const uint32_t aic8800dc_fw_tbl_u02_size;
extern const uint8_t aic8800dc_fw_patch_ipc[];
extern const uint32_t aic8800dc_fw_patch_ipc_size;
extern const uint8_t aic8800dc_fw_patch_ipc_u02[];
extern const uint32_t aic8800dc_fw_patch_ipc_u02_size;
extern const uint8_t aic8800dc_fw_tbl_ipc_u02[];
extern const uint32_t aic8800dc_fw_tbl_ipc_u02_size;
extern const uint8_t aic8800dc_fw_lmac[];
extern const uint32_t aic8800dc_fw_lmac_size;

static int aic8800dc_embedded_firmware(const char *name,
                                       const uint8_t **data,
                                       uint32_t *size)
{
    if (!name || !data || !size)
        return 0;
    if (!strcmp(name, "aic_userconfig_8800dc.txt")) {
        *data = aic8800dc_fw_userconfig;
        *size = aic8800dc_fw_userconfig_size;
    } else if (!strcmp(name, "fmacfw_patch_8800dc.bin")) {
        *data = aic8800dc_fw_patch;
        *size = aic8800dc_fw_patch_size;
    } else if (!strcmp(name, "fmacfw_patch_8800dc_u02.bin")) {
        *data = aic8800dc_fw_patch_u02;
        *size = aic8800dc_fw_patch_u02_size;
    } else if (!strcmp(name, "fmacfw_patch_tbl_8800dc_u02.bin")) {
        *data = aic8800dc_fw_tbl_u02;
        *size = aic8800dc_fw_tbl_u02_size;
    } else if (!strcmp(name, "fmacfw_patch_8800dc_ipc.bin")) {
        *data = aic8800dc_fw_patch_ipc;
        *size = aic8800dc_fw_patch_ipc_size;
    } else if (!strcmp(name, "fmacfw_patch_8800dc_ipc_u02.bin")) {
        *data = aic8800dc_fw_patch_ipc_u02;
        *size = aic8800dc_fw_patch_ipc_u02_size;
    } else if (!strcmp(name, "fmacfw_patch_tbl_8800dc_ipc_u02.bin")) {
        *data = aic8800dc_fw_tbl_ipc_u02;
        *size = aic8800dc_fw_tbl_ipc_u02_size;
    } else if (!strcmp(name, "lmacfw_rf_8800dc.bin")) {
        *data = aic8800dc_fw_lmac;
        *size = aic8800dc_fw_lmac_size;
    } else {
        return 0;
    }
    return *data && *size;
}

static int aic8800dc_fw_name_allowed(const char *name)
{
    const struct aic8800dc_firmware_part *parts;
    uint32_t count;
    uint32_t i;

    if (!name || !*name)
        return 0;
    for (i = 0; name[i]; i++) {
        if (name[i] == '/' || name[i] == '\\' || name[i] == ':' ||
            name[i] == '.' && name[i + 1] == '.')
            return 0;
    }

    parts = aic8800dc_firmware_parts(&count);
    for (i = 0; i < count; i++) {
        const char *a = name;
        const char *b = parts[i].name;
        while (*a && *a == *b) {
            a++;
            b++;
        }
        if (!*a && !*b)
            return 1;
    }
    return 0;
}

int aic8800dc_firmware_load(const char *name, void **data, uint32_t *size)
{
    struct file *file;
    void *buffer;
    uint32_t file_size;
    uint32_t offset = 0;

    if (!data || !size || !aic8800dc_fw_name_allowed(name))
        return -EINVAL;
    *data = 0;
    *size = 0;

    /* Keep the firmware in kernel.bin, matching the existing RTL8188 path.
     * The filesystem/module path remains a compatibility fallback for old
     * boot media. */
    {
        const uint8_t *embedded;
        uint32_t embedded_size;
        if (aic8800dc_embedded_firmware(name, &embedded, &embedded_size)) {
            buffer = kmalloc(embedded_size);
            if (!buffer)
                return -ENOMEM;
            memcpy(buffer, embedded, embedded_size);
            *data = buffer;
            *size = embedded_size;
            return 0;
        }
    }

    {
        char path[128];
        uint32_t prefix = (uint32_t)strlen(AIC8800DC_FW_DIR);
        uint32_t name_len = (uint32_t)strlen(name);
        if (prefix + name_len + 1u > sizeof(path))
            return -EINVAL;
        memcpy(path, AIC8800DC_FW_DIR, prefix);
        memcpy(path + prefix, name, name_len + 1u);
        file = filp_open(path, O_RDONLY);
    }
    if (!file)
        return -ENOENT;
    file_size = file->f_inode ? file->f_inode->i_size : 0;
    if (!file_size || file_size > AIC8800DC_FW_MAX_SIZE) {
        filp_close(file);
        return -EINVAL;
    }

    buffer = kmalloc(file_size);
    if (!buffer) {
        filp_close(file);
        return -ENOMEM;
    }

    while (offset < file_size) {
        int ret = filp_read(file, (char *)buffer + offset, file_size - offset);
        if (ret <= 0 || (uint32_t)ret > file_size - offset) {
            kfree(buffer);
            filp_close(file);
            return -EIO;
        }
        offset += (uint32_t)ret;
    }

    filp_close(file);
    *data = buffer;
    *size = file_size;
    return 0;
}

void aic8800dc_firmware_release(void *data)
{
    if (data)
        kfree(data);
}
