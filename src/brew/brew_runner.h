#ifndef BREW_RUNNER_H
#define BREW_RUNNER_H

#include "brew_types.h"
#include <stdbool.h>
#include <stddef.h>

typedef enum {
    BREW_SEARCH_ALL = 0,
    BREW_SEARCH_FORMULAE,
    BREW_SEARCH_CASKS,
} brew_search_scope;

typedef enum {
    BREW_JOB_IDLE = 0,
    BREW_JOB_RUNNING,
    BREW_JOB_SUCCEEDED,
    BREW_JOB_FAILED,
    BREW_JOB_CANCELLED,
} brew_job_status;

typedef struct {
    bool auto_update;
    bool greedy_casks;
    char executable_override[512];
} brew_runner_config;

typedef struct {
    brew_job_status status;
    char title[160];
    char command_line[384];
    int exit_code;
    bool mutating;
    uint64_t job_id;
} brew_job_info;

typedef struct {
    bool has_event;
    brew_job_status status;
    char title[160];
    int exit_code;
    bool mutating;
    bool is_doctor;
    char summary[2048];
} brew_job_event;

typedef struct brew_manager brew_manager;

brew_manager *brew_manager_create(void);
void brew_manager_destroy(brew_manager *mgr);

void brew_manager_set_config(brew_manager *mgr, const brew_runner_config *cfg);

/* Trigger an async refresh of installed packages, outdated status, services, taps, and env. */
bool brew_manager_refresh(brew_manager *mgr);

/* Trigger an async catalog search. */
bool brew_manager_search(brew_manager *mgr, const char *query,
                         brew_search_scope scope, bool search_desc);

/* Fetch full metadata for a package (e.g., an uninstalled Discover item). */
bool brew_manager_inspect(brew_manager *mgr, brew_pkg_kind kind, const char *name);

/* Run a streaming brew command (argv excludes "brew" itself, NULL-terminated or argc).
 * Returns false if another job is already running or brew is unavailable. */
bool brew_manager_run(brew_manager *mgr, const char *title,
                      const char *const *args, int arg_count,
                      bool mutating, bool allow_auto_update, bool is_doctor);

/* Cancel the active streaming brew command if one is running. */
void brew_manager_cancel_job(brew_manager *mgr);

/* Convenience wrappers for validated Homebrew actions. */
bool brew_manager_install(brew_manager *mgr, brew_pkg_kind kind, const char *name);
bool brew_manager_upgrade_pkg(brew_manager *mgr, brew_pkg_kind kind, const char *name);
bool brew_manager_upgrade_all(brew_manager *mgr, bool greedy);
bool brew_manager_uninstall(brew_manager *mgr, brew_pkg_kind kind, const char *name);
bool brew_manager_reinstall(brew_manager *mgr, brew_pkg_kind kind, const char *name);
bool brew_manager_pin(brew_manager *mgr, const char *name, bool pin);
bool brew_manager_service_action(brew_manager *mgr, const char *name, const char *verb);
bool brew_manager_tap_action(brew_manager *mgr, const char *tap_name, bool add);
bool brew_manager_update(brew_manager *mgr);
bool brew_manager_cleanup(brew_manager *mgr, bool dry_run);
bool brew_manager_autoremove(brew_manager *mgr, bool dry_run);
bool brew_manager_doctor(brew_manager *mgr);
bool brew_manager_export_brewfile(brew_manager *mgr, const char *dest_path);

/* Thread-safe polling / snapshots for the UI thread. */
bool brew_manager_is_refreshing(brew_manager *mgr);
bool brew_manager_is_searching(brew_manager *mgr);
bool brew_manager_is_inspecting(brew_manager *mgr);
bool brew_manager_has_active_work(brew_manager *mgr);

void brew_manager_get_env(brew_manager *mgr, brew_env_info *out);
void brew_manager_get_refresh_error(brew_manager *mgr, char *out, size_t cap);
void brew_manager_get_job(brew_manager *mgr, brew_job_info *out);
bool brew_manager_take_job_event(brew_manager *mgr, brew_job_event *out);

/* Drain newly streamed console bytes into buf; returns byte count copied. */
size_t brew_manager_drain_output(brew_manager *mgr, char *buf, size_t cap);

/* Copy latest inventory if generation changed; returns true if out was updated. */
bool brew_manager_sync_inventory(brew_manager *mgr, uint64_t *generation, brew_inventory *out);

/* Copy latest search results if generation changed; returns true if out was updated. */
bool brew_manager_sync_search(brew_manager *mgr, uint64_t *generation,
                              brew_search_results *out, char *err, size_t err_cap);

/* Copy latest inspected package if generation changed; returns true if out was updated. */
bool brew_manager_sync_inspect(brew_manager *mgr, uint64_t *generation,
                               bool *has_pkg, brew_package *out, char *err, size_t err_cap);

/* Detect brew binary path synchronously (exposed for diagnostics / tests). */
bool brew_detect_executable(const char *override_path, char *out, size_t cap);

#endif
