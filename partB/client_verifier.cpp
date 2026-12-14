#include <iostream>
#include <fstream>
#include <sstream>
#include <vector>
#include <string>
#include <thread>
#include <atomic>
#include <mutex>
#include <random>
#include <filesystem>
#include <algorithm>
#include <cstring>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <csignal>
#include "include/nlohmann/json.hpp"

using json = nlohmann::json;
namespace fs = std::filesystem;

struct WorkloadFile {
    std::string wire_name;
    std::string content;
};

// Client-side failure tracking (Rule B14 & B6)
std::atomic<long> g_success{0};
std::atomic<long> g_err_connect{0};       // ERR failed to connect to backend
std::atomic<long> g_err_backend_died{0};  // ERR backend failure
std::atomic<long> g_err_other{0};         // Other ERR messages
std::atomic<long> g_short_read_get{0};    // Socket closed before declared bytes arrived on GET
std::atomic<long> g_closed_mid_put{0};    // Socket closed mid-exchange on PUT

bool send_all(int fd, const char* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t s = send(fd, data + sent, len - sent, MSG_NOSIGNAL);
        if (s <= 0) return false;
        sent += (size_t)s;
    }
    return true;
}

bool read_line(int fd, std::string& line) {
    line.clear();
    char ch;
    while (true) {
        ssize_t r = recv(fd, &ch, 1, 0);
        if (r <= 0) return !line.empty();
        if (ch == '\n') return true;
        line += ch;
    }
}

int connect_to_server(const std::string& ip, int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    struct timeval tv;
    tv.tv_sec  = 5;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port   = htons(port);
    if (inet_pton(AF_INET, ip.c_str(), &addr.sin_addr) <= 0) {
        close(fd);
        return -1;
    }

    if (connect(fd, (sockaddr*)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

void do_verified_get(const std::string& ip, int port, const std::string& name) {
    int fd = connect_to_server(ip, port);
    if (fd < 0) {
        g_err_connect++;
        return;
    }

    std::string req = "GET " + name + "\n";
    if (!send_all(fd, req.data(), req.size())) {
        close(fd);
        g_err_connect++;
        return;
    }

    std::string resp;
    if (!read_line(fd, resp)) {
        close(fd);
        g_short_read_get++;
        return;
    }

    if (resp.rfind("ERR", 0) == 0) {
        if (resp.find("failed to connect") != std::string::npos) g_err_connect++;
        else if (resp.find("backend failure") != std::string::npos) g_err_backend_died++;
        else g_err_other++;
        close(fd);
        return;
    }

    if (resp.rfind("OK ", 0) != 0) {
        g_err_other++;
        close(fd);
        return;
    }

    long declared_size = 0;
    try {
        declared_size = std::stol(resp.substr(3));
    } catch (...) {
        g_err_other++;
        close(fd);
        return;
    }

    long received = 0;
    char buf[16384];
    while (received < declared_size) {
        long to_read = std::min((long)sizeof(buf), declared_size - received);
        ssize_t r = recv(fd, buf, to_read, 0);
        if (r <= 0) break;
        received += r;
    }

    if (received < declared_size) {
        g_short_read_get++; // Rule B6 failure: short read
    } else {
        g_success++;
    }
    close(fd);
}

void do_verified_put(const std::string& ip, int port, const std::string& name, const std::string& content) {
    int fd = connect_to_server(ip, port);
    if (fd < 0) {
        g_err_connect++;
        return;
    }

    std::string req = "PUT " + name + " " + std::to_string(content.size()) + "\n";
    if (!send_all(fd, req.data(), req.size())) {
        close(fd);
        g_err_connect++;
        return;
    }

    std::string resp1;
    if (!read_line(fd, resp1)) {
        close(fd);
        g_closed_mid_put++;
        return;
    }

    if (resp1.rfind("ERR", 0) == 0) {
        if (resp1.find("failed to connect") != std::string::npos) g_err_connect++;
        else if (resp1.find("backend failure") != std::string::npos) g_err_backend_died++;
        else g_err_other++;
        close(fd);
        return;
    }

    if (resp1 != "OK 0") {
        g_err_other++;
        close(fd);
        return;
    }

    // Send payload
    if (!send_all(fd, content.data(), content.size())) {
        close(fd);
        g_closed_mid_put++;
        return;
    }

    // Await second OK 0
    std::string resp2;
    if (!read_line(fd, resp2)) {
        close(fd);
        g_closed_mid_put++;
        return;
    }

    if (resp2 == "OK 0") {
        g_success++;
    } else {
        g_closed_mid_put++;
    }
    close(fd);
}

int main(int argc, char* argv[]) {
    std::signal(SIGPIPE, SIG_IGN);

    std::string config_path = "config.json";
    std::string workload_dir = "../partA/workload";
    int num_requests = 1000;
    std::string out_file = "client_fault_summary.txt";

    for (int i = 1; i < argc; i++) {
        std::string arg = argv[i];
        if (arg == "--config" && i + 1 < argc) {
            config_path = argv[++i];
        } else if (arg == "--workload" && i + 1 < argc) {
            workload_dir = argv[++i];
        } else if (arg == "--requests" && i + 1 < argc) {
            num_requests = std::stoi(argv[++i]);
        } else if (arg == "--out" && i + 1 < argc) {
            out_file = argv[++i];
        }
    }

    // Read config
    std::ifstream cf(config_path);
    if (!cf.is_open()) {
        std::cerr << "error: cannot open " << config_path << std::endl;
        return 1;
    }
    json cfg = json::parse(cf);
    std::string ip = cfg["server"]["ip"];
    int port = cfg["server"]["port"];
    int client_threads = cfg["server"]["client_threads"];

    // Load files
    std::vector<WorkloadFile> files;
    for (const auto& entry : fs::directory_iterator(workload_dir)) {
        if (fs::is_regular_file(entry.status())) {
            std::ifstream f(entry.path(), std::ios::binary);
            std::stringstream ss;
            ss << f.rdbuf();
            files.push_back({entry.path().filename().string(), ss.str()});
        }
    }

    if (files.empty()) {
        std::cerr << "error: no files in workload directory" << std::endl;
        return 1;
    }

    // Seed workload files
    for (const auto& wf : files) {
        do_verified_put(ip, port, wf.wire_name, wf.content);
    }
    g_success = 0; // reset seed count

    std::atomic<int> counter(0);
    auto worker_fn = [&](unsigned int tid) {
        std::mt19937 rng(std::random_device{}() ^ (tid * 2654435761U));
        std::uniform_int_distribution<size_t> file_dist(0, files.size() - 1);
        std::uniform_int_distribution<int> op_dist(0, 1);

        while (true) {
            int idx = counter.fetch_add(1);
            if (idx >= num_requests) break;

            const auto& wf = files[file_dist(rng)];
            int op = op_dist(rng);

            if (op == 0) {
                do_verified_get(ip, port, wf.wire_name);
            } else {
                do_verified_put(ip, port, wf.wire_name, wf.content);
            }
        }
    };

    std::vector<std::thread> threads;
    for (int t = 0; t < client_threads; t++) {
        threads.emplace_back(worker_fn, (unsigned int)(t + 1));
    }
    for (auto& th : threads) {
        if (th.joinable()) th.join();
    }

    long total_succ = g_success.load();
    long c_conn = g_err_connect.load();
    long c_died = g_err_backend_died.load();
    long c_oth  = g_err_other.load();
    long c_get  = g_short_read_get.load();
    long c_put  = g_closed_mid_put.load();
    long total_fail = c_conn + c_died + c_oth + c_get + c_put;

    std::stringstream ss;
    ss << "=== Client-Side Request Outcome Verification (Rule B14) ===\n"
       << "Total Requests Executed:                                    " << (total_succ + total_fail) << "\n"
       << "Total Succeeded:                                            " << total_succ << "\n"
       << "Total Failed:                                               " << total_fail << "\n"
       << "  - ERR 'failed to connect to backend' (ECONNREFUSED):      " << c_conn << "\n"
       << "  - ERR 'backend failure' (died before response bytes):     " << c_died << "\n"
       << "  - Short read on GET body (socket closed mid-stream):      " << c_get << "\n"
       << "  - Abrupt socket close mid-exchange on PUT:                " << c_put << "\n"
       << "  - Other protocol errors:                                  " << c_oth << "\n";

    std::cout << ss.str() << std::endl;

    std::ofstream out(out_file);
    if (out.is_open()) {
        out << ss.str();
    }

    return 0;
}
