#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "brew_runner.h"
#include "brew_parse.h"
#include "app_log.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#include <windows.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

enum {
    BREW_OUTPUT_QUEUE_CAP = 256 * 1024,
    BREW_CAPTURE_MAX = 16 * 1024 * 1024,
    BREW_MAX_ARGS = 32,
};

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} byte_buf;

static void byte_buf_free(byte_buf *b) {
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static bool byte_buf_append(byte_buf *b, const char *chunk, size_t n) {
    if (!b || !chunk || n == 0) return true;
    if (b->len + n + 1 > BREW_CAPTURE_MAX) return false;
    if (b->len + n + 1 > b->cap) {
        size_t next_cap = b->cap > 0 ? b->cap * 2 : 4096;
        while (next_cap < b->len + n + 1) next_cap *= 2;
        if (next_cap > BREW_CAPTURE_MAX) next_cap = BREW_CAPTURE_MAX;
        char *next = realloc(b->data, next_cap);
        if (!next) return false;
        b->data = next;
        b->cap = next_cap;
    }
    memcpy(b->data + b->len, chunk, n);
    b->len += n;
    b->data[b->len] = '\0';
    return true;
}

static void copy_str(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t len = strlen(src);
    if (len >= cap) len = cap - 1;
    memcpy(dst, src, len);
    dst[len] = '\0';
}

/* Strip ANSI escape sequences for plain summary display. */
static void strip_ansi_into(const char *src, size_t src_len, char *dst, size_t dst_cap) {
    if (!dst || dst_cap == 0) return;
    size_t out = 0;
    size_t i = 0;
    while (i < src_len && out + 1 < dst_cap) {
        if ((unsigned char)src[i] == 0x1b && i + 1 < src_len && src[i + 1] == '[') {
            i += 2;
            while (i < src_len && !((unsigned char)src[i] >= 0x40 && (unsigned char)src[i] <= 0x7e)) {
                ++i;
            }
            if (i < src_len) ++i;
            continue;
        }
        if (src[i] == '\r') {
            ++i;
            continue;
        }
        dst[out++] = src[i++];
    }
    dst[out] = '\0';
}

#ifndef _WIN32

static bool is_executable_file(const char *path) {
    if (!path || !path[0]) return false;
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) && access(path, X_OK) == 0;
}

bool brew_detect_executable(const char *override_path, char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';

    if (override_path && override_path[0]) {
        if (is_executable_file(override_path)) {
            copy_str(out, cap, override_path);
            return true;
        }
    }

    const char *env_prefix = getenv("HOMEBREW_PREFIX");
    if (env_prefix && env_prefix[0]) {
        char candidate[512];
        int n = snprintf(candidate, sizeof candidate, "%s/bin/brew", env_prefix);
        if (n > 0 && (size_t)n < sizeof candidate && is_executable_file(candidate)) {
            copy_str(out, cap, candidate);
            return true;
        }
    }

    static const char *const candidates[] = {
        "/opt/homebrew/bin/brew",
        "/usr/local/bin/brew",
        "/home/linuxbrew/.linuxbrew/bin/brew",
    };
    for (size_t i = 0; i < sizeof candidates / sizeof candidates[0]; ++i) {
        if (is_executable_file(candidates[i])) {
            copy_str(out, cap, candidates[i]);
            return true;
        }
    }

    const char *path_env = getenv("PATH");
    if (path_env && path_env[0]) {
        const char *p = path_env;
        while (*p) {
            const char *colon = strchr(p, ':');
            size_t seg_len = colon ? (size_t)(colon - p) : strlen(p);
            if (seg_len > 0 && seg_len < 480) {
                char candidate[512];
                int n = snprintf(candidate, sizeof candidate, "%.*s/brew", (int)seg_len, p);
                if (n > 0 && (size_t)n < sizeof candidate && is_executable_file(candidate)) {
                    copy_str(out, cap, candidate);
                    return true;
                }
            }
            if (!colon) break;
            p = colon + 1;
        }
    }
    return false;
}

struct brew_manager {
    pthread_mutex_t mu;
    bool shutting_down;
    brew_runner_config config;

    /* Environment & Inventory */
    brew_env_info env;
    brew_inventory inventory;
    uint64_t inventory_gen;
    bool refreshing;
    bool has_refresh_thread;
    pthread_t refresh_thread;
    pid_t refresh_pid;
    char refresh_error[256];

    /* Search */
    brew_search_results search_results;
    uint64_t search_gen;
    uint64_t search_req_id;
    bool searching;
    bool has_search_thread;
    pthread_t search_thread;
    pid_t search_pid;
    char search_error[256];

    /* Inspect */
    bool has_inspected;
    brew_package inspected_pkg;
    uint64_t inspect_gen;
    uint64_t inspect_req_id;
    bool inspecting;
    bool has_inspect_thread;
    pthread_t inspect_thread;
    pid_t inspect_pid;
    char inspect_error[256];

    /* Streaming command job */
    brew_job_info job;
    brew_job_event job_event;
    bool job_cancel_requested;
    bool has_job_thread;
    pthread_t job_thread;
    pid_t job_pid;
    uint64_t next_job_id;

    /* Ring buffer for streamed console output */
    char *out_queue;
    size_t out_head;
    size_t out_len;
};

static void kill_child_group(pid_t pid) {
    if (pid <= 0) return;
    kill(-pid, SIGTERM);
}

static void setup_child_env(const char *brew_exe, bool allow_auto_update, bool enable_color) {
    char dir[512] = "";
    const char *slash = strrchr(brew_exe, '/');
    if (slash && slash > brew_exe) {
        size_t n = (size_t)(slash - brew_exe);
        if (n >= sizeof dir) n = sizeof dir - 1;
        memcpy(dir, brew_exe, n);
        dir[n] = '\0';
    }
    const char *old_path = getenv("PATH");
    char new_path[2048];
    snprintf(new_path, sizeof new_path, "%s%s/opt/homebrew/bin:/opt/homebrew/sbin:/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/usr/sbin:/sbin%s%s",
             dir[0] ? dir : "",
             dir[0] ? ":" : "",
             (old_path && old_path[0]) ? ":" : "",
             (old_path && old_path[0]) ? old_path : "");
    setenv("PATH", new_path, 1);
    setenv("HOMEBREW_NO_ENV_HINTS", "1", 1);
    setenv("NONINTERACTIVE", "1", 1);
    if (!allow_auto_update) {
        setenv("HOMEBREW_NO_AUTO_UPDATE", "1", 1);
    } else {
        unsetenv("HOMEBREW_NO_AUTO_UPDATE");
    }
    if (enable_color) {
        setenv("HOMEBREW_COLOR", "1", 1);
        setenv("CLICOLOR_FORCE", "1", 1);
    } else {
        setenv("HOMEBREW_NO_COLOR", "1", 1);
        unsetenv("HOMEBREW_COLOR");
        unsetenv("CLICOLOR_FORCE");
    }
}

/* Spawn an executable, capture stdout (and optionally stderr), cancellable via pid_slot. */
static int run_capture(brew_manager *mgr, pid_t *pid_slot,
                       const char *exe, const char *const *argv,
                       bool merge_stderr, bool allow_auto_update,
                       byte_buf *stdout_buf, bool *was_cancelled) {
    if (was_cancelled) *was_cancelled = false;
    int pipe_fd[2];
    if (pipe(pipe_fd) != 0) return -1;

    pid_t pid = fork();
    if (pid < 0) {
        close(pipe_fd[0]);
        close(pipe_fd[1]);
        return -1;
    }
    if (pid == 0) {
        setpgid(0, 0);
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            close(devnull);
        }
        dup2(pipe_fd[1], STDOUT_FILENO);
        if (merge_stderr) {
            dup2(pipe_fd[1], STDERR_FILENO);
        } else {
            int dn_err = open("/dev/null", O_WRONLY);
            if (dn_err >= 0) {
                dup2(dn_err, STDERR_FILENO);
                close(dn_err);
            }
        }
        close(pipe_fd[0]);
        close(pipe_fd[1]);
        setup_child_env(exe, allow_auto_update, false);
        execvp(exe, (char *const *)argv);
        _exit(127);
    }

    close(pipe_fd[1]);
    setpgid(pid, pid);

    pthread_mutex_lock(&mgr->mu);
    if (pid_slot) *pid_slot = pid;
    bool abort_now = mgr->shutting_down;
    pthread_mutex_unlock(&mgr->mu);

    if (abort_now) {
        kill_child_group(pid);
    }

    int flags = fcntl(pipe_fd[0], F_GETFL, 0);
    if (flags >= 0) fcntl(pipe_fd[0], F_SETFL, flags | O_NONBLOCK);

    char chunk[8192];
    bool cancelled = abort_now;
    for (;;) {
        struct pollfd pfd = { .fd = pipe_fd[0], .events = POLLIN };
        int pr = poll(&pfd, 1, 50);
        if (pr > 0) {
            ssize_t r = read(pipe_fd[0], chunk, sizeof chunk);
            if (r > 0) {
                if (stdout_buf) byte_buf_append(stdout_buf, chunk, (size_t)r);
            } else if (r == 0) {
                break;
            } else if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
                break;
            }
        } else if (pr < 0 && errno != EINTR) {
            break;
        }
        pthread_mutex_lock(&mgr->mu);
        bool stop = mgr->shutting_down || (pid_slot && *pid_slot == 0);
        pthread_mutex_unlock(&mgr->mu);
        if (stop && !cancelled) {
            cancelled = true;
            kill_child_group(pid);
        }
    }
    close(pipe_fd[0]);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}

    pthread_mutex_lock(&mgr->mu);
    if (pid_slot && *pid_slot == pid) *pid_slot = 0;
    pthread_mutex_unlock(&mgr->mu);

    if (was_cancelled) *was_cancelled = cancelled;
    if (cancelled) return -1;
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return -1;
}

static void queue_output_locked(brew_manager *mgr, const char *data, size_t n) {
    if (!mgr->out_queue || !data || n == 0) return;
    if (n >= BREW_OUTPUT_QUEUE_CAP) {
        data += n - BREW_OUTPUT_QUEUE_CAP;
        n = BREW_OUTPUT_QUEUE_CAP;
    }
    if (mgr->out_len + n > BREW_OUTPUT_QUEUE_CAP) {
        size_t drop = (mgr->out_len + n) - BREW_OUTPUT_QUEUE_CAP;
        mgr->out_head = (mgr->out_head + drop) % BREW_OUTPUT_QUEUE_CAP;
        mgr->out_len -= drop;
    }
    size_t tail = (mgr->out_head + mgr->out_len) % BREW_OUTPUT_QUEUE_CAP;
    size_t first = BREW_OUTPUT_QUEUE_CAP - tail;
    if (first > n) first = n;
    memcpy(mgr->out_queue + tail, data, first);
    if (n > first) {
        memcpy(mgr->out_queue, data + first, n - first);
    }
    mgr->out_len += n;
}

static void queue_output(brew_manager *mgr, const char *data, size_t n) {
    pthread_mutex_lock(&mgr->mu);
    queue_output_locked(mgr, data, n);
    pthread_mutex_unlock(&mgr->mu);
}

/* ---- Refresh worker ---------------------------------------------------- */

static void trim_line(const char *src, char *dst, size_t cap) {
    if (!dst || cap == 0) return;
    dst[0] = '\0';
    if (!src) return;
    while (*src && isspace((unsigned char)*src)) ++src;
    const char *end = src + strlen(src);
    while (end > src && isspace((unsigned char)end[-1])) --end;
    size_t n = (size_t)(end - src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void *refresh_worker(void *arg) {
    brew_manager *mgr = arg;
    brew_runner_config cfg;
    pthread_mutex_lock(&mgr->mu);
    cfg = mgr->config;
    pthread_mutex_unlock(&mgr->mu);

    brew_env_info env;
    memset(&env, 0, sizeof env);
    brew_inventory inv;
    brew_inventory_init(&inv);
    char err[256] = "";
    bool cancelled = false;

    if (!brew_detect_executable(cfg.executable_override, env.executable, sizeof env.executable)) {
        copy_str(err, sizeof err, "Homebrew executable not found. Install Homebrew or set its path in Settings.");
        goto finish;
    }
    env.available = true;

    /* 1. Version & prefix & cache */
    {
        byte_buf b = { 0 };
        const char *argv[] = { env.executable, "--version", NULL };
        if (run_capture(mgr, &mgr->refresh_pid, env.executable, argv, false, false, &b, &cancelled) == 0 && b.data) {
            brew_parse_version_line(b.data, env.version, sizeof env.version);
        }
        byte_buf_free(&b);
        if (cancelled) goto finish;
    }
    {
        byte_buf b = { 0 };
        const char *argv[] = { env.executable, "--prefix", NULL };
        if (run_capture(mgr, &mgr->refresh_pid, env.executable, argv, false, false, &b, &cancelled) == 0 && b.data) {
            trim_line(b.data, env.prefix, sizeof env.prefix);
        }
        byte_buf_free(&b);
        if (cancelled) goto finish;
    }
    {
        byte_buf b = { 0 };
        const char *argv[] = { env.executable, "--cache", NULL };
        if (run_capture(mgr, &mgr->refresh_pid, env.executable, argv, false, false, &b, &cancelled) == 0 && b.data) {
            trim_line(b.data, env.cache_dir, sizeof env.cache_dir);
        }
        byte_buf_free(&b);
        if (cancelled) goto finish;
    }
    if (env.cache_dir[0]) {
        byte_buf b = { 0 };
        const char *argv[] = { "/usr/bin/du", "-sh", env.cache_dir, NULL };
        if (run_capture(mgr, &mgr->refresh_pid, "/usr/bin/du", argv, false, false, &b, &cancelled) == 0 && b.data) {
            const char *p = b.data;
            while (*p && isspace((unsigned char)*p)) ++p;
            size_t i = 0;
            while (p[i] && !isspace((unsigned char)p[i]) && i + 1 < sizeof env.cache_size) {
                env.cache_size[i] = p[i];
                ++i;
            }
            env.cache_size[i] = '\0';
        }
        byte_buf_free(&b);
        if (cancelled) goto finish;
    }

    /* 2. Installed packages (formulae + casks) */
    {
        byte_buf b = { 0 };
        const char *argv[] = { env.executable, "info", "--json=v2", "--installed", NULL };
        int rc = run_capture(mgr, &mgr->refresh_pid, env.executable, argv, false, false, &b, &cancelled);
        if (!cancelled) {
            if (rc == 0 && b.data && b.len > 0) {
                if (!brew_parse_info_json(b.data, b.len, &inv)) {
                    copy_str(err, sizeof err, "Could not parse installed packages JSON from Homebrew.");
                }
            } else {
                snprintf(err, sizeof err, "brew info failed (exit code %d).", rc);
            }
        }
        byte_buf_free(&b);
        if (cancelled) goto finish;
    }

    /* 3. Outdated packages (respects --greedy preference) */
    {
        byte_buf b = { 0 };
        const char *argv_std[] = { env.executable, "outdated", "--json=v2", NULL };
        const char *argv_greedy[] = { env.executable, "outdated", "--json=v2", "--greedy", NULL };
        const char *const *argv = cfg.greedy_casks ? argv_greedy : argv_std;
        int rc = run_capture(mgr, &mgr->refresh_pid, env.executable, argv, false, false, &b, &cancelled);
        if (!cancelled && rc == 0 && b.data && b.len > 0) {
            brew_parse_outdated_json(b.data, b.len, &inv);
        }
        byte_buf_free(&b);
        if (cancelled) goto finish;
    }

    /* 4. Services */
    {
        byte_buf b = { 0 };
        const char *argv[] = { env.executable, "services", "list", "--json", NULL };
        int rc = run_capture(mgr, &mgr->refresh_pid, env.executable, argv, false, false, &b, &cancelled);
        if (!cancelled && rc == 0 && b.data && b.len > 0) {
            brew_parse_services_json(b.data, b.len, &inv);
        }
        byte_buf_free(&b);
        if (cancelled) goto finish;
    }

    /* 5. Taps */
    {
        byte_buf b = { 0 };
        const char *argv[] = { env.executable, "tap-info", "--installed", "--json", NULL };
        int rc = run_capture(mgr, &mgr->refresh_pid, env.executable, argv, false, false, &b, &cancelled);
        bool taps_ok = false;
        if (!cancelled && rc == 0 && b.data && b.len > 0) {
            taps_ok = brew_parse_taps_json(b.data, b.len, &inv);
        }
        byte_buf_free(&b);
        if (!cancelled && !taps_ok) {
            byte_buf fb = { 0 };
            const char *fb_argv[] = { env.executable, "tap", NULL };
            if (run_capture(mgr, &mgr->refresh_pid, env.executable, fb_argv, false, false, &fb, &cancelled) == 0 && fb.data) {
                brew_parse_taps_lines(fb.data, fb.len, &inv);
            }
            byte_buf_free(&fb);
        }
        if (cancelled) goto finish;
    }

    brew_inventory_finalize(&inv);

finish:
    pthread_mutex_lock(&mgr->mu);
    if (!cancelled && !mgr->shutting_down) {
        mgr->env = env;
        copy_str(mgr->refresh_error, sizeof mgr->refresh_error, err);
        if (!err[0] || !env.available) {
            brew_inventory_free(&mgr->inventory);
            mgr->inventory = inv;
            memset(&inv, 0, sizeof inv);
            mgr->inventory_gen++;
        }
    }
    mgr->refreshing = false;
    pthread_mutex_unlock(&mgr->mu);

    brew_inventory_free(&inv);
    return NULL;
}

/* ---- Search worker ----------------------------------------------------- */

typedef struct {
    brew_manager *mgr;
    uint64_t req_id;
    char query[192];
    brew_search_scope scope;
    bool search_desc;
} search_task;

static void *search_worker(void *arg) {
    search_task *task = arg;
    brew_manager *mgr = task->mgr;
    char exe[512];
    char override_path[512];

    pthread_mutex_lock(&mgr->mu);
    copy_str(override_path, sizeof override_path, mgr->config.executable_override);
    pthread_mutex_unlock(&mgr->mu);

    brew_search_results results = { 0 };
    char err[256] = "";
    bool cancelled = false;

    if (!brew_detect_executable(override_path, exe, sizeof exe)) {
        copy_str(err, sizeof err, "Homebrew executable not found.");
        goto done;
    }

    if (task->search_desc) {
        byte_buf b = { 0 };
        const char *argv[8];
        int ac = 0;
        argv[ac++] = exe;
        argv[ac++] = "search";
        argv[ac++] = "--desc";
        if (task->scope == BREW_SEARCH_FORMULAE) argv[ac++] = "--formula";
        else if (task->scope == BREW_SEARCH_CASKS) argv[ac++] = "--cask";
        argv[ac++] = "--";
        argv[ac++] = task->query;
        argv[ac] = NULL;
        int rc = run_capture(mgr, &mgr->search_pid, exe, argv, false, false, &b, &cancelled);
        if (!cancelled && b.data && b.len > 0) {
            brew_pkg_kind def_kind = (task->scope == BREW_SEARCH_CASKS) ? BREW_PKG_CASK : BREW_PKG_FORMULA;
            brew_parse_search_desc(b.data, b.len, def_kind, &results);
        } else if (!cancelled && rc != 0 && results.count == 0) {
            /* brew search exits 1 when no matches found; that's not an error. */
        }
        byte_buf_free(&b);
    } else {
        if (task->scope == BREW_SEARCH_ALL || task->scope == BREW_SEARCH_FORMULAE) {
            byte_buf b = { 0 };
            const char *argv[] = { exe, "search", "--formula", "--", task->query, NULL };
            run_capture(mgr, &mgr->search_pid, exe, argv, false, false, &b, &cancelled);
            if (!cancelled && b.data && b.len > 0) {
                brew_parse_search_names(b.data, b.len, BREW_PKG_FORMULA, &results);
            }
            byte_buf_free(&b);
            if (cancelled) goto done;
        }
        if (task->scope == BREW_SEARCH_ALL || task->scope == BREW_SEARCH_CASKS) {
            byte_buf b = { 0 };
            const char *argv[] = { exe, "search", "--cask", "--", task->query, NULL };
            run_capture(mgr, &mgr->search_pid, exe, argv, false, false, &b, &cancelled);
            if (!cancelled && b.data && b.len > 0) {
                brew_parse_search_names(b.data, b.len, BREW_PKG_CASK, &results);
            }
            byte_buf_free(&b);
            if (cancelled) goto done;
        }
    }

done:
    pthread_mutex_lock(&mgr->mu);
    if (!cancelled && !mgr->shutting_down && task->req_id == mgr->search_req_id) {
        /* Mark items that are already installed */
        for (int i = 0; i < results.count; ++i) {
            results.items[i].installed =
                brew_inventory_find(&mgr->inventory, results.items[i].kind, results.items[i].name) != NULL;
        }
        brew_search_results_free(&mgr->search_results);
        mgr->search_results = results;
        memset(&results, 0, sizeof results);
        copy_str(mgr->search_error, sizeof mgr->search_error, err);
        mgr->search_gen++;
        mgr->searching = false;
    } else if (task->req_id == mgr->search_req_id) {
        mgr->searching = false;
    }
    pthread_mutex_unlock(&mgr->mu);

    brew_search_results_free(&results);
    free(task);
    return NULL;
}

/* ---- Inspect worker ---------------------------------------------------- */

typedef struct {
    brew_manager *mgr;
    uint64_t req_id;
    brew_pkg_kind kind;
    char name[192];
} inspect_task;

static void *inspect_worker(void *arg) {
    inspect_task *task = arg;
    brew_manager *mgr = task->mgr;
    char exe[512];
    char override_path[512];

    pthread_mutex_lock(&mgr->mu);
    copy_str(override_path, sizeof override_path, mgr->config.executable_override);
    pthread_mutex_unlock(&mgr->mu);

    brew_package pkg;
    memset(&pkg, 0, sizeof pkg);
    bool parsed = false;
    bool cancelled = false;
    char err[256] = "";

    if (!brew_detect_executable(override_path, exe, sizeof exe)) {
        copy_str(err, sizeof err, "Homebrew executable not found.");
        goto done;
    }

    {
        byte_buf b = { 0 };
        const char *flag = task->kind == BREW_PKG_CASK ? "--cask" : "--formula";
        const char *argv[] = { exe, "info", "--json=v2", flag, "--", task->name, NULL };
        int rc = run_capture(mgr, &mgr->inspect_pid, exe, argv, false, false, &b, &cancelled);
        if (!cancelled) {
            if (rc == 0 && b.data && b.len > 0) {
                parsed = brew_parse_single_info_json(b.data, b.len, task->kind, &pkg);
                if (!parsed) copy_str(err, sizeof err, "Could not parse package info.");
            } else {
                snprintf(err, sizeof err, "Could not load details for %s.", task->name);
            }
        }
        byte_buf_free(&b);
    }

done:
    pthread_mutex_lock(&mgr->mu);
    if (!cancelled && !mgr->shutting_down && task->req_id == mgr->inspect_req_id) {
        brew_package_free(&mgr->inspected_pkg);
        memset(&mgr->inspected_pkg, 0, sizeof mgr->inspected_pkg);
        mgr->has_inspected = parsed;
        if (parsed) {
            mgr->inspected_pkg = pkg;
            memset(&pkg, 0, sizeof pkg);
        }
        copy_str(mgr->inspect_error, sizeof mgr->inspect_error, err);
        mgr->inspect_gen++;
        mgr->inspecting = false;
    } else if (task->req_id == mgr->inspect_req_id) {
        mgr->inspecting = false;
    }
    pthread_mutex_unlock(&mgr->mu);

    brew_package_free(&pkg);
    free(task);
    return NULL;
}

/* ---- Streaming command job worker -------------------------------------- */

typedef struct {
    brew_manager *mgr;
    char title[160];
    char exe[512];
    char *args[BREW_MAX_ARGS];
    int arg_count;
    bool mutating;
    bool allow_auto_update;
    bool is_doctor;
} job_task;

static void job_task_free(job_task *t) {
    if (!t) return;
    for (int i = 0; i < t->arg_count; ++i) free(t->args[i]);
    free(t);
}

static void *job_worker(void *arg) {
    job_task *task = arg;
    brew_manager *mgr = task->mgr;

    /* Echo the command cleanly into the terminal */
    char header[512];
    int hlen = snprintf(header, sizeof header, "\x1b[1;36m$ brew");
    for (int i = 0; i < task->arg_count && hlen > 0 && (size_t)hlen < sizeof header - 16; ++i) {
        int n = snprintf(header + hlen, sizeof header - (size_t)hlen, " %s", task->args[i]);
        if (n > 0) hlen += n;
    }
    if (hlen > 0 && (size_t)hlen < sizeof header - 8) {
        snprintf(header + hlen, sizeof header - (size_t)hlen, "\x1b[0m\n");
    }
    queue_output(mgr, header, strlen(header));

    const char *argv[BREW_MAX_ARGS + 2];
    argv[0] = task->exe;
    for (int i = 0; i < task->arg_count; ++i) argv[i + 1] = task->args[i];
    argv[task->arg_count + 1] = NULL;

    byte_buf full_out = { 0 };
    int exit_code = -1;
    bool cancelled = false;

    int pipe_fd[2];
    if (pipe(pipe_fd) != 0) {
        const char *msg = "\x1b[31mError: failed to create output pipe.\x1b[0m\n";
        queue_output(mgr, msg, strlen(msg));
        goto finish;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(pipe_fd[0]);
        close(pipe_fd[1]);
        const char *msg = "\x1b[31mError: failed to start brew process.\x1b[0m\n";
        queue_output(mgr, msg, strlen(msg));
        goto finish;
    }
    if (pid == 0) {
        setpgid(0, 0);
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            close(devnull);
        }
        dup2(pipe_fd[1], STDOUT_FILENO);
        dup2(pipe_fd[1], STDERR_FILENO);
        close(pipe_fd[0]);
        close(pipe_fd[1]);
        setup_child_env(task->exe, task->allow_auto_update, true);
        execvp(task->exe, (char *const *)argv);
        _exit(127);
    }

    close(pipe_fd[1]);
    setpgid(pid, pid);

    pthread_mutex_lock(&mgr->mu);
    mgr->job_pid = pid;
    bool abort_now = mgr->shutting_down || mgr->job_cancel_requested;
    pthread_mutex_unlock(&mgr->mu);

    if (abort_now) {
        cancelled = true;
        kill_child_group(pid);
    }

    int flags = fcntl(pipe_fd[0], F_GETFL, 0);
    if (flags >= 0) fcntl(pipe_fd[0], F_SETFL, flags | O_NONBLOCK);

    char chunk[4096];
    for (;;) {
        struct pollfd pfd = { .fd = pipe_fd[0], .events = POLLIN };
        int pr = poll(&pfd, 1, 50);
        if (pr > 0) {
            ssize_t r = read(pipe_fd[0], chunk, sizeof chunk);
            if (r > 0) {
                queue_output(mgr, chunk, (size_t)r);
                if (full_out.len < 64 * 1024) {
                    byte_buf_append(&full_out, chunk, (size_t)r);
                }
            } else if (r == 0) {
                break;
            } else if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
                break;
            }
        } else if (pr < 0 && errno != EINTR) {
            break;
        }

        pthread_mutex_lock(&mgr->mu);
        bool stop = mgr->shutting_down || mgr->job_cancel_requested;
        pthread_mutex_unlock(&mgr->mu);
        if (stop && !cancelled) {
            cancelled = true;
            kill_child_group(pid);
        }
    }
    close(pipe_fd[0]);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (WIFEXITED(status)) exit_code = WEXITSTATUS(status);

    pthread_mutex_lock(&mgr->mu);
    if (mgr->job_pid == pid) mgr->job_pid = 0;
    pthread_mutex_unlock(&mgr->mu);

finish:;
    brew_job_status final_status = cancelled ? BREW_JOB_CANCELLED :
                                   (exit_code == 0 ? BREW_JOB_SUCCEEDED : BREW_JOB_FAILED);
    char footer[128];
    if (final_status == BREW_JOB_SUCCEEDED) {
        snprintf(footer, sizeof footer, "\x1b[32m✓ Completed successfully.\x1b[0m\n\n");
    } else if (final_status == BREW_JOB_CANCELLED) {
        snprintf(footer, sizeof footer, "\x1b[33m■ Cancelled.\x1b[0m\n\n");
    } else {
        snprintf(footer, sizeof footer, "\x1b[31m✗ Failed (exit code %d).\x1b[0m\n\n", exit_code);
    }
    queue_output(mgr, footer, strlen(footer));

    pthread_mutex_lock(&mgr->mu);
    mgr->job.status = final_status;
    mgr->job.exit_code = exit_code;
    mgr->job_cancel_requested = false;
    if (!mgr->shutting_down) {
        mgr->job_event.has_event = true;
        mgr->job_event.status = final_status;
        copy_str(mgr->job_event.title, sizeof mgr->job_event.title, task->title);
        mgr->job_event.exit_code = exit_code;
        mgr->job_event.mutating = task->mutating;
        mgr->job_event.is_doctor = task->is_doctor;
        if (full_out.data && full_out.len > 0) {
            strip_ansi_into(full_out.data, full_out.len, mgr->job_event.summary, sizeof mgr->job_event.summary);
        } else {
            mgr->job_event.summary[0] = '\0';
        }
    }
    pthread_mutex_unlock(&mgr->mu);

    byte_buf_free(&full_out);
    job_task_free(task);
    return NULL;
}

/* ---- Public API (POSIX) ------------------------------------------------ */

brew_manager *brew_manager_create(void) {
    brew_manager *mgr = calloc(1, sizeof *mgr);
    if (!mgr) return NULL;
    pthread_mutex_init(&mgr->mu, NULL);
    mgr->out_queue = malloc(BREW_OUTPUT_QUEUE_CAP);
    if (!mgr->out_queue) {
        pthread_mutex_destroy(&mgr->mu);
        free(mgr);
        return NULL;
    }
    brew_inventory_init(&mgr->inventory);
    return mgr;
}

void brew_manager_destroy(brew_manager *mgr) {
    if (!mgr) return;

    pthread_mutex_lock(&mgr->mu);
    mgr->shutting_down = true;
    mgr->job_cancel_requested = true;
    pid_t p_ref = mgr->refresh_pid;
    pid_t p_srch = mgr->search_pid;
    pid_t p_insp = mgr->inspect_pid;
    pid_t p_job = mgr->job_pid;
    bool join_ref = mgr->has_refresh_thread;
    bool join_srch = mgr->has_search_thread;
    bool join_insp = mgr->has_inspect_thread;
    bool join_job = mgr->has_job_thread;
    pthread_t t_ref = mgr->refresh_thread;
    pthread_t t_srch = mgr->search_thread;
    pthread_t t_insp = mgr->inspect_thread;
    pthread_t t_job = mgr->job_thread;
    pthread_mutex_unlock(&mgr->mu);

    kill_child_group(p_ref);
    kill_child_group(p_srch);
    kill_child_group(p_insp);
    kill_child_group(p_job);

    if (join_ref) pthread_join(t_ref, NULL);
    if (join_srch) pthread_join(t_srch, NULL);
    if (join_insp) pthread_join(t_insp, NULL);
    if (join_job) pthread_join(t_job, NULL);

    brew_inventory_free(&mgr->inventory);
    brew_search_results_free(&mgr->search_results);
    brew_package_free(&mgr->inspected_pkg);
    free(mgr->out_queue);
    pthread_mutex_destroy(&mgr->mu);
    free(mgr);
}

void brew_manager_set_config(brew_manager *mgr, const brew_runner_config *cfg) {
    if (!mgr || !cfg) return;
    pthread_mutex_lock(&mgr->mu);
    mgr->config = *cfg;
    pthread_mutex_unlock(&mgr->mu);
}

bool brew_manager_refresh(brew_manager *mgr) {
    if (!mgr) return false;
    pthread_mutex_lock(&mgr->mu);
    if (mgr->shutting_down || mgr->refreshing) {
        pthread_mutex_unlock(&mgr->mu);
        return false;
    }
    bool need_join = mgr->has_refresh_thread;
    pthread_t old_thread = mgr->refresh_thread;
    mgr->has_refresh_thread = false;
    mgr->refreshing = true;
    pthread_mutex_unlock(&mgr->mu);

    if (need_join) pthread_join(old_thread, NULL);

    pthread_t tid;
    if (pthread_create(&tid, NULL, refresh_worker, mgr) != 0) {
        pthread_mutex_lock(&mgr->mu);
        mgr->refreshing = false;
        pthread_mutex_unlock(&mgr->mu);
        return false;
    }

    pthread_mutex_lock(&mgr->mu);
    mgr->refresh_thread = tid;
    mgr->has_refresh_thread = true;
    pthread_mutex_unlock(&mgr->mu);
    return true;
}

bool brew_manager_search(brew_manager *mgr, const char *query,
                         brew_search_scope scope, bool search_desc) {
    if (!mgr || !query || !query[0]) return false;

    pthread_mutex_lock(&mgr->mu);
    if (mgr->shutting_down) {
        pthread_mutex_unlock(&mgr->mu);
        return false;
    }
    pid_t old_pid = mgr->search_pid;
    mgr->search_pid = 0;
    bool need_join = mgr->has_search_thread;
    pthread_t old_thread = mgr->search_thread;
    mgr->has_search_thread = false;
    uint64_t req_id = ++mgr->search_req_id;
    mgr->searching = true;
    mgr->search_error[0] = '\0';
    pthread_mutex_unlock(&mgr->mu);

    if (old_pid > 0) kill_child_group(old_pid);
    if (need_join) pthread_join(old_thread, NULL);

    search_task *task = calloc(1, sizeof *task);
    if (!task) {
        pthread_mutex_lock(&mgr->mu);
        mgr->searching = false;
        pthread_mutex_unlock(&mgr->mu);
        return false;
    }
    task->mgr = mgr;
    task->req_id = req_id;
    copy_str(task->query, sizeof task->query, query);
    task->scope = scope;
    task->search_desc = search_desc;

    pthread_t tid;
    if (pthread_create(&tid, NULL, search_worker, task) != 0) {
        free(task);
        pthread_mutex_lock(&mgr->mu);
        mgr->searching = false;
        pthread_mutex_unlock(&mgr->mu);
        return false;
    }

    pthread_mutex_lock(&mgr->mu);
    mgr->search_thread = tid;
    mgr->has_search_thread = true;
    pthread_mutex_unlock(&mgr->mu);
    return true;
}

bool brew_manager_inspect(brew_manager *mgr, brew_pkg_kind kind, const char *name) {
    if (!mgr || !brew_validate_package_name(name)) return false;

    pthread_mutex_lock(&mgr->mu);
    if (mgr->shutting_down) {
        pthread_mutex_unlock(&mgr->mu);
        return false;
    }
    pid_t old_pid = mgr->inspect_pid;
    mgr->inspect_pid = 0;
    bool need_join = mgr->has_inspect_thread;
    pthread_t old_thread = mgr->inspect_thread;
    mgr->has_inspect_thread = false;
    uint64_t req_id = ++mgr->inspect_req_id;
    mgr->inspecting = true;
    mgr->inspect_error[0] = '\0';
    pthread_mutex_unlock(&mgr->mu);

    if (old_pid > 0) kill_child_group(old_pid);
    if (need_join) pthread_join(old_thread, NULL);

    inspect_task *task = calloc(1, sizeof *task);
    if (!task) {
        pthread_mutex_lock(&mgr->mu);
        mgr->inspecting = false;
        pthread_mutex_unlock(&mgr->mu);
        return false;
    }
    task->mgr = mgr;
    task->req_id = req_id;
    task->kind = kind;
    copy_str(task->name, sizeof task->name, name);

    pthread_t tid;
    if (pthread_create(&tid, NULL, inspect_worker, task) != 0) {
        free(task);
        pthread_mutex_lock(&mgr->mu);
        mgr->inspecting = false;
        pthread_mutex_unlock(&mgr->mu);
        return false;
    }

    pthread_mutex_lock(&mgr->mu);
    mgr->inspect_thread = tid;
    mgr->has_inspect_thread = true;
    pthread_mutex_unlock(&mgr->mu);
    return true;
}

bool brew_manager_run(brew_manager *mgr, const char *title,
                      const char *const *args, int arg_count,
                      bool mutating, bool allow_auto_update, bool is_doctor) {
    if (!mgr || !args || arg_count <= 0 || arg_count >= BREW_MAX_ARGS) return false;

    pthread_mutex_lock(&mgr->mu);
    if (mgr->shutting_down || mgr->job.status == BREW_JOB_RUNNING) {
        pthread_mutex_unlock(&mgr->mu);
        return false;
    }
    char override_path[512];
    copy_str(override_path, sizeof override_path, mgr->config.executable_override);
    bool cfg_auto_update = mgr->config.auto_update;
    bool need_join = mgr->has_job_thread;
    pthread_t old_thread = mgr->job_thread;
    mgr->has_job_thread = false;
    pthread_mutex_unlock(&mgr->mu);

    if (need_join) pthread_join(old_thread, NULL);

    char exe[512];
    if (!brew_detect_executable(override_path, exe, sizeof exe)) {
        return false;
    }

    job_task *task = calloc(1, sizeof *task);
    if (!task) return false;
    task->mgr = mgr;
    copy_str(task->title, sizeof task->title, title ? title : "Running brew");
    copy_str(task->exe, sizeof task->exe, exe);
    task->mutating = mutating;
    task->allow_auto_update = allow_auto_update || cfg_auto_update;
    task->is_doctor = is_doctor;
    for (int i = 0; i < arg_count; ++i) {
        size_t len = strlen(args[i]);
        task->args[i] = malloc(len + 1);
        if (!task->args[i]) {
            job_task_free(task);
            return false;
        }
        memcpy(task->args[i], args[i], len + 1);
        task->arg_count++;
    }

    char cmdline[384];
    int used = snprintf(cmdline, sizeof cmdline, "brew");
    for (int i = 0; i < arg_count && used > 0 && (size_t)used < sizeof cmdline - 4; ++i) {
        int n = snprintf(cmdline + used, sizeof cmdline - (size_t)used, " %s", args[i]);
        if (n > 0) used += n;
    }

    pthread_mutex_lock(&mgr->mu);
    mgr->job.status = BREW_JOB_RUNNING;
    copy_str(mgr->job.title, sizeof mgr->job.title, task->title);
    copy_str(mgr->job.command_line, sizeof mgr->job.command_line, cmdline);
    mgr->job.exit_code = 0;
    mgr->job.mutating = mutating;
    mgr->job.job_id = ++mgr->next_job_id;
    mgr->job_cancel_requested = false;
    pthread_mutex_unlock(&mgr->mu);

    app_log_info("Starting command: %s", cmdline);

    pthread_t tid;
    if (pthread_create(&tid, NULL, job_worker, task) != 0) {
        job_task_free(task);
        pthread_mutex_lock(&mgr->mu);
        mgr->job.status = BREW_JOB_FAILED;
        mgr->job.exit_code = -1;
        pthread_mutex_unlock(&mgr->mu);
        return false;
    }

    pthread_mutex_lock(&mgr->mu);
    mgr->job_thread = tid;
    mgr->has_job_thread = true;
    pthread_mutex_unlock(&mgr->mu);
    return true;
}

void brew_manager_cancel_job(brew_manager *mgr) {
    if (!mgr) return;
    pthread_mutex_lock(&mgr->mu);
    mgr->job_cancel_requested = true;
    pid_t pid = mgr->job_pid;
    pthread_mutex_unlock(&mgr->mu);
    if (pid > 0) kill_child_group(pid);
}

bool brew_manager_is_refreshing(brew_manager *mgr) {
    if (!mgr) return false;
    pthread_mutex_lock(&mgr->mu);
    bool v = mgr->refreshing;
    pthread_mutex_unlock(&mgr->mu);
    return v;
}

bool brew_manager_is_searching(brew_manager *mgr) {
    if (!mgr) return false;
    pthread_mutex_lock(&mgr->mu);
    bool v = mgr->searching;
    pthread_mutex_unlock(&mgr->mu);
    return v;
}

bool brew_manager_is_inspecting(brew_manager *mgr) {
    if (!mgr) return false;
    pthread_mutex_lock(&mgr->mu);
    bool v = mgr->inspecting;
    pthread_mutex_unlock(&mgr->mu);
    return v;
}

bool brew_manager_has_active_work(brew_manager *mgr) {
    if (!mgr) return false;
    pthread_mutex_lock(&mgr->mu);
    bool v = mgr->refreshing || mgr->searching || mgr->inspecting ||
             mgr->job.status == BREW_JOB_RUNNING || mgr->out_len > 0 || mgr->job_event.has_event;
    pthread_mutex_unlock(&mgr->mu);
    return v;
}

void brew_manager_get_env(brew_manager *mgr, brew_env_info *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!mgr) return;
    pthread_mutex_lock(&mgr->mu);
    *out = mgr->env;
    pthread_mutex_unlock(&mgr->mu);
}

void brew_manager_get_refresh_error(brew_manager *mgr, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!mgr) return;
    pthread_mutex_lock(&mgr->mu);
    copy_str(out, cap, mgr->refresh_error);
    pthread_mutex_unlock(&mgr->mu);
}

void brew_manager_get_job(brew_manager *mgr, brew_job_info *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!mgr) return;
    pthread_mutex_lock(&mgr->mu);
    *out = mgr->job;
    pthread_mutex_unlock(&mgr->mu);
}

bool brew_manager_take_job_event(brew_manager *mgr, brew_job_event *out) {
    if (!mgr || !out) return false;
    pthread_mutex_lock(&mgr->mu);
    bool has = mgr->job_event.has_event;
    if (has) {
        *out = mgr->job_event;
        mgr->job_event.has_event = false;
    }
    pthread_mutex_unlock(&mgr->mu);
    return has;
}

size_t brew_manager_drain_output(brew_manager *mgr, char *buf, size_t cap) {
    if (!mgr || !buf || cap == 0) return 0;
    pthread_mutex_lock(&mgr->mu);
    size_t n = mgr->out_len < cap ? mgr->out_len : cap;
    if (n > 0) {
        size_t first = BREW_OUTPUT_QUEUE_CAP - mgr->out_head;
        if (first > n) first = n;
        memcpy(buf, mgr->out_queue + mgr->out_head, first);
        if (n > first) {
            memcpy(buf + first, mgr->out_queue, n - first);
        }
        mgr->out_head = (mgr->out_head + n) % BREW_OUTPUT_QUEUE_CAP;
        mgr->out_len -= n;
    }
    pthread_mutex_unlock(&mgr->mu);
    return n;
}

static bool copy_inventory(brew_inventory *dst, const brew_inventory *src) {
    brew_inventory tmp;
    brew_inventory_init(&tmp);
    if (src->package_count > 0) {
        tmp.packages = calloc((size_t)src->package_count, sizeof(brew_package));
        if (!tmp.packages) return false;
        tmp.package_cap = src->package_count;
        for (int i = 0; i < src->package_count; ++i) {
            if (!brew_package_copy(&tmp.packages[i], &src->packages[i])) {
                tmp.package_count = i;
                brew_inventory_free(&tmp);
                return false;
            }
            tmp.package_count = i + 1;
        }
    }
    if (src->service_count > 0) {
        tmp.services = malloc((size_t)src->service_count * sizeof(brew_service));
        if (!tmp.services) {
            brew_inventory_free(&tmp);
            return false;
        }
        memcpy(tmp.services, src->services, (size_t)src->service_count * sizeof(brew_service));
        tmp.service_count = src->service_count;
        tmp.service_cap = src->service_count;
    }
    if (src->tap_count > 0) {
        tmp.taps = malloc((size_t)src->tap_count * sizeof(brew_tap));
        if (!tmp.taps) {
            brew_inventory_free(&tmp);
            return false;
        }
        memcpy(tmp.taps, src->taps, (size_t)src->tap_count * sizeof(brew_tap));
        tmp.tap_count = src->tap_count;
        tmp.tap_cap = src->tap_count;
    }
    tmp.formula_count = src->formula_count;
    tmp.cask_count = src->cask_count;
    tmp.outdated_count = src->outdated_count;
    tmp.leaf_count = src->leaf_count;
    tmp.running_service_count = src->running_service_count;

    brew_inventory_free(dst);
    *dst = tmp;
    return true;
}

bool brew_manager_sync_inventory(brew_manager *mgr, uint64_t *generation, brew_inventory *out) {
    if (!mgr || !generation || !out) return false;
    pthread_mutex_lock(&mgr->mu);
    if (mgr->inventory_gen == *generation) {
        pthread_mutex_unlock(&mgr->mu);
        return false;
    }
    bool ok = copy_inventory(out, &mgr->inventory);
    if (ok) *generation = mgr->inventory_gen;
    pthread_mutex_unlock(&mgr->mu);
    return ok;
}

bool brew_manager_sync_search(brew_manager *mgr, uint64_t *generation,
                              brew_search_results *out, char *err, size_t err_cap) {
    if (!mgr || !generation || !out) return false;
    pthread_mutex_lock(&mgr->mu);
    if (mgr->search_gen == *generation) {
        pthread_mutex_unlock(&mgr->mu);
        return false;
    }
    brew_search_results tmp = { 0 };
    if (mgr->search_results.count > 0) {
        tmp.items = malloc((size_t)mgr->search_results.count * sizeof(brew_search_item));
        if (tmp.items) {
            memcpy(tmp.items, mgr->search_results.items,
                   (size_t)mgr->search_results.count * sizeof(brew_search_item));
            tmp.count = mgr->search_results.count;
            tmp.cap = mgr->search_results.count;
        }
    }
    brew_search_results_free(out);
    *out = tmp;
    if (err && err_cap > 0) copy_str(err, err_cap, mgr->search_error);
    *generation = mgr->search_gen;
    pthread_mutex_unlock(&mgr->mu);
    return true;
}

bool brew_manager_sync_inspect(brew_manager *mgr, uint64_t *generation,
                               bool *has_pkg, brew_package *out, char *err, size_t err_cap) {
    if (!mgr || !generation || !has_pkg || !out) return false;
    pthread_mutex_lock(&mgr->mu);
    if (mgr->inspect_gen == *generation) {
        pthread_mutex_unlock(&mgr->mu);
        return false;
    }
    brew_package_free(out);
    memset(out, 0, sizeof *out);
    *has_pkg = mgr->has_inspected && brew_package_copy(out, &mgr->inspected_pkg);
    if (err && err_cap > 0) copy_str(err, err_cap, mgr->inspect_error);
    *generation = mgr->inspect_gen;
    pthread_mutex_unlock(&mgr->mu);
    return true;
}

#else /* _WIN32 stubs so Windows CI compiles and passes smoke tests cleanly */

struct brew_manager {
    brew_runner_config config;
    uint64_t inventory_gen;
    uint64_t search_gen;
    uint64_t inspect_gen;
};

bool brew_detect_executable(const char *override_path, char *out, size_t cap) {
    (void)override_path;
    if (out && cap > 0) out[0] = '\0';
    return false;
}

brew_manager *brew_manager_create(void) {
    return calloc(1, sizeof(brew_manager));
}

void brew_manager_destroy(brew_manager *mgr) { free(mgr); }

void brew_manager_set_config(brew_manager *mgr, const brew_runner_config *cfg) {
    if (mgr && cfg) mgr->config = *cfg;
}

bool brew_manager_refresh(brew_manager *mgr) {
    if (!mgr) return false;
    mgr->inventory_gen++;
    return true;
}

bool brew_manager_search(brew_manager *mgr, const char *query,
                         brew_search_scope scope, bool search_desc) {
    (void)query; (void)scope; (void)search_desc;
    if (!mgr) return false;
    mgr->search_gen++;
    return true;
}

bool brew_manager_inspect(brew_manager *mgr, brew_pkg_kind kind, const char *name) {
    (void)kind; (void)name;
    if (!mgr) return false;
    mgr->inspect_gen++;
    return true;
}

bool brew_manager_run(brew_manager *mgr, const char *title,
                      const char *const *args, int arg_count,
                      bool mutating, bool allow_auto_update, bool is_doctor) {
    (void)mgr; (void)title; (void)args; (void)arg_count;
    (void)mutating; (void)allow_auto_update; (void)is_doctor;
    return false;
}

void brew_manager_cancel_job(brew_manager *mgr) { (void)mgr; }
bool brew_manager_is_refreshing(brew_manager *mgr) { (void)mgr; return false; }
bool brew_manager_is_searching(brew_manager *mgr) { (void)mgr; return false; }
bool brew_manager_is_inspecting(brew_manager *mgr) { (void)mgr; return false; }
bool brew_manager_has_active_work(brew_manager *mgr) { (void)mgr; return false; }

void brew_manager_get_env(brew_manager *mgr, brew_env_info *out) {
    (void)mgr;
    if (out) memset(out, 0, sizeof *out);
}

void brew_manager_get_refresh_error(brew_manager *mgr, char *out, size_t cap) {
    (void)mgr;
    copy_str(out, cap, "Homebrew is available on macOS and Linux.");
}

void brew_manager_get_job(brew_manager *mgr, brew_job_info *out) {
    (void)mgr;
    if (out) memset(out, 0, sizeof *out);
}

bool brew_manager_take_job_event(brew_manager *mgr, brew_job_event *out) {
    (void)mgr; (void)out;
    return false;
}

size_t brew_manager_drain_output(brew_manager *mgr, char *buf, size_t cap) {
    (void)mgr; (void)buf; (void)cap;
    return 0;
}

bool brew_manager_sync_inventory(brew_manager *mgr, uint64_t *generation, brew_inventory *out) {
    if (!mgr || !generation || !out || *generation == mgr->inventory_gen) return false;
    *generation = mgr->inventory_gen;
    return true;
}

bool brew_manager_sync_search(brew_manager *mgr, uint64_t *generation,
                              brew_search_results *out, char *err, size_t err_cap) {
    if (!mgr || !generation || !out || *generation == mgr->search_gen) return false;
    copy_str(err, err_cap, "Homebrew is available on macOS and Linux.");
    *generation = mgr->search_gen;
    return true;
}

bool brew_manager_sync_inspect(brew_manager *mgr, uint64_t *generation,
                               bool *has_pkg, brew_package *out, char *err, size_t err_cap) {
    if (!mgr || !generation || !has_pkg || !out || *generation == mgr->inspect_gen) return false;
    *has_pkg = false;
    copy_str(err, err_cap, "Homebrew is available on macOS and Linux.");
    *generation = mgr->inspect_gen;
    return true;
}

#endif

/* ---- Validated convenience wrappers (shared across platforms) ---------- */

bool brew_manager_install(brew_manager *mgr, brew_pkg_kind kind, const char *name) {
    if (!brew_validate_package_name(name)) return false;
    char title[160];
    snprintf(title, sizeof title, "Installing %s", name);
    const char *args[] = { "install", kind == BREW_PKG_CASK ? "--cask" : "--formula", "--", name };
    return brew_manager_run(mgr, title, args, 4, true, false, false);
}

bool brew_manager_upgrade_pkg(brew_manager *mgr, brew_pkg_kind kind, const char *name) {
    if (!brew_validate_package_name(name)) return false;
    char title[160];
    snprintf(title, sizeof title, "Upgrading %s", name);
    const char *args[] = { "upgrade", kind == BREW_PKG_CASK ? "--cask" : "--formula", "--", name };
    return brew_manager_run(mgr, title, args, 4, true, false, false);
}

bool brew_manager_upgrade_all(brew_manager *mgr, bool greedy) {
    if (greedy) {
        const char *args[] = { "upgrade", "--greedy" };
        return brew_manager_run(mgr, "Upgrading all packages", args, 2, true, false, false);
    }
    const char *args[] = { "upgrade" };
    return brew_manager_run(mgr, "Upgrading all packages", args, 1, true, false, false);
}

bool brew_manager_uninstall(brew_manager *mgr, brew_pkg_kind kind, const char *name) {
    if (!brew_validate_package_name(name)) return false;
    char title[160];
    snprintf(title, sizeof title, "Uninstalling %s", name);
    const char *args[] = { "uninstall", kind == BREW_PKG_CASK ? "--cask" : "--formula", "--", name };
    return brew_manager_run(mgr, title, args, 4, true, false, false);
}

bool brew_manager_reinstall(brew_manager *mgr, brew_pkg_kind kind, const char *name) {
    if (!brew_validate_package_name(name)) return false;
    char title[160];
    snprintf(title, sizeof title, "Reinstalling %s", name);
    const char *args[] = { "reinstall", kind == BREW_PKG_CASK ? "--cask" : "--formula", "--", name };
    return brew_manager_run(mgr, title, args, 4, true, false, false);
}

bool brew_manager_pin(brew_manager *mgr, const char *name, bool pin) {
    if (!brew_validate_package_name(name)) return false;
    char title[160];
    snprintf(title, sizeof title, "%s %s", pin ? "Pinning" : "Unpinning", name);
    const char *args[] = { pin ? "pin" : "unpin", "--", name };
    return brew_manager_run(mgr, title, args, 3, true, false, false);
}

bool brew_manager_service_action(brew_manager *mgr, const char *name, const char *verb) {
    if (!brew_validate_package_name(name) || !verb) return false;
    if (strcmp(verb, "start") != 0 && strcmp(verb, "stop") != 0 && strcmp(verb, "restart") != 0)
        return false;
    char title[160];
    snprintf(title, sizeof title, "%c%s service %s",
             (char)toupper((unsigned char)verb[0]), verb + 1, name);
    const char *args[] = { "services", verb, name };
    return brew_manager_run(mgr, title, args, 3, true, false, false);
}

bool brew_manager_tap_action(brew_manager *mgr, const char *tap_name, bool add) {
    if (!brew_validate_tap_name(tap_name)) return false;
    char title[160];
    snprintf(title, sizeof title, "%s tap %s", add ? "Adding" : "Removing", tap_name);
    const char *args[] = { add ? "tap" : "untap", "--", tap_name };
    return brew_manager_run(mgr, title, args, 3, true, false, false);
}

bool brew_manager_update(brew_manager *mgr) {
    const char *args[] = { "update" };
    return brew_manager_run(mgr, "Updating Homebrew", args, 1, true, true, false);
}

bool brew_manager_cleanup(brew_manager *mgr, bool dry_run) {
    if (dry_run) {
        const char *args[] = { "cleanup", "--dry-run" };
        return brew_manager_run(mgr, "Previewing cache cleanup", args, 2, false, false, false);
    }
    const char *args[] = { "cleanup" };
    return brew_manager_run(mgr, "Cleaning up cache", args, 1, true, false, false);
}

bool brew_manager_autoremove(brew_manager *mgr, bool dry_run) {
    if (dry_run) {
        const char *args[] = { "autoremove", "--dry-run" };
        return brew_manager_run(mgr, "Previewing unused dependencies", args, 2, false, false, false);
    }
    const char *args[] = { "autoremove" };
    return brew_manager_run(mgr, "Removing unused dependencies", args, 1, true, false, false);
}

bool brew_manager_doctor(brew_manager *mgr) {
    const char *args[] = { "doctor" };
    return brew_manager_run(mgr, "Running brew doctor", args, 1, false, false, true);
}

bool brew_manager_export_brewfile(brew_manager *mgr, const char *dest_path) {
    if (!dest_path || !dest_path[0]) return false;
    const char *args[] = { "bundle", "dump", "--force", "--file", dest_path };
    return brew_manager_run(mgr, "Exporting Brewfile", args, 5, false, false, false);
}
