#include <arpa/inet.h>
#include <curl/curl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>

static constexpr unsigned short kListenPort = 7777;
static constexpr unsigned short kReplyPort = 45001;
static constexpr size_t kMaxDatagram = 1400;

static size_t collect_body(char *data, size_t size, size_t count, void *opaque)
{
    std::string *body = static_cast<std::string *>(opaque);
    size_t bytes = size * count;
    if (body->size() + bytes > 1024 * 1024) return 0;
    body->append(data, bytes);
    return bytes;
}

static std::string json_escape(const std::string &input)
{
    std::string out;
    for (unsigned char c : input) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                static const char hex[] = "0123456789abcdef";
                out += "\\u00"; out += hex[c >> 4]; out += hex[c & 15];
            } else out += static_cast<char>(c);
        }
    }
    return out;
}

static bool json_string_at(const std::string &json, size_t quote, std::string &out)
{
    if (quote >= json.size() || json[quote] != '"') return false;
    out.clear();
    for (size_t i = quote + 1; i < json.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(json[i]);
        if (c == '"') return true;
        if (c != '\\') { out += static_cast<char>(c); continue; }
        if (++i >= json.size()) return false;
        switch (json[i]) {
        case '"': out += '"'; break;
        case '\\': out += '\\'; break;
        case '/': out += '/'; break;
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'n': out += '\n'; break;
        case 'r': out += '\r'; break;
        case 't': out += '\t'; break;
        default: return false; // llama-server answers are UTF-8; reject unsupported escapes.
        }
    }
    return false;
}

static bool extract_content(const std::string &json, std::string &content)
{
    size_t key = json.find("\"content\"");
    if (key == std::string::npos) return false;
    size_t colon = json.find(':', key + 9);
    size_t quote = colon == std::string::npos ? colon : json.find('"', colon + 1);
    return quote != std::string::npos && json_string_at(json, quote, content);
}

static bool ask_granite(const std::string &prompt, std::string &answer)
{
    const char *url = std::getenv("GRANITE_API_URL");
    const char *model = std::getenv("GRANITE_MODEL");
    if (!url) url = "http://127.0.0.1:8080/v1/chat/completions";
    if (!model) model = "granite";
    std::string request = "{\"model\":\"" + json_escape(model) +
        "\",\"messages\":[{\"role\":\"user\",\"content\":\"" +
        json_escape(prompt) + "\"}],\"max_tokens\":256,\"stream\":false}";
    std::string response;
    CURL *curl = curl_easy_init();
    if (!curl) { answer = "[bridge] libcurl initialization failed"; return false; }
    struct curl_slist *headers = nullptr;
    headers = curl_slist_append(headers, "Content-Type: application/json");
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, request.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(request.size()));
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, collect_body);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 120L);
    CURLcode rc = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    if (rc != CURLE_OK) {
        answer = std::string("[bridge] llama-server request failed: ") + curl_easy_strerror(rc);
        return false;
    }
    if (status < 200 || status >= 300) {
        answer = "[bridge] llama-server HTTP status " + std::to_string(status);
        return false;
    }
    if (!extract_content(response, answer)) {
        answer = "[bridge] could not parse llama-server chat response";
        return false;
    }
    return true;
}

int main()
{
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        std::cerr << "libcurl initialization failed\n";
        return 1;
    }
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) { perror("socket"); curl_global_cleanup(); return 1; }
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    local.sin_port = htons(kListenPort);
    if (bind(fd, reinterpret_cast<sockaddr *>(&local), sizeof(local)) < 0) {
        perror("bind UDP 7777"); close(fd); curl_global_cleanup(); return 1;
    }
    const char *url = std::getenv("GRANITE_API_URL");
    if (!url) url = "http://127.0.0.1:8080/v1/chat/completions";
    std::cout << "Granite UDP bridge on 0.0.0.0:" << kListenPort
              << " -> " << url << std::endl;
    for (;;) {
        unsigned char packet[512];
        sockaddr_in peer{};
        socklen_t peer_len = sizeof(peer);
        ssize_t n = recvfrom(fd, packet, sizeof(packet), 0,
                             reinterpret_cast<sockaddr *>(&peer), &peer_len);
        if (n < 8 || std::memcmp(packet, "HAI1", 4) != 0) continue;
        std::string prompt(reinterpret_cast<char *>(packet + 8), static_cast<size_t>(n - 8));
        if (prompt.empty() || prompt.size() > 504) continue;
        std::string answer;
        ask_granite(prompt, answer);
        /* Fit the fixed UDP datagram without cutting a UTF-8 codepoint. */
        if (answer.size() > kMaxDatagram - 8) {
            answer.resize(kMaxDatagram - 8);
            size_t start = answer.size() - 1;
            while (start > 0 &&
                   (static_cast<unsigned char>(answer[start]) & 0xc0) == 0x80)
                --start;
            unsigned char lead = static_cast<unsigned char>(answer[start]);
            size_t need = lead < 0x80 ? 1 : (lead & 0xe0) == 0xc0 ? 2 :
                          (lead & 0xf0) == 0xe0 ? 3 : (lead & 0xf8) == 0xf0 ? 4 : 1;
            if (answer.size() - start < need) answer.resize(start);
        }
        unsigned char reply[kMaxDatagram];
        std::memcpy(reply, packet, 8);
        std::memcpy(reply + 8, answer.data(), answer.size());
        sockaddr_in destination = peer;
        destination.sin_port = htons(kReplyPort);
        sendto(fd, reply, answer.size() + 8, 0,
               reinterpret_cast<sockaddr *>(&destination), sizeof(destination));
        char ip[INET_ADDRSTRLEN] = {};
        inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));
        std::cout << ip << " prompt=" << prompt.size() << " reply=" << answer.size() << std::endl;
    }
}
