#pragma once

#include <linux/capability.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <functional>

namespace devmgr::test {

// Forks a child process, drops CAP_DAC_OVERRIDE and CAP_DAC_READ_SEARCH from
// its effective, permitted, and inheritable capability sets (matching the
// shipped devmgrd systemd unit), runs `body`, and returns its exit code.
// As non-root, clearing those bits is a no-op and file modes already apply.
// `body` runs in the forked child and MUST NOT invoke gtest assertions.
inline int runWithoutDac(const std::function<int()>& body) {
    std::fflush(nullptr);
    const pid_t pid = ::fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        __user_cap_header_struct hdr{.version = _LINUX_CAPABILITY_VERSION_3, .pid = 0};
        std::array<__user_cap_data_struct, 2> data{};
        if (::syscall(SYS_capget, &hdr, data.data()) != 0) ::_exit(125);
        const std::uint32_t mask = (1U << static_cast<unsigned>(CAP_DAC_OVERRIDE)) |
                                   (1U << static_cast<unsigned>(CAP_DAC_READ_SEARCH));
        data[0].effective &= ~mask;
        data[0].permitted &= ~mask;
        data[0].inheritable &= ~mask;
        if (::syscall(SYS_capset, &hdr, data.data()) != 0) ::_exit(126);

        int rc = 124;
        try {
            rc = body();
        } catch (...) {
            rc = 124;
        }
        ::_exit(rc);
    }

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

}  // namespace devmgr::test
