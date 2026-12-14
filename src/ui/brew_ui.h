#ifndef BREW_UI_H
#define BREW_UI_H

#include <cui/cui.h>
#include "app_chrome.h"
#include "brew_runner.h"

typedef enum {
    BREW_VIEW_INSTALLED = 0,
    BREW_VIEW_FORMULAE,
    BREW_VIEW_CASKS,
    BREW_VIEW_OUTDATED,
    BREW_VIEW_DISCOVER,
    BREW_VIEW_SERVICES,
    BREW_VIEW_TAPS,
    BREW_VIEW_MAINTENANCE,
    BREW_VIEW_COUNT,
} brew_view_id;

typedef enum {
    BREW_FILTER_ALL = 0,
    BREW_FILTER_LEAVES,
    BREW_FILTER_PINNED,
} brew_list_filter;

typedef enum {
    BREW_SORT_NAME = 0,
    BREW_SORT_OUTDATED_FIRST,
    BREW_SORT_RECENT,
} brew_list_sort;

enum {
    BREW_CONSOLE_TEXT_CAP = 512 * 1024,
    BREW_CONSOLE_LINE_CAP = 8192,
};

typedef struct {
    char path[512];
    cui_texture tex;
    bool tried;
} brew_icon_entry;

typedef struct {
    brew_manager *mgr;
    brew_env_info env;
    brew_inventory inventory;
    uint64_t inventory_gen;
    bool initial_load_done;
    bool startup_refresh_started;
    char refresh_error[256];

    /* Navigation & layout */
    brew_view_id view;
    int panes;
    bool sidebar_drawer;
    bool detail_sheet;
    bool console_open;
    float console_split;

    /* Installed package list state */
    char filter_query[128];
    int list_filter; /* brew_list_filter */
    int list_sort;   /* brew_list_sort */
    bool focus_search_pending;

    /* Selection */
    bool has_selection;
    bool selection_from_discover;
    brew_pkg_kind selected_kind;
    char selected_name[192];

    /* Discover state */
    char discover_query[128];
    char last_discover_query[128];
    int discover_scope; /* brew_search_scope */
    bool discover_desc;
    brew_search_results search_results;
    uint64_t search_gen;
    char search_error[256];

    /* Inspected remote package (for Discover items not installed locally) */
    bool has_inspected;
    brew_package inspected_pkg;
    uint64_t inspect_gen;
    char inspect_error[256];

    /* Services filter */
    char service_filter[128];

    /* Dialogs */
    bool add_tap_open;
    char add_tap_input[192];
    bool confirm_uninstall_open;
    brew_pkg_kind pending_uninstall_kind;
    char pending_uninstall_name[192];

    /* Diagnostics / doctor summary */
    bool has_doctor_report;
    bool doctor_ok;
    char doctor_report[2048];

    /* Console terminal buffer */
    cui_terminal_buffer console;
    char *console_text;
    cui_terminal_line *console_lines;

    /* Tracked config sync */
    char synced_exe[512];
    bool synced_auto_update;
    bool synced_greedy_casks;
    bool config_synced;

    /* Cached native app icon textures for installed casks */
    cui_ctx *icon_ui;
    brew_icon_entry *icon_cache;
    int icon_count;
    int icon_cap;
    int icon_loads_this_frame;
} brew_ui_state;

bool brew_ui_init(brew_ui_state *state);
void brew_ui_shutdown(brew_ui_state *state);

/* Main per-frame draw & background polling. */
void brew_ui_frame(brew_ui_state *state, app_chrome *chrome, cui_ctx *ui);

/* Actions callable from menus, shortcuts, and Command Palette. */
void brew_ui_set_view(brew_ui_state *state, brew_view_id view);
void brew_ui_focus_search(brew_ui_state *state);
void brew_ui_toggle_console(brew_ui_state *state);
void brew_ui_trigger_refresh(brew_ui_state *state, app_chrome *chrome, cui_ctx *ui);
void brew_ui_trigger_update(brew_ui_state *state, app_chrome *chrome, cui_ctx *ui);
void brew_ui_trigger_upgrade_all(brew_ui_state *state, app_chrome *chrome, cui_ctx *ui);
void brew_ui_trigger_export_brewfile(brew_ui_state *state, app_chrome *chrome, cui_ctx *ui);
void brew_ui_trigger_doctor(brew_ui_state *state, app_chrome *chrome, cui_ctx *ui);
void brew_ui_trigger_cleanup(brew_ui_state *state, app_chrome *chrome, cui_ctx *ui, bool dry_run);
void brew_ui_trigger_autoremove(brew_ui_state *state, app_chrome *chrome, cui_ctx *ui, bool dry_run);

/* Populate dynamic Command Palette entries for navigation & current selection. */
void brew_ui_populate_palette(brew_ui_state *state, app_chrome *chrome, app_palette_builder *builder);

#endif
