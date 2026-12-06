#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_SOCKET_PATH "/run/lw-keytick/tick.sock"
#define DEFAULT_WINDOW_NAME "Typing Desktop Companion"

typedef struct _XDisplay Display;
typedef unsigned long XID;
typedef XID Window;
typedef unsigned long Atom;
typedef unsigned long Time;
typedef unsigned long KeySym;
typedef unsigned char KeyCode;
typedef int Bool;
typedef int Status;

enum {
    X11_False = 0,
    X11_True = 1,
    X11_None = 0,
    X11_CurrentTime = 0,
    X11_KeyPress = 2,
    X11_KeyRelease = 3,
    X11_BadWindow = 3,
    X11_AnyPropertyType = 0,
    X11_KeyPressMask = 1 << 0,
    X11_KeyReleaseMask = 1 << 1
};

typedef struct {
    int type;
    unsigned long serial;
    Bool send_event;
    Display *display;
    Window window;
    Window root;
    Window subwindow;
    Time time;
    int x, y;
    int x_root, y_root;
    unsigned int state;
    unsigned int keycode;
    Bool same_screen;
} XKeyEvent;

typedef union {
    int type;
    XKeyEvent xkey;
    long pad[24];
} XEvent;

typedef struct {
    int type;
    Display *display;
    XID resourceid;
    unsigned long serial;
    unsigned char error_code;
    unsigned char request_code;
    unsigned char minor_code;
} XErrorEvent;

typedef int (*XErrorHandler)(Display *, XErrorEvent *);

typedef struct {
    void *handle;
    Display *(*XOpenDisplay)(const char *);
    int (*XCloseDisplay)(Display *);
    Window (*XDefaultRootWindow)(Display *);
    Atom (*XInternAtom)(Display *, const char *, Bool);
    Status (*XQueryTree)(Display *, Window, Window *, Window *, Window **, unsigned int *);
    int (*XGetWindowProperty)(Display *, Window, Atom, long, long, Bool, Atom, Atom *, int *,
                              unsigned long *, unsigned long *, unsigned char **);
    Status (*XFetchName)(Display *, Window, char **);
    int (*XFree)(void *);
    KeyCode (*XKeysymToKeycode)(Display *, KeySym);
    Status (*XSendEvent)(Display *, Window, Bool, long, XEvent *);
    int (*XFlush)(Display *);
    int (*XSync)(Display *, Bool);
    XErrorHandler (*XSetErrorHandler)(XErrorHandler);
} X11Api;

static volatile sig_atomic_t g_running = 1;
static volatile int g_bad_window = 0;

static void handle_signal(int sig) {
    (void)sig;
    g_running = 0;
}

static int x11_error_handler(Display *dpy, XErrorEvent *ev) {
    (void)dpy;
    if (ev && ev->error_code == X11_BadWindow) {
        g_bad_window = 1;
    }
    return 0;
}

#define LOAD_SYM(api, name)                                                         \
    do {                                                                            \
        *(void **)(&(api)->name) = dlsym((api)->handle, #name);                     \
        if (!(api)->name) {                                                         \
            fprintf(stderr, "[lw-bridge] Missing libX11 symbol: %s\n", #name);      \
            return false;                                                           \
        }                                                                           \
    } while (0)

static bool load_x11(X11Api *x11) {
    memset(x11, 0, sizeof(*x11));
    x11->handle = dlopen("libX11.so.6", RTLD_LAZY);
    if (!x11->handle) {
        fprintf(stderr, "[lw-bridge] Cannot load libX11.so.6: %s\n", dlerror());
        return false;
    }

    LOAD_SYM(x11, XOpenDisplay);
    LOAD_SYM(x11, XCloseDisplay);
    LOAD_SYM(x11, XDefaultRootWindow);
    LOAD_SYM(x11, XInternAtom);
    LOAD_SYM(x11, XQueryTree);
    LOAD_SYM(x11, XGetWindowProperty);
    LOAD_SYM(x11, XFetchName);
    LOAD_SYM(x11, XFree);
    LOAD_SYM(x11, XKeysymToKeycode);
    LOAD_SYM(x11, XSendEvent);
    LOAD_SYM(x11, XFlush);
    LOAD_SYM(x11, XSync);
    LOAD_SYM(x11, XSetErrorHandler);
    return true;
}

static bool window_name_matches(const X11Api *x11, Display *dpy, Window w, Atom net_wm_name,
                                const char *needle) {
    Atom actual_type = X11_None;
    int actual_format = 0;
    unsigned long nitems = 0;
    unsigned long bytes_after = 0;
    unsigned char *prop = NULL;

    if (net_wm_name != X11_None &&
        x11->XGetWindowProperty(dpy, w, net_wm_name, 0, 256, X11_False, X11_AnyPropertyType,
                                &actual_type, &actual_format, &nitems, &bytes_after, &prop) == 0 &&
        prop != NULL) {
        bool match = (actual_format == 8 && nitems > 0 && strstr((const char *)prop, needle) != NULL);
        x11->XFree(prop);
        if (match) {
            return true;
        }
    }

    char *wm_name = NULL;
    if (x11->XFetchName(dpy, w, &wm_name) && wm_name != NULL) {
        bool match = (strstr(wm_name, needle) != NULL);
        x11->XFree(wm_name);
        if (match) {
            return true;
        }
    }

    return false;
}

static Window find_window_recursive(const X11Api *x11, Display *dpy, Window w, Atom net_wm_name,
                                    const char *needle) {
    if (window_name_matches(x11, dpy, w, net_wm_name, needle)) {
        return w;
    }

    Window root = X11_None;
    Window parent = X11_None;
    Window *children = NULL;
    unsigned int nchildren = 0;

    if (!x11->XQueryTree(dpy, w, &root, &parent, &children, &nchildren) || !children) {
        return X11_None;
    }

    Window found = X11_None;
    for (unsigned int i = 0; i < nchildren; i++) {
        found = find_window_recursive(x11, dpy, children[i], net_wm_name, needle);
        if (found != X11_None) {
            break;
        }
    }

    x11->XFree(children);
    return found;
}

static bool send_safe_key(const X11Api *x11, Display *dpy, Window root, Window target,
                          KeyCode keycode) {
    XEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.xkey.display = dpy;
    ev.xkey.window = target;
    ev.xkey.root = root;
    ev.xkey.subwindow = X11_None;
    ev.xkey.time = X11_CurrentTime;
    ev.xkey.x = 1;
    ev.xkey.y = 1;
    ev.xkey.x_root = 1;
    ev.xkey.y_root = 1;
    ev.xkey.same_screen = X11_True;
    ev.xkey.state = 0;
    ev.xkey.keycode = keycode;

    g_bad_window = 0;

    ev.xkey.type = X11_KeyPress;
    x11->XSendEvent(dpy, target, X11_True, X11_KeyPressMask, &ev);
    x11->XFlush(dpy);

    struct timespec ts = {.tv_sec = 0, .tv_nsec = 3000000L}; /* 3 ms */
    nanosleep(&ts, NULL);

    ev.xkey.type = X11_KeyRelease;
    x11->XSendEvent(dpy, target, X11_True, X11_KeyReleaseMask, &ev);
    x11->XSync(dpy, X11_False);

    return g_bad_window == 0;
}

static int connect_tick_socket(const char *sock_path) {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -1;
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(sock_path) >= sizeof(addr.sun_path)) {
        close(fd);
        errno = ENAMETOOLONG;
        return -1;
    }
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", sock_path);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }
    return fd;
}

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static void print_usage(const char *prog) {
    fprintf(stderr,
            "Usage: %s [--socket PATH] [--window NAME] [--test] [--check-x11]\n"
            "  --socket PATH   Unix socket path (default: %s)\n"
            "  --window NAME   Target X11 window substring (default: \"%s\")\n"
            "  --test          Send 3 test keys ('a', 'b', 'c') directly and exit\n"
            "  --check-x11     Verify libX11.so.6 symbol loading and exit\n",
            prog, DEFAULT_SOCKET_PATH, DEFAULT_WINDOW_NAME);
}

int main(int argc, char **argv) {
    const char *sock_path = DEFAULT_SOCKET_PATH;
    const char *window_name = getenv("LW_WINDOW_NAME");
    if (!window_name || !window_name[0]) {
        window_name = DEFAULT_WINDOW_NAME;
    }
    bool test_mode = false;
    bool check_x11_only = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--socket") == 0 && i + 1 < argc) {
            sock_path = argv[++i];
        } else if (strcmp(argv[i], "--window") == 0 && i + 1 < argc) {
            window_name = argv[++i];
        } else if (strcmp(argv[i], "--test") == 0) {
            test_mode = true;
        } else if (strcmp(argv[i], "--check-x11") == 0) {
            check_x11_only = true;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        } else {
            print_usage(argv[0]);
            return 2;
        }
    }

    signal(SIGINT, handle_signal);
    signal(SIGTERM, handle_signal);
    signal(SIGPIPE, SIG_IGN);

    X11Api x11;
    if (!load_x11(&x11)) {
        return 1;
    }
    if (check_x11_only) {
        printf("[lw-bridge] libX11.so.6 loaded and all symbols resolved OK.\n");
        dlclose(x11.handle);
        return 0;
    }

    Display *dpy = x11.XOpenDisplay(NULL);
    if (!dpy) {
        fprintf(stderr,
                "[lw-bridge] Cannot open X11 display (DISPLAY=%s). Make sure XWayland is active.\n",
                getenv("DISPLAY") ? getenv("DISPLAY") : "(unset)");
        dlclose(x11.handle);
        return 1;
    }

    x11.XSetErrorHandler(x11_error_handler);
    Window root = x11.XDefaultRootWindow(dpy);
    Atom net_wm_name = x11.XInternAtom(dpy, "_NET_WM_NAME", X11_True);

    const char *safe_chars = "asdfjklghqweruiop";
    KeyCode safe_codes[32];
    size_t safe_count = 0;
    for (size_t i = 0; safe_chars[i] != '\0' && safe_count < 32; i++) {
        KeyCode kc = x11.XKeysymToKeycode(dpy, (KeySym)(unsigned char)safe_chars[i]);
        if (kc != 0) {
            safe_codes[safe_count++] = kc;
        }
    }
    if (safe_count == 0) {
        fprintf(stderr, "[lw-bridge] Failed to map any safe X11 keycodes.\n");
        x11.XCloseDisplay(dpy);
        dlclose(x11.handle);
        return 1;
    }

    if (test_mode) {
        Window win = find_window_recursive(&x11, dpy, root, net_wm_name, window_name);
        if (win == X11_None) {
            fprintf(stderr, "[lw-bridge] Window matching \"%s\" not found.\n", window_name);
            x11.XCloseDisplay(dpy);
            dlclose(x11.handle);
            return 1;
        }
        printf("[lw-bridge] Found \"%s\" (WID=%lu). Sending 3 test keys...\n", window_name, win);
        const char *test_keys = "abc";
        for (int i = 0; test_keys[i] != '\0'; i++) {
            KeyCode kc = x11.XKeysymToKeycode(dpy, (KeySym)(unsigned char)test_keys[i]);
            if (kc != 0) {
                send_safe_key(&x11, dpy, root, win, kc);
            }
        }
        printf("[lw-bridge] Done.\n");
        x11.XCloseDisplay(dpy);
        dlclose(x11.handle);
        return 0;
    }

    int sock_fd = -1;
    Window target_win = X11_None;
    uint64_t last_win_search = 0;
    uint64_t last_conn_err = 0;
    size_t key_idx = 0;

    fprintf(stderr, "[lw-bridge] Started (socket=%s, window=\"%s\")\n", sock_path, window_name);

    while (g_running) {
        if (sock_fd < 0) {
            sock_fd = connect_tick_socket(sock_path);
            if (sock_fd < 0) {
                uint64_t now = now_ms();
                if (last_conn_err == 0 || now - last_conn_err >= 5000) {
                    last_conn_err = now;
                    fprintf(stderr, "[lw-bridge] Waiting for %s: %s\n", sock_path, strerror(errno));
                }
                struct timespec ts = {.tv_sec = 1, .tv_nsec = 0};
                nanosleep(&ts, NULL);
                continue;
            }
            last_conn_err = 0;
            fprintf(stderr, "[lw-bridge] Connected to %s\n", sock_path);
        }

        struct pollfd pfd = {.fd = sock_fd, .events = POLLIN};
        int rc = poll(&pfd, 1, 1000);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (rc == 0) {
            continue;
        }

        char buf[64];
        ssize_t n = read(sock_fd, buf, sizeof(buf));
        if (n <= 0) {
            if (n < 0 && errno == EINTR) {
                continue;
            }
            fprintf(stderr, "[lw-bridge] Disconnected from daemon, reconnecting...\n");
            close(sock_fd);
            sock_fd = -1;
            continue;
        }

        if (target_win == X11_None) {
            uint64_t now = now_ms();
            if (now - last_win_search >= 2000) {
                last_win_search = now;
                target_win = find_window_recursive(&x11, dpy, root, net_wm_name, window_name);
                if (target_win != X11_None) {
                    fprintf(stderr, "[lw-bridge] Found window \"%s\" (WID=%lu)\n", window_name,
                            target_win);
                }
            }
            if (target_win == X11_None) {
                continue;
            }
        }

        for (ssize_t i = 0; i < n; i++) {
            if (buf[i] != '1') {
                continue;
            }
            KeyCode kc = safe_codes[key_idx % safe_count];
            key_idx++;
            if (!send_safe_key(&x11, dpy, root, target_win, kc)) {
                fprintf(stderr, "[lw-bridge] Target window closed; will search again.\n");
                target_win = X11_None;
                last_win_search = 0;
                break;
            }
        }
    }

    if (sock_fd >= 0) {
        close(sock_fd);
    }
    x11.XCloseDisplay(dpy);
    dlclose(x11.handle);
    return 0;
}
