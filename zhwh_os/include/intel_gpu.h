#ifndef ZHWH_INTEL_GPU_H
#define ZHWH_INTEL_GPU_H

#include "stdint.h"
#include "pci.h"

void intel_gpu_probe(pci_dev_t **devices, unsigned int count);

#endif
