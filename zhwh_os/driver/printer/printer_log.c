#include "printer_log.h"
#include "netdebug.h"

static int printer_log_ready;

void printer_log_enable(void)
{
    if (printer_log_ready)
        return;
    netdebug_init();
    netdebug_set_dest(0xffffffffu, 9999);
    netdebug_set_level(NETDEBUG_LEVEL_DEBUG);
    netdebug_enable(1);
    printer_log_ready = 1;
    netdebug_info("[printer] UDP diagnostics enabled on broadcast port 9999\n");
}
