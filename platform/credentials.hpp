// Platform: session credentials. They come from environment variables or from a file only its owner can read;
// never from the command line (visible in `ps`), and nothing here prints them. Memory is wiped on destruction.
#pragma once

#include <cstdlib>
#include <fcntl.h>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace qa {

class Credentials {
public:
    Credentials(std::string user, std::string password) : user_(std::move(user)), password_(std::move(password)) {
        auto bad = [](const std::string& s, std::size_t max) {
            if (s.empty() || s.size() > max) return true;
            for (unsigned char c : s) if (c <= 0x20 || c >= 0x7F) return true;
            return false;
        };
        if (bad(user_, 6)) throw std::runtime_error("credentials: the user name must be 1-6 printable characters");
        if (bad(password_, 10)) throw std::runtime_error("credentials: the password must be 1-10 printable characters");
    }
    Credentials(const Credentials&) = default;
    Credentials& operator=(const Credentials&) = delete;
    ~Credentials() { wipe(user_); wipe(password_); }

    // QA_SOUP_FILE names a 0600 file (user on line 1, password on line 2); otherwise QA_SOUP_USER and
    // QA_SOUP_PASSWORD. The variables are removed from the environment once read, so children don't inherit them.
    static Credentials load() {
        if (const char* f = std::getenv("QA_SOUP_FILE")) return from_file(f);
        const char *u = std::getenv("QA_SOUP_USER"), *p = std::getenv("QA_SOUP_PASSWORD");
        if (u == nullptr || p == nullptr) throw std::runtime_error("credentials: set QA_SOUP_FILE, or QA_SOUP_USER and QA_SOUP_PASSWORD");
        Credentials c{u, p};
        ::unsetenv("QA_SOUP_USER");
        ::unsetenv("QA_SOUP_PASSWORD");
        return c;
    }
    static Credentials from_file(const std::string& path) {
        const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        if (fd < 0) throw std::runtime_error("credentials: cannot open the file (missing, unreadable or a symbolic link)");
        struct stat st{};
        char buf[256];
        ssize_t n = -1;
        const bool safe = ::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 077) == 0 && st.st_uid == ::geteuid();
        if (safe) n = ::read(fd, buf, sizeof buf);
        ::close(fd);
        if (!safe) throw std::runtime_error("credentials: the file must be a regular file of yours with mode 0600");
        std::string all(buf, n > 0 ? static_cast<std::size_t>(n) : 0);
        volatile char* w = buf;
        for (std::size_t i = 0; i < sizeof buf; ++i) w[i] = 0;
        const auto a = all.find('\n');
        const auto b = a == std::string::npos ? a : all.find('\n', a + 1);
        std::string u = all.substr(0, a), p = a == std::string::npos ? "" : all.substr(a + 1, b == std::string::npos ? b : b - a - 1);
        wipe(all);
        return Credentials{std::move(u), std::move(p)};
    }
    [[nodiscard]] const std::string& user() const noexcept { return user_; }
    [[nodiscard]] const std::string& password() const noexcept { return password_; }

private:
    static void wipe(std::string& s) noexcept {
        volatile char* p = s.data();
        for (std::size_t i = 0; i < s.size(); ++i) p[i] = 0;
    }
    std::string user_, password_;
};

}  // namespace qa
