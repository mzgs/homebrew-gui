#include <cui/cui_app.h>
#include <cui/cui.h>
#include "app_chrome.h"
#include "brew_ui.h"

typedef struct {
    app_chrome chrome;
    brew_ui_state brew;
} app_state;

static void on_refresh(cui_ctx *ui, void *user) {
    app_state *app = user;
    brew_ui_trigger_refresh(&app->brew, &app->chrome, ui);
}

static void on_update_brew(cui_ctx *ui, void *user) {
    app_state *app = user;
    brew_ui_trigger_update(&app->brew, &app->chrome, ui);
}

static void on_upgrade_all(cui_ctx *ui, void *user) {
    app_state *app = user;
    brew_ui_trigger_upgrade_all(&app->brew, &app->chrome, ui);
}

static void on_install_package(cui_ctx *ui, void *user) {
    (void)ui;
    app_state *app = user;
    brew_ui_set_view(&app->brew, BREW_VIEW_DISCOVER);
    brew_ui_focus_search(&app->brew);
}

static void on_export_brewfile(cui_ctx *ui, void *user) {
    app_state *app = user;
    brew_ui_trigger_export_brewfile(&app->brew, &app->chrome, ui);
}

static void on_find(cui_ctx *ui, void *user) {
    (void)ui;
    app_state *app = user;
    if (app->brew.view == BREW_VIEW_TAPS || app->brew.view == BREW_VIEW_MAINTENANCE) {
        brew_ui_set_view(&app->brew, BREW_VIEW_INSTALLED);
    }
    brew_ui_focus_search(&app->brew);
}

static void on_toggle_console(cui_ctx *ui, void *user) {
    (void)ui;
    app_state *app = user;
    brew_ui_toggle_console(&app->brew);
}

static void on_palette_populate(app_palette_builder *builder, void *user) {
    app_state *app = user;
    brew_ui_populate_palette(&app->brew, &app->chrome, builder);
}

static void frame(cui_ctx *ui, void *user) {
    app_state *app = user;
    app_chrome_begin_frame(&app->chrome, ui);
    brew_ui_frame(&app->brew, &app->chrome, ui);
    app_chrome_end_frame(&app->chrome, ui);
}

int main(int argc, char **argv) {
    static app_state app;
    static const app_action_desc actions[] = {
        {
            .id = "refresh",
            .title = "Refresh Inventory",
            .icon = CUI_ICON_REFRESH_CW,
            .group = "Homebrew",
            .menu = APP_MENU_FILE,
            .default_combo = { CUI_MOD_PRIMARY, CUI_KEY_R },
            .on_trigger = on_refresh,
        },
        {
            .id = "update_brew",
            .title = "Update Homebrew",
            .icon = CUI_ICON_DOWNLOAD,
            .group = "Homebrew",
            .menu = APP_MENU_FILE,
            .default_combo = { CUI_MOD_PRIMARY | CUI_MOD_SHIFT, CUI_KEY_U },
            .on_trigger = on_update_brew,
        },
        {
            .id = "upgrade_all",
            .title = "Upgrade All Outdated",
            .icon = CUI_ICON_ARROW_UP,
            .group = "Homebrew",
            .menu = APP_MENU_FILE,
            .default_combo = { CUI_MOD_PRIMARY | CUI_MOD_ALT, CUI_KEY_U },
            .on_trigger = on_upgrade_all,
        },
        {
            .id = "install_package",
            .title = "Install Package…",
            .icon = CUI_ICON_PLUS,
            .group = "Homebrew",
            .menu = APP_MENU_FILE,
            .default_combo = { CUI_MOD_PRIMARY, CUI_KEY_I },
            .on_trigger = on_install_package,
        },
        {
            .id = "export_brewfile",
            .title = "Export Brewfile…",
            .icon = CUI_ICON_SAVE,
            .group = "Homebrew",
            .menu = APP_MENU_FILE,
            .default_combo = { CUI_MOD_PRIMARY | CUI_MOD_SHIFT, CUI_KEY_E },
            .on_trigger = on_export_brewfile,
        },
        {
            .id = "find",
            .title = "Search Packages",
            .icon = CUI_ICON_SEARCH,
            .group = "Navigation",
            .menu = APP_MENU_EDIT,
            .default_combo = { CUI_MOD_PRIMARY, CUI_KEY_F },
            .on_trigger = on_find,
        },
        {
            .id = "toggle_console",
            .title = "Toggle Console",
            .icon = CUI_ICON_TERMINAL,
            .group = "View",
            .menu = APP_MENU_VIEW,
            .default_combo = { CUI_MOD_PRIMARY, CUI_KEY_J },
            .on_trigger = on_toggle_console,
        },
    };

    int exit_code = 0;
    if (!app_chrome_init(&app.chrome, argc, argv, &exit_code))
        return exit_code;
    if (!brew_ui_init(&app.brew)) {
        app_chrome_shutdown(&app.chrome);
        return 1;
    }

    app_chrome_register_actions(&app.chrome, actions,
                                sizeof actions / sizeof actions[0], &app);
    app_chrome_set_palette_provider(&app.chrome, on_palette_populate, &app);

    cui_app_desc desc = app_chrome_app_desc(&app.chrome);
    int status = cui_app_run(&desc, frame, &app);
    brew_ui_shutdown(&app.brew);
    app_chrome_shutdown(&app.chrome);
    return status;
}
