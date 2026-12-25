#ifndef HILLSON_HP_M30W_PWG_H
#define HILLSON_HP_M30W_PWG_H

#include "types.h"
#include "net_tcp_client.h"

/* Prepare one A4 monochrome PWG Raster document.  The returned size includes
 * the four-byte PWG sync word, the 1796-byte page header and compressed rows.
 * The formatter owns one static workspace and must be serialized by caller. */
uint32_t hp_m30w_pwg_prepare(const char *text, uint32_t text_length,
                             uint32_t dpi);

/* Send the document most recently prepared by hp_m30w_pwg_prepare(). */
int hp_m30w_pwg_send(struct net_tcp_client *client,
                     uint32_t timeout_ticks);

uint32_t hp_m30w_pwg_width(void);
uint32_t hp_m30w_pwg_height(void);
uint32_t hp_m30w_pwg_dpi(void);

#endif
