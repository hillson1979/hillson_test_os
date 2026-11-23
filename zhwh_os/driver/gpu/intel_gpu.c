#include "intel_gpu.h"
#include "printf.h"
#include "intel_mmio.h"
#include "string.h"

#define PCI_VENDOR_INTEL 0x8086u
#define PCI_DEVICE_HD620_GT2 0x5916u
#define PCI_DEVICE_HD620_GT2_ALT 0x5917u
#define PCI_DEVICE_HD620_GT2_ALT2 0x591bu
#define PCI_DEVICE_UHD610_GT1 0x3e90u
#define PCI_DEVICE_UHD610_GT1_ALT 0x3e91u
#define PCI_DEVICE_UHD610_GT1_ALT2 0x3e92u
#define PCI_DEVICE_UHD610_GT1_ALT3 0x3e93u
#define PCI_DEVICE_UHD610_GT1_ALT4 0x3e9cu
#define PCI_DEVICE_UHD610_GT1_ALT5 0x3e9du
#define PCI_CLASS_DISPLAY 0x03u
#define PCI_SUBCLASS_VGA 0x00u
#define PCI_COMMAND_REG 0x04u
extern void kernel_usb_status_line(const char *stage, const char *detail);
extern void usb_log_append(const char *text);

static void gpu_log(const char *text)
{
    usb_log_append(text);
    usb_log_append("\n");
}

static void gpu_logf(const char *format, unsigned int a, unsigned int b)
{
    char line[96];
    extern int snprintf(char *, unsigned int, const char *, ...);
    snprintf(line, sizeof(line), format, a, b);
    gpu_log(line);
}

static int is_intel_display(const pci_dev_t *dev)
{
    return dev->header.vendor_id == PCI_VENDOR_INTEL &&
           dev->header.class == PCI_CLASS_DISPLAY &&
           dev->header.subclass == PCI_SUBCLASS_VGA;
}

static const char *intel_name(uint16_t id)
{
    if (id == PCI_DEVICE_HD620_GT2 || id == PCI_DEVICE_HD620_GT2_ALT ||
        id == PCI_DEVICE_HD620_GT2_ALT2) return "HD Graphics 620 Kaby Lake GT2";
    if (id >= PCI_DEVICE_UHD610_GT1 && id <= PCI_DEVICE_UHD610_GT1_ALT3)
        return "UHD Graphics 610 Coffee Lake GT1";
    if (id == PCI_DEVICE_UHD610_GT1_ALT4 || id == PCI_DEVICE_UHD610_GT1_ALT5)
        return "UHD Graphics 610 variant";
    return 0;
}

void intel_gpu_probe(pci_dev_t **devices, unsigned int count)
{
    unsigned int i, bar;
    int found = 0;

    if (!devices) return;
    for (i = 0; i < count; ++i) {
        pci_dev_t *dev = devices[i];
        uint16_t command;

        if (!dev || !is_intel_display(dev)) continue;
        printf("[intel-gpu] display device %02x:%02x.%x id=%04x:%04x\n",
               dev->bus_id, dev->dev_id, dev->fn_id,
               dev->header.vendor_id, dev->header.device_id);
        {
            const char *name = intel_name(dev->header.device_id);
            if (!name) {
                printf("[intel-gpu] unsupported Intel display ID; probe only\n");
                continue;
            }
            found = 1;
            command = pci_read_config_word(dev->bus_id, dev->dev_id,
                                           dev->fn_id, PCI_COMMAND_REG);
            printf("[intel-gpu] %s detected; command=%04x\n", name, command);
            gpu_logf("[intel-gpu] device=%04x:%04x", dev->header.vendor_id,
                     dev->header.device_id);
            gpu_logf("[intel-gpu] command=%04x bus=%02x", command, dev->bus_id);
            gpu_logf("[intel-gpu] revision=%02x class=%02x", dev->header.revision_id,
                     dev->header.class);
            gpu_logf("[intel-gpu] subsystem=%04x:%04x",
                     dev->header.u.h00.subsys_vendor_id,
                     dev->header.u.h00.subsys_id);
            kernel_usb_status_line("GPU", name);
            (void)intel_mmio_probe_device(dev);
            for (bar = 0; bar < 6; ++bar) {
                uint32_t value = dev->header.u.h00.bar[bar];
                uint32_t type;
                if (!value) continue;
                gpu_logf("[intel-gpu] BAR%u raw=%08x", bar, value);
                if (value & 1u) {
                    gpu_logf("[intel-gpu] BAR%u io-base=%04x", bar, value & ~3u);
                    continue;
                }
                type = (value >> 1) & 3u;
                if (type == 2u && bar < 5) {
                    uint32_t high = dev->header.u.h00.bar[bar + 1];
                    char line[96];
                    extern int snprintf(char *, unsigned int, const char *, ...);
                    snprintf(line, sizeof(line),
                             "[intel-gpu] BAR%u 64bit base=%08x%08x prefetch=%u",
                             bar, high, value & ~15u, (value >> 3) & 1u);
                    gpu_log(line);
                    ++bar;
                } else {
                    gpu_logf("[intel-gpu] BAR%u 32bit base=%08x", bar,
                             value & ~15u);
                }
            }
            gpu_log("[intel-gpu] BAR size probe skipped to avoid live BAR writes");
        }
        for (bar = 0; bar < 6; ++bar) {
            uint32_t value = dev->header.u.h00.bar[bar];
            if (!value) continue;
            if (value & 1u) {
                printf("[intel-gpu] BAR%u I/O base=%04x\n", bar, value & ~3u);
            } else {
                uint32_t type = (value >> 1) & 3u;
                printf("[intel-gpu] BAR%u MMIO base=%08x type=%u prefetch=%u\n",
                       bar, value & ~15u, type, (value >> 3) & 1u);
                {
                    char line[64];
                    extern int snprintf(char *, unsigned int, const char *, ...);
                    snprintf(line, sizeof(line), "Intel BAR%u MMIO %08x",
                             bar, value & ~15u);
                    kernel_usb_status_line("GPU", line);
                }
                if (type == 2u && bar < 5) {
                    uint32_t high = dev->header.u.h00.bar[bar + 1];
                    printf("[intel-gpu] BAR%u 64-bit base=%08x%08x\n",
                           bar, high, value & ~15u);
                    ++bar;
                }
            }
        }
        printf("[intel-gpu] safe probe complete; display engine not programmed\n");
    }
    if (!found)
        printf("[intel-gpu] supported HD 620/UHD 610 IDs not found\n");
}
