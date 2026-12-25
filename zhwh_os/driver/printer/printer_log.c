#include "printer_log.h"
#include "netdebug.h"
#include "net.h"

static int printer_log_ready;

void printer_log_enable(void)
{
    if (!printer_log_ready) {
        netdebug_init();
        printer_log_ready = 1;
    }

    /* Reassert the destination and enabled state for every printer command. */
    /* User-configured remote log collector: 192.168.0.105:9999. */
    netdebug_set_dest(0xC0A80069u, 9999);
    /* netdebug accepts messages whose numeric level is >= min_level.
     * ERROR is zero, so this setting keeps ERROR/WARN/INFO/DEBUG visible. */
    netdebug_set_level(NETDEBUG_LEVEL_ERROR);
    netdebug_enable(1);
}

void printer_log_begin(void)
{
    printer_log_enable();
    netdebug_reset_pending();
}

void printer_log_poll(void)
{
    netdebug_poll();
}

void printer_log_poll_now(void)
{
    netdebug_poll_now();
}

void printer_log_finish(void)
{
    net_device_t *dev = net_device_get_default();
    int i;

    /* One immediate poll sends at most one datagram.  Eight final messages
     * cover parsed status, status-message, response summary, result and the
     * syscall return while staying within the AIC8800DC TX queue depth. */
    for (i = 0; i < 8; ++i) {
        if (dev)
            net_poll_rx(dev);
        arp_pending_poll();
        netdebug_poll_now();
    }
}
