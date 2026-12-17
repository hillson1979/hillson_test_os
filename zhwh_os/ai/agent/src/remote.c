#include "agent.h"
#include "libuser.h"
#include "deepseek_api.h"

int ai_agent_remote_request(const char *bridge_ip, int bridge_port,
                            const char *prompt, char *answer, int capacity)
{
    static uint32_t request_id = 0;
    return deepseek_api_request(bridge_ip, bridge_port, ++request_id,
                                prompt, answer, capacity);
}
