#include "printer_log.h"
#include "netdebug.h"

static int printer_log_ready;

void printer_log_enable(void)
{
    if (!printer_log_ready) {
        netdebug_init();
        printer_log_ready = 1;
    }

    /* Reassert the destination and enabled state for every printer command. */
    /* User-configured remote log collector: 192.168.0.104:9999. */
    netdebug_set_dest(0xC0A80068u, 9999);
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
