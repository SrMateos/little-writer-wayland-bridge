#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#define DEFAULT_SOCKET_PATH "/run/lw-keytick/tick.sock"
#define MAX_CLIENTS 8
#define MAX_KEYBOARDS 32

static volatile sig_atomic_t g_running = 1;

static void handle_signal(int sig) {
    (void)sig;
    g_running = 0;
}

static bool test_bit(const uint8_t *bits, unsigned int bit) {
    return (bits[bit / 8] & (1u << (bit % 8))) != 0;
}

static bool is_ignored_key(uint16_t code) {
    switch (code) {
        case KEY_ESC:
        case KEY_LEFTCTRL:
        case KEY_RIGHTCTRL:
        case KEY_LEFTSHIFT:
        case KEY_RIGHTSHIFT:
        case KEY_LEFTALT:
        case KEY_RIGHTALT:
        case KEY_CAPSLOCK:
        case KEY_LEFTMETA:
        case KEY_RIGHTMETA:
            return true;
        default:
            return false;
    }
}

static bool is_physical_keyboard(int fd, char *name_out, size_t name_sz) {
    uint8_t ev_bits[(EV_MAX + 7) / 8] = {0};
    uint8_t key_bits[(KEY_MAX + 7) / 8] = {0};

    if (ioctl(fd, EVIOCGBIT(0, sizeof(ev_bits)), ev_bits) < 0) {
        return false;
    }
    if (!test_bit(ev_bits, EV_KEY)) {
        return false;
    }
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(key_bits)), key_bits) < 0) {
        return false;
    }

    for (unsigned int k = KEY_Q; k <= KEY_P; k++) {
        if (!test_bit(key_bits, k)) {
            return false;
        }
    }
    for (unsigned int k = KEY_A; k <= KEY_L; k++) {
        if (!test_bit(key_bits, k)) {
            return false;
        }
    }

    if (ioctl(fd, EVIOCGNAME(name_sz), name_out) < 0) {
        snprintf(name_out, name_sz, "unknown");
    }
    name_out[name_sz - 1] = '\0';
    return true;
}

typedef struct {
    int fd;
    char path[64];
    char name[128];
} Keyboard;

static void close_keyboards(Keyboard *kbds, size_t *count) {
    for (size_t i = 0; i < *count; i++) {
        close(kbds[i].fd);
    }
    *count = 0;
}

static bool has_keyboard_path(const Keyboard *kbds, size_t count, const char *path) {
    for (size_t i = 0; i < count; i++) {
        if (strcmp(kbds[i].path, path) == 0) {
            return true;
        }
    }
    return false;
}

static void scan_keyboards(Keyboard *kbds, size_t *count) {
    DIR *dir = opendir("/dev/input");
    if (!dir) {
        fprintf(stderr, "[lw-keytickd] Cannot open /dev/input: %s\n", strerror(errno));
        return;
    }

    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL && *count < MAX_KEYBOARDS) {
        if (strncmp(ent->d_name, "event", 5) != 0) {
            continue;
        }
        char path[64];
        int n = snprintf(path, sizeof(path), "/dev/input/%s", ent->d_name);
        if (n < 0 || (size_t)n >= sizeof(path)) {
            continue;
        }
        if (has_keyboard_path(kbds, *count, path)) {
            continue;
        }

        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) {
            if (errno == EACCES || errno == EPERM) {
                fprintf(stderr, "[lw-keytickd] Permission denied: %s\n", path);
            }
            continue;
        }

        char name[128];
        if (!is_physical_keyboard(fd, name, sizeof(name))) {
            close(fd);
            continue;
        }

        Keyboard *k = &kbds[*count];
        k->fd = fd;
        snprintf(k->path, sizeof(k->path), "%s", path);
        snprintf(k->name, sizeof(k->name), "%s", name);
        (*count)++;
        fprintf(stderr, "[lw-keytickd] Watching keyboard: %s (%s)\n", k->name, k->path);
    }

    closedir(dir);
}

static int create_server_socket(const char *sock_path) {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        perror("socket");
        return -1;
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(sock_path) >= sizeof(addr.sun_path)) {
        fprintf(stderr, "[lw-keytickd] Socket path too long: %s\n", sock_path);
        close(fd);
        return -1;
    }
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", sock_path);

    unlink(sock_path);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        close(fd);
        return -1;
    }

    if (chmod(sock_path, 0666) < 0) {
        perror("chmod");
        close(fd);
        return -1;
    }

    if (listen(fd, MAX_CLIENTS) < 0) {
        perror("listen");
        close(fd);
        return -1;
    }

    return fd;
}

static int get_systemd_socket_fd(void) {
    const char *listen_fds = getenv("LISTEN_FDS");
    const char *listen_pid = getenv("LISTEN_PID");
    if (!listen_fds || !listen_pid) {
        return -1;
    }
    if ((pid_t)strtol(listen_pid, NULL, 10) != getpid()) {
        return -1;
    }
    if (atoi(listen_fds) < 1) {
        return -1;
    }

    int fd = 3; /* SD_LISTEN_FDS_START */
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        perror("fcntl(O_NONBLOCK)");
        return -1;
    }
    int fdflags = fcntl(fd, F_GETFD, 0);
    if (fdflags >= 0) {
        (void)fcntl(fd, F_SETFD, fdflags | FD_CLOEXEC);
    }
    return fd;
}

static void broadcast_ticks(int *clients, size_t *client_count, size_t ticks) {
    if (ticks == 0 || *client_count == 0) {
        return;
    }
    char buf[64];
    if (ticks > sizeof(buf)) {
        ticks = sizeof(buf);
    }
    memset(buf, '1', ticks);

    for (size_t i = 0; i < *client_count; ) {
        ssize_t sent = send(clients[i], buf, ticks, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
            close(clients[i]);
            clients[i] = clients[*client_count - 1];
            (*client_count)--;
            fprintf(stderr, "[lw-keytickd] Client disconnected (%zu active)\n", *client_count);
            continue;
        }
        i++;
    }
}

int main(int argc, char **argv) {
    const char *sock_path = DEFAULT_SOCKET_PATH;
    if (argc >= 2 && argv[1][0] != '\0') {
        sock_path = argv[1];
    }

    signal(SIGINT, handle_signal);
    signal(SIGTERM, handle_signal);
    signal(SIGPIPE, SIG_IGN);

    bool socket_activated = false;
    int server_fd = get_systemd_socket_fd();
    if (server_fd >= 0) {
        socket_activated = true;
    } else {
        server_fd = create_server_socket(sock_path);
        if (server_fd < 0) {
            return 1;
        }
    }

    int inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (inotify_fd >= 0) {
        if (inotify_add_watch(inotify_fd, "/dev/input", IN_CREATE | IN_ATTRIB) < 0) {
            close(inotify_fd);
            inotify_fd = -1;
        }
    }

    fprintf(stderr, "[lw-keytickd] Listening (%s) — idle until a client connects\n",
            socket_activated ? "systemd socket activation" : sock_path);

    int clients[MAX_CLIENTS];
    size_t client_count = 0;
    Keyboard kbds[MAX_KEYBOARDS];
    size_t kbd_count = 0;

    while (g_running) {
        struct pollfd pfds[2 + MAX_CLIENTS + MAX_KEYBOARDS];
        nfds_t nfds = 0;

        size_t server_idx = nfds;
        pfds[nfds++] = (struct pollfd){.fd = server_fd, .events = POLLIN};

        size_t inotify_idx = (size_t)-1;
        if (inotify_fd >= 0 && client_count > 0) {
            inotify_idx = nfds;
            pfds[nfds++] = (struct pollfd){.fd = inotify_fd, .events = POLLIN};
        }

        size_t client_start = nfds;
        for (size_t i = 0; i < client_count; i++) {
            pfds[nfds++] = (struct pollfd){.fd = clients[i], .events = POLLIN};
        }

        size_t kbd_start = nfds;
        for (size_t i = 0; i < kbd_count; i++) {
            pfds[nfds++] = (struct pollfd){.fd = kbds[i].fd, .events = POLLIN};
        }

        int rc = poll(pfds, nfds, 1000);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("poll");
            break;
        }
        if (rc == 0) {
            continue;
        }

        if (pfds[server_idx].revents & POLLIN) {
            for (;;) {
                int cfd = accept4(server_fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
                if (cfd < 0) {
                    break;
                }
                if (client_count >= MAX_CLIENTS) {
                    close(cfd);
                    continue;
                }
                bool was_idle = (client_count == 0);
                clients[client_count++] = cfd;
                fprintf(stderr, "[lw-keytickd] Client connected (%zu active)\n", client_count);
                if (was_idle) {
                    scan_keyboards(kbds, &kbd_count);
                }
            }
        }

        for (size_t i = 0; i < client_count; ) {
            short rev = pfds[client_start + i].revents;
            if (rev & (POLLHUP | POLLERR | POLLNVAL | POLLIN)) {
                char discard[64];
                ssize_t n = recv(clients[i], discard, sizeof(discard), MSG_DONTWAIT);
                if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) ||
                    (rev & (POLLHUP | POLLERR | POLLNVAL))) {
                    close(clients[i]);
                    clients[i] = clients[client_count - 1];
                    pfds[client_start + i] = pfds[client_start + client_count - 1];
                    client_count--;
                    fprintf(stderr, "[lw-keytickd] Client disconnected (%zu active)\n", client_count);
                    continue;
                }
            }
            i++;
        }

        if (client_count == 0) {
            if (kbd_count > 0) {
                close_keyboards(kbds, &kbd_count);
                fprintf(stderr, "[lw-keytickd] No clients; closed keyboard devices\n");
            }
            continue;
        }

        if (inotify_idx != (size_t)-1 && (pfds[inotify_idx].revents & POLLIN)) {
            char ibuf[1024];
            while (read(inotify_fd, ibuf, sizeof(ibuf)) > 0) {
            }
            scan_keyboards(kbds, &kbd_count);
        }

        size_t total_ticks = 0;
        for (size_t i = 0; i < kbd_count; ) {
            short rev = pfds[kbd_start + i].revents;
            if (!(rev & (POLLIN | POLLERR | POLLHUP))) {
                i++;
                continue;
            }

            struct input_event evs[64];
            ssize_t n = read(kbds[i].fd, evs, sizeof(evs));
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    i++;
                    continue;
                }
                fprintf(stderr, "[lw-keytickd] Keyboard removed: %s (%s)\n", kbds[i].name, kbds[i].path);
                close(kbds[i].fd);
                kbds[i] = kbds[kbd_count - 1];
                pfds[kbd_start + i] = pfds[kbd_start + kbd_count - 1];
                kbd_count--;
                continue;
            }

            size_t count = (size_t)n / sizeof(struct input_event);
            for (size_t j = 0; j < count; j++) {
                if (evs[j].type == EV_KEY && evs[j].value == 1 && evs[j].code < 256 &&
                    !is_ignored_key(evs[j].code)) {
                    total_ticks++;
                }
            }
            i++;
        }

        broadcast_ticks(clients, &client_count, total_ticks);
        if (client_count == 0 && kbd_count > 0) {
            close_keyboards(kbds, &kbd_count);
            fprintf(stderr, "[lw-keytickd] No clients; closed keyboard devices\n");
        }
    }

    close_keyboards(kbds, &kbd_count);
    for (size_t i = 0; i < client_count; i++) {
        close(clients[i]);
    }
    if (inotify_fd >= 0) {
        close(inotify_fd);
    }
    close(server_fd);
    if (!socket_activated) {
        unlink(sock_path);
    }
    return 0;
}
