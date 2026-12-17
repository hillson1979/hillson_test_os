#include "agent.h"
#include "libuser.h"

int deepseek_api_request(const char *bridge_ip, int bridge_port,
                         uint32_t request_id, const char *prompt,
                         char *answer, int answer_capacity)
{
    char packet[512];
    int n = 0;
    if (!bridge_ip || !prompt || !answer || answer_capacity < 2) return -1;
    while (prompt[n] && n < (int)sizeof(packet) - 9) ++n;
    if (prompt[n]) return -2;
    packet[0]='H'; packet[1]='A'; packet[2]='I'; packet[3]='1';
    packet[4]=(char)(request_id>>24); packet[5]=(char)(request_id>>16);
    packet[6]=(char)(request_id>>8); packet[7]=(char)request_id;
    for (int i=0; i<n; ++i) packet[8+i]=prompt[i];
    if (net_set_device("wlan1") < 0 || net_bind_udp(45001) < 0) return -3;
    if (net_send_udp(bridge_ip, bridge_port, packet, n+8) < 0) return -4;
    for (int tries=0; tries<180; ++tries) {
        char reply[1400];
        (void)net_poll_rx();
        int got=net_recv_udp(reply, sizeof(reply));
        if (got>8 && reply[0]=='H' && reply[1]=='A' && reply[2]=='I' && reply[3]=='1') {
            int len=got-8; if (len>=answer_capacity) len=answer_capacity-1;
            for (int i=0;i<len;++i) answer[i]=reply[8+i];
            answer[len]=0; return len;
        }
        yield();
    }
    answer[0]=0; return -5;
}
