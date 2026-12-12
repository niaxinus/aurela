#include "proc.hpp"
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

ProcKimenet proc_futtat(const std::vector<std::string>& args, const std::string* stdin_adat, const std::string* cwd) {
    ProcKimenet r;
    int in_p[2], out_p[2], err_p[2], exec_p[2];
    if (pipe(in_p) || pipe(out_p) || pipe(err_p) || pipe2(exec_p, O_CLOEXEC)) { r.hiba = strerror(errno); return r; }
    pid_t pid = fork();
    if (pid < 0) { r.hiba = strerror(errno); r.errno_kod = errno; return r; }
    if (pid == 0) {
        if (!stdin_adat) { int n = open("/dev/null", O_RDONLY); dup2(n, 0); close(n); } else dup2(in_p[0], 0);
        dup2(out_p[1], 1); dup2(err_p[1], 2);
        close(in_p[0]); close(in_p[1]); close(out_p[0]); close(out_p[1]); close(err_p[0]); close(err_p[1]);
        std::vector<char*> av;
        for (auto& a : args) av.push_back(const_cast<char*>(a.c_str()));
        av.push_back(nullptr);
        if (cwd && chdir(cwd->c_str()) != 0) { int e = errno; (void)!write(exec_p[1], &e, sizeof e); _exit(127); }
        execvp(av[0], av.data());
        int e = errno;
        (void)!write(exec_p[1], &e, sizeof e);
        _exit(127);
    }
    close(in_p[0]); close(out_p[1]); close(err_p[1]); close(exec_p[1]);
    int ee = 0;
    ssize_t n = read(exec_p[0], &ee, sizeof ee);
    close(exec_p[0]);
    if (n == (ssize_t)sizeof ee) {
        close(in_p[1]); close(out_p[0]); close(err_p[0]);
        waitpid(pid, nullptr, 0);
        r.hiba = strerror(ee);
        r.errno_kod = ee;
        return r;
    }
    r.indult = true;
    signal(SIGPIPE, SIG_IGN);
    size_t kuldve = 0;
    int in_fd = in_p[1], out_fd = out_p[0], err_fd = err_p[0];
    if (!stdin_adat || stdin_adat->empty()) { close(in_fd); in_fd = -1; }
    char buf[65536];
    while (in_fd >= 0 || out_fd >= 0 || err_fd >= 0) {
        struct pollfd pf[3]; int k = 0, idx[3];
        if (in_fd >= 0) { pf[k] = {in_fd, POLLOUT, 0}; idx[k++] = 0; }
        if (out_fd >= 0) { pf[k] = {out_fd, POLLIN, 0}; idx[k++] = 1; }
        if (err_fd >= 0) { pf[k] = {err_fd, POLLIN, 0}; idx[k++] = 2; }
        if (poll(pf, k, -1) < 0) { if (errno == EINTR) continue; break; }
        for (int i = 0; i < k; i++) {
            if (!pf[i].revents) continue;
            if (idx[i] == 0) {
                ssize_t w = write(in_fd, stdin_adat->data() + kuldve, stdin_adat->size() - kuldve);
                if (w > 0) kuldve += w;
                if (w < 0 || kuldve >= stdin_adat->size()) { close(in_fd); in_fd = -1; }
            } else {
                int& fd = idx[i] == 1 ? out_fd : err_fd;
                ssize_t m = read(fd, buf, sizeof buf);
                if (m > 0) (idx[i] == 1 ? r.out : r.err).append(buf, m);
                else { close(fd); fd = -1; }
            }
        }
    }
    int st = 0;
    waitpid(pid, &st, 0);
    r.kod = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    return r;
}

int proc_status(const std::vector<std::string>& args, std::string* hiba, int* errno_kod) {
    int exec_p[2];
    if (pipe2(exec_p, O_CLOEXEC)) { if (hiba) *hiba = strerror(errno); if (errno_kod) *errno_kod = errno; return -2; }
    pid_t pid = fork();
    if (pid < 0) { if (hiba) *hiba = strerror(errno); if (errno_kod) *errno_kod = errno; return -2; }
    if (pid == 0) {
        std::vector<char*> av;
        for (auto& a : args) av.push_back(const_cast<char*>(a.c_str()));
        av.push_back(nullptr);
        execvp(av[0], av.data());
        int e = errno;
        (void)!write(exec_p[1], &e, sizeof e);
        _exit(127);
    }
    close(exec_p[1]);
    int ee = 0;
    ssize_t n = read(exec_p[0], &ee, sizeof ee);
    close(exec_p[0]);
    if (n == (ssize_t)sizeof ee) {
        waitpid(pid, nullptr, 0);
        if (hiba) *hiba = strerror(ee);
        if (errno_kod) *errno_kod = ee;
        return -2;
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}
