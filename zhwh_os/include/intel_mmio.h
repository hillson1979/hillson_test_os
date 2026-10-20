#ifndef ZHWH_INTEL_MMIO_H
#define ZHWH_INTEL_MMIO_H
#include "stdint.h"
#include "pci.h"
int intel_mmio_probe_device(pci_dev_t *dev);
#endif
