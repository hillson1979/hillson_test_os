#ifndef HILLSON_HP_LASERJET_MFP_M30W_H
#define HILLSON_HP_LASERJET_MFP_M30W_H

#include "../printer.h"

#define HP_M30W_DEFAULT_HOST "192.168.0.107"
#define HP_M30W_DEFAULT_PORT 3911
#define HP_M30W_DEFAULT_PATH "/"

struct hp_m30w_capabilities {
    uint16_t horizontal_dpi;
    uint16_t vertical_dpi;
    uint8_t monochrome;
    uint8_t duplex;
    uint8_t a4;
    uint8_t pclm_s;
};

/* Configure the common printer layer for the endpoint discovered by Windows. */
int hp_laserjet_mfp_m30w_init(void);

/* Configure another address while retaining this model's identity. */
int hp_laserjet_mfp_m30w_init_at(const char *host, uint16_t port,
                                 const char *path);

const struct hp_m30w_capabilities *hp_laserjet_mfp_m30w_capabilities(void);
int hp_laserjet_mfp_m30w_print_test_page(void);
int hp_laserjet_mfp_m30w_print_test_page_at(uint32_t address, uint16_t port,
                                            const char *path);
int hp_laserjet_mfp_m30w_print_text_at(uint32_t address, uint16_t port,
                                       const char *path, const char *text,
                                       uint32_t length);

#endif
