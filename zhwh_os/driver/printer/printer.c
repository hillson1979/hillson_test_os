#include "printer.h"
#include "string.h"

struct printer_state {
    struct printer_endpoint endpoint;
    printer_transport_submit_t submit;
    void *transport_context;
    volatile uint32_t busy;
    uint8_t initialized;
    uint8_t configured;
};

static struct printer_state state;

static int copy_text(char *destination, uint32_t capacity, const char *source)
{
    uint32_t i;
    if (!destination || !source || capacity == 0)
        return PRINTER_ERR_ARGUMENT;
    for (i = 0; source[i] != '\0'; ++i) {
        if (i + 1 >= capacity)
            return PRINTER_ERR_ARGUMENT;
        destination[i] = source[i];
    }
    destination[i] = '\0';
    return PRINTER_OK;
}

static int format_valid(enum printer_document_format format)
{
    return format >= PRINTER_FORMAT_PCLM &&
           format <= PRINTER_FORMAT_OCTET_STREAM;
}

static int try_lock(void)
{
    uint32_t value = 1;
    __asm__ volatile("xchgl %0, %1"
                     : "+r"(value), "+m"(state.busy) :: "memory");
    return value == 0;
}

static void unlock(void)
{
    __asm__ volatile("movl $0, %0" : "=m"(state.busy) :: "memory");
}

void printer_init(void)
{
    memset(&state, 0, sizeof(state));
    state.initialized = 1;
}

int printer_configure(const struct printer_endpoint *endpoint)
{
    struct printer_endpoint next;
    if (!state.initialized)
        return PRINTER_ERR_NOT_INITIALIZED;
    if (!endpoint || !endpoint->host[0] || endpoint->port == 0)
        return PRINTER_ERR_ARGUMENT;
    memset(&next, 0, sizeof(next));
    if (copy_text(next.name, sizeof(next.name), endpoint->name) != PRINTER_OK ||
        copy_text(next.host, sizeof(next.host), endpoint->host) != PRINTER_OK ||
        copy_text(next.path, sizeof(next.path),
                  endpoint->path[0] ? endpoint->path : "/") != PRINTER_OK)
        return PRINTER_ERR_ARGUMENT;
    next.port = endpoint->port;
    if (!try_lock())
        return PRINTER_ERR_BUSY;
    state.endpoint = next;
    state.configured = 1;
    unlock();
    return PRINTER_OK;
}

int printer_get_endpoint(struct printer_endpoint *endpoint)
{
    if (!state.initialized)
        return PRINTER_ERR_NOT_INITIALIZED;
    if (!endpoint)
        return PRINTER_ERR_ARGUMENT;
    if (!state.configured)
        return PRINTER_ERR_NOT_CONFIGURED;
    *endpoint = state.endpoint;
    return PRINTER_OK;
}

int printer_set_transport(printer_transport_submit_t submit, void *context)
{
    if (!state.initialized)
        return PRINTER_ERR_NOT_INITIALIZED;
    if (!try_lock())
        return PRINTER_ERR_BUSY;
    state.submit = submit;
    state.transport_context = context;
    unlock();
    return PRINTER_OK;
}

int printer_submit(const struct printer_job *job)
{
    int result;
    if (!state.initialized)
        return PRINTER_ERR_NOT_INITIALIZED;
    if (!state.configured)
        return PRINTER_ERR_NOT_CONFIGURED;
    if (!job || !job->data || job->length == 0 || job->copies == 0 ||
        !format_valid(job->format))
        return PRINTER_ERR_ARGUMENT;
    if (!state.submit)
        return PRINTER_ERR_TRANSPORT_UNAVAILABLE;
    if (!try_lock())
        return PRINTER_ERR_BUSY;
    result = state.submit(&state.endpoint, job, state.transport_context);
    unlock();
    return result == PRINTER_OK ? PRINTER_OK : PRINTER_ERR_TRANSPORT;
}

int printer_print_pcl5_test_page(void)
{
    static const uint8_t page[] = {
        0x1b, 'E',                         /* reset */
        0x1b, '&', 'l', '2', 'A',         /* A4 */
        0x1b, '&', 'l', '0', 'O',         /* portrait */
        0x1b, '(', 's', '1', '2', 'V',
        'H','i','l','l','s','o','n',' ','O','S',' ','p','r','i','n','t','e','r',' ','t','e','s','t','\r','\n',
        0x0c,                              /* form feed */
        0x1b, 'E'
    };
    struct printer_job job;
    job.data = page;
    job.length = sizeof(page);
    job.format = PRINTER_FORMAT_PCL5;
    job.copies = 1;
    job.duplex = 0;
    return printer_submit(&job);
}

const char *printer_status_string(int status)
{
    switch (status) {
    case PRINTER_OK: return "ok";
    case PRINTER_ERR_ARGUMENT: return "invalid argument";
    case PRINTER_ERR_NOT_INITIALIZED: return "printer is not initialized";
    case PRINTER_ERR_NOT_CONFIGURED: return "printer is not configured";
    case PRINTER_ERR_TRANSPORT_UNAVAILABLE: return "printer transport is unavailable";
    case PRINTER_ERR_TRANSPORT: return "printer transport failed";
    case PRINTER_ERR_BUSY: return "printer is busy";
    default: return "unknown printer error";
    }
}
