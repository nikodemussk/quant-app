// Logon credentials: from the environment (FIX_USERNAME, FIX_PASSWORD, FIX_NEW_PASSWORD) or from a file only its owner
// can read, with lines username=, password=, new_password=. Never from the command line, where every user sees them.
#pragma once

#include <cstdlib>
#include <string>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "adapters/fix/codec.hpp"
#include "adapters/fix/message_store.hpp"

namespace qa::fix {

struct Credentials { std::string username, password, new_password; };

inline void check_credentials(const Credentials& c) {
    for (const std::string* s : {&c.username, &c.password, &c.new_password})
        if (!s->empty() && (!clean(*s) || s->size() > 128)) throw StoreError("credentials must be printable ASCII, at most 128 characters");
}

[[nodiscard]] inline Credentials credentials_from_file(const std::string& path) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) throw StoreError("cannot open the credentials file " + path);
    struct stat st {};
    std::string text(4096, '\0');
    const bool ours = ::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == ::geteuid() && (st.st_mode & 077) == 0;
    const ssize_t n = ours ? ::read(fd, text.data(), text.size()) : -1;
    ::close(fd);
    if (!ours) throw StoreError(path + " must be a regular file of this user with mode 0600");
    if (n < 0 || n == static_cast<ssize_t>(text.size())) throw StoreError("cannot read " + path);
    text.resize(static_cast<std::size_t>(n));
    Credentials c;
    for (std::size_t i = 0; i < text.size();) {
        const std::size_t e = std::min(text.find('\n', i), text.size()), eq = text.find('=', i);
        const std::string line = text.substr(i, e - i);
        i = e + 1;
        if (line.empty() || line[0] == '#') continue;
        if (eq == std::string::npos || eq >= e) throw StoreError(path + ": expected name=value");
        const std::string k = line.substr(0, line.find('=')), v = line.substr(line.find('=') + 1);
        if (k == "username") c.username = v;
        else if (k == "password") c.password = v;
        else if (k == "new_password") c.new_password = v;
        else throw StoreError(path + ": unknown name");  // the line itself could be a secret
    }
    check_credentials(c);
    return c;
}

// Reads the variables and removes them, so child processes do not inherit them.
[[nodiscard]] inline Credentials credentials_from_env() {
    auto take = [](const char* k) { const char* v = std::getenv(k); std::string s = v ? v : ""; ::unsetenv(k); return s; };
    Credentials c{take("FIX_USERNAME"), take("FIX_PASSWORD"), take("FIX_NEW_PASSWORD")};
    check_credentials(c);
    return c;
}

[[nodiscard]] inline bool same_secret(std::string_view a, std::string_view b) noexcept {  // time does not depend on content
    unsigned d = a.size() == b.size() ? 0U : 1U;
    for (std::size_t i = 0; i < a.size(); ++i) d |= static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b.empty() ? 0 : b[i % b.size()]);
    return d == 0;
}

}  // namespace qa::fix
