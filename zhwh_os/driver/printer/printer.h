#ifndef HILLSON_DRIVER_PRINTER_H
#define HILLSON_DRIVER_PRINTER_H

#include "types.h"

#define PRINTER_NAME_MAX 64
#define PRINTER_HOST_MAX 64
#define PRINTER_PATH_MAX 96

enum printer_status {
    PRINTER_OK = 0,
    PRINTER_ERR_ARGUMENT = -1,
    PRINTER_ERR_NOT_INITIALIZED = -2,
    PRINTER_ERR_NOT_CONFIGURED = -3,
    PRINTER_ERR_TRANSPORT_UNAVAILABLE = -4,
    PRINTER_ERR_TRANSPORT = -5,
    PRINTER_ERR_BUSY = -6
};

enum printer_document_format {
    PRINTER_FORMAT_PCLM = 1,
    PRINTER_FORMAT_PCL5 = 2,
    PRINTER_FORMAT_PCL6 = 3,
    PRINTER_FORMAT_PDF = 4,
    PRINTER_FORMAT_OCTET_STREAM = 5
};

struct printer_endpoint {
    char name[PRINTER_NAME_MAX];
    char host[PRINTER_HOST_MAX];
    char path[PRINTER_PATH_MAX];
    uint16_t port;
};

struct printer_job {
    const void *data;
    uint32_t length;
    enum printer_document_format format;
    uint16_t copies;
    uint8_t duplex;
};

/*
 * A transport owns connection setup, framing and response validation.  It
 * must return PRINTER_OK only after the complete job has been accepted by the
 * remote printer.  This keeps WSD/IPP/JetDirect policy out of the core API.
 */
typedef int (*printer_transport_submit_t)(const struct printer_endpoint *endpoint,
                                          const struct printer_job *job,
                                          void *context);

void printer_init(void);
int printer_configure(const struct printer_endpoint *endpoint);
int printer_get_endpoint(struct printer_endpoint *endpoint);
int printer_set_transport(printer_transport_submit_t submit, void *context);
int printer_submit(const struct printer_job *job);
int printer_print_pcl5_test_page(void);
const char *printer_status_string(int status);

#endif
