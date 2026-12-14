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
#include <ctime>
#include <deque>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <atomic>
#include <algorithm>
#include <csignal>
#include <cmath>
#include <iomanip>
#include "include/nlohmann/json.hpp"
using json = nlohmann::json;

// ─────────────────────────────────────────────
// Request struct (A17: preserves state across preemptions)
// ─────────────────────────────────────────────
struct Request {
    int client_fd;
    std::string op;           // "GET" or "PUT"
    std::string filename;
    long byte_count;          // file size (GET) or declared bytes (PUT)
    long size;                // job size for scheduling (same as byte_count)
    long bytes_sent;          // bytes already transferred (for RR/DRR resume)
    long deficit;             // DRR: unused allowance carried over
    std::string put_buffer;   // PUT: buffered bytes received so far across rounds
    long long arrival_ns;     // when request entered the queue
    long long start_ns;       // when a worker first picked it up
    long long finish_ns;      // when last byte was transferred
    int request_id;
    int rounds;               // how many times scheduled
    long forfeited_bytes;     // bytes wasted at RR preemption
};

// ─────────────────────────────────────────────
// Global shared state
// ─────────────────────────────────────────────
std::deque<Request>     request_queue;
std::mutex              queue_mutex;
std::condition_variable queue_cv;

std::vector<Request>    completed_requests;
std::mutex              metrics_mutex;

std::atomic<bool>       server_running(true);
std::atomic<int>        active_workers(0);
std::atomic<int>        next_request_id(1);
std::atomic<long>       g_a14_count(0);  // tracks how often rule A14 fired
int                     g_server_fd = -1;

std::string             g_file_dir;      // set by --file flag
std::string             g_sched;         // fcfs | sjf | rr | drr
int                     g_quantum = 0;   // bytes per round (rr/drr only)
int                     g_p       = 1;   // packetization lines (--p flag)

// ─────────────────────────────────────────────
// Signal handler for graceful shutdown (A26)
// ─────────────────────────────────────────────
void signal_handler(int) {
    server_running = false;
    if (g_server_fd >= 0) {
        shutdown(g_server_fd, SHUT_RDWR);
    }
    queue_cv.notify_all();
}

// ─────────────────────────────────────────────
// Helpers
// ─────────────────────────────────────────────
long long now_ns() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

// Nearest-rank percentile (A22): index = ceil(p/100 * N) - 1
long long percentile_nearest_rank(const std::vector<long long>& sorted_vals, double p) {
    if (sorted_vals.empty()) return 0;
    size_t n = sorted_vals.size();
    size_t idx = (size_t)std::ceil((p / 100.0) * (double)n);
    if (idx == 0) idx = 1;
    if (idx > n) idx = n;
    return sorted_vals[idx - 1];
}

// Loop until all len bytes are written to socket (A6, A8)
bool send_all(int fd, const char* data, size_t len) {
    size_t total_sent = 0;
    while (total_sent < len) {
        ssize_t s = send(fd, data + total_sent, len - total_sent, 0);
        if (s <= 0) return false;
        total_sent += (size_t)s;
    }
    return true;
}

// Read one header line up to '\n'. Reading 1 byte at a time ensures
// any body bytes sent in the same packet remain in the socket buffer (Page 3).
bool read_line(int fd, std::string& line) {
    line.clear();
    char ch;
    while (true) {
        ssize_t r = recv(fd, &ch, 1, 0);
        if (r <= 0) {
            return !line.empty();
        }
        if (ch == '\n') return true;
        line += ch;
    }
}

std::vector<std::string> split(const std::string& line) {
    std::vector<std::string> tokens;
    std::istringstream ss(line);
    std::string word;
    while (ss >> word) tokens.push_back(word);
    return tokens;
}

bool is_valid_filename(const std::string& name) {
    if (name.empty()) return false;
    if (name == "." || name == "..") return false;
    if (name.find('/') != std::string::npos) return false;
    return true;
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
// GET Round Handler (supports FCFS, SJF, RR, DRR, and --p batching)
// Returns true if request is completely finished, false if preempted
// ─────────────────────────────────────────────
bool serve_get_round(Request& req) {
    std::string filepath = g_file_dir + "/" + req.filename;
    std::ifstream file(filepath, std::ios::binary);
    if (!file.is_open()) {
        if (req.rounds == 1) {
            std::string err = "ERR file not found\n";
            send_all(req.client_fd, err.c_str(), err.size());
        }
        return true;
    }

    // Send "OK <size>\n" only on the very first round
    if (req.rounds == 1) {
        std::string header = "OK " + std::to_string(req.byte_count) + "\n";
        if (!send_all(req.client_fd, header.c_str(), header.size())) {
            return true;
        }
    }

    // Determine byte allowance for this round
    long allowance = 0;
    if (g_sched == "fcfs" || g_sched == "sjf") {
        allowance = req.byte_count - req.bytes_sent;
    } else if (g_sched == "rr") {
        allowance = g_quantum;
    } else if (g_sched == "drr") {
        allowance = req.deficit + g_quantum;
    }

    long remaining_allowance = allowance;
    long sent_this_round     = 0;

    // Seek to where we left off (A17)
    file.seekg(req.bytes_sent, std::ios::beg);

    std::string batch;
    int lines_in_batch = 0;

    while (req.bytes_sent < req.byte_count) {
        std::string line;
        if (!std::getline(file, line)) break;
        if (!file.eof()) {
            line += '\n';  // restore newline consumed by getline (A7)
        }

        long line_len = (long)line.size();

        if (line_len <= remaining_allowance) {
            // Line fits within remaining allowance
            batch += line;
            lines_in_batch++;
            req.bytes_sent      += line_len;
            remaining_allowance -= line_len;
            sent_this_round     += line_len;

            // Packetization (--p N, rule A8)
            if (lines_in_batch == g_p) {
                if (!send_all(req.client_fd, batch.data(), batch.size())) return true;
                batch.clear();
                lines_in_batch = 0;
            }
        } else if (g_sched == "rr" && sent_this_round == 0 && line_len > g_quantum) {
            // Rule A14: Under RR, if the next line by itself is longer than Q,
            // send it in full and end the round immediately (overrunning allowance).
            g_a14_count++;
            if (!send_all(req.client_fd, line.data(), line.size())) return true;
            req.bytes_sent      += line_len;
            sent_this_round     += line_len;
            remaining_allowance  = 0;
            break;
        } else {
            // Next line would exceed remaining allowance — end the round here (A13, A16)
            break;
        }
    }

    bool hit_unexpected_eof = (req.bytes_sent < req.byte_count && file.eof());

    // Flush any remaining lines in batch (A8)
    if (!batch.empty()) {
        if (!send_all(req.client_fd, batch.data(), batch.size())) return true;
    }

    file.close();

    // Check if transfer is complete or preempted
    bool finished = (req.bytes_sent >= req.byte_count) || hit_unexpected_eof;
    if (!finished) {
        if (g_sched == "rr") {
            // Unused allowance in a preempted round is forfeited (A13, A23)
            req.forfeited_bytes += remaining_allowance;
        } else if (g_sched == "drr") {
            // Unused allowance is retained in deficit (A15)
            req.deficit = remaining_allowance;
        }
    } else {
        // Request finished: discard deficit (A15)
        req.deficit = 0;
    }

    return finished;
}

// ─────────────────────────────────────────────
// PUT Round Handler (byte-exact, rules A9, A13)
// Returns true if request is completely finished, false if preempted
// ─────────────────────────────────────────────
bool serve_put_round(Request& req) {
    // On the first round, send initial "OK 0\n" acknowledgement
    if (req.rounds == 1) {
        std::string ack = "OK 0\n";
        if (!send_all(req.client_fd, ack.c_str(), ack.size())) return true;
        req.put_buffer.reserve(req.byte_count);
    }

    // Determine byte allowance for this round
    long allowance = 0;
    if (g_sched == "fcfs" || g_sched == "sjf") {
        allowance = req.byte_count - req.bytes_sent;
    } else if (g_sched == "rr") {
        allowance = g_quantum;
    } else if (g_sched == "drr") {
        allowance = req.deficit + g_quantum;
    }

    long remaining_in_req = req.byte_count - req.bytes_sent;
    long to_read          = std::min(remaining_in_req, allowance);

    if (to_read > 0) {
        std::vector<char> buf(to_read);
        if (!recv_exact(req.client_fd, buf.data(), to_read)) {
            std::string err = "ERR failed to receive file data\n";
            send_all(req.client_fd, err.c_str(), err.size());
            return true;
        }
        req.put_buffer.append(buf.data(), to_read);
        req.bytes_sent += to_read;
    }

    long remaining_allowance = allowance - to_read;
    bool finished = (req.bytes_sent >= req.byte_count);

    if (!finished) {
        if (g_sched == "drr") {
            req.deficit = remaining_allowance;
        }
        return false;
    }

    // All bytes received — write atomically via temp file + rename so concurrent GETs
    // never observe a truncated file on disk, then send final "OK 0\n"
    req.deficit = 0;
    std::string filepath = g_file_dir + "/" + req.filename;
    std::string tmppath  = filepath + ".tmp." + std::to_string(req.request_id);
    std::ofstream file(tmppath, std::ios::binary);
    if (!file.is_open()) {
        std::string err = "ERR cannot write file\n";
        send_all(req.client_fd, err.c_str(), err.size());
        return true;
    }
    file.write(req.put_buffer.data(), req.put_buffer.size());
    file.close();
    std::rename(tmppath.c_str(), filepath.c_str());
    req.put_buffer.clear();

    std::string done = "OK 0\n";
    send_all(req.client_fd, done.c_str(), done.size());
    return true;
}

// ─────────────────────────────────────────────
// Worker thread — picks requests from queue and serves them
// ─────────────────────────────────────────────
void worker_thread() {
    // Block SIGINT/SIGTERM in worker threads so the main acceptor thread handles them
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &mask, nullptr);

    while (true) {
        Request req;

        {
            std::unique_lock<std::mutex> lock(queue_mutex);
            queue_cv.wait(lock, [] {
                return !request_queue.empty() || (!server_running && active_workers == 0);
            });

            if (request_queue.empty()) {
                if (!server_running && active_workers == 0) break;
                continue;
            }

            if (g_sched == "sjf") {
                // SJF: pick the request with the smallest declared byte count (A11)
                auto it = std::min_element(request_queue.begin(), request_queue.end(),
                    [](const Request& a, const Request& b) {
                        return a.size < b.size;
                    });
                req = std::move(*it);
                request_queue.erase(it);
            } else {
                // FCFS, RR, DRR: pick from the front of the queue
                req = std::move(request_queue.front());
                request_queue.pop_front();
            }
            active_workers++;
        }

        // Record start_ns ONLY when a worker first picks up the request (A18)
        if (req.rounds == 0) {
            req.start_ns = now_ns();
        }
        req.rounds++;

        // Serve one round of the request
        bool finished = false;
        if (req.op == "GET") {
            finished = serve_get_round(req);
        } else if (req.op == "PUT") {
            finished = serve_put_round(req);
        }

        if (finished) {
            // Request completed! Record finish time and close connection
            req.finish_ns = now_ns();
            close(req.client_fd);

            {
                std::lock_guard<std::mutex> mlock(metrics_mutex);
                completed_requests.push_back(req);
            }

            {
                std::lock_guard<std::mutex> qlock(queue_mutex);
                active_workers--;
                if (!server_running && request_queue.empty() && active_workers == 0) {
                    queue_cv.notify_all();
                }
            }
        } else {
            // Preempted! Requeue at the tail of the queue (A12, A17)
            {
                std::lock_guard<std::mutex> qlock(queue_mutex);
                request_queue.push_back(std::move(req));
                active_workers--;
            }
            queue_cv.notify_one();
        }
    }
}

// ─────────────────────────────────────────────
// main
// ─────────────────────────────────────────────
int main(int argc, char* argv[]) {
    // Ignore SIGPIPE so writing to a disconnected client returns an error instead of crashing
    std::signal(SIGPIPE, SIG_IGN);

    // ── Parse command-line arguments (A.1) ────────────
    std::string config_path = "config.json";  // default
    std::string metrics_out = "metrics.csv";  // default
    g_file_dir              = "";
    g_sched                 = "";
    g_quantum               = 0;
    g_p                     = 1;
    bool quantum_supplied   = false;

    for (int i = 1; i < argc; i++) {
        std::string arg = argv[i];

        if (arg == "--sched" && i + 1 < argc) {
            g_sched = argv[++i];
        } else if (arg == "--file" && i + 1 < argc) {
            g_file_dir = argv[++i];
        } else if (arg == "--quantum" && i + 1 < argc) {
            try {
                g_quantum = std::stoi(argv[++i]);
                quantum_supplied = true;
            } catch (...) {
                std::cerr << "error: invalid --quantum value" << std::endl;
                return 1;
            }
        } else if (arg == "--config" && i + 1 < argc) {
            config_path = argv[++i];
        } else if (arg == "--metrics-out" && i + 1 < argc) {
            metrics_out = argv[++i];
        } else if (arg == "--p" && i + 1 < argc) {
            try {
                g_p = std::stoi(argv[++i]);
            } catch (...) {
                std::cerr << "error: invalid --p value" << std::endl;
                return 1;
            }
        } else {
            std::cerr << "error: unknown or incomplete flag '" << arg << "'" << std::endl;
            return 1;
        }
    }

    // ── Validate required flags (A1) ──────────────────
    if (g_sched.empty()) {
        std::cerr << "error: missing required flag '--sched' (fcfs | sjf | rr | drr)" << std::endl;
        return 1;
    }
    if (g_sched != "fcfs" && g_sched != "sjf" &&
        g_sched != "rr"   && g_sched != "drr") {
        std::cerr << "error: invalid --sched policy '" << g_sched
                  << "'. Must be one of: fcfs, sjf, rr, drr" << std::endl;
        return 1;
    }
    if (g_file_dir.empty()) {
        std::cerr << "error: missing required flag '--file'" << std::endl;
        return 1;
    }
    if ((g_sched == "rr" || g_sched == "drr") && (!quantum_supplied || g_quantum <= 0)) {
        std::cerr << "error: --quantum (> 0) is required when --sched is rr or drr" << std::endl;
        return 1;
    }
    if ((g_sched == "fcfs" || g_sched == "sjf") && quantum_supplied) {
        std::cerr << "error: --quantum is not allowed when --sched is fcfs or sjf" << std::endl;
        return 1;
    }
    if (g_p <= 0) {
        std::cerr << "error: --p must be >= 1" << std::endl;
        return 1;
    }

    // ── Parse and validate config.json (Page 2) ───────
    std::ifstream f(config_path);
    if (!f.is_open()) {
        std::cerr << "error: cannot open config file '" << config_path << "'" << std::endl;
        return 1;
    }

    json config;
    try {
        config = json::parse(f);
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

    std::string ip     = srv["ip"];
    int port           = srv["port"];
    int server_threads = srv["server_threads"];

    // ── Install SIGINT and SIGTERM handlers (A26) ─────
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; // no SA_RESTART so accept() is interrupted immediately
    sigaction(SIGINT,  &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);

    // ── Create listening socket (A26: SO_REUSEADDR) ───
    g_server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (g_server_fd < 0) { perror("socket failed"); return 1; }

    int opt = 1;
    setsockopt(g_server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    if (inet_pton(AF_INET, ip.c_str(), &addr.sin_addr) <= 0) {
        addr.sin_addr.s_addr = INADDR_ANY;
    }
    addr.sin_port = htons(port);

    if (bind(g_server_fd, (sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("bind failed");
        return 1;
    }
    if (listen(g_server_fd, 128) < 0) {
        perror("listen failed");
        return 1;
    }

    std::cout << "Server listening on " << ip << ":" << port
              << " | sched=" << g_sched
              << " | quantum=" << g_quantum
              << " | threads=" << server_threads
              << " | file_dir=" << g_file_dir << std::endl;

    // ── Launch worker threads ─────────────────────────
    std::vector<std::thread> workers;
    for (int i = 0; i < server_threads; i++) {
        workers.emplace_back(worker_thread);
    }

    // ── Acceptor loop (A5) ────────────────────────────
    while (server_running) {
        sockaddr_in client_addr;
        socklen_t client_len = sizeof(client_addr);

        int client_fd = accept(g_server_fd, (sockaddr*)&client_addr, &client_len);
        if (client_fd < 0) {
            if (!server_running) break;
            continue;
        }

        // Apply receive timeout so a slow/silent client never blocks admission (A5)
        struct timeval tv;
        tv.tv_sec  = 5;
        tv.tv_usec = 0;
        setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

        std::string line;
        if (!read_line(client_fd, line)) {
            std::string err = "ERR header read timeout or empty request\n";
            send_all(client_fd, err.c_str(), err.size());
            close(client_fd);
            continue;
        }

        auto tokens = split(line);
        if (tokens.empty()) {
            std::string err = "ERR empty request\n";
            send_all(client_fd, err.c_str(), err.size());
            close(client_fd);
            continue;
        }

        // HEALTH — answered immediately out-of-band, never queued or logged in CSV (A5, B8)
        if (tokens[0] == "HEALTH" && tokens.size() == 1) {
            int depth = 0;
            {
                std::lock_guard<std::mutex> lock(queue_mutex);
                depth = (int)request_queue.size();
            }
            std::string resp = "OK " + std::to_string(depth) + "\n";
            send_all(client_fd, resp.c_str(), resp.size());
            close(client_fd);
            continue;
        }

        // GET <name>
        if (tokens[0] == "GET" && tokens.size() == 2) {
            std::string filename = tokens[1];

            if (!is_valid_filename(filename)) {
                std::string err = "ERR invalid filename\n";
                send_all(client_fd, err.c_str(), err.size());
                close(client_fd);
                continue;
            }

            // Determine file size BEFORE enqueuing (A5)
            std::string filepath = g_file_dir + "/" + filename;
            std::ifstream test(filepath, std::ios::binary | std::ios::ate);
            if (!test.is_open()) {
                std::string err = "ERR file not found\n";
                send_all(client_fd, err.c_str(), err.size());
                close(client_fd);
                continue;
            }
            long file_size = test.tellg();
            test.close();

            Request req;
            req.client_fd       = client_fd;
            req.op              = "GET";
            req.filename        = filename;
            req.byte_count      = file_size;
            req.size            = file_size;
            req.bytes_sent      = 0;
            req.deficit         = 0;
            req.arrival_ns      = now_ns();
            req.start_ns        = 0;
            req.finish_ns       = 0;
            req.request_id      = next_request_id++;
            req.rounds          = 0;
            req.forfeited_bytes = 0;

            {
                std::lock_guard<std::mutex> lock(queue_mutex);
                request_queue.push_back(std::move(req));
            }
            queue_cv.notify_one();
            continue;
        }

        // PUT <name> <bytes>
        if (tokens[0] == "PUT" && tokens.size() == 3) {
            std::string filename = tokens[1];
            long byte_count = -1;
            try {
                size_t pos = 0;
                byte_count = std::stol(tokens[2], &pos);
                if (pos != tokens[2].size()) byte_count = -1;
            } catch (...) {
                byte_count = -1;
            }

            if (byte_count < 0) {
                std::string err = "ERR invalid byte count\n";
                send_all(client_fd, err.c_str(), err.size());
                close(client_fd);
                continue;
            }

            if (!is_valid_filename(filename)) {
                std::string err = "ERR invalid filename\n";
                send_all(client_fd, err.c_str(), err.size());
                close(client_fd);
                continue;
            }

            Request req;
            req.client_fd       = client_fd;
            req.op              = "PUT";
            req.filename        = filename;
            req.byte_count      = byte_count;
            req.size            = byte_count;
            req.bytes_sent      = 0;
            req.deficit         = 0;
            req.arrival_ns      = now_ns();
            req.start_ns        = 0;
            req.finish_ns       = 0;
            req.request_id      = next_request_id++;
            req.rounds          = 0;
            req.forfeited_bytes = 0;

            {
                std::lock_guard<std::mutex> lock(queue_mutex);
                request_queue.push_back(std::move(req));
            }
            queue_cv.notify_one();
            continue;
        }

        // Unknown or malformed request (A24)
        std::string err = "ERR malformed or unknown request\n";
        send_all(client_fd, err.c_str(), err.size());
        close(client_fd);
    }

    // ── Graceful shutdown: drain admitted requests & join threads (A26) ──
    server_running = false;
    queue_cv.notify_all();
    for (auto& w : workers) {
        if (w.joinable()) w.join();
    }
    if (g_server_fd >= 0) {
        close(g_server_fd);
    }

    // Sort completed requests by request_id
    std::sort(completed_requests.begin(), completed_requests.end(),
        [](const Request& a, const Request& b) {
            return a.request_id < b.request_id;
        });

    // ── Write per-request CSV (A23) ───────────────────
    std::ofstream csv(metrics_out);
    if (csv.is_open()) {
        csv << "request_id,op,filename,bytes,rounds,forfeited_bytes,arrival_ns,start_ns,finish_ns\n";
        for (const auto& r : completed_requests) {
            csv << r.request_id << ","
                << r.op << ","
                << r.filename << ","
                << r.byte_count << ","
                << r.rounds << ","
                << r.forfeited_bytes << ","
                << r.arrival_ns << ","
                << r.start_ns << ","
                << r.finish_ns << "\n";
        }
        csv.close();
    } else {
        std::cerr << "error: could not write CSV to '" << metrics_out << "'" << std::endl;
    }

    // ── Print aggregate summary (A19, A20, A22, A26) ──
    size_t n = completed_requests.size();
    std::cout << "\n=== Server Shutdown Summary ===" << std::endl;
    std::cout << "Policy:            " << g_sched << std::endl;
    std::cout << "Requests served:   " << n << std::endl;
    if (n > 0) {
        std::vector<long long> waiting_ns;
        std::vector<long long> response_ns;
        waiting_ns.reserve(n);
        response_ns.reserve(n);

        long long min_arrival = completed_requests[0].arrival_ns;
        long long max_finish  = completed_requests[0].finish_ns;
        long long total_forfeited = 0;

        for (const auto& r : completed_requests) {
            waiting_ns.push_back(r.start_ns - r.arrival_ns);
            response_ns.push_back(r.finish_ns - r.arrival_ns);
            if (r.arrival_ns < min_arrival) min_arrival = r.arrival_ns;
            if (r.finish_ns  > max_finish)  max_finish  = r.finish_ns;
            total_forfeited += r.forfeited_bytes;
        }

        std::sort(waiting_ns.begin(), waiting_ns.end());
        std::sort(response_ns.begin(), response_ns.end());

        double window_sec = (double)(max_finish - min_arrival) / 1e9;
        double throughput = (window_sec > 0) ? ((double)n / window_sec) : 0.0;

        std::cout << std::fixed << std::setprecision(2);
        std::cout << "Waiting p50 (ms):  " << (percentile_nearest_rank(waiting_ns, 50.0) / 1e6) << std::endl;
        std::cout << "Waiting p99 (ms):  " << (percentile_nearest_rank(waiting_ns, 99.0) / 1e6) << std::endl;
        std::cout << "Response p50 (ms): " << (percentile_nearest_rank(response_ns, 50.0) / 1e6) << std::endl;
        std::cout << "Response p99 (ms): " << (percentile_nearest_rank(response_ns, 99.0) / 1e6) << std::endl;
        std::cout << "Throughput (req/s):" << throughput << std::endl;
        std::cout << "Forfeited bytes:   " << total_forfeited << std::endl;
        std::cout << "A14 overruns:      " << g_a14_count.load() << std::endl;
    }
    std::cout << "Metrics written to " << metrics_out << std::endl;

    return 0;
}
