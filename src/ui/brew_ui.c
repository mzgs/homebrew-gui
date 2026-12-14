#include "brew_ui.h"
#include "brew_parse.h"
#include "app_log.h"
#include "platform.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---- Small helpers ----------------------------------------------------- */

static bool contains_ci(const char *haystack, const char *needle) {
    if (!needle || !needle[0]) return true;
    if (!haystack || !haystack[0]) return false;
    for (const char *p = haystack; *p; ++p) {
        const char *a = p;
        const char *b = needle;
        while (*a && *b && tolower((unsigned char)*a) == tolower((unsigned char)*b)) {
            ++a;
            ++b;
        }
        if (!*b) return true;
    }
    return false;
}

static int cmp_ci(const char *a, const char *b) {
    if (!a) a = "";
    if (!b) b = "";
    while (*a && *b) {
        int ca = tolower((unsigned char)*a);
        int cb = tolower((unsigned char)*b);
        if (ca != cb) return ca - cb;
        ++a;
        ++b;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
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

static void format_short_url(const char *url, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!url || !url[0]) return;
    const char *p = url;
    if (strncmp(p, "https://", 8) == 0) p += 8;
    else if (strncmp(p, "http://", 7) == 0) p += 7;
    if (strncmp(p, "www.", 4) == 0) p += 4;
    size_t len = strlen(p);
    while (len > 0 && p[len - 1] == '/') --len;
    if (len > 28 && cap > 32) {
        memcpy(out, p, 27);
        memcpy(out + 27, "…", 4); /* 3-byte UTF-8 ellipsis + NUL */
    } else {
        if (len >= cap) len = cap - 1;
        memcpy(out, p, len);
        out[len] = '\0';
    }
}

static void format_short_path(const char *path, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!path || !path[0]) return;
    size_t len = strlen(path);
    if (len <= 30 || cap <= 34) {
        copy_str(out, cap, path);
        return;
    }
    size_t start = len - 27;
    while (start < len && ((unsigned char)path[start] & 0xC0u) == 0x80u) ++start;
    size_t tail = len - start;
    memcpy(out, "…", 3);
    memcpy(out + 3, path + start, tail);
    out[3 + tail] = '\0';
}

static void format_date(int64_t ts, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (ts <= 0) {
        out[0] = '\0';
        return;
    }
    time_t t = (time_t)ts;
    struct tm tm_buf;
#ifdef _WIN32
    if (localtime_s(&tm_buf, &t) != 0) {
        out[0] = '\0';
        return;
    }
#else
    if (!localtime_r(&t, &tm_buf)) {
        out[0] = '\0';
        return;
    }
#endif
    strftime(out, cap, "%Y-%m-%d", &tm_buf);
}

static bool is_package_view(brew_view_id v) {
    return v == BREW_VIEW_INSTALLED || v == BREW_VIEW_FORMULAE ||
           v == BREW_VIEW_CASKS || v == BREW_VIEW_OUTDATED || v == BREW_VIEW_DISCOVER;
}

static void select_installed_pkg(brew_ui_state *s, brew_pkg_kind kind, const char *name, bool open_sheet) {
    s->has_selection = true;
    s->selection_from_discover = false;
    s->selected_kind = kind;
    copy_str(s->selected_name, sizeof s->selected_name, name);
    if (open_sheet && s->panes < 3) s->detail_sheet = true;
}

static void select_discover_pkg(brew_ui_state *s, brew_pkg_kind kind, const char *name, bool open_sheet) {
    bool same = s->has_selection && s->selection_from_discover &&
                s->selected_kind == kind && strcmp(s->selected_name, name) == 0;
    s->has_selection = true;
    s->selection_from_discover = true;
    s->selected_kind = kind;
    copy_str(s->selected_name, sizeof s->selected_name, name);
    if (open_sheet && s->panes < 3) s->detail_sheet = true;

    /* If already installed locally, we can show rich installed data immediately; otherwise fetch remote info. */
    if (!brew_inventory_find(&s->inventory, kind, name)) {
        if (!same || !s->has_inspected || strcmp(s->inspected_pkg.name, name) != 0) {
            brew_package_free(&s->inspected_pkg);
            memset(&s->inspected_pkg, 0, sizeof s->inspected_pkg);
            s->has_inspected = false;
            s->inspect_error[0] = '\0';
            brew_manager_inspect(s->mgr, kind, name);
        }
    }
}

static const brew_package *resolve_selected_package(const brew_ui_state *s) {
    if (!s->has_selection) return NULL;
    const brew_package *local = brew_inventory_find(&s->inventory, s->selected_kind, s->selected_name);
    if (local) return local;
    if (s->selection_from_discover && s->has_inspected &&
        s->inspected_pkg.kind == s->selected_kind &&
        (strcmp(s->inspected_pkg.name, s->selected_name) == 0 ||
         strcmp(s->inspected_pkg.full_name, s->selected_name) == 0)) {
        return &s->inspected_pkg;
    }
    return NULL;
}

static void maybe_open_console(brew_ui_state *s, const app_chrome *chrome) {
    if (chrome && chrome->settings.brew.open_console_on_run) {
        s->console_open = true;
    }
}

static void notify_busy(app_chrome *chrome, cui_ctx *ui) {
    app_chrome_notify(chrome, ui, "Another Homebrew command is already running.", CUI_TONE_WARNING);
}

static void run_install(brew_ui_state *s, app_chrome *chrome, cui_ctx *ui,
                        brew_pkg_kind kind, const char *name) {
    if (brew_manager_install(s->mgr, kind, name)) {
        maybe_open_console(s, chrome);
    } else {
        notify_busy(chrome, ui);
    }
}

static void run_upgrade_pkg(brew_ui_state *s, app_chrome *chrome, cui_ctx *ui,
                            brew_pkg_kind kind, const char *name) {
    if (brew_manager_upgrade_pkg(s->mgr, kind, name)) {
        maybe_open_console(s, chrome);
    } else {
        notify_busy(chrome, ui);
    }
}

static void run_uninstall(brew_ui_state *s, app_chrome *chrome, cui_ctx *ui,
                          brew_pkg_kind kind, const char *name) {
    if (brew_manager_uninstall(s->mgr, kind, name)) {
        maybe_open_console(s, chrome);
    } else {
        notify_busy(chrome, ui);
    }
}

static void run_reinstall(brew_ui_state *s, app_chrome *chrome, cui_ctx *ui,
                          brew_pkg_kind kind, const char *name) {
    if (brew_manager_reinstall(s->mgr, kind, name)) {
        maybe_open_console(s, chrome);
    } else {
        notify_busy(chrome, ui);
    }
}

static void run_pin(brew_ui_state *s, app_chrome *chrome, cui_ctx *ui,
                    const char *name, bool pin) {
    if (brew_manager_pin(s->mgr, name, pin)) {
        maybe_open_console(s, chrome);
    } else {
        notify_busy(chrome, ui);
    }
}

static void run_service(brew_ui_state *s, app_chrome *chrome, cui_ctx *ui,
                        const char *name, const char *verb) {
    if (brew_manager_service_action(s->mgr, name, verb)) {
        maybe_open_console(s, chrome);
    } else {
        notify_busy(chrome, ui);
    }
}

/* ---- Row background painter (matches Better-C-UI mail/tracker pattern) - */

typedef struct {
    bool hovered;
    bool selected;
    bool hide_sep;
} pkg_row_bg;

static void paint_pkg_row(cui_ctx *ui, cui_rect r, void *user) {
    const pkg_row_bg *b = user;
    if (b->selected) {
        cui_draw_rect(ui, r, CUI_CORNERS(8), cui_token_color(ui, CUI_TOKEN_ACTIVE));
    } else if (b->hovered) {
        cui_draw_rect(ui, r, CUI_CORNERS(8), cui_token_color(ui, CUI_TOKEN_HOVER));
    } else if (!b->hide_sep) {
        cui_rect line = { r.x + 12.0f, r.y + r.h - 1.0f, r.w - 24.0f, 1.0f };
        if (line.w > 0.0f) {
            cui_draw_rect(ui, line, CUI_CORNERS(0), cui_token_color(ui, CUI_TOKEN_BORDER_SUBTLE));
        }
    }
}

/* ---- Native cask app icon cache ---------------------------------------- */

enum {
    BREW_ICON_PIXEL_SIZE = 96,
    BREW_ICON_MAX_LOADS_PER_FRAME = 4,
};

static bool ends_with_ci(const char *str, const char *suffix) {
    if (!str || !suffix) return false;
    size_t slen = strlen(str);
    size_t suflen = strlen(suffix);
    if (slen < suflen) return false;
    const char *p = str + (slen - suflen);
    for (size_t i = 0; i < suflen; ++i) {
        if (tolower((unsigned char)p[i]) != tolower((unsigned char)suffix[i])) return false;
    }
    return true;
}

static bool cask_icon_path(const brew_package *pkg, char *out, size_t cap) {
    if (!pkg || !out || cap == 0) return false;
    out[0] = '\0';
    if (pkg->kind != BREW_PKG_CASK || !pkg->installed) return false;

    if (pkg->artifact_path[0] &&
        (ends_with_ci(pkg->artifact_path, ".app") || ends_with_ci(pkg->artifact_path, ".prefPane"))) {
        copy_str(out, cap, pkg->artifact_path);
        return true;
    }
    if (pkg->display_name[0]) {
        int n = snprintf(out, cap, "/Applications/%s.app", pkg->display_name);
        return n > 0 && (size_t)n < cap;
    }
    return false;
}

static void invalidate_missing_icons(brew_ui_state *s) {
    if (!s || !s->icon_cache) return;
    int dst = 0;
    for (int i = 0; i < s->icon_count; ++i) {
        if (s->icon_cache[i].tex != 0) {
            if (dst != i) s->icon_cache[dst] = s->icon_cache[i];
            ++dst;
        }
    }
    s->icon_count = dst;
}

static cui_texture lookup_cask_icon(brew_ui_state *s, cui_ctx *ui, const brew_package *pkg) {
    if (!s || !ui || !pkg) return 0;
    if (s->icon_ui != ui) {
        s->icon_count = 0;
        s->icon_ui = ui;
    }

    char path[512];
    if (!cask_icon_path(pkg, path, sizeof path)) return 0;

    for (int i = 0; i < s->icon_count; ++i) {
        if (strcmp(s->icon_cache[i].path, path) == 0) {
            return s->icon_cache[i].tex;
        }
    }

    if (s->icon_loads_this_frame >= BREW_ICON_MAX_LOADS_PER_FRAME) {
        cui_request_redraw(ui);
        return 0;
    }
    s->icon_loads_this_frame++;

    if (s->icon_count >= s->icon_cap) {
        int next_cap = s->icon_cap > 0 ? s->icon_cap * 2 : 32;
        brew_icon_entry *next = realloc(s->icon_cache, (size_t)next_cap * sizeof(brew_icon_entry));
        if (!next) return 0;
        s->icon_cache = next;
        s->icon_cap = next_cap;
    }

    brew_icon_entry *entry = &s->icon_cache[s->icon_count++];
    memset(entry, 0, sizeof *entry);
    copy_str(entry->path, sizeof entry->path, path);
    entry->tried = true;

    unsigned char *rgba = malloc((size_t)BREW_ICON_PIXEL_SIZE * (size_t)BREW_ICON_PIXEL_SIZE * 4u);
    if (rgba) {
        if (app_load_file_icon_rgba(path, BREW_ICON_PIXEL_SIZE, rgba)) {
            entry->tex = cui_image_create(ui, BREW_ICON_PIXEL_SIZE, BREW_ICON_PIXEL_SIZE, rgba);
        }
        free(rgba);
    }
    return entry->tex;
}

static void draw_pkg_icon_slot(cui_ctx *ui, brew_ui_state *s,
                               brew_pkg_kind kind, const brew_package *pkg, bool selected) {
    cui_texture tex = (kind == BREW_PKG_CASK && pkg) ? lookup_cask_icon(s, ui, pkg) : 0;
    cui_box(ui, .width = CUI_PX(24), .height = CUI_PX(24),
            .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
        if (tex) {
            cui_image(ui, tex, .width = CUI_PX(24), .height = CUI_PX(24));
        } else {
            cui_icon(ui, kind == BREW_PKG_CASK ? CUI_ICON_BOX : CUI_ICON_TERMINAL,
                     16, selected ? CUI_COLOR_ACCENT : CUI_COLOR_TEXT_SECONDARY);
        }
    }
}

/* ---- Lifecycle --------------------------------------------------------- */

bool brew_ui_init(brew_ui_state *s) {
    if (!s) return false;
    memset(s, 0, sizeof *s);
    s->console_split = 0.68f;
    s->view = BREW_VIEW_INSTALLED;
    brew_inventory_init(&s->inventory);

    s->mgr = brew_manager_create();
    if (!s->mgr) return false;

    s->console_text = malloc(BREW_CONSOLE_TEXT_CAP);
    s->console_lines = malloc(BREW_CONSOLE_LINE_CAP * sizeof(cui_terminal_line));
    if (!s->console_text || !s->console_lines) {
        brew_ui_shutdown(s);
        return false;
    }
    cui_terminal_init(&s->console, s->console_text, BREW_CONSOLE_TEXT_CAP,
                      s->console_lines, BREW_CONSOLE_LINE_CAP);
    return true;
}

void brew_ui_shutdown(brew_ui_state *s) {
    if (!s) return;
    if (s->mgr) {
        brew_manager_destroy(s->mgr);
        s->mgr = NULL;
    }
    brew_inventory_free(&s->inventory);
    brew_search_results_free(&s->search_results);
    brew_package_free(&s->inspected_pkg);
    free(s->console_text);
    free(s->console_lines);
    free(s->icon_cache);
    s->console_text = NULL;
    s->console_lines = NULL;
    s->icon_cache = NULL;
    s->icon_count = 0;
    s->icon_cap = 0;
    s->icon_ui = NULL;
}

/* ---- Public actions ---------------------------------------------------- */

void brew_ui_set_view(brew_ui_state *s, brew_view_id view) {
    if (!s || view < 0 || view >= BREW_VIEW_COUNT) return;
    if (s->view != view) {
        s->view = view;
        s->sidebar_drawer = false;
        if (view == BREW_VIEW_DISCOVER) {
            if (!s->selection_from_discover) {
                s->has_selection = false;
                s->detail_sheet = false;
            }
        } else {
            if (s->selection_from_discover) {
                s->has_selection = false;
                s->selection_from_discover = false;
                s->detail_sheet = false;
            }
            /* On Outdated/Formulae/Casks, auto-select a matching item if current selection doesn't belong */
            if (is_package_view(view)) {
                const brew_package *cur = s->has_selection
                    ? brew_inventory_find(&s->inventory, s->selected_kind, s->selected_name) : NULL;
                bool matches = cur &&
                    (view == BREW_VIEW_INSTALLED ||
                     (view == BREW_VIEW_FORMULAE && cur->kind == BREW_PKG_FORMULA) ||
                     (view == BREW_VIEW_CASKS && cur->kind == BREW_PKG_CASK) ||
                     (view == BREW_VIEW_OUTDATED && cur->outdated));
                if (!matches && s->panes == 3) {
                    s->has_selection = false;
                    for (int i = 0; i < s->inventory.package_count; ++i) {
                        const brew_package *p = &s->inventory.packages[i];
                        bool ok = (view == BREW_VIEW_INSTALLED) ||
                                  (view == BREW_VIEW_FORMULAE && p->kind == BREW_PKG_FORMULA) ||
                                  (view == BREW_VIEW_CASKS && p->kind == BREW_PKG_CASK) ||
                                  (view == BREW_VIEW_OUTDATED && p->outdated);
                        if (ok) {
                            select_installed_pkg(s, p->kind, p->name, false);
                            break;
                        }
                    }
                }
            }
        }
    }
}

void brew_ui_focus_search(brew_ui_state *s) {
    if (!s) return;
    s->focus_search_pending = true;
}

void brew_ui_toggle_console(brew_ui_state *s) {
    if (!s) return;
    s->console_open = !s->console_open;
}

void brew_ui_trigger_refresh(brew_ui_state *s, app_chrome *chrome, cui_ctx *ui) {
    (void)chrome;
    (void)ui;
    if (!s || !s->mgr) return;
    brew_manager_refresh(s->mgr);
}

void brew_ui_trigger_update(brew_ui_state *s, app_chrome *chrome, cui_ctx *ui) {
    if (!s || !s->mgr) return;
    if (brew_manager_update(s->mgr)) {
        maybe_open_console(s, chrome);
    } else {
        notify_busy(chrome, ui);
    }
}

void brew_ui_trigger_upgrade_all(brew_ui_state *s, app_chrome *chrome, cui_ctx *ui) {
    if (!s || !s->mgr) return;
    bool greedy = chrome ? chrome->settings.brew.greedy_casks : false;
    if (brew_manager_upgrade_all(s->mgr, greedy)) {
        maybe_open_console(s, chrome);
    } else {
        notify_busy(chrome, ui);
    }
}

void brew_ui_trigger_export_brewfile(brew_ui_state *s, app_chrome *chrome, cui_ctx *ui) {
    if (!s || !s->mgr) return;
    char path[4096];
    if (cui_app_file_dialog(NULL, &(cui_file_dialog_opts){
            .kind = CUI_FILE_SAVE,
            .title = "Export Brewfile",
            .default_name = "Brewfile",
        }, path, sizeof path)) {
        if (brew_manager_export_brewfile(s->mgr, path)) {
            maybe_open_console(s, chrome);
        } else {
            notify_busy(chrome, ui);
        }
    }
}

void brew_ui_trigger_doctor(brew_ui_state *s, app_chrome *chrome, cui_ctx *ui) {
    if (!s || !s->mgr) return;
    if (brew_manager_doctor(s->mgr)) {
        maybe_open_console(s, chrome);
    } else {
        notify_busy(chrome, ui);
    }
}

void brew_ui_trigger_cleanup(brew_ui_state *s, app_chrome *chrome, cui_ctx *ui, bool dry_run) {
    if (!s || !s->mgr) return;
    if (brew_manager_cleanup(s->mgr, dry_run)) {
        maybe_open_console(s, chrome);
    } else {
        notify_busy(chrome, ui);
    }
}

void brew_ui_trigger_autoremove(brew_ui_state *s, app_chrome *chrome, cui_ctx *ui, bool dry_run) {
    if (!s || !s->mgr) return;
    if (brew_manager_autoremove(s->mgr, dry_run)) {
        maybe_open_console(s, chrome);
    } else {
        notify_busy(chrome, ui);
    }
}

/* ---- Background sync & polling ----------------------------------------- */

static void sync_settings_and_poll(brew_ui_state *s, app_chrome *chrome, cui_ctx *ui) {
    /* Keep runner config in sync with persisted app settings. */
    const app_settings *st = app_chrome_settings(chrome);
    bool cfg_changed = !s->config_synced ||
                       strcmp(s->synced_exe, st->brew.executable) != 0 ||
                       s->synced_auto_update != st->brew.auto_update ||
                       s->synced_greedy_casks != st->brew.greedy_casks;
    if (cfg_changed) {
        bool greedy_or_exe_changed = s->config_synced &&
            (strcmp(s->synced_exe, st->brew.executable) != 0 ||
             s->synced_greedy_casks != st->brew.greedy_casks);
        brew_runner_config cfg;
        memset(&cfg, 0, sizeof cfg);
        cfg.auto_update = st->brew.auto_update;
        cfg.greedy_casks = st->brew.greedy_casks;
        copy_str(cfg.executable_override, sizeof cfg.executable_override, st->brew.executable);
        brew_manager_set_config(s->mgr, &cfg);

        copy_str(s->synced_exe, sizeof s->synced_exe, st->brew.executable);
        s->synced_auto_update = st->brew.auto_update;
        s->synced_greedy_casks = st->brew.greedy_casks;
        s->config_synced = true;

        if (greedy_or_exe_changed) {
            brew_manager_refresh(s->mgr);
        }
    }

    if (!s->startup_refresh_started) {
        s->startup_refresh_started = true;
        brew_manager_refresh(s->mgr);
    }

    /* Sync inventory updates */
    if (brew_manager_sync_inventory(s->mgr, &s->inventory_gen, &s->inventory)) {
        s->initial_load_done = true;
        invalidate_missing_icons(s);
        brew_manager_get_env(s->mgr, &s->env);
        brew_manager_get_refresh_error(s->mgr, s->refresh_error, sizeof s->refresh_error);

        /* Refresh installed flags in Discover results too */
        for (int i = 0; i < s->search_results.count; ++i) {
            s->search_results.items[i].installed =
                brew_inventory_find(&s->inventory, s->search_results.items[i].kind,
                                    s->search_results.items[i].name) != NULL;
        }
        /* Keep selection valid if a package was uninstalled */
        if (s->has_selection && !s->selection_from_discover &&
            !brew_inventory_find(&s->inventory, s->selected_kind, s->selected_name)) {
            s->has_selection = false;
            s->detail_sheet = false;
        }
        /* Auto-select first package on wide screens if nothing selected yet */
        if (!s->has_selection && s->inventory.package_count > 0 && s->panes == 3 &&
            is_package_view(s->view) && s->view != BREW_VIEW_DISCOVER) {
            select_installed_pkg(s, s->inventory.packages[0].kind, s->inventory.packages[0].name, false);
        }
    }

    /* Sync Discover search results */
    if (brew_manager_sync_search(s->mgr, &s->search_gen, &s->search_results,
                                 s->search_error, sizeof s->search_error)) {
        if (s->search_results.count > 0 && s->panes == 3 && s->view == BREW_VIEW_DISCOVER) {
            select_discover_pkg(s, s->search_results.items[0].kind, s->search_results.items[0].name, false);
        }
    }

    /* Sync inspected remote package */
    brew_manager_sync_inspect(s->mgr, &s->inspect_gen, &s->has_inspected,
                              &s->inspected_pkg, s->inspect_error, sizeof s->inspect_error);

    /* Drain streaming console bytes */
    char chunk[8192];
    size_t n = 0;
    while ((n = brew_manager_drain_output(s->mgr, chunk, sizeof chunk)) > 0) {
        cui_terminal_write(&s->console, chunk, (int)n);
    }

    /* Handle job completion event */
    brew_job_event ev;
    if (brew_manager_take_job_event(s->mgr, &ev)) {
        if (ev.is_doctor) {
            s->has_doctor_report = true;
            s->doctor_ok = (ev.status == BREW_JOB_SUCCEEDED);
            copy_str(s->doctor_report, sizeof s->doctor_report,
                     ev.summary[0] ? ev.summary
                                   : (s->doctor_ok ? "Your system is ready to brew." : "Doctor reported issues. Open Console for details."));
        }
        char msg[220];
        if (ev.status == BREW_JOB_SUCCEEDED) {
            snprintf(msg, sizeof msg, "%s completed.", ev.title);
            app_chrome_notify(chrome, ui, msg, CUI_TONE_SUCCESS);
        } else if (ev.status == BREW_JOB_CANCELLED) {
            snprintf(msg, sizeof msg, "%s cancelled.", ev.title);
            app_chrome_notify(chrome, ui, msg, CUI_TONE_WARNING);
        } else {
            snprintf(msg, sizeof msg, "%s failed (exit %d).", ev.title, ev.exit_code);
            app_chrome_notify(chrome, ui, msg, CUI_TONE_DANGER);
        }
        if (ev.mutating) {
            brew_manager_refresh(s->mgr);
        }
    }

    /* Keep menu checkmarks & action enabled state synced */
    brew_job_info job;
    brew_manager_get_job(s->mgr, &job);
    bool busy = (job.status == BREW_JOB_RUNNING);
    app_chrome_set_action_checked(chrome, "toggle_console", s->console_open);
    app_chrome_set_action_enabled(chrome, "update_brew", s->env.available && !busy);
    app_chrome_set_action_enabled(chrome, "upgrade_all", s->env.available && !busy && s->inventory.outdated_count > 0);
    app_chrome_set_action_enabled(chrome, "export_brewfile", s->env.available && !busy);

    /* Wake smoothly while background work is active; sleep completely when idle */
    if (brew_manager_has_active_work(s->mgr)) {
        cui_request_wakeup(ui, 0.05f);
    }
}

/* ---- Sidebar ----------------------------------------------------------- */

static void draw_sidebar(cui_ctx *ui, brew_ui_state *s, app_chrome *chrome, bool in_drawer) {
    bool refreshing = brew_manager_is_refreshing(s->mgr);
    brew_job_info job;
    brew_manager_get_job(s->mgr, &job);
    bool running = (job.status == BREW_JOB_RUNNING);

    cui_column(ui, .width = in_drawer ? CUI_FILL : CUI_PX(224), .height = CUI_FILL,
               .bg = in_drawer ? CUI_TRANSPARENT : CUI_COLOR_SURFACE_MUTED,
               .pad = in_drawer ? 0 : 12, .gap = 2) {
        if (!in_drawer) {
            cui_row(ui, .gap = 10, .pad_x = 6, .pad_top = 4, .pad_bottom = 14, .align = CUI_ALIGN_CENTER) {
                cui_box(ui, .width = CUI_PX(26), .height = CUI_PX(26), .radius = 8,
                        .bg = CUI_COLOR_ACCENT, .dir = CUI_STACK,
                        .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                    cui_icon(ui, CUI_ICON_PACKAGE, 14, CUI_COLOR_ACCENT_FOREGROUND);
                }
                cui_text(ui, "Homebrew", .font = CUI_FONT_MEDIUM, .size = 15, .width = CUI_FILL, .nowrap = true);
                if (cui_icon_button(ui, CUI_ICON_REFRESH_CW, .size = CUI_SIZE_SM,
                                    .loading = refreshing,
                                    .tooltip = "Refresh inventory", .shortcut = "Cmd R")) {
                    brew_ui_trigger_refresh(s, chrome, ui);
                }
            }
        }

        char b_all[16] = "", b_form[16] = "", b_cask[16] = "", b_out[16] = "";
        char b_svc[16] = "", b_tap[16] = "";
        if (s->initial_load_done) {
            if (s->inventory.package_count > 0) snprintf(b_all, sizeof b_all, "%d", s->inventory.package_count);
            if (s->inventory.formula_count > 0) snprintf(b_form, sizeof b_form, "%d", s->inventory.formula_count);
            if (s->inventory.cask_count > 0) snprintf(b_cask, sizeof b_cask, "%d", s->inventory.cask_count);
            if (s->inventory.outdated_count > 0) snprintf(b_out, sizeof b_out, "%d", s->inventory.outdated_count);
            if (s->inventory.running_service_count > 0) snprintf(b_svc, sizeof b_svc, "%d", s->inventory.running_service_count);
            if (s->inventory.tap_count > 0) snprintf(b_tap, sizeof b_tap, "%d", s->inventory.tap_count);
        }

        cui_nav_section(ui, "Packages");
        if (cui_nav_item(ui, "Installed", .icon = CUI_ICON_LAYERS,
                         .badge = b_all[0] ? b_all : NULL,
                         .selected = s->view == BREW_VIEW_INSTALLED, .group = "brew-nav")) {
            brew_ui_set_view(s, BREW_VIEW_INSTALLED);
        }
        if (cui_nav_item(ui, "Formulae", .icon = CUI_ICON_TERMINAL,
                         .badge = b_form[0] ? b_form : NULL,
                         .selected = s->view == BREW_VIEW_FORMULAE, .group = "brew-nav")) {
            brew_ui_set_view(s, BREW_VIEW_FORMULAE);
        }
        if (cui_nav_item(ui, "Casks", .icon = CUI_ICON_BOX,
                         .badge = b_cask[0] ? b_cask : NULL,
                         .selected = s->view == BREW_VIEW_CASKS, .group = "brew-nav")) {
            brew_ui_set_view(s, BREW_VIEW_CASKS);
        }
        if (cui_nav_item(ui, "Outdated", .icon = CUI_ICON_ARROW_UP,
                         .badge = b_out[0] ? b_out : NULL,
                         .selected = s->view == BREW_VIEW_OUTDATED, .group = "brew-nav")) {
            brew_ui_set_view(s, BREW_VIEW_OUTDATED);
        }
        if (cui_nav_item(ui, "Discover", .icon = CUI_ICON_COMPASS,
                         .selected = s->view == BREW_VIEW_DISCOVER, .group = "brew-nav")) {
            brew_ui_set_view(s, BREW_VIEW_DISCOVER);
        }

        cui_gap(ui, 12);
        cui_nav_section(ui, "System");
        if (cui_nav_item(ui, "Services", .icon = CUI_ICON_SERVER,
                         .badge = b_svc[0] ? b_svc : NULL,
                         .selected = s->view == BREW_VIEW_SERVICES, .group = "brew-nav")) {
            brew_ui_set_view(s, BREW_VIEW_SERVICES);
        }
        if (cui_nav_item(ui, "Taps", .icon = CUI_ICON_GIT_BRANCH,
                         .badge = b_tap[0] ? b_tap : NULL,
                         .selected = s->view == BREW_VIEW_TAPS, .group = "brew-nav")) {
            brew_ui_set_view(s, BREW_VIEW_TAPS);
        }
        if (cui_nav_item(ui, "Maintenance", .icon = CUI_ICON_SHIELD,
                         .selected = s->view == BREW_VIEW_MAINTENANCE, .group = "brew-nav")) {
            brew_ui_set_view(s, BREW_VIEW_MAINTENANCE);
        }

        cui_spacer(ui);

        if (running) {
            cui_card(ui, .pad = 12, .gap = 8) {
                cui_row(ui, .gap = 8, .align = CUI_ALIGN_CENTER) {
                    cui_spinner(ui, 14);
                    cui_text(ui, job.title, .font = CUI_FONT_MEDIUM, .size = 12.5f,
                             .width = CUI_FILL, .nowrap = true);
                }
                cui_progress(ui, 0.0f, .indeterminate = true, .height = 4);
                cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                    if (cui_button(ui, s->console_open ? "Hide log" : "View log",
                                   .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                        s->console_open = !s->console_open;
                    }
                    cui_spacer(ui);
                    if (cui_button(ui, "Cancel", .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                        brew_manager_cancel_job(s->mgr);
                    }
                }
            }
            cui_gap(ui, 8);
        }

        cui_separator(ui);
        cui_row(ui, .gap = 4, .pad_top = 6, .align = CUI_ALIGN_CENTER) {
            if (cui_button(ui, "Update", .icon = CUI_ICON_REFRESH_CW,
                           .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                           .disabled = !s->env.available || running,
                           .tooltip = "Run brew update")) {
                brew_ui_trigger_update(s, chrome, ui);
            }
            cui_spacer(ui);
            if (cui_icon_button(ui, CUI_ICON_TERMINAL, .size = CUI_SIZE_SM,
                                .selected = s->console_open,
                                .tooltip = s->console_open ? "Hide console" : "Show console",
                                .shortcut = "Cmd J")) {
                s->console_open = !s->console_open;
            }
            if (cui_icon_button(ui, CUI_ICON_SETTINGS, .size = CUI_SIZE_SM,
                                .tooltip = "Settings", .shortcut = "Cmd ,")) {
                chrome->settings_open = true;
                s->sidebar_drawer = false;
            }
        }
    }
}

/* ---- Filtering & sorting installed packages ---------------------------- */

typedef struct {
    const brew_package *packages;
    int sort_mode;
} pkg_sort_ctx;

static const pkg_sort_ctx *g_sort_ctx = NULL;

static int cmp_filtered_idx(const void *pa, const void *pb) {
    int ia = *(const int *)pa;
    int ib = *(const int *)pb;
    const brew_package *a = &g_sort_ctx->packages[ia];
    const brew_package *b = &g_sort_ctx->packages[ib];

    if (g_sort_ctx->sort_mode == BREW_SORT_OUTDATED_FIRST) {
        if (a->outdated != b->outdated) return a->outdated ? -1 : 1;
    } else if (g_sort_ctx->sort_mode == BREW_SORT_RECENT) {
        if (a->installed_time != b->installed_time) {
            return (a->installed_time > b->installed_time) ? -1 : 1;
        }
    }
    int c = cmp_ci(a->name, b->name);
    if (c != 0) return c;
    return (int)a->kind - (int)b->kind;
}

static int collect_filtered_packages(const brew_ui_state *s, int *indices, int cap) {
    int count = 0;
    for (int i = 0; i < s->inventory.package_count && count < cap; ++i) {
        const brew_package *p = &s->inventory.packages[i];
        if (s->view == BREW_VIEW_FORMULAE && p->kind != BREW_PKG_FORMULA) continue;
        if (s->view == BREW_VIEW_CASKS && p->kind != BREW_PKG_CASK) continue;
        if (s->view == BREW_VIEW_OUTDATED && !p->outdated) continue;

        if (s->view == BREW_VIEW_INSTALLED || s->view == BREW_VIEW_FORMULAE) {
            if (s->list_filter == BREW_FILTER_LEAVES) {
                if (p->kind == BREW_PKG_FORMULA && !p->installed_on_request && p->required_by.count > 0)
                    continue;
            } else if (s->list_filter == BREW_FILTER_PINNED) {
                if (!p->pinned) continue;
            }
        }

        if (s->filter_query[0]) {
            bool hit = contains_ci(p->name, s->filter_query) ||
                       contains_ci(p->display_name, s->filter_query) ||
                       contains_ci(p->desc, s->filter_query) ||
                       contains_ci(p->tap, s->filter_query);
            if (!hit) continue;
        }
        indices[count++] = i;
    }

    if (count > 1) {
        pkg_sort_ctx ctx = { .packages = s->inventory.packages, .sort_mode = s->list_sort };
        g_sort_ctx = &ctx;
        qsort(indices, (size_t)count, sizeof(int), cmp_filtered_idx);
        g_sort_ctx = NULL;
    }
    return count;
}

/* ---- Installed / Formulae / Casks / Outdated list view ----------------- */

static void draw_loading_skeletons(cui_ctx *ui) {
    cui_column(ui, .width = CUI_FILL, .pad = 20, .gap = 18) {
        for (int i = 0; i < 6; ++i) {
            cui_row(ui, .width = CUI_FILL, .gap = 12, .align = CUI_ALIGN_CENTER) {
                cui_skeleton(ui, CUI_PX(20), 20);
                cui_column(ui, .width = CUI_FILL, .gap = 6) {
                    cui_skeleton(ui, CUI_PCT(i % 2 == 0 ? 32 : 44), 13);
                    cui_skeleton(ui, CUI_PCT(i % 3 == 0 ? 72 : 58), 11);
                }
                cui_skeleton(ui, CUI_PX(68), 12);
            }
        }
    }
}

static void draw_package_list_view(cui_ctx *ui, brew_ui_state *s, app_chrome *chrome) {
    static const char *const titles[] = {
        "Installed", "Formulae", "Casks", "Outdated", "Discover", "Services", "Taps", "Maintenance"
    };
    brew_job_info job;
    brew_manager_get_job(s->mgr, &job);
    bool running = (job.status == BREW_JOB_RUNNING);
    bool refreshing = brew_manager_is_refreshing(s->mgr);
    bool compact = (s->panes == 1);

    int filtered_cap = s->inventory.package_count > 0 ? s->inventory.package_count : 1;
    int *filtered = malloc((size_t)filtered_cap * sizeof(int));
    int filtered_count = filtered ? collect_filtered_packages(s, filtered, filtered_cap) : 0;

    /* Keyboard Up/Down navigation when no text field is focused */
    if (!cui_wants_keyboard(ui) && !chrome->settings_open && !chrome->palette_open &&
        !s->add_tap_open && !s->confirm_uninstall_open && filtered_count > 0) {
        int cur_pos = -1;
        if (s->has_selection && !s->selection_from_discover) {
            for (int i = 0; i < filtered_count; ++i) {
                const brew_package *p = &s->inventory.packages[filtered[i]];
                if (p->kind == s->selected_kind && strcmp(p->name, s->selected_name) == 0) {
                    cur_pos = i;
                    break;
                }
            }
        }
        if (cui_key_pressed(ui, CUI_KEY_DOWN)) {
            int next = (cur_pos < 0) ? 0 : (cur_pos + 1 < filtered_count ? cur_pos + 1 : filtered_count - 1);
            const brew_package *p = &s->inventory.packages[filtered[next]];
            select_installed_pkg(s, p->kind, p->name, false);
        } else if (cui_key_pressed(ui, CUI_KEY_UP)) {
            int prev = (cur_pos <= 0) ? 0 : cur_pos - 1;
            const brew_package *p = &s->inventory.packages[filtered[prev]];
            select_installed_pkg(s, p->kind, p->name, false);
        } else if (cui_key_pressed(ui, CUI_KEY_ENTER) && cur_pos >= 0 && s->panes < 3) {
            s->detail_sheet = true;
        }
    }

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
        /* View Header */
        cui_row(ui, .width = CUI_FILL, .pad_x = compact ? 12 : 20, .pad_top = 14, .pad_bottom = 10,
                .gap = 10, .align = CUI_ALIGN_CENTER) {
            if (compact && cui_icon_button(ui, CUI_ICON_MENU, .tooltip = "Navigation")) {
                s->sidebar_drawer = true;
            }
            cui_column(ui, .width = CUI_FILL, .gap = 1) {
                cui_heading(ui, titles[s->view], 4);
                if (s->initial_load_done && s->env.available) {
                    char sub[96];
                    if (s->view == BREW_VIEW_OUTDATED) {
                        if (s->inventory.outdated_count == 0) copy_str(sub, sizeof sub, "All installed packages are up to date");
                        else snprintf(sub, sizeof sub, "%d package%s ready to upgrade",
                                      s->inventory.outdated_count, s->inventory.outdated_count == 1 ? "" : "s");
                    } else if (s->filter_query[0] || s->list_filter != BREW_FILTER_ALL) {
                        snprintf(sub, sizeof sub, "Showing %d matching package%s",
                                 filtered_count, filtered_count == 1 ? "" : "s");
                    } else if (s->view == BREW_VIEW_INSTALLED) {
                        snprintf(sub, sizeof sub, "%d %s · %d %s",
                                 s->inventory.formula_count, s->inventory.formula_count == 1 ? "formula" : "formulae",
                                 s->inventory.cask_count, s->inventory.cask_count == 1 ? "cask" : "casks");
                    } else if (s->view == BREW_VIEW_FORMULAE) {
                        snprintf(sub, sizeof sub, "%d installed · %d requested",
                                 s->inventory.formula_count, s->inventory.leaf_count);
                    } else {
                        snprintf(sub, sizeof sub, "%d desktop application%s",
                                 s->inventory.cask_count, s->inventory.cask_count == 1 ? "" : "s");
                    }
                    cui_text(ui, sub, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                }
            }
            if (s->view == BREW_VIEW_OUTDATED) {
                if (cui_button(ui, compact ? "Check" : "Check updates", .icon = CUI_ICON_REFRESH_CW,
                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                               .disabled = !s->env.available || running)) {
                    brew_ui_trigger_update(s, chrome, ui);
                }
                if (s->inventory.outdated_count > 0) {
                    if (cui_button(ui, "Upgrade all", .icon = CUI_ICON_ARROW_UP,
                                   .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                                   .disabled = !s->env.available || running)) {
                        brew_ui_trigger_upgrade_all(s, chrome, ui);
                    }
                }
            } else {
                if (s->inventory.outdated_count > 0 && s->view == BREW_VIEW_INSTALLED && !compact) {
                    char up_lbl[32];
                    snprintf(up_lbl, sizeof up_lbl, "Upgrade all (%d)", s->inventory.outdated_count);
                    if (cui_button(ui, up_lbl, .icon = CUI_ICON_ARROW_UP,
                                   .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                                   .disabled = !s->env.available || running)) {
                        brew_ui_trigger_upgrade_all(s, chrome, ui);
                    }
                }
                if (cui_button(ui, compact ? "Install" : "Install package", .icon = CUI_ICON_PLUS,
                               .variant = (s->inventory.outdated_count == 0 || s->view != BREW_VIEW_INSTALLED)
                                              ? CUI_BUTTON_PRIMARY : CUI_BUTTON_SECONDARY,
                               .size = CUI_SIZE_SM)) {
                    brew_ui_set_view(s, BREW_VIEW_DISCOVER);
                    brew_ui_focus_search(s);
                }
            }
        }

        /* Filter & Search Bar */
        cui_row(ui, .width = CUI_FILL, .pad_x = compact ? 12 : 20, .pad_bottom = 12,
                .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
            cui_box(ui, .width = CUI_FILL, .min_width = 180) {
                cui_search(ui, "pkg-filter", s->filter_query, sizeof s->filter_query,
                           .placeholder = "Filter by name or description…", .size = CUI_SIZE_SM);
                if (s->focus_search_pending) {
                    cui_set_focus(ui, cui_make_id(ui, "pkg-filter"));
                    s->focus_search_pending = false;
                }
            }
            if (s->view == BREW_VIEW_INSTALLED || s->view == BREW_VIEW_FORMULAE) {
                static const char *const filter_labels[] = { "All", "Leaves", "Pinned" };
                cui_segmented(ui, "pkg-subfilter", filter_labels, 3, &s->list_filter, .size = CUI_SIZE_SM);
            }
            if (!compact && s->view != BREW_VIEW_OUTDATED) {
                static const char *const sort_labels[] = { "Name", "Outdated first", "Recent" };
                cui_menu(ui, sort_labels[s->list_sort], .icon = CUI_ICON_SLIDERS_HORIZONTAL,
                         .variant = CUI_BUTTON_GHOST, .placement = CUI_PLACE_BOTTOM_END) {
                    for (int k = 0; k < 3; ++k) {
                        if (cui_menu_item(ui, sort_labels[k], .checked = s->list_sort == k)) {
                            s->list_sort = k;
                        }
                    }
                }
            }
        }

        cui_separator(ui);

        /* Body states */
        if (!s->initial_load_done && refreshing) {
            draw_loading_skeletons(ui);
        } else if (s->initial_load_done && !s->env.available) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .justify = CUI_JUSTIFY_CENTER, .pad = 24) {
                if (cui_empty_state(ui, "Homebrew not found",
                                    .icon = CUI_ICON_TRIANGLE_ALERT,
                                    .description = s->refresh_error[0] ? s->refresh_error
                                                                       : "Install Homebrew or configure the brew path in Settings.",
                                    .action = "Open Settings")) {
                    chrome->settings_section = SETTINGS_SECTION_GENERAL;
                    chrome->settings_open = true;
                }
            }
        } else if (s->refresh_error[0] && s->inventory.package_count == 0) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .justify = CUI_JUSTIFY_CENTER, .pad = 24) {
                if (cui_empty_state(ui, "Couldn't load packages",
                                    .icon = CUI_ICON_CIRCLE_ALERT,
                                    .description = s->refresh_error,
                                    .action = "Retry")) {
                    brew_ui_trigger_refresh(s, chrome, ui);
                }
            }
        } else if (filtered_count == 0) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .justify = CUI_JUSTIFY_CENTER, .pad = 24) {
                if (s->view == BREW_VIEW_OUTDATED && !s->filter_query[0]) {
                    if (cui_empty_state(ui, "Everything is up to date",
                                        .icon = CUI_ICON_CIRCLE_CHECK,
                                        .description = "All installed formulae and casks are on their latest versions.",
                                        .action = "Check for updates")) {
                        brew_ui_trigger_update(s, chrome, ui);
                    }
                } else if (s->filter_query[0] || s->list_filter != BREW_FILTER_ALL) {
                    if (cui_empty_state(ui, "No matching packages",
                                        .icon = CUI_ICON_SEARCH,
                                        .description = "Try clearing your filter or search the Homebrew catalog in Discover.",
                                        .action = "Clear filters")) {
                        s->filter_query[0] = '\0';
                        s->list_filter = BREW_FILTER_ALL;
                    }
                } else {
                    if (cui_empty_state(ui, "No packages installed",
                                        .icon = CUI_ICON_PACKAGE,
                                        .description = "Browse and install formulae or desktop casks in Discover.",
                                        .action = "Open Discover")) {
                        brew_ui_set_view(s, BREW_VIEW_DISCOVER);
                    }
                }
            }
        } else {
            int first = 0, last = 0;
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .pad_x = compact ? 6 : 10, .pad_y = 6) {
                cui_virtual_list(ui, "pkg-list", filtered_count, 58.0f, CUI_FILL, &first, &last) {
                    for (int row = first; row < last; ++row) {
                        const brew_package *p = &s->inventory.packages[filtered[row]];
                        bool is_sel = s->has_selection && !s->selection_from_discover &&
                                      s->selected_kind == p->kind && strcmp(s->selected_name, p->name) == 0;
                        bool next_sel = false;
                        if (row + 1 < filtered_count) {
                            const brew_package *np = &s->inventory.packages[filtered[row + 1]];
                            next_sel = s->has_selection && !s->selection_from_discover &&
                                       s->selected_kind == np->kind && strcmp(s->selected_name, np->name) == 0;
                        }

                        cui_push_id_int(ui, filtered[row]);
                        cui_box(ui, .dir = CUI_STACK, .width = CUI_FILL, .height = CUI_PX(58)) {
                            bool *hover = cui_state(ui, cui_make_id(ui, "rbg"), sizeof(bool));
                            pkg_row_bg bg = { *hover, is_sel, (row + 1 == filtered_count) || next_sel };
                            cui_canvas_result cr = cui_canvas(ui, "rbg", CUI_FILL, CUI_FILL,
                                                              paint_pkg_row, &bg, sizeof bg);
                            *hover = cr.hovered;
                            if (cr.clicked) {
                                select_installed_pkg(s, p->kind, p->name, true);
                            }

                            cui_row(ui, .width = CUI_FILL, .height = CUI_FILL,
                                    .pad_x = 12, .gap = 12, .align = CUI_ALIGN_CENTER) {
                                draw_pkg_icon_slot(ui, s, p->kind, p, is_sel);

                                cui_column(ui, .width = CUI_FILL, .gap = 2) {
                                    cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                                        const char *primary_name = (p->kind == BREW_PKG_CASK && p->display_name[0])
                                                                       ? p->display_name : p->name;
                                        cui_text(ui, primary_name, .font = CUI_FONT_MEDIUM, .size = 13.5f, .nowrap = true);
                                        if (p->kind == BREW_PKG_CASK && strcmp(primary_name, p->name) != 0 &&
                                            !compact && s->view != BREW_VIEW_OUTDATED) {
                                            cui_text(ui, p->name, .font = CUI_FONT_MONO, .size = 11.5f,
                                                     .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
                                        }
                                        if (s->view == BREW_VIEW_INSTALLED && p->kind == BREW_PKG_CASK) {
                                            cui_badge(ui, "Cask", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                                        }
                                        if (p->outdated && s->view != BREW_VIEW_OUTDATED) {
                                            cui_badge(ui, "Outdated", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
                                        }
                                        if (p->pinned) {
                                            cui_badge(ui, "Pinned", .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                                        }
                                        if (p->disabled || p->deprecated) {
                                            cui_badge(ui, p->disabled ? "Disabled" : "Deprecated",
                                                      .tone = CUI_TONE_DANGER, .size = CUI_SIZE_SM);
                                        }
                                    }
                                    cui_text(ui, p->desc[0] ? p->desc : "No description available.",
                                             .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                                }

                                if (p->outdated && p->latest_version[0]) {
                                    char ver[208];
                                    snprintf(ver, sizeof ver, "%s -> %s",
                                             p->installed_version[0] ? p->installed_version : "?",
                                             p->latest_version);
                                    cui_box(ui, .max_width = compact ? 104 : 172) {
                                        cui_text(ui, ver, .font = CUI_FONT_MONO, .size = 12,
                                                 .color = CUI_COLOR_WARNING, .tabular = true, .nowrap = true);
                                    }
                                } else if (p->installed_version[0]) {
                                    cui_box(ui, .max_width = compact ? 92 : 148) {
                                        cui_text(ui, p->installed_version, .font = CUI_FONT_MONO, .size = 12,
                                                 .color = CUI_COLOR_TEXT_MUTED, .tabular = true, .nowrap = true);
                                    }
                                }

                                if (s->view == BREW_VIEW_OUTDATED && !compact) {
                                    if (cui_button(ui, "Upgrade", .variant = CUI_BUTTON_SECONDARY,
                                                   .size = CUI_SIZE_SM, .disabled = running)) {
                                        run_upgrade_pkg(s, chrome, ui, p->kind, p->name);
                                    }
                                }
                            }
                        }
                        cui_context_menu(ui, "pkg-ctx") {
                            if (p->outdated) {
                                if (cui_menu_item(ui, "Upgrade", .icon = CUI_ICON_ARROW_UP, .disabled = running)) {
                                    run_upgrade_pkg(s, chrome, ui, p->kind, p->name);
                                }
                            }
                            if (cui_menu_item(ui, "Reinstall", .icon = CUI_ICON_REFRESH_CW, .disabled = running)) {
                                run_reinstall(s, chrome, ui, p->kind, p->name);
                            }
                            if (p->kind == BREW_PKG_FORMULA) {
                                if (cui_menu_item(ui, p->pinned ? "Unpin version" : "Pin version",
                                                  .icon = p->pinned ? CUI_ICON_UNLOCK : CUI_ICON_LOCK,
                                                  .disabled = running)) {
                                    run_pin(s, chrome, ui, p->name, !p->pinned);
                                }
                            }
                            if (p->homepage[0]) {
                                if (cui_menu_item(ui, "Open homepage", .icon = CUI_ICON_EXTERNAL_LINK)) {
                                    cui_app_open_url(p->homepage);
                                }
                            }
                            cui_menu_separator(ui);
                            if (cui_menu_item(ui, "Uninstall…", .icon = CUI_ICON_TRASH_2,
                                              .danger = true, .disabled = running)) {
                                s->confirm_uninstall_open = true;
                                s->pending_uninstall_kind = p->kind;
                                copy_str(s->pending_uninstall_name, sizeof s->pending_uninstall_name, p->name);
                            }
                        }
                        cui_pop_id(ui);
                    }
                }
            }
        }
    }

    free(filtered);
}

/* ---- Discover view ----------------------------------------------------- */

static void trigger_discover_search(brew_ui_state *s) {
    if (!s->discover_query[0]) return;
    copy_str(s->last_discover_query, sizeof s->last_discover_query, s->discover_query);
    brew_manager_search(s->mgr, s->discover_query, (brew_search_scope)s->discover_scope, s->discover_desc);
}

static void draw_discover_view(cui_ctx *ui, brew_ui_state *s, app_chrome *chrome) {
    bool searching = brew_manager_is_searching(s->mgr);
    brew_job_info job;
    brew_manager_get_job(s->mgr, &job);
    bool running = (job.status == BREW_JOB_RUNNING);
    bool compact = (s->panes == 1);

    /* Up/Down keyboard navigation through Discover results */
    if (!cui_wants_keyboard(ui) && !chrome->settings_open && !chrome->palette_open &&
        !s->add_tap_open && !s->confirm_uninstall_open && s->search_results.count > 0) {
        int cur_pos = -1;
        if (s->has_selection && s->selection_from_discover) {
            for (int i = 0; i < s->search_results.count; ++i) {
                const brew_search_item *it = &s->search_results.items[i];
                if (it->kind == s->selected_kind && strcmp(it->name, s->selected_name) == 0) {
                    cur_pos = i;
                    break;
                }
            }
        }
        if (cui_key_pressed(ui, CUI_KEY_DOWN)) {
            int next = (cur_pos < 0) ? 0 : (cur_pos + 1 < s->search_results.count ? cur_pos + 1 : s->search_results.count - 1);
            const brew_search_item *it = &s->search_results.items[next];
            select_discover_pkg(s, it->kind, it->name, false);
        } else if (cui_key_pressed(ui, CUI_KEY_UP)) {
            int prev = (cur_pos <= 0) ? 0 : cur_pos - 1;
            const brew_search_item *it = &s->search_results.items[prev];
            select_discover_pkg(s, it->kind, it->name, false);
        } else if (cui_key_pressed(ui, CUI_KEY_ENTER) && cur_pos >= 0 && s->panes < 3) {
            s->detail_sheet = true;
        }
    }

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
        cui_row(ui, .width = CUI_FILL, .pad_x = compact ? 12 : 20, .pad_top = 14, .pad_bottom = 10,
                .gap = 10, .align = CUI_ALIGN_CENTER) {
            if (compact && cui_icon_button(ui, CUI_ICON_MENU, .tooltip = "Navigation")) {
                s->sidebar_drawer = true;
            }
            cui_column(ui, .width = CUI_FILL, .gap = 1) {
                cui_heading(ui, "Discover", 4);
                cui_text(ui, "Search formulae and casks across Homebrew taps",
                         .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
            }
        }

        cui_column(ui, .width = CUI_FILL, .pad_x = compact ? 12 : 20, .pad_bottom = 12, .gap = 8) {
            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                cui_box(ui, .width = CUI_FILL) {
                    int flags = cui_search(ui, "discover-search", s->discover_query,
                                           sizeof s->discover_query,
                                           .placeholder = "Search formulae and casks (e.g. ripgrep, jq, vlc)…",
                                           .size = CUI_SIZE_SM);
                    if (s->focus_search_pending) {
                        cui_set_focus(ui, cui_make_id(ui, "discover-search"));
                        s->focus_search_pending = false;
                    }
                    if (flags & CUI_SUBMITTED) {
                        trigger_discover_search(s);
                    }
                }
                if (cui_button(ui, "Search", .icon = CUI_ICON_SEARCH, .variant = CUI_BUTTON_PRIMARY,
                               .size = CUI_SIZE_SM, .loading = searching,
                               .disabled = !s->env.available || !s->discover_query[0])) {
                    trigger_discover_search(s);
                }
            }

            cui_row(ui, .width = CUI_FILL, .gap = 12, .wrap = true, .align = CUI_ALIGN_CENTER) {
                static const char *const scopes[] = { "All", "Formulae", "Casks" };
                if (cui_segmented(ui, "discover-scope", scopes, 3, &s->discover_scope, .size = CUI_SIZE_SM)) {
                    if (s->last_discover_query[0]) trigger_discover_search(s);
                }
                if (cui_checkbox(ui, "Search descriptions", &s->discover_desc)) {
                    if (s->last_discover_query[0]) trigger_discover_search(s);
                }
                cui_spacer(ui);
                if (!searching && s->last_discover_query[0]) {
                    char cnt[48];
                    snprintf(cnt, sizeof cnt, "%d result%s", s->search_results.count,
                             s->search_results.count == 1 ? "" : "s");
                    cui_text(ui, cnt, .size = 12, .color = CUI_COLOR_TEXT_MUTED, .tabular = true);
                }
            }
        }

        cui_separator(ui);

        if (!s->env.available && s->initial_load_done) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .justify = CUI_JUSTIFY_CENTER, .pad = 24) {
                cui_empty_state(ui, "Homebrew not found", .icon = CUI_ICON_TRIANGLE_ALERT,
                                .description = s->refresh_error[0] ? s->refresh_error : "Configure Homebrew in Settings to browse packages.");
            }
        } else if (searching) {
            draw_loading_skeletons(ui);
        } else if (!s->last_discover_query[0]) {
            /* Clean quick-lookup starting page */
            static const char *const pop_formulae[] = {
                "ripgrep", "fd", "bat", "fzf", "jq", "gh", "htop", "tmux", "neovim", "tree", "wget", "ffmpeg"
            };
            static const char *const pop_casks[] = {
                "raycast", "iterm2", "ghostty", "orbstack", "visual-studio-code", "zed", "obsidian", "vlc", "firefox", "rectangle"
            };
            static const char *const topics[] = {
                "git", "json", "database", "terminal", "browser", "docker", "python", "rust"
            };

            cui_scroll(ui, .id = "discover-home", .pad = compact ? 14 : 24, .gap = 22, .fade_edges = true) {
                cui_column(ui, .width = CUI_FILL, .gap = 10) {
                    cui_label(ui, "Popular formulae");
                    cui_text(ui, "Select a package to inspect its live Homebrew metadata and install it.",
                             .size = 12.5f, .color = CUI_COLOR_TEXT_SECONDARY);
                    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true) {
                        for (size_t i = 0; i < sizeof pop_formulae / sizeof pop_formulae[0]; ++i) {
                            const char *name = pop_formulae[i];
                            bool inst = brew_inventory_find(&s->inventory, BREW_PKG_FORMULA, name) != NULL;
                            bool sel = s->has_selection && s->selected_kind == BREW_PKG_FORMULA &&
                                       strcmp(s->selected_name, name) == 0;
                            cui_push_id_int(ui, (int)i);
                            if (cui_button(ui, name,
                                           .icon = inst ? CUI_ICON_CHECK : CUI_ICON_TERMINAL,
                                           .variant = sel ? CUI_BUTTON_PRIMARY : CUI_BUTTON_OUTLINE,
                                           .size = CUI_SIZE_SM)) {
                                select_discover_pkg(s, BREW_PKG_FORMULA, name, true);
                            }
                            cui_pop_id(ui);
                        }
                    }
                }

                cui_separator(ui);

                cui_column(ui, .width = CUI_FILL, .gap = 10) {
                    cui_label(ui, "Popular desktop apps (casks)");
                    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true) {
                        for (size_t i = 0; i < sizeof pop_casks / sizeof pop_casks[0]; ++i) {
                            const char *name = pop_casks[i];
                            bool inst = brew_inventory_find(&s->inventory, BREW_PKG_CASK, name) != NULL;
                            bool sel = s->has_selection && s->selected_kind == BREW_PKG_CASK &&
                                       strcmp(s->selected_name, name) == 0;
                            cui_push_id_int(ui, 100 + (int)i);
                            if (cui_button(ui, name,
                                           .icon = inst ? CUI_ICON_CHECK : CUI_ICON_BOX,
                                           .variant = sel ? CUI_BUTTON_PRIMARY : CUI_BUTTON_OUTLINE,
                                           .size = CUI_SIZE_SM)) {
                                select_discover_pkg(s, BREW_PKG_CASK, name, true);
                            }
                            cui_pop_id(ui);
                        }
                    }
                }

                cui_separator(ui);

                cui_column(ui, .width = CUI_FILL, .gap = 10) {
                    cui_label(ui, "Quick searches");
                    cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true) {
                        for (size_t i = 0; i < sizeof topics / sizeof topics[0]; ++i) {
                            cui_push_id_int(ui, 200 + (int)i);
                            if (cui_button(ui, topics[i], .icon = CUI_ICON_SEARCH,
                                           .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                                copy_str(s->discover_query, sizeof s->discover_query, topics[i]);
                                trigger_discover_search(s);
                            }
                            cui_pop_id(ui);
                        }
                    }
                }
            }
        } else if (s->search_error[0]) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .justify = CUI_JUSTIFY_CENTER, .pad = 24) {
                cui_empty_state(ui, "Search failed", .icon = CUI_ICON_CIRCLE_ALERT,
                                .description = s->search_error);
            }
        } else if (s->search_results.count == 0) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .justify = CUI_JUSTIFY_CENTER, .pad = 24) {
                if (cui_empty_state(ui, "No packages found",
                                    .icon = CUI_ICON_SEARCH,
                                    .description = "Try a shorter keyword or enable Search descriptions.",
                                    .action = s->discover_desc ? "Clear search" : "Search descriptions")) {
                    if (s->discover_desc) {
                        s->discover_query[0] = '\0';
                        s->last_discover_query[0] = '\0';
                        brew_search_results_free(&s->search_results);
                    } else {
                        s->discover_desc = true;
                        trigger_discover_search(s);
                    }
                }
            }
        } else {
            int first = 0, last = 0;
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .pad_x = compact ? 6 : 10, .pad_y = 6) {
                cui_virtual_list(ui, "discover-list", s->search_results.count, 54.0f, CUI_FILL, &first, &last) {
                    for (int row = first; row < last; ++row) {
                        const brew_search_item *it = &s->search_results.items[row];
                        bool is_sel = s->has_selection && s->selection_from_discover &&
                                      s->selected_kind == it->kind && strcmp(s->selected_name, it->name) == 0;
                        bool next_sel = false;
                        if (row + 1 < s->search_results.count) {
                            const brew_search_item *nx = &s->search_results.items[row + 1];
                            next_sel = s->has_selection && s->selection_from_discover &&
                                       s->selected_kind == nx->kind && strcmp(s->selected_name, nx->name) == 0;
                        }

                        cui_push_id_int(ui, row);
                        cui_box(ui, .dir = CUI_STACK, .width = CUI_FILL, .height = CUI_PX(54)) {
                            bool *hover = cui_state(ui, cui_make_id(ui, "dbg"), sizeof(bool));
                            pkg_row_bg bg = { *hover, is_sel, (row + 1 == s->search_results.count) || next_sel };
                            cui_canvas_result cr = cui_canvas(ui, "dbg", CUI_FILL, CUI_FILL,
                                                              paint_pkg_row, &bg, sizeof bg);
                            *hover = cr.hovered;
                            if (cr.clicked) {
                                select_discover_pkg(s, it->kind, it->name, true);
                            }

                            cui_row(ui, .width = CUI_FILL, .height = CUI_FILL,
                                    .pad_x = 12, .gap = 12, .align = CUI_ALIGN_CENTER) {
                                const brew_package *local_pkg = it->installed
                                    ? brew_inventory_find(&s->inventory, it->kind, it->name) : NULL;
                                draw_pkg_icon_slot(ui, s, it->kind, local_pkg, is_sel);
                                cui_column(ui, .width = CUI_FILL, .gap = 2) {
                                    cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                                        cui_text(ui, it->name, .font = CUI_FONT_MEDIUM, .size = 13.5f, .nowrap = true);
                                        cui_badge(ui, it->kind == BREW_PKG_CASK ? "Cask" : "Formula",
                                                  .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                                    }
                                    if (it->desc[0]) {
                                        cui_text(ui, it->desc, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                                    }
                                }
                                if (it->installed) {
                                    cui_badge(ui, "Installed", .tone = CUI_TONE_SUCCESS,
                                              .icon = CUI_ICON_CHECK, .size = CUI_SIZE_SM);
                                } else if (!compact) {
                                    if (cui_button(ui, "Install", .icon = CUI_ICON_DOWNLOAD,
                                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                                   .disabled = running)) {
                                        run_install(s, chrome, ui, it->kind, it->name);
                                    }
                                }
                            }
                        }
                        cui_pop_id(ui);
                    }
                }
            }
        }
    }
}

/* ---- Package Inspector pane / sheet ------------------------------------ */

static void inspector_prop(cui_ctx *ui, const char *label) {
    cui_text(ui, label, .size = 12.5f, .color = CUI_COLOR_TEXT_SECONDARY,
             .width = CUI_PX(96), .nowrap = true);
}

static void draw_inspector(cui_ctx *ui, brew_ui_state *s, app_chrome *chrome, bool in_sheet) {
    brew_job_info job;
    brew_manager_get_job(s->mgr, &job);
    bool running = (job.status == BREW_JOB_RUNNING);
    bool inspecting = brew_manager_is_inspecting(s->mgr);
    const brew_package *pkg = resolve_selected_package(s);

    cui_column(ui, .width = in_sheet ? CUI_FILL : CUI_PX(376), .height = CUI_FILL,
               .bg = in_sheet ? CUI_TRANSPARENT : CUI_COLOR_SURFACE) {
        if (!s->has_selection) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .justify = CUI_JUSTIFY_CENTER, .pad = 24) {
                cui_empty_state(ui, "No package selected",
                                .icon = CUI_ICON_PACKAGE,
                                .description = "Choose a formula or cask from the list to inspect its details, dependencies, and actions.");
            }
        } else if (!pkg) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .justify = CUI_JUSTIFY_CENTER,
                       .align = CUI_ALIGN_CENTER, .gap = 12, .pad = 24) {
                if (inspecting) {
                    cui_spinner(ui, 22);
                    char lbl[240];
                    snprintf(lbl, sizeof lbl, "Loading details for %s…", s->selected_name);
                    cui_secondary(ui, lbl);
                } else {
                    cui_empty_state(ui, "Couldn't load package info",
                                    .icon = CUI_ICON_CIRCLE_ALERT,
                                    .description = s->inspect_error[0] ? s->inspect_error : "Homebrew did not return metadata for this package.");
                }
            }
        } else {
            char install_cmd[256];
            snprintf(install_cmd, sizeof install_cmd, "brew install %s%s",
                     pkg->kind == BREW_PKG_CASK ? "--cask " : "", pkg->name);

            char local_path[640] = "";
            if (pkg->installed) {
                if (pkg->kind == BREW_PKG_CASK && pkg->artifact_path[0]) {
                    copy_str(local_path, sizeof local_path, pkg->artifact_path);
                } else if (pkg->kind == BREW_PKG_FORMULA && s->env.prefix[0]) {
                    snprintf(local_path, sizeof local_path, "%s/Cellar/%s", s->env.prefix, pkg->name);
                }
            }

            if (!in_sheet) {
                cui_row(ui, .width = CUI_FILL, .pad_x = 18, .pad_y = 12, .gap = 6, .align = CUI_ALIGN_CENTER) {
                    cui_badge(ui, pkg->kind == BREW_PKG_CASK ? "Cask" : "Formula",
                              .icon = pkg->kind == BREW_PKG_CASK ? CUI_ICON_BOX : CUI_ICON_TERMINAL,
                              .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                    if (pkg->outdated) {
                        cui_badge(ui, "Outdated", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
                    } else if (pkg->installed) {
                        cui_badge(ui, "Installed", .tone = CUI_TONE_SUCCESS, .size = CUI_SIZE_SM);
                    }
                    if (pkg->pinned) {
                        cui_badge(ui, "Pinned", .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                    }
                    cui_spacer(ui);
                    if (cui_copy_button(ui, "copy-install-cmd", install_cmd)) {
                        app_chrome_notify(chrome, ui, "Install command copied.", CUI_TONE_INFO);
                    }
                    cui_menu(ui, "Package actions", .icon = CUI_ICON_ELLIPSIS, .icon_only = true,
                             .variant = CUI_BUTTON_GHOST, .placement = CUI_PLACE_BOTTOM_END) {
                        if (pkg->homepage[0]) {
                            if (cui_menu_item(ui, "Open homepage", .icon = CUI_ICON_EXTERNAL_LINK)) {
                                cui_app_open_url(pkg->homepage);
                            }
                        }
                        if (local_path[0]) {
                            if (cui_menu_item(ui, "Reveal installed path", .icon = CUI_ICON_FOLDER_OPEN)) {
                                if (!cui_app_open_url(local_path)) {
                                    app_chrome_notify(chrome, ui, "Could not open path.", CUI_TONE_WARNING);
                                }
                            }
                        }
                        if (pkg->installed) {
                            cui_menu_separator(ui);
                            if (cui_menu_item(ui, "Reinstall", .icon = CUI_ICON_REFRESH_CW, .disabled = running)) {
                                run_reinstall(s, chrome, ui, pkg->kind, pkg->name);
                            }
                            if (pkg->kind == BREW_PKG_FORMULA) {
                                if (cui_menu_item(ui, pkg->pinned ? "Unpin version" : "Pin version",
                                                  .icon = pkg->pinned ? CUI_ICON_UNLOCK : CUI_ICON_LOCK,
                                                  .disabled = running)) {
                                    run_pin(s, chrome, ui, pkg->name, !pkg->pinned);
                                }
                            }
                        }
                    }
                }
                cui_separator(ui);
            }

            cui_scroll(ui, .id = "pkg-inspector", .pad = in_sheet ? 4 : 20, .gap = 18, .fade_edges = true) {
                /* Identity & description */
                cui_column(ui, .width = CUI_FILL, .gap = 8) {
                    const char *heading = (pkg->kind == BREW_PKG_CASK && pkg->display_name[0])
                                              ? pkg->display_name : pkg->name;
                    cui_texture app_icon = (pkg->kind == BREW_PKG_CASK)
                                               ? lookup_cask_icon(s, ui, pkg) : 0;
                    if (app_icon) {
                        cui_row(ui, .width = CUI_FILL, .gap = 12, .align = CUI_ALIGN_CENTER) {
                            cui_image(ui, app_icon, .width = CUI_PX(44), .height = CUI_PX(44));
                            cui_column(ui, .width = CUI_FILL, .gap = 2) {
                                cui_text(ui, heading, .font = CUI_FONT_DISPLAY, .size = 20, .line_height = 1.2f);
                                if (strcmp(heading, pkg->full_name) != 0) {
                                    cui_text(ui, pkg->full_name, .font = CUI_FONT_MONO, .size = 12,
                                             .color = CUI_COLOR_TEXT_MUTED, .selectable = true);
                                }
                            }
                        }
                    } else {
                        cui_text(ui, heading, .font = CUI_FONT_DISPLAY, .size = 20, .line_height = 1.25f);
                        if (strcmp(heading, pkg->full_name) != 0) {
                            cui_text(ui, pkg->full_name, .font = CUI_FONT_MONO, .size = 12,
                                     .color = CUI_COLOR_TEXT_MUTED, .selectable = true);
                        }
                    }
                    if (pkg->desc[0]) {
                        cui_text(ui, pkg->desc, .color = CUI_COLOR_TEXT_SECONDARY, .line_height = 1.5f);
                    }
                }

                if (pkg->disabled || pkg->deprecated) {
                    cui_alert(ui, pkg->disabled ? "Package disabled" : "Package deprecated",
                              .description = pkg->disabled
                                  ? "This package has been disabled upstream by Homebrew."
                                  : "This package is deprecated and may be removed in a future release.",
                              .tone = pkg->disabled ? CUI_TONE_DANGER : CUI_TONE_WARNING);
                }

                /* Primary actions */
                cui_push_id(ui, pkg->full_name);
                cui_row(ui, .width = CUI_FILL, .gap = 8, .wrap = true, .align = CUI_ALIGN_CENTER) {
                    if (!pkg->installed) {
                        if (cui_button(ui, "Install package", .icon = CUI_ICON_DOWNLOAD,
                                       .variant = CUI_BUTTON_PRIMARY, .disabled = running)) {
                            run_install(s, chrome, ui, pkg->kind, pkg->name);
                        }
                    } else {
                        if (pkg->outdated) {
                            if (cui_button(ui, "Upgrade", .icon = CUI_ICON_ARROW_UP,
                                           .variant = CUI_BUTTON_PRIMARY, .disabled = running)) {
                                run_upgrade_pkg(s, chrome, ui, pkg->kind, pkg->name);
                            }
                        } else {
                            if (cui_button(ui, "Reinstall", .icon = CUI_ICON_REFRESH_CW,
                                           .variant = CUI_BUTTON_SECONDARY, .disabled = running)) {
                                run_reinstall(s, chrome, ui, pkg->kind, pkg->name);
                            }
                        }
                        if (pkg->kind == BREW_PKG_FORMULA) {
                            if (cui_button(ui, pkg->pinned ? "Unpin" : "Pin",
                                           .icon = pkg->pinned ? CUI_ICON_UNLOCK : CUI_ICON_LOCK,
                                           .variant = CUI_BUTTON_GHOST, .disabled = running)) {
                                run_pin(s, chrome, ui, pkg->name, !pkg->pinned);
                            }
                        }
                        if (!running) {
                            if (cui_confirm_button(ui, "Uninstall", .icon = CUI_ICON_TRASH_2,
                                                   .confirm_label = "Confirm uninstall",
                                                   .variant = CUI_BUTTON_GHOST)) {
                                run_uninstall(s, chrome, ui, pkg->kind, pkg->name);
                            }
                        } else {
                            cui_button(ui, "Uninstall", .icon = CUI_ICON_TRASH_2,
                                       .variant = CUI_BUTTON_GHOST, .disabled = true);
                        }
                    }
                }
                cui_pop_id(ui);

                cui_separator(ui);

                /* Metadata rows */
                cui_column(ui, .width = CUI_FILL, .gap = 10) {
                    cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                        inspector_prop(ui, "Version");
                        if (pkg->installed && pkg->outdated && pkg->latest_version[0]) {
                            char ver[208];
                            snprintf(ver, sizeof ver, "%s -> %s", pkg->installed_version, pkg->latest_version);
                            cui_text(ui, ver, .font = CUI_FONT_MONO, .size = 12.5f,
                                     .color = CUI_COLOR_WARNING, .tabular = true, .selectable = true);
                        } else {
                            const char *v = pkg->installed && pkg->installed_version[0]
                                                ? pkg->installed_version : pkg->latest_version;
                            cui_text(ui, v[0] ? v : "—", .font = CUI_FONT_MONO, .size = 12.5f,
                                     .tabular = true, .selectable = true);
                        }
                    }

                    if (pkg->tap[0]) {
                        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                            inspector_prop(ui, "Tap");
                            cui_text(ui, pkg->tap, .font = CUI_FONT_MONO, .size = 12.5f, .nowrap = true);
                        }
                    }

                    if (pkg->license[0]) {
                        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                            inspector_prop(ui, "License");
                            cui_text(ui, pkg->license, .size = 12.5f, .width = CUI_FILL);
                        }
                    }

                    if (pkg->installed) {
                        char install_kind[96] = "";
                        if (pkg->kind == BREW_PKG_FORMULA) {
                            snprintf(install_kind, sizeof install_kind, "%s%s%s",
                                     pkg->installed_on_request ? "Requested" : "Dependency",
                                     pkg->built_as_bottle ? " · Bottle" : "",
                                     pkg->keg_only ? " · Keg-only" : "");
                        } else {
                            snprintf(install_kind, sizeof install_kind, "%s",
                                     pkg->auto_updates ? "Desktop app · Auto-updates" : "Desktop app");
                        }
                        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                            inspector_prop(ui, "Install type");
                            cui_text(ui, install_kind, .size = 12.5f, .width = CUI_FILL);
                        }
                    }

                    if (pkg->installed_time > 0) {
                        char date_buf[32];
                        format_date(pkg->installed_time, date_buf, sizeof date_buf);
                        if (date_buf[0]) {
                            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                                inspector_prop(ui, "Installed");
                                cui_text(ui, date_buf, .size = 12.5f, .tabular = true);
                            }
                        }
                    }

                    if (pkg->homepage[0]) {
                        char short_url[64];
                        format_short_url(pkg->homepage, short_url, sizeof short_url);
                        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                            inspector_prop(ui, "Homepage");
                            cui_box(ui, .width = CUI_FILL, .clip = true) {
                                if (cui_link(ui, short_url)) {
                                    cui_app_open_url(pkg->homepage);
                                }
                                cui_tooltip(ui, pkg->homepage);
                            }
                        }
                    }

                    if (local_path[0]) {
                        char short_path[64];
                        format_short_path(local_path, short_path, sizeof short_path);
                        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                            inspector_prop(ui, "Location");
                            cui_box(ui, .width = CUI_FILL, .clip = true) {
                                if (cui_link(ui, short_path)) {
                                    cui_app_open_url(local_path);
                                }
                                cui_tooltip(ui, local_path);
                            }
                        }
                    }
                }

                /* Associated Service controls */
                const brew_service *svc = (pkg->kind == BREW_PKG_FORMULA)
                                              ? brew_inventory_find_service(&s->inventory, pkg->name) : NULL;
                if (svc) {
                    cui_separator(ui);
                    cui_column(ui, .width = CUI_FILL, .gap = 10) {
                        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                            cui_label(ui, "Background service");
                            cui_spacer(ui);
                            cui_tone tone = svc->status == BREW_SVC_STARTED ? CUI_TONE_SUCCESS :
                                            (svc->status == BREW_SVC_ERROR ? CUI_TONE_DANGER : CUI_TONE_NEUTRAL);
                            const char *st_label = svc->status == BREW_SVC_STARTED ? "Running" :
                                                   (svc->status == BREW_SVC_ERROR ? "Error" : "Stopped");
                            cui_badge(ui, st_label, .tone = tone, .dot = true, .size = CUI_SIZE_SM);
                        }
                        cui_row(ui, .gap = 8, .wrap = true) {
                            if (svc->status == BREW_SVC_STARTED) {
                                if (cui_button(ui, "Restart", .icon = CUI_ICON_REFRESH_CW,
                                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                               .disabled = running)) {
                                    run_service(s, chrome, ui, svc->name, "restart");
                                }
                                if (cui_button(ui, "Stop", .icon = CUI_ICON_PAUSE,
                                               .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                               .disabled = running)) {
                                    run_service(s, chrome, ui, svc->name, "stop");
                                }
                            } else {
                                if (cui_button(ui, "Start service", .icon = CUI_ICON_PLAY,
                                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                               .disabled = running)) {
                                    run_service(s, chrome, ui, svc->name, "start");
                                }
                            }
                        }
                    }
                }

                /* Caveats */
                if (pkg->caveats && pkg->caveats[0]) {
                    cui_separator(ui);
                    cui_column(ui, .width = CUI_FILL, .gap = 8) {
                        cui_label(ui, "Caveats");
                        cui_column(ui, .width = CUI_FILL, .bg = CUI_COLOR_SURFACE_MUTED,
                                   .radius = 10, .pad_x = 12, .pad_y = 10) {
                            cui_text(ui, pkg->caveats, .font = CUI_FONT_MONO, .size = 11.5f,
                                     .line_height = 1.45f, .selectable = true);
                        }
                    }
                }

                /* Dependencies */
                if (pkg->dependencies.count > 0) {
                    cui_separator(ui);
                    char dep_hdr[48];
                    snprintf(dep_hdr, sizeof dep_hdr, "Dependencies (%d)", pkg->dependencies.count);
                    cui_column(ui, .width = CUI_FILL, .gap = 8) {
                        cui_label(ui, dep_hdr);
                        cui_row(ui, .width = CUI_FILL, .gap = 6, .wrap = true) {
                            for (int i = 0; i < pkg->dependencies.count; ++i) {
                                const char *dep = pkg->dependencies.items[i];
                                const brew_package *found = brew_inventory_find(&s->inventory, BREW_PKG_FORMULA, dep);
                                cui_push_id_int(ui, 1000 + i);
                                if (found) {
                                    if (cui_button(ui, dep, .variant = CUI_BUTTON_OUTLINE, .size = CUI_SIZE_SM)) {
                                        select_installed_pkg(s, found->kind, found->name, false);
                                    }
                                } else {
                                    cui_badge(ui, dep, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                                }
                                cui_pop_id(ui);
                            }
                        }
                    }
                }

                /* Reverse dependencies */
                if (pkg->required_by.count > 0) {
                    cui_separator(ui);
                    char rdep_hdr[48];
                    snprintf(rdep_hdr, sizeof rdep_hdr, "Required by (%d)", pkg->required_by.count);
                    cui_column(ui, .width = CUI_FILL, .gap = 8) {
                        cui_label(ui, rdep_hdr);
                        cui_row(ui, .width = CUI_FILL, .gap = 6, .wrap = true) {
                            for (int i = 0; i < pkg->required_by.count; ++i) {
                                const char *req = pkg->required_by.items[i];
                                cui_push_id_int(ui, 2000 + i);
                                if (cui_button(ui, req, .variant = CUI_BUTTON_OUTLINE, .size = CUI_SIZE_SM)) {
                                    select_installed_pkg(s, BREW_PKG_FORMULA, req, false);
                                }
                                cui_pop_id(ui);
                            }
                        }
                    }
                }
            }
        }
    }
}

/* ---- Services view ----------------------------------------------------- */

static void draw_services_view(cui_ctx *ui, brew_ui_state *s, app_chrome *chrome) {
    brew_job_info job;
    brew_manager_get_job(s->mgr, &job);
    bool running = (job.status == BREW_JOB_RUNNING);
    bool refreshing = brew_manager_is_refreshing(s->mgr);
    bool compact = (s->panes == 1);

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
        cui_row(ui, .width = CUI_FILL, .pad_x = compact ? 12 : 24, .pad_top = 14, .pad_bottom = 12,
                .gap = 10, .align = CUI_ALIGN_CENTER) {
            if (compact && cui_icon_button(ui, CUI_ICON_MENU, .tooltip = "Navigation")) {
                s->sidebar_drawer = true;
            }
            cui_column(ui, .width = CUI_FILL, .gap = 1) {
                cui_heading(ui, "Services", 4);
                char sub[96];
                snprintf(sub, sizeof sub, "%d running · %d total",
                         s->inventory.running_service_count, s->inventory.service_count);
                cui_text(ui, sub, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
            }
            if (cui_button(ui, "Refresh", .icon = CUI_ICON_REFRESH_CW, .variant = CUI_BUTTON_SECONDARY,
                           .size = CUI_SIZE_SM, .loading = refreshing)) {
                brew_ui_trigger_refresh(s, chrome, ui);
            }
        }

        if (s->inventory.service_count > 4) {
            cui_row(ui, .width = CUI_FILL, .pad_x = compact ? 12 : 24, .pad_bottom = 12) {
                cui_search(ui, "svc-filter", s->service_filter, sizeof s->service_filter,
                           .placeholder = "Filter services…", .size = CUI_SIZE_SM, .width = CUI_FILL);
                if (s->focus_search_pending) {
                    cui_set_focus(ui, cui_make_id(ui, "svc-filter"));
                    s->focus_search_pending = false;
                }
            }
        } else {
            s->focus_search_pending = false;
        }

        cui_separator(ui);

        if (!s->initial_load_done && refreshing) {
            draw_loading_skeletons(ui);
        } else if (s->inventory.service_count == 0) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .justify = CUI_JUSTIFY_CENTER, .pad = 24) {
                cui_empty_state(ui, "No Homebrew services",
                                .icon = CUI_ICON_SERVER,
                                .description = "Installed formulae that provide background daemons (such as PostgreSQL, MariaDB, or Redis) appear here.");
            }
        } else {
            cui_scroll(ui, .id = "services-scroll", .pad = compact ? 12 : 24, .gap = 0, .fade_edges = true) {
                cui_column(ui, .width = CUI_FILL, .max_width = 880,
                           .bg = CUI_COLOR_SURFACE, .border = 1, .border_color = CUI_COLOR_BORDER,
                           .radius = 14, .clip = true, .gap = 0) {
                    int shown = 0;
                    for (int i = 0; i < s->inventory.service_count; ++i) {
                        const brew_service *svc = &s->inventory.services[i];
                        if (s->service_filter[0] && !contains_ci(svc->name, s->service_filter)) continue;
                        if (shown > 0) cui_separator(ui);
                        ++shown;

                        cui_push_id_int(ui, i);
                        cui_row(ui, .width = CUI_FILL, .pad_x = 18, .pad_y = 14,
                                .gap = 12, .wrap = compact, .align = CUI_ALIGN_CENTER) {
                            cui_column(ui, .width = CUI_FILL, .min_width = 180, .gap = 4) {
                                cui_row(ui, .gap = 8, .align = CUI_ALIGN_CENTER) {
                                    cui_text(ui, svc->name, .font = CUI_FONT_MEDIUM, .size = 14);
                                    cui_tone tone = svc->status == BREW_SVC_STARTED ? CUI_TONE_SUCCESS :
                                                    (svc->status == BREW_SVC_ERROR ? CUI_TONE_DANGER :
                                                     (svc->status == BREW_SVC_SCHEDULED ? CUI_TONE_INFO : CUI_TONE_NEUTRAL));
                                    const char *st_label = svc->status == BREW_SVC_STARTED ? "Running" :
                                                           (svc->status == BREW_SVC_ERROR ? "Error" :
                                                            (svc->status == BREW_SVC_SCHEDULED ? "Scheduled" : "Stopped"));
                                    cui_badge(ui, st_label, .tone = tone, .dot = true, .size = CUI_SIZE_SM);
                                    if (svc->user[0]) {
                                        cui_text(ui, svc->user, .size = 12, .color = CUI_COLOR_TEXT_MUTED);
                                    }
                                }
                                if (svc->file[0]) {
                                    cui_text(ui, svc->file, .font = CUI_FONT_MONO, .size = 11.5f,
                                             .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                                }
                            }

                            cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                                if (svc->status == BREW_SVC_STARTED) {
                                    if (cui_button(ui, "Restart", .icon = CUI_ICON_REFRESH_CW,
                                                   .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                                   .disabled = running)) {
                                        run_service(s, chrome, ui, svc->name, "restart");
                                    }
                                    if (cui_button(ui, "Stop", .icon = CUI_ICON_PAUSE,
                                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                                   .disabled = running)) {
                                        run_service(s, chrome, ui, svc->name, "stop");
                                    }
                                } else {
                                    if (cui_button(ui, "Start", .icon = CUI_ICON_PLAY,
                                                   .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                                                   .disabled = running)) {
                                        run_service(s, chrome, ui, svc->name, "start");
                                    }
                                }
                            }
                        }
                        cui_pop_id(ui);
                    }
                    if (shown == 0) {
                        cui_column(ui, .pad = 24) {
                            cui_secondary(ui, "No services match your filter.");
                        }
                    }
                }
            }
        }
    }
}

/* ---- Taps view --------------------------------------------------------- */

static void draw_taps_view(cui_ctx *ui, brew_ui_state *s, app_chrome *chrome) {
    brew_job_info job;
    brew_manager_get_job(s->mgr, &job);
    bool running = (job.status == BREW_JOB_RUNNING);
    bool refreshing = brew_manager_is_refreshing(s->mgr);
    bool compact = (s->panes == 1);

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
        cui_row(ui, .width = CUI_FILL, .pad_x = compact ? 12 : 24, .pad_top = 14, .pad_bottom = 12,
                .gap = 10, .align = CUI_ALIGN_CENTER) {
            if (compact && cui_icon_button(ui, CUI_ICON_MENU, .tooltip = "Navigation")) {
                s->sidebar_drawer = true;
            }
            cui_column(ui, .width = CUI_FILL, .gap = 1) {
                cui_heading(ui, "Taps", 4);
                cui_text(ui, "Package repositories available to Homebrew",
                         .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
            }
            if (cui_button(ui, "Add tap", .icon = CUI_ICON_PLUS, .variant = CUI_BUTTON_PRIMARY,
                           .size = CUI_SIZE_SM, .disabled = !s->env.available || running)) {
                s->add_tap_input[0] = '\0';
                s->add_tap_open = true;
            }
        }

        cui_separator(ui);

        if (!s->initial_load_done && refreshing) {
            draw_loading_skeletons(ui);
        } else if (s->inventory.tap_count == 0) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .justify = CUI_JUSTIFY_CENTER, .pad = 24) {
                if (cui_empty_state(ui, "No taps found",
                                    .icon = CUI_ICON_GIT_BRANCH,
                                    .description = "Add a third-party GitHub repository as a Homebrew tap.",
                                    .action = "Add tap")) {
                    s->add_tap_input[0] = '\0';
                    s->add_tap_open = true;
                }
            }
        } else {
            cui_scroll(ui, .id = "taps-scroll", .pad = compact ? 12 : 24, .gap = 16, .fade_edges = true) {
                cui_column(ui, .width = CUI_FILL, .max_width = 880,
                           .bg = CUI_COLOR_SURFACE, .border = 1, .border_color = CUI_COLOR_BORDER,
                           .radius = 14, .clip = true, .gap = 0) {
                    for (int i = 0; i < s->inventory.tap_count; ++i) {
                        const brew_tap *t = &s->inventory.taps[i];
                        if (i > 0) cui_separator(ui);
                        cui_push_id_int(ui, i);
                        cui_row(ui, .width = CUI_FILL, .pad_x = 18, .pad_y = 14,
                                .gap = 12, .wrap = compact, .align = CUI_ALIGN_CENTER) {
                            cui_icon(ui, CUI_ICON_GIT_BRANCH, 16, CUI_COLOR_TEXT_SECONDARY);
                            cui_column(ui, .width = CUI_FILL, .min_width = 180, .gap = 4) {
                                cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER, .wrap = true) {
                                    cui_text(ui, t->name, .font = CUI_FONT_MONO, .size = 13.5f);
                                    if (t->official) {
                                        cui_badge(ui, "Official", .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                                    }
                                    if (!t->installed_clone) {
                                        cui_badge(ui, "JSON API", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                                    }
                                }
                                char meta[256];
                                if (t->formula_count > 0 && t->cask_count > 0) {
                                    snprintf(meta, sizeof meta, "%d %s · %d %s",
                                             t->formula_count, t->formula_count == 1 ? "formula" : "formulae",
                                             t->cask_count, t->cask_count == 1 ? "cask" : "casks");
                                } else if (t->formula_count > 0) {
                                    snprintf(meta, sizeof meta, "%d %s",
                                             t->formula_count, t->formula_count == 1 ? "formula" : "formulae");
                                } else if (t->cask_count > 0) {
                                    snprintf(meta, sizeof meta, "%d %s",
                                             t->cask_count, t->cask_count == 1 ? "cask" : "casks");
                                } else {
                                    copy_str(meta, sizeof meta, t->remote[0] ? t->remote : t->path);
                                }
                                cui_text(ui, meta, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                            }

                            if (t->installed_clone && !running) {
                                if (cui_confirm_button(ui, "Untap", .icon = CUI_ICON_TRASH_2,
                                                       .confirm_label = "Confirm untap",
                                                       .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                                    if (brew_manager_tap_action(s->mgr, t->name, false)) {
                                        maybe_open_console(s, chrome);
                                    } else {
                                        notify_busy(chrome, ui);
                                    }
                                }
                            }
                        }
                        cui_pop_id(ui);
                    }
                }
            }
        }
    }
}

/* ---- Maintenance view -------------------------------------------------- */

static void draw_stat_cell(cui_ctx *ui, const char *label, const char *value,
                           const char *sub, cui_color value_color) {
    cui_column(ui, .width = CUI_GROW(1), .pad_x = 18, .pad_y = 14, .gap = 4) {
        cui_text(ui, label, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
        cui_text(ui, value, .font = CUI_FONT_DISPLAY, .size = 22,
                 .color = value_color, .tabular = true, .nowrap = true);
        cui_text(ui, sub, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
    }
}

static void draw_maintenance_view(cui_ctx *ui, brew_ui_state *s, app_chrome *chrome) {
    brew_job_info job;
    brew_manager_get_job(s->mgr, &job);
    bool running = (job.status == BREW_JOB_RUNNING);
    bool compact = (s->panes == 1);
    bool ready = s->env.available && !running;

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
        cui_row(ui, .width = CUI_FILL, .pad_x = compact ? 12 : 24, .pad_top = 14, .pad_bottom = 12,
                .gap = 10, .align = CUI_ALIGN_CENTER) {
            if (compact && cui_icon_button(ui, CUI_ICON_MENU, .tooltip = "Navigation")) {
                s->sidebar_drawer = true;
            }
            cui_column(ui, .width = CUI_FILL, .gap = 1) {
                cui_heading(ui, "Maintenance", 4);
                cui_text(ui, "Update Homebrew, free disk space, and diagnose installation issues",
                         .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
            }
        }

        cui_separator(ui);

        cui_scroll(ui, .id = "maint-scroll", .pad = compact ? 12 : 24, .gap = 20, .fade_edges = true) {
            cui_column(ui, .width = CUI_FILL, .max_width = 880, .gap = 20) {
                /* Environment summary strip (one flush surface, hairline separators) */
                cui_column(ui, .width = CUI_FILL, .bg = CUI_COLOR_SURFACE,
                           .border = 1, .border_color = CUI_COLOR_BORDER,
                           .radius = 14, .clip = true, .gap = 0) {
                    float avail = cui_viewport_size(ui).x - (compact ? 24.0f : 272.0f);
                    bool two_col = avail < 660.0f;

                    char ver_num[48] = "—";
                    if (s->env.version[0]) {
                        const char *sp = strchr(s->env.version, ' ');
                        copy_str(ver_num, sizeof ver_num, sp ? sp + 1 : s->env.version);
                    }
                    char inst_val[24], inst_sub[64], out_val[24];
                    snprintf(inst_val, sizeof inst_val, "%d", s->inventory.package_count);
                    snprintf(inst_sub, sizeof inst_sub, "%d %s · %d %s",
                             s->inventory.formula_count, s->inventory.formula_count == 1 ? "formula" : "formulae",
                             s->inventory.cask_count, s->inventory.cask_count == 1 ? "cask" : "casks");
                    snprintf(out_val, sizeof out_val, "%d", s->inventory.outdated_count);

                    cui_box(ui, .dir = two_col ? CUI_GRID : CUI_ROW, .columns = 2,
                            .width = CUI_FILL, .gap = 0) {
                        draw_stat_cell(ui, "Homebrew", ver_num,
                                       s->env.prefix[0] ? s->env.prefix : "Not detected",
                                       CUI_COLOR_FOREGROUND);
                        if (!two_col) cui_separator(ui);
                        draw_stat_cell(ui, "Installed", inst_val, inst_sub, CUI_COLOR_FOREGROUND);
                        if (!two_col) cui_separator(ui);
                        draw_stat_cell(ui, "Outdated", out_val,
                                       s->inventory.outdated_count > 0 ? "Updates available" : "All up to date",
                                       s->inventory.outdated_count > 0 ? CUI_COLOR_WARNING : CUI_COLOR_SUCCESS);
                        if (!two_col) cui_separator(ui);
                        draw_stat_cell(ui, "Download cache",
                                       s->env.cache_size[0] ? s->env.cache_size : "—",
                                       s->env.cache_dir[0] ? s->env.cache_dir : "Cache directory",
                                       CUI_COLOR_FOREGROUND);
                    }
                }

                /* Operations list */
                cui_column(ui, .width = CUI_FILL, .bg = CUI_COLOR_SURFACE,
                           .border = 1, .border_color = CUI_COLOR_BORDER,
                           .radius = 14, .clip = true, .gap = 0) {
                    /* 1. Update Homebrew */
                    cui_row(ui, .width = CUI_FILL, .pad_x = 18, .pad_y = 14,
                            .gap = 12, .wrap = compact, .align = CUI_ALIGN_CENTER) {
                        cui_column(ui, .width = CUI_FILL, .min_width = 200, .gap = 2) {
                            cui_text(ui, "Update Homebrew", .font = CUI_FONT_MEDIUM, .size = 14);
                            cui_text(ui, "Fetch the latest package metadata and tap definitions.",
                                     .size = 12.5f, .color = CUI_COLOR_TEXT_SECONDARY);
                        }
                        if (cui_button(ui, "Run update", .icon = CUI_ICON_REFRESH_CW,
                                       .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                       .disabled = !ready)) {
                            brew_ui_trigger_update(s, chrome, ui);
                        }
                    }

                    cui_separator(ui);

                    /* 2. Upgrade all */
                    cui_row(ui, .width = CUI_FILL, .pad_x = 18, .pad_y = 14,
                            .gap = 12, .wrap = compact, .align = CUI_ALIGN_CENTER) {
                        cui_column(ui, .width = CUI_FILL, .min_width = 200, .gap = 2) {
                            cui_text(ui, "Upgrade all packages", .font = CUI_FONT_MEDIUM, .size = 14);
                            cui_text(ui, "Upgrade every outdated formula and cask to its newest version.",
                                     .size = 12.5f, .color = CUI_COLOR_TEXT_SECONDARY);
                        }
                        char up_lbl[32] = "Upgrade all";
                        if (s->inventory.outdated_count > 0) {
                            snprintf(up_lbl, sizeof up_lbl, "Upgrade all (%d)", s->inventory.outdated_count);
                        }
                        if (cui_button(ui, up_lbl, .icon = CUI_ICON_ARROW_UP,
                                       .variant = s->inventory.outdated_count > 0 ? CUI_BUTTON_PRIMARY : CUI_BUTTON_SECONDARY,
                                       .size = CUI_SIZE_SM,
                                       .disabled = !ready || s->inventory.outdated_count == 0)) {
                            brew_ui_trigger_upgrade_all(s, chrome, ui);
                        }
                    }

                    cui_separator(ui);

                    /* 3. Cleanup */
                    cui_row(ui, .width = CUI_FILL, .pad_x = 18, .pad_y = 14,
                            .gap = 12, .wrap = compact, .align = CUI_ALIGN_CENTER) {
                        cui_column(ui, .width = CUI_FILL, .min_width = 200, .gap = 2) {
                            cui_text(ui, "Clean up cache and old versions", .font = CUI_FONT_MEDIUM, .size = 14);
                            cui_text(ui, "Delete stale download archives and old Cellar versions to reclaim disk space.",
                                     .size = 12.5f, .color = CUI_COLOR_TEXT_SECONDARY);
                        }
                        cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                            if (cui_button(ui, "Dry run##cleanup", .variant = CUI_BUTTON_GHOST,
                                           .size = CUI_SIZE_SM, .disabled = !ready)) {
                                brew_ui_trigger_cleanup(s, chrome, ui, true);
                            }
                            if (cui_button(ui, "Clean up", .icon = CUI_ICON_TRASH_2,
                                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                           .disabled = !ready)) {
                                brew_ui_trigger_cleanup(s, chrome, ui, false);
                            }
                        }
                    }

                    cui_separator(ui);

                    /* 4. Autoremove */
                    cui_row(ui, .width = CUI_FILL, .pad_x = 18, .pad_y = 14,
                            .gap = 12, .wrap = compact, .align = CUI_ALIGN_CENTER) {
                        cui_column(ui, .width = CUI_FILL, .min_width = 200, .gap = 2) {
                            cui_text(ui, "Remove unused dependencies", .font = CUI_FONT_MEDIUM, .size = 14);
                            cui_text(ui, "Uninstall dependency formulae that are no longer required by any package.",
                                     .size = 12.5f, .color = CUI_COLOR_TEXT_SECONDARY);
                        }
                        cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                            if (cui_button(ui, "Dry run##autoremove", .variant = CUI_BUTTON_GHOST,
                                           .size = CUI_SIZE_SM, .disabled = !ready)) {
                                brew_ui_trigger_autoremove(s, chrome, ui, true);
                            }
                            if (cui_button(ui, "Autoremove", .icon = CUI_ICON_MINUS,
                                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                           .disabled = !ready)) {
                                brew_ui_trigger_autoremove(s, chrome, ui, false);
                            }
                        }
                    }

                    cui_separator(ui);

                    /* 5. Brew Doctor */
                    cui_row(ui, .width = CUI_FILL, .pad_x = 18, .pad_y = 14,
                            .gap = 12, .wrap = compact, .align = CUI_ALIGN_CENTER) {
                        cui_column(ui, .width = CUI_FILL, .min_width = 200, .gap = 2) {
                            cui_text(ui, "Diagnostics (brew doctor)", .font = CUI_FONT_MEDIUM, .size = 14);
                            cui_text(ui, "Check your Homebrew installation for warnings, broken symlinks, or PATH issues.",
                                     .size = 12.5f, .color = CUI_COLOR_TEXT_SECONDARY);
                        }
                        if (cui_button(ui, "Run doctor", .icon = CUI_ICON_ACTIVITY,
                                       .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                       .disabled = !ready)) {
                            brew_ui_trigger_doctor(s, chrome, ui);
                        }
                    }

                    cui_separator(ui);

                    /* 6. Export Brewfile */
                    cui_row(ui, .width = CUI_FILL, .pad_x = 18, .pad_y = 14,
                            .gap = 12, .wrap = compact, .align = CUI_ALIGN_CENTER) {
                        cui_column(ui, .width = CUI_FILL, .min_width = 200, .gap = 2) {
                            cui_text(ui, "Export Brewfile", .font = CUI_FONT_MEDIUM, .size = 14);
                            cui_text(ui, "Save a snapshot of installed taps, formulae, and casks for backup or another Mac.",
                                     .size = 12.5f, .color = CUI_COLOR_TEXT_SECONDARY);
                        }
                        if (cui_button(ui, "Export…", .icon = CUI_ICON_DOWNLOAD,
                                       .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                       .disabled = !ready)) {
                            brew_ui_trigger_export_brewfile(s, chrome, ui);
                        }
                    }
                }

                /* Doctor report card (shown after running doctor) */
                if (s->has_doctor_report) {
                    cui_card(ui, .pad = 16, .gap = 10) {
                        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                            cui_text(ui, "Latest doctor report", .font = CUI_FONT_MEDIUM, .size = 14);
                            cui_badge(ui, s->doctor_ok ? "Healthy" : "Attention",
                                      .tone = s->doctor_ok ? CUI_TONE_SUCCESS : CUI_TONE_WARNING,
                                      .dot = true, .size = CUI_SIZE_SM);
                            cui_spacer(ui);
                            if (cui_copy_button(ui, "copy-doctor", s->doctor_report)) {
                                app_chrome_notify(chrome, ui, "Doctor output copied.", CUI_TONE_INFO);
                            }
                        }
                        cui_column(ui, .width = CUI_FILL, .bg = CUI_COLOR_SURFACE_MUTED,
                                   .radius = 10, .pad_x = 12, .pad_y = 10) {
                            cui_text(ui, s->doctor_report, .font = CUI_FONT_MONO, .size = 12,
                                     .line_height = 1.45f, .selectable = true);
                        }
                    }
                }
            }
        }
    }
}

/* ---- Console drawer & Status bar --------------------------------------- */

static void draw_console_drawer(cui_ctx *ui, brew_ui_state *s) {
    brew_job_info job;
    brew_manager_get_job(s->mgr, &job);
    bool running = (job.status == BREW_JOB_RUNNING);

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .bg = CUI_COLOR_SURFACE) {
        cui_row(ui, .width = CUI_FILL, .pad_x = 14, .pad_y = 6, .gap = 8,
                .bg = CUI_COLOR_SURFACE_MUTED, .align = CUI_ALIGN_CENTER) {
            cui_icon(ui, CUI_ICON_TERMINAL, 14, CUI_COLOR_TEXT_SECONDARY);
            cui_text(ui, "Console", .font = CUI_FONT_MEDIUM, .size = 12.5f);
            if (job.command_line[0]) {
                cui_text(ui, job.command_line, .font = CUI_FONT_MONO, .size = 12,
                         .color = CUI_COLOR_TEXT_MUTED, .width = CUI_FILL, .nowrap = true);
            } else {
                cui_spacer(ui);
            }
            if (running) {
                cui_spinner(ui, 13);
                cui_badge(ui, "Running", .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                if (cui_button(ui, "Cancel", .variant = CUI_BUTTON_DANGER, .size = CUI_SIZE_SM)) {
                    brew_manager_cancel_job(s->mgr);
                }
            } else if (job.status == BREW_JOB_SUCCEEDED) {
                cui_badge(ui, "Succeeded", .tone = CUI_TONE_SUCCESS, .size = CUI_SIZE_SM);
            } else if (job.status == BREW_JOB_FAILED) {
                cui_badge(ui, "Failed", .tone = CUI_TONE_DANGER, .size = CUI_SIZE_SM);
            } else if (job.status == BREW_JOB_CANCELLED) {
                cui_badge(ui, "Cancelled", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
            }
            if (cui_button(ui, "Clear", .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                cui_terminal_clear(&s->console);
            }
            if (cui_icon_button(ui, CUI_ICON_X, .size = CUI_SIZE_SM,
                                .tooltip = "Hide console", .shortcut = "Cmd J")) {
                s->console_open = false;
            }
        }
        cui_separator(ui);
        cui_terminal_result tr = cui_terminal(ui, "brew-console", &s->console,
                                              .height = -1, .no_input = true, .size = 12.5f);
        if (tr.link) {
            cui_app_open_url(tr.link);
        }
    }
}

static void draw_status_bar(cui_ctx *ui, brew_ui_state *s, app_chrome *chrome) {
    brew_job_info job;
    brew_manager_get_job(s->mgr, &job);
    bool running = (job.status == BREW_JOB_RUNNING);
    bool refreshing = brew_manager_is_refreshing(s->mgr);
    bool compact = (s->panes == 1);

    cui_status_bar(ui, "brew-statusbar") {
        if (s->env.available) {
            char env_label[192];
            if (!compact && s->env.prefix[0]) {
                snprintf(env_label, sizeof env_label, "%s · %s",
                         s->env.version[0] ? s->env.version : "Homebrew", s->env.prefix);
            } else {
                copy_str(env_label, sizeof env_label, s->env.version[0] ? s->env.version : "Homebrew");
            }
            cui_status_bar_text(ui, env_label, .icon = CUI_ICON_PACKAGE);

            if (s->initial_load_done && !compact) {
                if (s->inventory.outdated_count > 0) {
                    char out_txt[48];
                    snprintf(out_txt, sizeof out_txt, "%d outdated", s->inventory.outdated_count);
                    if (cui_status_bar_item(ui, out_txt, .icon = CUI_ICON_ARROW_UP,
                                            .tone = CUI_TONE_WARNING, .tooltip = "View outdated packages")) {
                        brew_ui_set_view(s, BREW_VIEW_OUTDATED);
                    }
                } else {
                    cui_status_bar_text(ui, "Up to date", .icon = CUI_ICON_CHECK, .tone = CUI_TONE_SUCCESS);
                }
            }
        } else if (s->initial_load_done) {
            if (cui_status_bar_item(ui, "Homebrew not found", .icon = CUI_ICON_TRIANGLE_ALERT,
                                    .tone = CUI_TONE_WARNING, .tooltip = "Configure Homebrew path in Settings")) {
                chrome->settings_section = SETTINGS_SECTION_GENERAL;
                chrome->settings_open = true;
            }
        } else {
            cui_status_bar_text(ui, "Loading Homebrew…", .icon = CUI_ICON_PACKAGE);
        }

        cui_status_bar_spacer(ui);

        if (running) {
            cui_status_bar_progress(ui, 0.0f, .indeterminate = true,
                                    .label = compact ? "Running" : job.title, .width = 76);
        } else if (refreshing) {
            cui_status_bar_progress(ui, 0.0f, .indeterminate = true,
                                    .label = "Refreshing", .width = 64);
        }

        cui_tone console_tone = running ? CUI_TONE_INFO :
                                (job.status == BREW_JOB_FAILED ? CUI_TONE_DANGER : CUI_TONE_NEUTRAL);
        if (cui_status_bar_item(ui, "Console", .icon = CUI_ICON_TERMINAL, .tone = console_tone,
                                .tooltip = s->console_open ? "Hide console (Cmd J)" : "Show console (Cmd J)")) {
            s->console_open = !s->console_open;
        }
    }
}

/* ---- Dialogs ----------------------------------------------------------- */

static void draw_dialogs(cui_ctx *ui, brew_ui_state *s, app_chrome *chrome) {
    /* Add Tap dialog */
    cui_dialog(ui, "Add Homebrew tap", &s->add_tap_open,
               .description = "Enter a GitHub repository in user/repo format (for example, oven-sh/bun).",
               .width = 440) {
        bool valid = brew_validate_tap_name(s->add_tap_input);
        const char *err = (s->add_tap_input[0] && !valid) ? "Use user/repo format without spaces." : NULL;
        int flags = cui_input(ui, "add-tap-name", s->add_tap_input, sizeof s->add_tap_input,
                              .label = "Tap repository", .placeholder = "user/repo",
                              .error = err, .autofocus = true, .width = CUI_FILL);
        bool submit = (flags & CUI_SUBMITTED) && valid;
        cui_dialog_footer(ui) {
            if (cui_button(ui, "Cancel")) s->add_tap_open = false;
            if (cui_button(ui, "Add tap", .variant = CUI_BUTTON_PRIMARY, .icon = CUI_ICON_PLUS,
                           .disabled = !valid) || submit) {
                if (brew_manager_tap_action(s->mgr, s->add_tap_input, true)) {
                    maybe_open_console(s, chrome);
                    s->add_tap_open = false;
                } else {
                    notify_busy(chrome, ui);
                }
            }
        }
    }

    /* Confirm Uninstall dialog (opened from context menu) */
    char uninstall_desc[320];
    snprintf(uninstall_desc, sizeof uninstall_desc,
             "Uninstall %s (%s)? Any dependent packages may stop working until reinstalled.",
             s->pending_uninstall_name,
             s->pending_uninstall_kind == BREW_PKG_CASK ? "cask" : "formula");
    cui_dialog(ui, "Uninstall package?", &s->confirm_uninstall_open,
               .description = uninstall_desc, .width = 430) {
        cui_dialog_footer(ui) {
            if (cui_button(ui, "Cancel")) s->confirm_uninstall_open = false;
            if (cui_button(ui, "Uninstall", .variant = CUI_BUTTON_DANGER, .icon = CUI_ICON_TRASH_2)) {
                run_uninstall(s, chrome, ui, s->pending_uninstall_kind, s->pending_uninstall_name);
                s->confirm_uninstall_open = false;
            }
        }
    }
}

/* ---- Main workspace frame ---------------------------------------------- */

static void draw_workspace(cui_ctx *ui, brew_ui_state *s, app_chrome *chrome) {
    bool show_inspector = (s->panes == 3) && is_package_view(s->view);

    cui_row(ui, .width = CUI_FILL, .height = CUI_FILL, .align = CUI_ALIGN_STRETCH) {
        if (s->panes >= 2) {
            draw_sidebar(ui, s, chrome, false);
            cui_separator(ui);
        }

        switch (s->view) {
        case BREW_VIEW_INSTALLED:
        case BREW_VIEW_FORMULAE:
        case BREW_VIEW_CASKS:
        case BREW_VIEW_OUTDATED:
            draw_package_list_view(ui, s, chrome);
            break;
        case BREW_VIEW_DISCOVER:
            draw_discover_view(ui, s, chrome);
            break;
        case BREW_VIEW_SERVICES:
            draw_services_view(ui, s, chrome);
            break;
        case BREW_VIEW_TAPS:
            draw_taps_view(ui, s, chrome);
            break;
        case BREW_VIEW_MAINTENANCE:
            draw_maintenance_view(ui, s, chrome);
            break;
        default:
            draw_package_list_view(ui, s, chrome);
            break;
        }

        if (show_inspector) {
            cui_separator(ui);
            draw_inspector(ui, s, chrome, false);
        }
    }
}

void brew_ui_frame(brew_ui_state *s, app_chrome *chrome, cui_ctx *ui) {
    if (!s || !chrome || !ui) return;
    s->icon_loads_this_frame = 0;

    float vw = cui_viewport_size(ui).x;
    s->panes = vw < 760.0f ? 1 : (vw < 1120.0f ? 2 : 3);
    if (s->panes >= 2) s->sidebar_drawer = false;
    if (s->panes == 3 || !is_package_view(s->view)) s->detail_sheet = false;

    sync_settings_and_poll(s, chrome, ui);

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .bg = CUI_COLOR_BACKGROUND) {
        if (s->console_open) {
            cui_split(ui, "brew-console-split", &s->console_split,
                      .vertical = true, .min_first = 240, .min_second = 140,
                      .width = CUI_FILL, .height = CUI_FILL) {
                draw_workspace(ui, s, chrome);
                cui_split_next(ui);
                draw_console_drawer(ui, s);
            }
        } else {
            draw_workspace(ui, s, chrome);
        }
        draw_status_bar(ui, s, chrome);
    }

    cui_sheet(ui, "Homebrew", &s->sidebar_drawer, .side = CUI_SIDE_LEFT, .size = 264) {
        draw_sidebar(ui, s, chrome, true);
    }

    const char *sheet_title = s->has_selection ? s->selected_name : "Package";
    cui_sheet(ui, sheet_title, &s->detail_sheet, .side = CUI_SIDE_RIGHT,
              .size = s->panes == 1 ? vw : 400.0f) {
        draw_inspector(ui, s, chrome, true);
    }

    draw_dialogs(ui, s, chrome);
}

/* ---- Dynamic Command Palette integration ------------------------------- */

typedef struct {
    brew_ui_state *state;
    app_chrome *chrome;
} palette_ctx;

static palette_ctx g_palette_ctx;

static void pal_go_installed(cui_ctx *ui, void *u) { (void)ui; brew_ui_set_view(((palette_ctx *)u)->state, BREW_VIEW_INSTALLED); }
static void pal_go_formulae(cui_ctx *ui, void *u) { (void)ui; brew_ui_set_view(((palette_ctx *)u)->state, BREW_VIEW_FORMULAE); }
static void pal_go_casks(cui_ctx *ui, void *u) { (void)ui; brew_ui_set_view(((palette_ctx *)u)->state, BREW_VIEW_CASKS); }
static void pal_go_outdated(cui_ctx *ui, void *u) { (void)ui; brew_ui_set_view(((palette_ctx *)u)->state, BREW_VIEW_OUTDATED); }
static void pal_go_discover(cui_ctx *ui, void *u) {
    (void)ui;
    brew_ui_set_view(((palette_ctx *)u)->state, BREW_VIEW_DISCOVER);
    brew_ui_focus_search(((palette_ctx *)u)->state);
}
static void pal_go_services(cui_ctx *ui, void *u) { (void)ui; brew_ui_set_view(((palette_ctx *)u)->state, BREW_VIEW_SERVICES); }
static void pal_go_taps(cui_ctx *ui, void *u) { (void)ui; brew_ui_set_view(((palette_ctx *)u)->state, BREW_VIEW_TAPS); }
static void pal_go_maint(cui_ctx *ui, void *u) { (void)ui; brew_ui_set_view(((palette_ctx *)u)->state, BREW_VIEW_MAINTENANCE); }
static void pal_doctor(cui_ctx *ui, void *u) {
    palette_ctx *c = u;
    brew_ui_trigger_doctor(c->state, c->chrome, ui);
}
static void pal_cleanup(cui_ctx *ui, void *u) {
    palette_ctx *c = u;
    brew_ui_trigger_cleanup(c->state, c->chrome, ui, false);
}
static void pal_autoremove(cui_ctx *ui, void *u) {
    palette_ctx *c = u;
    brew_ui_trigger_autoremove(c->state, c->chrome, ui, false);
}
static void pal_upgrade_selected(cui_ctx *ui, void *u) {
    palette_ctx *c = u;
    const brew_package *p = resolve_selected_package(c->state);
    if (p && p->installed && p->outdated) run_upgrade_pkg(c->state, c->chrome, ui, p->kind, p->name);
}
static void pal_open_homepage(cui_ctx *ui, void *u) {
    (void)ui;
    palette_ctx *c = u;
    const brew_package *p = resolve_selected_package(c->state);
    if (p && p->homepage[0]) cui_app_open_url(p->homepage);
}

void brew_ui_populate_palette(brew_ui_state *state, app_chrome *chrome, app_palette_builder *builder) {
    if (!state || !chrome || !builder) return;
    g_palette_ctx.state = state;
    g_palette_ctx.chrome = chrome;

    static const struct {
        const char *title;
        const char *icon;
        app_action_fn fn;
    } nav_cmds[] = {
        { "Go to Installed", CUI_ICON_LAYERS, pal_go_installed },
        { "Go to Formulae", CUI_ICON_TERMINAL, pal_go_formulae },
        { "Go to Casks", CUI_ICON_BOX, pal_go_casks },
        { "Go to Outdated", CUI_ICON_ARROW_UP, pal_go_outdated },
        { "Go to Discover", CUI_ICON_COMPASS, pal_go_discover },
        { "Go to Services", CUI_ICON_SERVER, pal_go_services },
        { "Go to Taps", CUI_ICON_GIT_BRANCH, pal_go_taps },
        { "Go to Maintenance", CUI_ICON_SHIELD, pal_go_maint },
    };
    for (size_t i = 0; i < sizeof nav_cmds / sizeof nav_cmds[0]; ++i) {
        app_palette_add(builder, &(app_palette_command){
            .title = nav_cmds[i].title,
            .icon = nav_cmds[i].icon,
            .group = "Navigation",
            .on_trigger = nav_cmds[i].fn,
            .user = &g_palette_ctx,
        });
    }

    brew_job_info job;
    brew_manager_get_job(state->mgr, &job);
    bool ready = state->env.available && job.status != BREW_JOB_RUNNING;

    if (ready) {
        app_palette_add(builder, &(app_palette_command){
            .title = "Run Brew Doctor",
            .icon = CUI_ICON_ACTIVITY,
            .group = "Maintenance",
            .on_trigger = pal_doctor,
            .user = &g_palette_ctx,
        });
        app_palette_add(builder, &(app_palette_command){
            .title = "Clean Up Homebrew Cache",
            .icon = CUI_ICON_TRASH_2,
            .group = "Maintenance",
            .on_trigger = pal_cleanup,
            .user = &g_palette_ctx,
        });
        app_palette_add(builder, &(app_palette_command){
            .title = "Remove Unused Dependencies",
            .icon = CUI_ICON_MINUS,
            .group = "Maintenance",
            .on_trigger = pal_autoremove,
            .user = &g_palette_ctx,
        });
    }

    const brew_package *sel = resolve_selected_package(state);
    if (sel) {
        if (ready && sel->installed && sel->outdated) {
            char title[192];
            snprintf(title, sizeof title, "Upgrade %s", sel->name);
            app_palette_add(builder, &(app_palette_command){
                .title = title,
                .icon = CUI_ICON_ARROW_UP,
                .group = "Selected Package",
                .on_trigger = pal_upgrade_selected,
                .user = &g_palette_ctx,
            });
        }
        if (sel->homepage[0]) {
            char title[192];
            snprintf(title, sizeof title, "Open %s Homepage", sel->name);
            app_palette_add(builder, &(app_palette_command){
                .title = title,
                .icon = CUI_ICON_EXTERNAL_LINK,
                .group = "Selected Package",
                .on_trigger = pal_open_homepage,
                .user = &g_palette_ctx,
            });
        }
    }
}
