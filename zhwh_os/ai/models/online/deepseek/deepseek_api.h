#ifndef HILLSON_DEEPSEEK_API_H
#define HILLSON_DEEPSEEK_API_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int deepseek_api_request(const char *bridge_ip, int bridge_port,
                         uint32_t request_id, const char *prompt,
                         char *answer, int answer_capacity);
int deepseek_api_begin(const char *bridge_ip, int bridge_port,
                       uint32_t request_id, const char *prompt);
/* Details of the most recent begin/send operation for UI diagnostics. */
int deepseek_api_last_stage(void);
int deepseek_api_last_transport_result(void);
int deepseek_api_socket_fd(void);
int deepseek_api_poll(char *answer, int answer_capacity);

#ifdef __cplusplus
}
#endif

#endif
