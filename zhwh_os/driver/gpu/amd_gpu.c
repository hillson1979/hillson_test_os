#include "amd_gpu.h"
#include "printf.h"

#define PCI_VENDOR_AMD 0x1002u
#define PCI_CLASS_DISPLAY 0x03u
#define PCI_SUBCLASS_VGA 0x00u
extern void kernel_usb_status_line(const char *stage, const char *detail);

void amd_gpu_probe(pci_dev_t **devices, unsigned int count)
{
    unsigned int i;
    int found = 0;
    if (!devices) return;
    for (i = 0; i < count; ++i) {
        pci_dev_t *dev = devices[i];
        if (!dev || dev->header.vendor_id != PCI_VENDOR_AMD ||
            dev->header.class != PCI_CLASS_DISPLAY ||
            dev->header.subclass != PCI_SUBCLASS_VGA) continue;
        found = 1;
        printf("[amd-gpu] display device %02x:%02x.%x id=%04x:%04x; probe only\n",
               dev->bus_id, dev->dev_id, dev->fn_id,
               dev->header.vendor_id, dev->header.device_id);
        kernel_usb_status_line("GPU", "AMD display device discovered");
    }
    if (!found) printf("[amd-gpu] no AMD VGA device found\n");
}
