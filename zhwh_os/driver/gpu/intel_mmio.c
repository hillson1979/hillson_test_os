#include "intel_mmio.h"
#include "highmem_mapping.h"
#include "page.h"
#include "printf.h"

#define PCI_COMMAND 0x04u
extern void kernel_usb_status_line(const char *stage, const char *detail);
extern void usb_log_append(const char *text);

static void mmio_log(const char *text)
{
    usb_log_append(text);
    usb_log_append("\n");
}

static volatile uint32_t *intel_bar0;

static void mmio_log_value(const char *label, uint32_t value)
{
    char line[96];
    extern int snprintf(char *, unsigned int, const char *, ...);
    snprintf(line, sizeof(line), "%s=%08x", label, value);
    mmio_log(line);
}

uint32_t intel_mmio_read32(uint32_t offset)
{
    if (!intel_bar0 || (offset & 3u) || offset >= PAGE_SIZE) return 0xffffffffu;
    return intel_bar0[offset >> 2];
}

int intel_mmio_probe_device(pci_dev_t *dev)
{
    uint32_t bar0;
    volatile uint32_t *mmio0;
    uint16_t command;
    if (!dev || dev->header.vendor_id != 0x8086u) return -1;
    bar0 = dev->header.u.h00.bar[0] & ~0x0fu;
    if (!bar0) return -1;
    if (((dev->header.u.h00.bar[0] >> 1) & 3u) == 2u &&
        dev->header.u.h00.bar[1] != 0) {
        mmio_log("[intel-mmio] BAR0 above 4GiB unsupported by 32-bit mapper");
        return -4;
    }
    command = pci_read_config_word(dev->bus_id, dev->dev_id,
                                   dev->fn_id, PCI_COMMAND);
    if (!(command & 2u)) {
        printf("[intel-mmio] memory BAR disabled; read-only probe skipped\n");
        mmio_log("[intel-mmio] memory BAR disabled; probe skipped");
        return -2;
    }
    mmio_log("[intel-mmio] BAR0 mapping start");
    kernel_usb_status_line("GPU", "Intel BAR0 MMIO map start");
    mmio0 = (volatile uint32_t *)map_highmem_physical(bar0, PAGE_SIZE, 0x10);
    if (!mmio0) {
        printf("[intel-mmio] BAR0 mapping failed phys=%08x\n", bar0);
        mmio_log("[intel-mmio] BAR0 mapping failed");
        kernel_usb_status_line("GPU", "Intel BAR0 MMIO map failed");
        return -3;
    }
    intel_bar0 = mmio0;
    mmio_log("[intel-mmio] BAR0 mapping complete");
    kernel_usb_status_line("GPU", "Intel BAR0 mapped; read register");
    {
        uint32_t register_value = intel_mmio_read32(0);
        char line[96];
        extern int snprintf(char *, unsigned int, const char *, ...);
        printf("[intel-mmio] BAR0 first dword=%08x\n", register_value);
        snprintf(line, sizeof(line), "[intel-mmio] BAR0 first dword=%08x",
                 register_value);
        mmio_log(line);
        mmio_log_value("[intel-mmio] BAR0 offset0", register_value);
    }
    printf("[intel-mmio] read-only MMIO probe complete\n");
    kernel_usb_status_line("GPU", "Intel BAR0 MMIO read OK");
    return 0;
}
