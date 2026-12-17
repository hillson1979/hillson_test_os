#ifndef HILLSON_DEEPSEEK_API_H
#define HILLSON_DEEPSEEK_API_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int deepseek_api_request(const char *bridge_ip, int bridge_port,
                         uint32_t request_id, const char *prompt,
                         char *answer, int answer_capacity);

#ifdef __cplusplus
}
#endif

#endif
