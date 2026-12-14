#include <iostream>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <cstring>
#include <fstream>
#include <sstream>
#include <vector>
#include <string>
#include <thread>
#include <atomic>
#include <random>
#include <filesystem>
#include <algorithm>
#include <csignal>
#include "include/nlohmann/json.hpp"

using json = nlohmann::json;
namespace fs = std::filesystem;

// ─────────────────────────────────────────────
// Socket helpers
// ─────────────────────────────────────────────
int connect_to_server(const std::string& ip, int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;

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

bool send_all(int fd, const char* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t s = send(fd, data + sent, len - sent, 0);
        if (s <= 0) return false;
        sent += (size_t)s;
    }
    return true;
}

// Read one header line up to '\n' (1 byte at a time so body bytes stay in socket buffer)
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

bool recv_exact(int fd, char* buf, long n) {
    long received = 0;
    while (received < n) {
        ssize_t r = recv(fd, buf + received, n - received, 0);
        if (r <= 0) return false;
        received += r;
    }
    return true;
}

// ─────────────────────────────────────────────
// Protocol exchanges (Page 2)
// ─────────────────────────────────────────────

// PUT exchange: C->S "PUT <name> <bytes>\n", S->C "OK 0\n", C->S <bytes>, S->C "OK 0\n"
bool do_put_memory(const std::string& ip, int port, const std::string& wire_name, const std::string& content, std::string& err_out) {
    int fd = connect_to_server(ip, port);
    if (fd < 0) {
        err_out = "connection failed";
        return false;
    }

    std::string req_hdr = "PUT " + wire_name + " " + std::to_string(content.size()) + "\n";
    if (!send_all(fd, req_hdr.data(), req_hdr.size())) {
        err_out = "failed to send PUT header";
        close(fd);
        return false;
    }

    std::string resp1;
    if (!read_line(fd, resp1) || resp1.rfind("OK ", 0) != 0) {
        err_out = resp1.empty() ? "connection closed waiting for first PUT ack" : resp1;
        close(fd);
        return false;
    }

    if (!content.empty() && !send_all(fd, content.data(), content.size())) {
        err_out = "failed to send PUT body";
        close(fd);
        return false;
    }

    std::string resp2;
    if (!read_line(fd, resp2) || resp2.rfind("OK ", 0) != 0) {
        err_out = resp2.empty() ? "connection closed waiting for final PUT ack" : resp2;
        close(fd);
        return false;
    }

    close(fd);
    return true;
}

// GET exchange: C->S "GET <name>\n", S->C "OK <size>\n", S->C <size bytes>
bool do_get(const std::string& ip, int port, const std::string& wire_name, bool write_to_disk, std::string& err_out) {
    int fd = connect_to_server(ip, port);
    if (fd < 0) {
        err_out = "connection failed";
        return false;
    }

    std::string req_hdr = "GET " + wire_name + "\n";
    if (!send_all(fd, req_hdr.data(), req_hdr.size())) {
        err_out = "failed to send GET header";
        close(fd);
        return false;
    }

    std::string resp;
    if (!read_line(fd, resp)) {
        err_out = "connection closed before GET response header";
        close(fd);
        return false;
    }

    if (resp.rfind("OK ", 0) != 0) {
        err_out = resp;
        close(fd);
        return false;
    }

    long byte_count = -1;
    try {
        byte_count = std::stol(resp.substr(3));
    } catch (...) {
        err_out = "invalid byte count in OK response: " + resp;
        close(fd);
        return false;
    }

    std::vector<char> buf(byte_count);
    if (byte_count > 0 && !recv_exact(fd, buf.data(), byte_count)) {
        err_out = "short read on GET response body";
        close(fd);
        return false;
    }

    close(fd);

    if (write_to_disk) {
        // A3: get writes to the current directory under the wire name
        std::ofstream out(wire_name, std::ios::binary);
        if (!out.is_open()) {
            err_out = "cannot write file to current directory: " + wire_name;
            return false;
        }
        if (byte_count > 0) {
            out.write(buf.data(), byte_count);
        }
        out.close();
    }

    return true;
}

// ─────────────────────────────────────────────
// Workload file entry for `load`
// ─────────────────────────────────────────────
struct WorkloadFile {
    std::string wire_name;
    std::string content;
};

int main(int argc, char* argv[]) {
    std::signal(SIGPIPE, SIG_IGN);

    std::string config_path = "config.json";
    int num_requests        = -1;
    bool requests_supplied  = false;
    std::vector<std::string> pos_args;

    for (int i = 1; i < argc; i++) {
        std::string arg = argv[i];
        if (arg == "--config" && i + 1 < argc) {
            config_path = argv[++i];
        } else if (arg == "--requests" && i + 1 < argc) {
            try {
                num_requests = std::stoi(argv[++i]);
                requests_supplied = true;
            } catch (...) {
                std::cerr << "error: invalid --requests value" << std::endl;
                return 1;
            }
        } else if (arg.rfind("--", 0) == 0) {
            std::cerr << "error: unknown or incomplete flag '" << arg << "'" << std::endl;
            return 1;
        } else {
            pos_args.push_back(arg);
        }
    }

    if (pos_args.size() != 2) {
        std::cerr << "usage:\n"
                  << "  ./client put <local-path> [--config <path>]\n"
                  << "  ./client get <name> [--config <path>]\n"
                  << "  ./client load <workload-dir> --requests <N> [--config <path>]" << std::endl;
        return 1;
    }

    std::string op     = pos_args[0];
    std::string target = pos_args[1];

    if (op != "put" && op != "get" && op != "load") {
        std::cerr << "error: unknown operation '" << op << "' (expected put, get, or load)" << std::endl;
        return 1;
    }

    // Validate --requests flag (A3: required by load and rejected otherwise)
    if (op == "load" && (!requests_supplied || num_requests <= 0)) {
        std::cerr << "error: --requests <N> (> 0) is required for 'load'" << std::endl;
        return 1;
    }
    if (op != "load" && requests_supplied) {
        std::cerr << "error: --requests is only allowed with 'load'" << std::endl;
        return 1;
    }

    // ── Read and validate config.json (Page 2) ────────
    std::ifstream cf(config_path);
    if (!cf.is_open()) {
        std::cerr << "error: cannot open config file '" << config_path << "'" << std::endl;
        return 1;
    }

    json config;
    try {
        config = json::parse(cf);
    } catch (const std::exception& e) {
        std::cerr << "error: malformed JSON in config file: " << e.what() << std::endl;
        return 1;
    }

    if (!config.is_object() || !config.contains("server") || !config["server"].is_object()) {
        std::cerr << "error: missing or invalid required field 'server'" << std::endl;
        return 1;
    }
    const auto& srv = config["server"];
    if (!srv.contains("ip") || !srv["ip"].is_string()) {
        std::cerr << "error: missing or invalid required field 'server.ip'" << std::endl;
        return 1;
    }
    if (!srv.contains("port") || !srv["port"].is_number_integer()) {
        std::cerr << "error: missing or invalid required field 'server.port'" << std::endl;
        return 1;
    }
    if (!srv.contains("server_threads") || !srv["server_threads"].is_number_integer()) {
        std::cerr << "error: missing or invalid required field 'server.server_threads'" << std::endl;
        return 1;
    }
    if (!srv.contains("client_threads") || !srv["client_threads"].is_number_integer()) {
        std::cerr << "error: missing or invalid required field 'server.client_threads'" << std::endl;
        return 1;
    }

    std::string server_ip = srv["ip"];
    int server_port       = srv["port"];
    int client_threads    = srv["client_threads"];

    // ── Operation 1: PUT <local-path> (A2, A3) ────────
    if (op == "put") {
        std::ifstream in(target, std::ios::binary);
        if (!in.is_open()) {
            std::cerr << "error: cannot open local file '" << target << "'" << std::endl;
            return 1;
        }
        std::ostringstream ss;
        ss << in.rdbuf();
        std::string content = ss.str();
        in.close();

        // Send only the base name on the wire (A2)
        std::string wire_name = fs::path(target).filename().string();
        std::string err;
        if (!do_put_memory(server_ip, server_port, wire_name, content, err)) {
            std::cerr << err << std::endl;
            return 1;
        }
        return 0;
    }

    // ── Operation 2: GET <name> (A2, A3) ──────────────
    if (op == "get") {
        std::string err;
        if (!do_get(server_ip, server_port, target, true, err)) {
            std::cerr << err << std::endl;
            return 1;
        }
        return 0;
    }

    // ── Operation 3: LOAD <workload-dir> (A4) ─────────
    if (!fs::exists(target) || !fs::is_directory(target)) {
        std::cerr << "error: workload directory '" << target << "' does not exist" << std::endl;
        return 1;
    }

    std::vector<WorkloadFile> files;
    for (const auto& entry : fs::directory_iterator(target)) {
        if (entry.is_regular_file()) {
            std::ifstream in(entry.path(), std::ios::binary);
            if (!in.is_open()) continue;
            std::ostringstream ss;
            ss << in.rdbuf();
            files.push_back({entry.path().filename().string(), ss.str()});
        }
    }

    // Sort by filename for deterministic seeding order
    std::sort(files.begin(), files.end(),
        [](const WorkloadFile& a, const WorkloadFile& b) {
            return a.wire_name < b.wire_name;
        });

    if (files.empty()) {
        std::cerr << "error: workload directory '" << target << "' contains no regular files" << std::endl;
        return 1;
    }

    // Step 1 of A4: Seed the server by PUTting every file in the workload directory once
    for (const auto& wf : files) {
        std::string err;
        if (!do_put_memory(server_ip, server_port, wf.wire_name, wf.content, err)) {
            std::cerr << "error seeding file '" << wf.wire_name << "': " << err << std::endl;
            return 1;
        }
    }

    // Step 2 of A4: Issue N requests from a shared counter across client_threads concurrent threads
    std::atomic<int> counter(0);

    auto worker_fn = [&](unsigned int thread_idx) {
        std::mt19937 rng(std::random_device{}() ^ (thread_idx * 2654435761U));
        std::uniform_int_distribution<size_t> file_dist(0, files.size() - 1);
        std::uniform_int_distribution<int> op_dist(0, 1); // 0 = GET, 1 = PUT (equal probability)

        while (true) {
            int idx = counter.fetch_add(1);
            if (idx >= num_requests) break;

            const auto& wf = files[file_dist(rng)];
            int choice = op_dist(rng);
            std::string err;

            // Closed-loop: wait for complete response before issuing the next request
            if (choice == 0) {
                do_get(server_ip, server_port, wf.wire_name, false, err);
            } else {
                do_put_memory(server_ip, server_port, wf.wire_name, wf.content, err);
            }
        }
    };

    std::vector<std::thread> threads;
    threads.reserve(client_threads);
    for (int t = 0; t < client_threads; t++) {
        threads.emplace_back(worker_fn, (unsigned int)(t + 1));
    }
    for (auto& th : threads) {
        if (th.joinable()) th.join();
    }

    // A4: "All metrics come from the server's CSV (A23); the client reports nothing."
    return 0;
}
