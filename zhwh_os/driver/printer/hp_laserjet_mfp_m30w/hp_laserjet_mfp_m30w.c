#include "hp_laserjet_mfp_m30w.h"

static const struct hp_m30w_capabilities capabilities = {
    600, 600, 1, 1, 1, 1
};

int hp_laserjet_mfp_m30w_init_at(const char *host, uint16_t port,
                                 const char *path)
{
    struct printer_endpoint endpoint;
    uint32_t i;

    if (!host || !host[0] || !path || !path[0] || port == 0)
        return PRINTER_ERR_ARGUMENT;

    printer_init();

    for (i = 0; i + 1 < sizeof(endpoint.name) &&
                "HP LaserJet MFP M30w"[i]; ++i)
        endpoint.name[i] = "HP LaserJet MFP M30w"[i];
    endpoint.name[i] = '\0';

    for (i = 0; i + 1 < sizeof(endpoint.host) && host[i]; ++i)
        endpoint.host[i] = host[i];
    if (host[i])
        return PRINTER_ERR_ARGUMENT;
    endpoint.host[i] = '\0';

    for (i = 0; i + 1 < sizeof(endpoint.path) && path[i]; ++i)
        endpoint.path[i] = path[i];
    if (path[i])
        return PRINTER_ERR_ARGUMENT;
    endpoint.path[i] = '\0';

    endpoint.port = port;
    return printer_configure(&endpoint);
}

int hp_laserjet_mfp_m30w_init(void)
{
    return hp_laserjet_mfp_m30w_init_at(HP_M30W_DEFAULT_HOST,
                                        HP_M30W_DEFAULT_PORT,
                                        HP_M30W_DEFAULT_PATH);
}

const struct hp_m30w_capabilities *hp_laserjet_mfp_m30w_capabilities(void)
{
    return &capabilities;
}
