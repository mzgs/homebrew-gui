#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include <cui/cui.h>
#include <cui/cui_render.h>
#include "app_chrome.h"
#include "brew_parse.h"
#include "brew_ui.h"
#include "platform.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#include <process.h>
#define getpid _getpid
#define test_rmdir _rmdir
#else
#include <sys/stat.h>
#include <unistd.h>
#define test_rmdir rmdir
#endif

static int failures = 0;

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        ++failures; \
    } \
} while (0)

typedef struct {
    app_chrome chrome;
    brew_ui_state brew;
} test_app;

static void on_palette(app_palette_builder *builder, void *user) {
    test_app *app = user;
    brew_ui_populate_palette(&app->brew, &app->chrome, builder);
}

static void populate_mock_data(brew_ui_state *s) {
    const char *info_json =
        "{"
        "  \"formulae\": ["
        "    {"
        "      \"name\": \"dav1d\", \"full_name\": \"dav1d\", \"tap\": \"homebrew/core\","
        "      \"desc\": \"AV1 decoder targeted to be small and fast\","
        "      \"license\": \"BSD-2-Clause\", \"homepage\": \"https://code.videolan.org/videolan/dav1d\","
        "      \"versions\": { \"stable\": \"1.5.4\" }, \"revision\": 0,"
        "      \"dependencies\": [\"nasm\"], \"build_dependencies\": [\"meson\"],"
        "      \"installed\": [{ \"version\": \"1.5.3\", \"poured_from_bottle\": true, \"time\": 1784035690, \"installed_on_request\": false }],"
        "      \"outdated\": true, \"pinned\": false"
        "    },"
        "    {"
        "      \"name\": \"mariadb\", \"full_name\": \"mariadb\", \"tap\": \"homebrew/core\","
        "      \"desc\": \"Drop-in replacement for MySQL\","
        "      \"license\": \"GPL-2.0-only\", \"homepage\": \"https://mariadb.org/\","
        "      \"versions\": { \"stable\": \"11.8.2\" }, \"revision\": 0,"
        "      \"dependencies\": [], \"caveats\": \"A \\\"/etc/my.cnf\\\" from another install may interfere with a Homebrew-built server starting up correctly.\","
        "      \"installed\": [{ \"version\": \"11.8.2\", \"poured_from_bottle\": true, \"time\": 1784035698, \"installed_on_request\": true }],"
        "      \"outdated\": false, \"pinned\": true, \"service\": { \"run\": [\"/opt/homebrew/opt/mariadb/bin/mysqld_safe\"] }"
        "    },"
        "    {"
        "      \"name\": \"ripgrep\", \"full_name\": \"ripgrep\", \"tap\": \"homebrew/core\","
        "      \"desc\": \"Search tool like grep and The Silver Searcher\","
        "      \"license\": \"MIT\", \"homepage\": \"https://github.com/BurntSushi/ripgrep\","
        "      \"versions\": { \"stable\": \"14.1.1\" }, \"revision\": 0,"
        "      \"dependencies\": [],"
        "      \"installed\": [{ \"version\": \"14.1.1\", \"poured_from_bottle\": true, \"time\": 1784035700, \"installed_on_request\": true }],"
        "      \"outdated\": false, \"pinned\": false"
        "    }"
        "  ],"
        "  \"casks\": ["
        "    {"
        "      \"token\": \"telegram\", \"full_token\": \"telegram\", \"tap\": \"homebrew/cask\","
        "      \"name\": [\"Telegram for macOS\"], \"desc\": \"Messaging app with a focus on speed and security\","
        "      \"homepage\": \"https://macos.telegram.org/\","
        "      \"version\": \"12.9,282555\", \"installed\": \"12.8,282011\", \"installed_time\": 1784026252,"
        "      \"outdated\": true, \"auto_updates\": true,"
        "      \"artifacts\": [{ \"app\": [\"Telegram.app\"], \"target\": \"/Applications/Telegram.app\" }]"
        "    }"
        "  ]"
        "}";

    const char *svc_json =
        "["
        "  { \"name\": \"mariadb\", \"status\": \"started\", \"user\": \"admin\", \"file\": \"/Users/admin/Library/LaunchAgents/homebrew.mxcl.mariadb.plist\", \"exit_code\": null },"
        "  { \"name\": \"php\", \"status\": \"none\", \"user\": null, \"file\": \"/opt/homebrew/opt/php/homebrew.mxcl.php.plist\", \"exit_code\": null }"
        "]";

    const char *tap_json =
        "["
        "  { \"name\": \"homebrew/core\", \"official\": true, \"trusted\": true, \"installed\": false, \"formula_names\": [\"a\", \"b\", \"c\"], \"cask_tokens\": [] },"
        "  { \"name\": \"homebrew/cask\", \"official\": true, \"trusted\": true, \"installed\": false, \"formula_names\": [], \"cask_tokens\": [\"x\", \"y\"] },"
        "  { \"name\": \"oven-sh/bun\", \"official\": false, \"trusted\": false, \"installed\": true, \"remote\": \"https://github.com/oven-sh/homebrew-bun\", \"formula_names\": [\"bun\"], \"cask_tokens\": [] }"
        "]";

    s->startup_refresh_started = true;
    s->initial_load_done = true;
    s->env.available = true;
    snprintf(s->env.executable, sizeof s->env.executable, "/opt/homebrew/bin/brew");
    snprintf(s->env.version, sizeof s->env.version, "Homebrew 6.0.11");
    snprintf(s->env.prefix, sizeof s->env.prefix, "/opt/homebrew");
    snprintf(s->env.cache_dir, sizeof s->env.cache_dir, "/Users/admin/Library/Caches/Homebrew");
    snprintf(s->env.cache_size, sizeof s->env.cache_size, "96M");

    CHECK(brew_parse_info_json(info_json, strlen(info_json), &s->inventory));
    CHECK(brew_parse_services_json(svc_json, strlen(svc_json), &s->inventory));
    CHECK(brew_parse_taps_json(tap_json, strlen(tap_json), &s->inventory));
    brew_inventory_finalize(&s->inventory);

    cui_terminal_printf(&s->console, "\x1b[1;36m$ brew upgrade dav1d\x1b[0m\n");
    cui_terminal_printf(&s->console, "==> Downloading https://ghcr.io/v2/homebrew/core/dav1d/manifests/1.5.4\n");
    cui_terminal_printf(&s->console, "==> Pouring dav1d--1.5.4.arm64_sequoia.bottle.tar.gz\n");
    cui_terminal_printf(&s->console, "\x1b[32mCompleted successfully.\x1b[0m\n");

    s->has_doctor_report = true;
    s->doctor_ok = true;
    snprintf(s->doctor_report, sizeof s->doctor_report, "Your system is ready to brew.");
}

static void render_frame(cui_ctx *ui, cui_sw_renderer *sw, test_app *app,
                         int w, int h, const char *dump_path) {
    cui_set_viewport(ui, (float)w, (float)h, 1.0f);
    for (int f = 0; f < 3; ++f) {
        cui_begin_frame(ui, 1.0f / 60.0f);
        app_chrome_begin_frame(&app->chrome, ui);
        brew_ui_frame(&app->brew, &app->chrome, ui);
        app_chrome_end_frame(&app->chrome, ui);
        cui_end_frame(ui);
        const cui_draw_data *dd = cui_get_draw_data(ui);
        if (f == 2 && dump_path && dump_path[0]) {
            unsigned char *px = calloc((size_t)w * (size_t)h * 4, 1);
            if (px) {
                cui_sw_render(sw, dd, px, w, h, w * 4, CUI_SW_RGBA);
                CHECK(cui_write_png(dump_path, px, w, h, w * 4));
                free(px);
            }
        }
    }
}

int main(void) {
    const char *dump_dir = getenv("BREW_UI_DUMP_DIR");
    char dir[512], settings_path[640];
    const char *tmp = getenv("TMPDIR");
#ifdef _WIN32
    if (!tmp || !tmp[0]) tmp = getenv("TEMP");
    if (!tmp || !tmp[0]) tmp = ".";
    snprintf(dir, sizeof dir, "%s\\brew_ui_test_%d", tmp, (int)getpid());
    (void)_mkdir(dir);
    snprintf(settings_path, sizeof settings_path, "%s\\settings.json", dir);
#else
    if (!tmp || !tmp[0]) tmp = "/tmp";
    snprintf(dir, sizeof dir, "%s/brew_ui_test_%d", tmp, (int)getpid());
    (void)mkdir(dir, 0700);
    snprintf(settings_path, sizeof settings_path, "%s/settings.json", dir);
#endif
    remove(settings_path);

    test_app app;
    memset(&app, 0, sizeof app);
    char *argv[] = { "ui_tests", "--settings", settings_path };
    int exit_code = 0;
    CHECK(app_chrome_init(&app.chrome, 3, argv, &exit_code));
    CHECK(brew_ui_init(&app.brew));
    app_chrome_set_palette_provider(&app.chrome, on_palette, &app);
    populate_mock_data(&app.brew);

    cui_sw_renderer *sw = cui_sw_create();
    CHECK(sw != NULL);
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(sw) });
    CHECK(ui != NULL);
    cui_set_reduced_motion(ui, true);

    /* Ensure deterministic theme */
    app.chrome.settings.appearance.theme_mode = APP_THEME_LIGHT;
    app.chrome.env_theme_override = false;

    char shot[1024];
    #define DUMP(name) (dump_dir && dump_dir[0] ? (snprintf(shot, sizeof shot, "%s/%s.png", dump_dir, name), shot) : NULL)

    /* 1. Installed + Inspector + Keyboard Down/Up selection */
    brew_ui_set_view(&app.brew, BREW_VIEW_INSTALLED);
    render_frame(ui, sw, &app, 1200, 760, NULL);
    cui_input_key(ui, CUI_KEY_DOWN, true, 0);
    render_frame(ui, sw, &app, 1200, 760, NULL);
    cui_input_key(ui, CUI_KEY_DOWN, false, 0);
    CHECK(app.brew.has_selection);
    CHECK(strcmp(app.brew.selected_name, "dav1d") == 0);

    cui_input_key(ui, CUI_KEY_DOWN, true, 0);
    render_frame(ui, sw, &app, 1200, 760, NULL);
    cui_input_key(ui, CUI_KEY_DOWN, false, 0);
    CHECK(strcmp(app.brew.selected_name, "mariadb") == 0);
    render_frame(ui, sw, &app, 1200, 760, DUMP("01-inspector-service"));

    /* 2. Outdated view */
    brew_ui_set_view(&app.brew, BREW_VIEW_OUTDATED);
    render_frame(ui, sw, &app, 1200, 760, DUMP("02-outdated"));

    /* 3. Discover view (empty quick-explore) */
    brew_ui_set_view(&app.brew, BREW_VIEW_DISCOVER);
    render_frame(ui, sw, &app, 1200, 760, DUMP("03-discover"));

    /* 4. Services view */
    brew_ui_set_view(&app.brew, BREW_VIEW_SERVICES);
    render_frame(ui, sw, &app, 1200, 760, DUMP("04-services"));

    /* 5. Taps view */
    brew_ui_set_view(&app.brew, BREW_VIEW_TAPS);
    render_frame(ui, sw, &app, 1200, 760, DUMP("05-taps"));

    /* 6. Maintenance view */
    brew_ui_set_view(&app.brew, BREW_VIEW_MAINTENANCE);
    render_frame(ui, sw, &app, 1200, 760, DUMP("06-maintenance"));

    /* 7. Console open in Dark theme */
    app.chrome.settings.appearance.theme_mode = APP_THEME_DARK;
    brew_ui_set_view(&app.brew, BREW_VIEW_INSTALLED);
    brew_ui_toggle_console(&app.brew);
    CHECK(app.brew.console_open);
    render_frame(ui, sw, &app, 1200, 760, DUMP("07-console-dark"));
    brew_ui_toggle_console(&app.brew);

    /* 8. Compact responsive layout (540px wide, 1 pane) */
    app.chrome.settings.appearance.theme_mode = APP_THEME_LIGHT;
    render_frame(ui, sw, &app, 540, 740, DUMP("08-compact"));
    CHECK(app.brew.panes == 1);

    /* 9. Medium responsive layout (900px wide, 2 panes) */
    render_frame(ui, sw, &app, 900, 700, NULL);
    CHECK(app.brew.panes == 2);

    /* 10. Settings dialog (General Homebrew section) */
    app.chrome.settings_section = SETTINGS_SECTION_GENERAL;
    app.chrome.settings_open = true;
    render_frame(ui, sw, &app, 1200, 760, DUMP("09-settings"));
    app.chrome.settings_open = false;

    /* 11. Casks view + native app icon loader check on macOS */
    brew_ui_set_view(&app.brew, BREW_VIEW_CASKS);
    render_frame(ui, sw, &app, 1200, 760, DUMP("10-casks"));
#ifdef __APPLE__
    {
        unsigned char px[64 * 64 * 4];
        CHECK(!app_load_file_icon_rgba("/nonexistent/FakeApp.app", 64, px));
        CHECK(!app_load_file_icon_rgba("/bin/sh", 64, px));
        if (access("/System/Applications/Calculator.app", F_OK) == 0) {
            CHECK(app_load_file_icon_rgba("/System/Applications/Calculator.app", 64, px));
            bool any_opaque = false;
            for (size_t i = 3; i < sizeof px; i += 4) {
                if (px[i] > 0) {
                    any_opaque = true;
                    break;
                }
            }
            CHECK(any_opaque);
        }
    }
#endif

    cui_destroy(ui);
    cui_sw_destroy(sw);
    brew_ui_shutdown(&app.brew);
    app_chrome_shutdown(&app.chrome);

    char log_path[640], log_bak[640];
#ifdef _WIN32
    snprintf(log_path, sizeof log_path, "%s\\app.log", dir);
    snprintf(log_bak, sizeof log_bak, "%s\\app.log.1", dir);
#else
    snprintf(log_path, sizeof log_path, "%s/app.log", dir);
    snprintf(log_bak, sizeof log_bak, "%s/app.log.1", dir);
#endif
    remove(settings_path);
    remove(log_path);
    remove(log_bak);
    test_rmdir(dir);

    if (failures > 0) {
        fprintf(stderr, "%d UI test(s) failed.\n", failures);
        return 1;
    }
    puts("All UI tests passed.");
    return 0;
}
