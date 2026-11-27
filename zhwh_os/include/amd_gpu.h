#ifndef ZHWH_AMD_GPU_H
#define ZHWH_AMD_GPU_H
#include "stdint.h"
#include "pci.h"
void amd_gpu_probe(pci_dev_t **devices, unsigned int count);
#endif
