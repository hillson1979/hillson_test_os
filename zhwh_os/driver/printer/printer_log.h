#ifndef HILLSON_DRIVER_PRINTER_LOG_H
#define HILLSON_DRIVER_PRINTER_LOG_H

/* Enable the printer UDP diagnostic stream.  Messages are sent to the
 * configured remote collector at 192.168.0.104:9999. */
void printer_log_enable(void);

/* Retry queued UDP diagnostics after the network driver has made progress. */
void printer_log_poll(void);

#endif
