// mock_exchange: a stand-in exchange on loopback, for tests.
//
//   mock_exchange feed --itch DAY.bin [--to 127.0.0.1:18160] [--rewind-at 127.0.0.1:18161] [--rate 20000]
//                      [--drop P] [--dup P] [--reorder P] [--garbage P] [--rewind-drop P] [--no-rewinds 1]
//                      [--stall-at HH:MM --stall-ms N] [--seed S] [--linger-s 2]
//   QA_SOUP_FILE=creds mock_exchange ouch [--port 18162] [--seed S] [--fill P] [--drop P] [--run-s 60]
#include <chrono>
#include <csignal>
#include <cstdio>
#include <map>
#include <string>
#include <thread>

#include "apps/mock_exchange/feed_publisher.hpp"
#include "apps/mock_exchange/mock_exchange.hpp"

using namespace qa;

namespace {
volatile std::sig_atomic_t g_stop = 0;
void on_signal(int) { g_stop = 1; }
}  // namespace

int main(int argc, char** argv) {
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    const std::string mode = argc > 1 ? argv[1] : "";
    std::map<std::string, std::string> a;
    for (int i = 2; i + 1 < argc; i += 2) a[argv[i]] = argv[i + 1];
    auto get = [&](const char* k, const char* d) { return a.count(k) ? a[k] : std::string(d); };
    try {
        if (mode == "feed") {
            mock::FeedOptions o;
            o.itch = get("--itch", "");
            o.to = net::parse_endpoint(get("--to", "127.0.0.1:18160"));
            o.rewind_at = net::parse_endpoint(get("--rewind-at", "127.0.0.1:18161"));
            o.rate = std::max(1.0, std::stod(get("--rate", "20000")));
            o.drop = std::stod(get("--drop", "0"));
            o.dup = std::stod(get("--dup", "0"));
            o.reorder = std::stod(get("--reorder", "0"));
            o.garbage = std::stod(get("--garbage", "0"));
            o.rewind_drop = std::stod(get("--rewind-drop", "0"));
            o.serve_rewinds = get("--no-rewinds", "0") != "1";
            o.seed = std::stoull(get("--seed", "1"));
            o.linger_s = std::stod(get("--linger-s", "2"));
            if (const std::string t = get("--stall-at", ""); t.size() == 5) {
                o.stall_at_ns = (std::stoll(t.substr(0, 2)) * 3600 + std::stoll(t.substr(3, 2)) * 60) * kNsPerSec;
                o.stall_ms = std::stoll(get("--stall-ms", "1000"));
            }
            mock::FeedPublisher(o).run();
            return 0;
        }
        if (mode == "ouch") {
            const int port = std::stoi(get("--port", "18162"));
            if (port < 0 || port > 65535) throw std::runtime_error("bad port");
            mock::MockExchange x(static_cast<std::uint16_t>(port), Credentials::load(), std::stoull(get("--seed", "1")));
            x.faults.fill = std::stod(get("--fill", "0"));
            x.faults.drop_after_process = std::stod(get("--drop", "0"));
            std::printf("mock_exchange: OUCH on 127.0.0.1:%u\n", static_cast<unsigned>(x.port()));
            std::fflush(stdout);
            const auto t0 = std::chrono::steady_clock::now();
            const auto run = std::chrono::duration<double>(std::stod(get("--run-s", "60")));
            while (g_stop == 0 && std::chrono::steady_clock::now() - t0 < run) {
                x.step((std::chrono::steady_clock::now() - t0).count());
                std::this_thread::sleep_for(std::chrono::microseconds(200));
            }
            return 0;
        }
        std::fprintf(stderr, "usage: mock_exchange feed|ouch [options]\n");
    } catch (const std::exception& e) {
        std::fprintf(stderr, "mock_exchange: %s\n", e.what());
    }
    return 1;
}
