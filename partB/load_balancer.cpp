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
#include <mutex>
#include <poll.h>
#include <csignal>
#include <chrono>
#include <iomanip>
#include <algorithm>
#include <memory>
#include "include/nlohmann/json.hpp"

using json = nlohmann::json;

// ─────────────────────────────────────────────
// Backend representation
// ─────────────────────────────────────────────
struct Backend {
    int id;
    std::string ip;
    int port;
    std::atomic<bool> is_healthy{false};
    std::atomic<int>  last_queue_depth{0};
    std::atomic<int>  active_requests{0};
    std::atomic<long> total_forwarded{0};
};

// ─────────────────────────────────────────────
// Global Load Balancer State
// ─────────────────────────────────────────────
std::vector<std::unique_ptr<Backend>> g_backends;
std::string          g_lb_ip;
int                  g_lb_port             = 8000;
int                  g_health_interval_ms  = 1000;
std::string          g_algo                = "probe"; // "probe" | "realtime" | "rr"
std::string          g_health_log_path     = "health.log";

std::atomic<bool>    g_running{true};
std::atomic<int>     g_in_flight_clients{0};
std::atomic<size_t>  g_rr_counter{0};
std::atomic<long>    g_failed_connect{0};
std::atomic<long>    g_failed_backend_died{0};
int                  g_listen_fd           = -1;
std::mutex           g_health_log_mutex;

// ─────────────────────────────────────────────
// Signal handler (B5)
// ─────────────────────────────────────────────
void signal_handler(int) {
    g_running = false;
    if (g_listen_fd >= 0) {
        shutdown(g_listen_fd, SHUT_RDWR);
    }
}

// ─────────────────────────────────────────────
// Networking Helpers
// ─────────────────────────────────────────────
long long now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

bool send_all(int fd, const char* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t s = send(fd, data + sent, len - sent, MSG_NOSIGNAL);
        if (s <= 0) return false;
        sent += (size_t)s;
    }
    return true;
}

int connect_with_timeout(const std::string& ip, int port, int timeout_ms) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    struct timeval tv;
    tv.tv_sec  = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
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

// ─────────────────────────────────────────────
// Health Checker Thread (B7--B10)
// Independent probe thread per backend
// ─────────────────────────────────────────────
void health_worker(int backend_idx) {
    auto& b = *g_backends[backend_idx];
    std::string backend_name = b.ip + ":" + std::to_string(b.port);

    while (g_running) {
        auto t_start = std::chrono::steady_clock::now();
        long long log_time = now_ms();

        int fd = connect_with_timeout(b.ip, b.port, g_health_interval_ms);
        bool probe_ok = false;
        int queue_depth = -1;
        double rtt_ms = 0.0;

        if (fd >= 0) {
            std::string ping = "HEALTH\n";
            if (send_all(fd, ping.data(), ping.size())) {
                std::string line;
                char ch;
                while (recv(fd, &ch, 1, 0) > 0) {
                    if (ch == '\n') break;
                    line += ch;
                }

                auto t_end = std::chrono::steady_clock::now();
                rtt_ms = std::chrono::duration<double, std::milli>(t_end - t_start).count();

                if (line.rfind("OK ", 0) == 0) {
                    try {
                        queue_depth = std::stoi(line.substr(3));
                        probe_ok = true;
                    } catch (...) {
                        probe_ok = false;
                    }
                }
            } else {
                auto t_end = std::chrono::steady_clock::now();
                rtt_ms = std::chrono::duration<double, std::milli>(t_end - t_start).count();
            }
            close(fd);
        } else {
            auto t_end = std::chrono::steady_clock::now();
            rtt_ms = std::chrono::duration<double, std::milli>(t_end - t_start).count();
        }

        // Update backend state
        if (probe_ok) {
            b.is_healthy = true;
            b.last_queue_depth = queue_depth;
        } else {
            b.is_healthy = false;
        }

        // B9: Append to health log CSV
        // timestamp,backend,status,rtt_ms,queue_depth
        {
            std::lock_guard<std::mutex> lock(g_health_log_mutex);
            std::ofstream log(g_health_log_path, std::ios::app);
            if (log.is_open()) {
                log << log_time << ","
                    << backend_name << ","
                    << (probe_ok ? "healthy" : "down") << ","
                    << std::fixed << std::setprecision(2) << rtt_ms << ","
                    << (probe_ok ? std::to_string(queue_depth) : "0") << "\n";
            }
        }

        // Sleep for remaining interval
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t_start).count();
        long sleep_ms = g_health_interval_ms - (long)elapsed;
        if (sleep_ms > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(sleep_ms));
        }
    }
}

// ─────────────────────────────────────────────
// Selection Algorithms (B11--B12)
// ─────────────────────────────────────────────
int select_backend() {
    std::vector<int> healthy_indices;
    for (size_t i = 0; i < g_backends.size(); i++) {
        if (g_backends[i]->is_healthy.load()) {
            healthy_indices.push_back((int)i);
        }
    }

    if (healthy_indices.empty()) {
        return -1; // All backends down
    }

    if (g_algo == "rr") {
        size_t idx = g_rr_counter.fetch_add(1) % healthy_indices.size();
        return healthy_indices[idx];
    }

    if (g_algo == "probe") {
        // Read only probe-cadence state: last reported queue depth (B12)
        int best_idx = healthy_indices[0];
        int min_depth = g_backends[best_idx]->last_queue_depth.load();

        std::vector<int> candidates;
        candidates.push_back(best_idx);

        for (size_t i = 1; i < healthy_indices.size(); i++) {
            int b_i = healthy_indices[i];
            int d = g_backends[b_i]->last_queue_depth.load();
            if (d < min_depth) {
                min_depth = d;
                candidates.clear();
                candidates.push_back(b_i);
            } else if (d == min_depth) {
                candidates.push_back(b_i);
            }
        }

        // Tie-break with round-robin among best
        size_t pick = g_rr_counter.fetch_add(1) % candidates.size();
        return candidates[pick];
    }

    if (g_algo == "realtime") {
        // Read real-time state observed at the LB: active in-flight requests (B12)
        int best_idx = healthy_indices[0];
        int min_inflight = g_backends[best_idx]->active_requests.load();

        std::vector<int> candidates;
        candidates.push_back(best_idx);

        for (size_t i = 1; i < healthy_indices.size(); i++) {
            int b_i = healthy_indices[i];
            int inflight = g_backends[b_i]->active_requests.load();
            if (inflight < min_inflight) {
                min_inflight = inflight;
                candidates.clear();
                candidates.push_back(b_i);
            } else if (inflight == min_inflight) {
                candidates.push_back(b_i);
            }
        }

        size_t pick = g_rr_counter.fetch_add(1) % candidates.size();
        return candidates[pick];
    }

    return healthy_indices[0];
}

// ─────────────────────────────────────────────
// Client Proxying Worker (B4, B6)
// ─────────────────────────────────────────────
void handle_client(int client_fd) {
    int b_idx = select_backend();
    if (b_idx < 0) {
        std::string err = "ERR no healthy backends available\n";
        send_all(client_fd, err.data(), err.size());
        close(client_fd);
        g_in_flight_clients--;
        return;
    }

    auto& backend = *g_backends[b_idx];
    backend.active_requests++;
    backend.total_forwarded++;

    // Connect to selected backend
    int backend_fd = connect_with_timeout(backend.ip, backend.port, 3000);
    if (backend_fd < 0) {
        // Backend connection failed
        backend.is_healthy = false;
        g_failed_connect++;
        std::string err = "ERR failed to connect to backend\n";
        send_all(client_fd, err.data(), err.size());
        backend.active_requests--;
        close(client_fd);
        g_in_flight_clients--;
        return;
    }

    // Bidirectional proxy stream with Rule B6 enforcement
    bool response_forwarded = false;
    char buf[16384];
    bool client_done = false;

    struct pollfd fds[2];
    fds[0].fd = client_fd;
    fds[0].events = POLLIN;
    fds[1].fd = backend_fd;
    fds[1].events = POLLIN;

    while (true) {
        fds[0].events = client_done ? 0 : POLLIN;
        fds[1].events = POLLIN;

        int ret = poll(fds, 2, 10000); // 10s inactivity timeout
        if (ret <= 0) break; // timeout or interrupt

        // Client -> Backend
        if (!client_done && (fds[0].revents & POLLIN)) {
            ssize_t n = recv(client_fd, buf, sizeof(buf), 0);
            if (n > 0) {
                if (!send_all(backend_fd, buf, n)) break;
            } else if (n == 0) {
                // Client closed write half
                client_done = true;
                shutdown(backend_fd, SHUT_WR);
            } else {
                break;
            }
        }

        // Backend -> Client
        if (fds[1].revents & POLLIN) {
            ssize_t n = recv(backend_fd, buf, sizeof(buf), 0);
            if (n > 0) {
                response_forwarded = true;
                if (!send_all(client_fd, buf, n)) break;
            } else {
                // Backend finished or closed
                break;
            }
        }

        if ((fds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) && !client_done) break;
        if (fds[1].revents & (POLLERR | POLLHUP | POLLNVAL)) break;
    }

    // Rule B6:
    // If backend fails before forwarding any response byte, reply ERR.
    // If it fails after, closing client connection is the short-read failure signal.
    if (!response_forwarded) {
        g_failed_backend_died++;
        std::string err = "ERR backend failure\n";
        send_all(client_fd, err.data(), err.size());
    }

    close(backend_fd);
    close(client_fd);
    backend.active_requests--;
    g_in_flight_clients--;
}

// ─────────────────────────────────────────────
// main
// ─────────────────────────────────────────────
int main(int argc, char* argv[]) {
    std::signal(SIGPIPE, SIG_IGN);

    std::string config_path = "config.json";

    for (int i = 1; i < argc; i++) {
        std::string arg = argv[i];
        if (arg == "--config" && i + 1 < argc) {
            config_path = argv[++i];
        } else if (arg == "--algo" && i + 1 < argc) {
            g_algo = argv[++i];
        } else if (arg == "--health-log" && i + 1 < argc) {
            g_health_log_path = argv[++i];
        } else {
            std::cerr << "error: unknown flag '" << arg << "'" << std::endl;
            return 1;
        }
    }

    if (g_algo != "probe" && g_algo != "realtime" && g_algo != "rr") {
        std::cerr << "error: unknown --algo '" << g_algo << "'. Must be probe, realtime, or rr." << std::endl;
        return 1;
    }

    // ── Parse config.json ─────────────────────────────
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

    // Validate load_balancer section
    if (!config.contains("load_balancer") || !config["load_balancer"].is_object()) {
        std::cerr << "error: missing required field 'load_balancer'" << std::endl;
        return 1;
    }
    const auto& lb = config["load_balancer"];
    if (!lb.contains("ip") || !lb["ip"].is_string()) {
        std::cerr << "error: missing required field 'load_balancer.ip'" << std::endl;
        return 1;
    }
    if (!lb.contains("port") || !lb["port"].is_number_integer()) {
        std::cerr << "error: missing required field 'load_balancer.port'" << std::endl;
        return 1;
    }
    if (!lb.contains("health_interval_ms") || !lb["health_interval_ms"].is_number_integer()) {
        std::cerr << "error: missing required field 'load_balancer.health_interval_ms'" << std::endl;
        return 1;
    }
    if (!lb.contains("backends") || !lb["backends"].is_array() || lb["backends"].size() != 4) {
        std::cerr << "error: 'load_balancer.backends' must be an array of exactly 4 backends" << std::endl;
        return 1;
    }

    g_lb_ip              = lb["ip"];
    g_lb_port            = lb["port"];
    g_health_interval_ms = lb["health_interval_ms"];

    for (size_t i = 0; i < lb["backends"].size(); i++) {
        const auto& b = lb["backends"][i];
        if (!b.contains("ip") || !b["ip"].is_string()) {
            std::cerr << "error: missing required field 'backends[" << i << "].ip'" << std::endl;
            return 1;
        }
        if (!b.contains("port") || !b["port"].is_number_integer()) {
            std::cerr << "error: missing required field 'backends[" << i << "].port'" << std::endl;
            return 1;
        }
        auto be = std::make_unique<Backend>();
        be->id   = (int)i + 1;
        be->ip   = b["ip"];
        be->port = b["port"];
        g_backends.push_back(std::move(be));
    }

    // Initialize health log file
    {
        std::ofstream log(g_health_log_path, std::ios::trunc);
        if (log.is_open()) {
            log << "timestamp,backend,status,rtt_ms,queue_depth\n";
        }
    }

    // Install signal handlers
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = signal_handler;
    sigaction(SIGINT,  &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);

    // Perform immediate initial probe for all backends to populate health status before opening socket
    for (size_t i = 0; i < g_backends.size(); i++) {
        auto& b = *g_backends[i];
        int fd = connect_with_timeout(b.ip, b.port, 1000);
        if (fd >= 0) {
            std::string ping = "HEALTH\n";
            if (send_all(fd, ping.data(), ping.size())) {
                std::string line;
                char ch;
                while (recv(fd, &ch, 1, 0) > 0) {
                    if (ch == '\n') break;
                    line += ch;
                }
                if (line.rfind("OK ", 0) == 0) {
                    try {
                        b.last_queue_depth = std::stoi(line.substr(3));
                        b.is_healthy = true;
                    } catch (...) {}
                }
            }
            close(fd);
        }
    }

    // Start health check threads (one independent thread per backend, B7)
    std::vector<std::thread> health_threads;
    for (size_t i = 0; i < g_backends.size(); i++) {
        health_threads.emplace_back(health_worker, (int)i);
    }

    // Setup LB listening socket (B1, B5)
    g_listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (g_listen_fd < 0) { perror("socket failed"); return 1; }

    int opt = 1;
    setsockopt(g_listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    if (inet_pton(AF_INET, g_lb_ip.c_str(), &addr.sin_addr) <= 0) {
        addr.sin_addr.s_addr = INADDR_ANY;
    }
    addr.sin_port = htons(g_lb_port);

    if (bind(g_listen_fd, (sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("bind failed");
        return 1;
    }
    if (listen(g_listen_fd, 128) < 0) {
        perror("listen failed");
        return 1;
    }

    std::cout << "Load Balancer listening on " << g_lb_ip << ":" << g_lb_port
              << " | algo=" << g_algo
              << " | health_interval=" << g_health_interval_ms << "ms" << std::endl;
    for (const auto& b : g_backends) {
        std::cout << "  Backend " << b->id << ": " << b->ip << ":" << b->port
                  << " (initial status: " << (b->is_healthy.load() ? "healthy" : "down") << ")" << std::endl;
    }

    // ── Main Accept Loop (B4 Concurrency) ─────────────
    std::vector<std::thread> client_threads;
    while (g_running) {
        sockaddr_in client_addr;
        socklen_t client_len = sizeof(client_addr);

        int client_fd = accept(g_listen_fd, (sockaddr*)&client_addr, &client_len);
        if (client_fd < 0) {
            if (!g_running) break;
            continue;
        }

        // Account for client in main thread before spawning to prevent shutdown race
        g_in_flight_clients++;

        // Handle each client in a detached thread for concurrency (B4)
        std::thread([client_fd]() {
            handle_client(client_fd);
        }).detach();
    }

    // ── Graceful Shutdown (B5) ────────────────────────
    std::cout << "\nShutting down Load Balancer..." << std::endl;
    while (g_in_flight_clients > 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    for (auto& th : health_threads) {
        if (th.joinable()) th.join();
    }

    if (g_listen_fd >= 0) close(g_listen_fd);

    // Print per-backend report at shutdown (B5)
    std::cout << "\n=== Load Balancer Shutdown Summary ===" << std::endl;
    std::cout << "Selection Algorithm: " << g_algo << std::endl;
    long total = 0;
    for (const auto& b : g_backends) {
        long cnt = b->total_forwarded.load();
        total += cnt;
        std::cout << "Backend " << b->id << " (" << b->ip << ":" << b->port << "): "
                  << cnt << " requests" << std::endl;
    }
    std::cout << "Total Requests Forwarded: " << total << std::endl;
    std::cout << "Requests Failed (connect failed - ERR sent):          " << g_failed_connect.load() << std::endl;
    std::cout << "Requests Failed (backend died before resp - ERR sent): " << g_failed_backend_died.load() << std::endl;
    std::cout << "Health log written to " << g_health_log_path << std::endl;

    return 0;
}
