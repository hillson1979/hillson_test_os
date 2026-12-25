#ifndef HILLSON_DRIVER_PRINTER_LOG_H
#define HILLSON_DRIVER_PRINTER_LOG_H

/* Enable the printer UDP diagnostic stream.  Messages are sent to the
 * configured remote collector at 192.168.0.105:9999. */
void printer_log_enable(void);

/* Enable diagnostics and discard stale lines from the previous printer
 * command.  Call once at the outer command boundary, not inside a driver. */
void printer_log_begin(void);

/* Retry queued UDP diagnostics after the network driver has made progress. */
void printer_log_poll(void);

/* Immediately attempt one queued UDP line without blocking. */
void printer_log_poll_now(void);

/* Drain a bounded number of final diagnostic lines after a synchronous
 * printer command has completed.  This never waits for network I/O. */
void printer_log_finish(void);

#endif
