#ifndef HILLSON_DRIVER_PRINTER_LOG_H
#define HILLSON_DRIVER_PRINTER_LOG_H

/* Enable the printer UDP diagnostic stream.  Messages are broadcast to UDP
 * port 9999 so a receiver on the same LAN can capture them without the OS
 * knowing the receiver's address. */
void printer_log_enable(void);

#endif
