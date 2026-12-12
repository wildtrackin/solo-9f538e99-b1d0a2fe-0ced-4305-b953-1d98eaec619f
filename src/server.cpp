// ============================================================================
// server.cpp — HTTP 服务：POST /exposure
//   请求:  {"precool_ms": 200, "saturation_g_m3": 12}
//   响应:  粗算/细算无水时段 + 最早开拍时刻（JSON）
// 另提供 GET /health。轻量实现（POSIX socket，每连接一线程），直接链接求解库。
// ============================================================================
#include "exposure.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

namespace {

constexpr size_t kMaxRequest = 1 << 20; // 1 MiB

// 在 JSON 文本中查找键并解析其后的整数值（支持若干别名）。
bool find_int(const std::string& body, const char* const* keys, size_t nkeys, int& out) {
    for (size_t k = 0; k < nkeys; k++) {
        std::string pat = std::string("\"") + keys[k] + "\"";
        size_t p = body.find(pat);
        if (p == std::string::npos) continue;
        p = body.find(':', p + pat.size());
        if (p == std::string::npos) continue;
        p++;
        while (p < body.size() && (body[p] == ' ' || body[p] == '\t' || body[p] == '\r' || body[p] == '\n')) p++;
        char* end = nullptr;
        long v = std::strtol(body.c_str() + p, &end, 10);
        if (end == body.c_str() + p) continue; // 不是数字，尝试下一个键
        out = (int)v;
        return true;
    }
    return false;
}

void append_interval(std::string& s, const char* name, const exposure::Interval& iv) {
    char buf[512];
    s += "    \"";
    s += name;
    s += "\": {\n";
    std::snprintf(buf, sizeof buf, "      \"dried\": %s,\n", iv.dried ? "true" : "false");
    s += buf;
    if (iv.dried) {
        std::snprintf(buf, sizeof buf, "      \"dry_start_ms\": %.2f,\n", iv.t_dry_ms);
        s += buf;
        double dry_end = iv.rewet ? iv.t_rewet_ms : 2000.0;
        std::snprintf(buf, sizeof buf, "      \"dry_end_ms\": %.2f,\n", dry_end);
        s += buf;
        std::snprintf(buf, sizeof buf, "      \"dry_duration_ms\": %.2f,\n", dry_end - iv.t_dry_ms);
        s += buf;
    } else {
        s += "      \"dry_start_ms\": null,\n      \"dry_end_ms\": null,\n      \"dry_duration_ms\": 0.0,\n";
    }
    std::snprintf(buf, sizeof buf, "      \"extends_beyond_window\": %s\n",
                  iv.extends_beyond ? "true" : "false");
    s += buf;
    s += "    }";
}

std::string build_report_json(int precool, int sat, const exposure::Report& rep, double elapsed_ms) {
    std::string s;
    char buf[1024];
    s += "{\n";
    std::snprintf(buf, sizeof buf,
                  "  \"precool_ms\": %d,\n  \"saturation_g_m3\": %d,\n"
                  "  \"burst_ms\": 40,\n  \"window_ms\": 2000,\n",
                  precool, sat);
    s += buf;
    s += "  \"intervals\": {\n";
    append_interval(s, "coarse", rep.coarse);
    s += ",\n";
    append_interval(s, "fine", rep.fine);
    s += "\n  },\n";
    std::snprintf(buf, sizeof buf, "  \"can_shoot\": %s,\n", rep.can_shoot ? "true" : "false");
    s += buf;
    if (rep.can_shoot) {
        std::snprintf(buf, sizeof buf, "  \"earliest_shoot_ms\": %.2f,\n", rep.earliest_shoot_ms);
    } else {
        std::snprintf(buf, sizeof buf, "  \"earliest_shoot_ms\": null,\n");
    }
    s += buf;
    if (!rep.fine.dried) {
        s += "  \"message\": \"升温后2秒内窗面水膜未蒸干，无法开拍。\",\n";
    } else if (!rep.can_shoot) {
        double dur = (rep.fine.rewet ? rep.fine.t_rewet_ms : 2000.0) - rep.fine.t_dry_ms;
        std::snprintf(buf, sizeof buf,
                      "  \"message\": \"无水时段仅%.1f ms（%.1f~%.1f ms），不足40 ms，连拍拍不满。\",\n",
                      dur, rep.fine.t_dry_ms, rep.fine.rewet ? rep.fine.t_rewet_ms : 2000.0);
        s += buf;
    } else {
        std::snprintf(buf, sizeof buf,
                      "  \"message\": \"最早可于 %.2f ms 开拍，无水时段满足40 ms连拍。\",\n",
                      rep.earliest_shoot_ms);
        s += buf;
    }
    std::snprintf(buf, sizeof buf,
                  "  \"solver\": {\"fine\": \"CN+解析BL启动, Richardson(N=800,1600), dt=10us\", "
                  "\"coarse\": \"CN+解析BL启动, N=192, dt=25us\", \"compute_ms\": %.1f},\n",
                  elapsed_ms);
    s += buf;
    s += "  \"status\": 0\n}\n";
    return s;
}

void send_all(int fd, const std::string& data) {
    size_t off = 0;
    while (off < data.size()) {
        ssize_t n = ::send(fd, data.data() + off, data.size() - off, MSG_NOSIGNAL);
        if (n <= 0) return;
        off += (size_t)n;
    }
}

void respond(int fd, int code, const char* reason, const std::string& body) {
    char head[256];
    std::snprintf(head, sizeof head,
                  "HTTP/1.1 %d %s\r\nContent-Type: application/json; charset=utf-8\r\n"
                  "Content-Length: %zu\r\nConnection: close\r\n\r\n",
                  code, reason, body.size());
    send_all(fd, head);
    send_all(fd, body);
}

void handle_request(int fd) {
    // 读取完整请求（头 + 按 Content-Length 读取正文）
    std::string req;
    req.reserve(4096);
    char buf[8192];
    size_t header_end = std::string::npos;
    while (req.size() < kMaxRequest) {
        ssize_t n = ::recv(fd, buf, sizeof buf, 0);
        if (n <= 0) break;
        req.append(buf, (size_t)n);
        header_end = req.find("\r\n\r\n");
        if (header_end != std::string::npos) break;
    }
    if (header_end == std::string::npos) { respond(fd, 400, "Bad Request", "{\"error\":\"malformed request\"}\n"); return; }

    // 请求行
    size_t line_end = req.find("\r\n");
    std::string reqline = req.substr(0, line_end);
    char method[16] = {0}, path[256] = {0};
    std::sscanf(reqline.c_str(), "%15s %255s", method, path);

    // Content-Length
    size_t content_length = 0;
    {
        std::string headers = req.substr(line_end, header_end - line_end);
        std::string key = "Content-Length:";
        size_t p = headers.find(key);
        if (p != std::string::npos) content_length = (size_t)std::strtoul(headers.c_str() + p + key.size(), nullptr, 10);
    }
    std::string body = req.substr(header_end + 4);
    while (body.size() < content_length) {
        ssize_t n = ::recv(fd, buf, sizeof buf, 0);
        if (n <= 0) break;
        body.append(buf, (size_t)n);
        if (body.size() > kMaxRequest) break;
    }
    body.resize(content_length);

    std::string p = path;
    if (p == "/health") {
        respond(fd, 200, "OK", "{\"status\":\"ok\"}\n");
        return;
    }
    if (p != "/exposure") {
        respond(fd, 404, "Not Found", "{\"error\":\"not found\"}\n");
        return;
    }
    if (std::strcmp(method, "POST") != 0) {
        respond(fd, 405, "Method Not Allowed", "{\"error\":\"use POST\"}\n");
        return;
    }

    int precool = 0, sat = 0;
    const char* precool_keys[] = {"precool_ms", "precool", "t_precool_ms", "pre_cool_ms"};
    const char* sat_keys[] = {"saturation_g_m3", "saturation", "sat", "c_sat"};
    bool ok1 = find_int(body, precool_keys, 4, precool);
    bool ok2 = find_int(body, sat_keys, 4, sat);
    if (!ok1 || !ok2) {
        respond(fd, 400, "Bad Request",
                "{\"error\":\"missing fields: need integer precool_ms (150..500) and saturation_g_m3 (11..14)\"}\n");
        return;
    }
    if (precool < 150 || precool > 500 || sat < 11 || sat > 14) {
        respond(fd, 400, "Bad Request",
                "{\"error\":\"out of range: precool_ms must be 150..500, saturation_g_m3 must be 11..14\"}\n");
        return;
    }

    auto t0 = std::chrono::steady_clock::now();
    exposure::Report rep = exposure::analyze(precool, sat);
    auto t1 = std::chrono::steady_clock::now();
    double elapsed = std::chrono::duration<double, std::milli>(t1 - t0).count();
    std::fprintf(stderr, "[exposure] precool=%d sat=%d -> dry=%.2f..%.2f ms can_shoot=%d (%.0f ms)\n",
                 precool, sat,
                 rep.fine.dried ? rep.fine.t_dry_ms : -1.0,
                 rep.fine.rewet ? rep.fine.t_rewet_ms : -1.0,
                 (int)rep.can_shoot, elapsed);
    respond(fd, 200, "OK", build_report_json(precool, sat, rep, elapsed));
}

} // namespace

int main() {
    const char* port_env = std::getenv("EXPOSURE_PORT");
    int port = port_env ? std::atoi(port_env) : 8080;

    int srv = ::socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) { std::perror("socket"); return 1; }
    int one = 1;
    ::setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons((uint16_t)port);
    if (::bind(srv, (sockaddr*)&addr, sizeof addr) < 0) { std::perror("bind"); return 1; }
    if (::listen(srv, 64) < 0) { std::perror("listen"); return 1; }
    std::fprintf(stderr, "[exposure] listening on :%d  (solver memory budget %.0f KiB << 8 MiB)\n",
                 port, exposure::estimate_memory_bytes() / 1024.0);

    for (;;) {
        int fd = ::accept(srv, nullptr, nullptr);
        if (fd < 0) continue;
        std::thread([fd] {
            handle_request(fd);
            ::close(fd);
        }).detach();
    }
    return 0;
}
