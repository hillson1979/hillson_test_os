#ifndef HILLSON_PRINTER_DISCOVERY_H
#define HILLSON_PRINTER_DISCOVERY_H

#include "types.h"

#define PRINTER_DISCOVERY_MAX 8

struct printer_discovered {
    char name[64];
    char host[64];
    char path[96];
    uint32_t address;
    uint16_t port;
    uint8_t secure;
};

int printer_discovery_scan(uint32_t timeout_ticks);
int printer_discovery_count(void);
int printer_discovery_get(int index, struct printer_discovered *result);
void printer_discovery_clear(void);

#endif
