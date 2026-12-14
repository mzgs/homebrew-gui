#include "brew_parse.h"
#include "brew_runner.h"
#include <stdio.h>
#include <string.h>

static int failures = 0;

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        ++failures; \
    } \
} while (0)

static void test_parse_info_and_rdeps(void) {
    const char *json =
        "{"
        "  \"formulae\": ["
        "    {"
        "      \"name\": \"fmt\","
        "      \"full_name\": \"fmt\","
        "      \"tap\": \"homebrew/core\","
        "      \"desc\": \"Open-source formatting library for C++\","
        "      \"license\": \"MIT\","
        "      \"homepage\": \"https://fmt.dev/\","
        "      \"versions\": { \"stable\": \"12.2.0\", \"head\": \"HEAD\" },"
        "      \"revision\": 0,"
        "      \"keg_only\": false,"
        "      \"dependencies\": [],"
        "      \"build_dependencies\": [\"cmake\"],"
        "      \"caveats\": null,"
        "      \"installed\": [{"
        "        \"version\": \"12.2.0\","
        "        \"poured_from_bottle\": true,"
        "        \"time\": 1784035690,"
        "        \"installed_on_request\": false"
        "      }],"
        "      \"pinned\": false,"
        "      \"outdated\": false,"
        "      \"deprecated\": false,"
        "      \"disabled\": false,"
        "      \"service\": null"
        "    },"
        "    {"
        "      \"name\": \"python@3.10\","
        "      \"full_name\": \"python@3.10\","
        "      \"tap\": \"homebrew/core\","
        "      \"desc\": \"Interpreted, interactive, object-oriented programming language\","
        "      \"license\": \"Python-2.0\","
        "      \"homepage\": \"https://www.python.org/\","
        "      \"versions\": { \"stable\": \"3.10.20\" },"
        "      \"revision\": 4,"
        "      \"keg_only\": true,"
        "      \"dependencies\": [\"fmt\"],"
        "      \"build_dependencies\": [],"
        "      \"caveats\": \"Python has been installed.\","
        "      \"installed\": [{"
        "        \"version\": \"3.10.20_3\","
        "        \"poured_from_bottle\": true,"
        "        \"time\": 1784035698,"
        "        \"installed_on_request\": true"
        "      }],"
        "      \"pinned\": false,"
        "      \"outdated\": true,"
        "      \"deprecated\": false,"
        "      \"disabled\": false,"
        "      \"service\": { \"run\": [\"/opt/homebrew/bin/python\"] }"
        "    }"
        "  ],"
        "  \"casks\": ["
        "    {"
        "      \"token\": \"vlc\","
        "      \"full_token\": \"vlc\","
        "      \"tap\": \"homebrew/cask\","
        "      \"name\": [\"VLC media player\"],"
        "      \"desc\": \"Multimedia player\","
        "      \"homepage\": \"https://www.videolan.org/vlc/\","
        "      \"version\": \"3.0.23\","
        "      \"installed\": \"3.0.23\","
        "      \"installed_time\": 1784026252,"
        "      \"pinned\": false,"
        "      \"outdated\": false,"
        "      \"auto_updates\": true,"
        "      \"deprecated\": false,"
        "      \"disabled\": false,"
        "      \"artifacts\": ["
        "        { \"app\": [\"VLC.app\"], \"target\": \"/Applications/VLC.app\" }"
        "      ]"
        "    }"
        "  ]"
        "}";

    brew_inventory inv;
    brew_inventory_init(&inv);
    CHECK(brew_parse_info_json(json, strlen(json), &inv));
    brew_inventory_finalize(&inv);

    CHECK(inv.package_count == 3);
    CHECK(inv.formula_count == 2);
    CHECK(inv.cask_count == 1);
    CHECK(inv.outdated_count == 1);
    CHECK(inv.leaf_count == 1);

    const brew_package *fmt = brew_inventory_find(&inv, BREW_PKG_FORMULA, "fmt");
    CHECK(fmt != NULL);
    CHECK(fmt->installed);
    CHECK(!fmt->installed_on_request);
    CHECK(fmt->required_by.count == 1);
    CHECK(strcmp(fmt->required_by.items[0], "python@3.10") == 0);

    const brew_package *py = brew_inventory_find(&inv, BREW_PKG_FORMULA, "python@3.10");
    CHECK(py != NULL);
    CHECK(py->outdated);
    CHECK(py->keg_only);
    CHECK(py->has_service);
    CHECK(strcmp(py->installed_version, "3.10.20_3") == 0);
    CHECK(strcmp(py->latest_version, "3.10.20_4") == 0);
    CHECK(py->caveats != NULL && strstr(py->caveats, "Python") != NULL);

    const brew_package *vlc = brew_inventory_find(&inv, BREW_PKG_CASK, "vlc");
    CHECK(vlc != NULL);
    CHECK(strcmp(vlc->display_name, "VLC media player") == 0);
    CHECK(strcmp(vlc->artifact_path, "/Applications/VLC.app") == 0);
    CHECK(vlc->auto_updates);

    /* Merge greedy outdated JSON */
    const char *outdated_json =
        "{"
        "  \"formulae\": [],"
        "  \"casks\": ["
        "    { \"name\": \"vlc\", \"installed_versions\": [\"3.0.23\"], \"current_version\": \"3.0.24\", \"pinned\": false }"
        "  ]"
        "}";
    CHECK(brew_parse_outdated_json(outdated_json, strlen(outdated_json), &inv));
    CHECK(inv.outdated_count == 2);
    vlc = brew_inventory_find(&inv, BREW_PKG_CASK, "vlc");
    CHECK(vlc->outdated);
    CHECK(strcmp(vlc->latest_version, "3.0.24") == 0);

    brew_inventory_free(&inv);
}

static void test_parse_single_uninstalled(void) {
    const char *json =
        "{"
        "  \"formulae\": [{"
        "    \"name\": \"ripgrep\","
        "    \"full_name\": \"ripgrep\","
        "    \"tap\": \"homebrew/core\","
        "    \"desc\": \"Search tool like grep and The Silver Searcher\","
        "    \"versions\": { \"stable\": \"14.1.1\" },"
        "    \"revision\": 0,"
        "    \"installed\": [],"
        "    \"dependencies\": [\"pcre2\"]"
        "  }],"
        "  \"casks\": []"
        "}";

    brew_package pkg;
    memset(&pkg, 0, sizeof pkg);
    CHECK(brew_parse_single_info_json(json, strlen(json), BREW_PKG_FORMULA, &pkg));
    CHECK(!pkg.installed);
    CHECK(strcmp(pkg.name, "ripgrep") == 0);
    CHECK(strcmp(pkg.latest_version, "14.1.1") == 0);
    CHECK(pkg.dependencies.count == 1);
    brew_package_free(&pkg);
}

static void test_parse_services_and_taps(void) {
    const char *svc_json =
        "["
        "  { \"name\": \"mariadb\", \"status\": \"started\", \"user\": \"admin\", \"file\": \"/tmp/a.plist\", \"exit_code\": null },"
        "  { \"name\": \"php\", \"status\": \"none\", \"user\": null, \"file\": \"/tmp/b.plist\", \"exit_code\": null },"
        "  { \"name\": \"redis\", \"status\": \"error\", \"user\": \"admin\", \"file\": \"/tmp/c.plist\", \"exit_code\": 1 }"
        "]";

    const char *tap_json =
        "["
        "  { \"name\": \"homebrew/core\", \"official\": true, \"trusted\": true, \"installed\": false, \"formula_names\": [\"a\", \"b\"], \"cask_tokens\": [] },"
        "  { \"name\": \"oven-sh/bun\", \"official\": false, \"trusted\": false, \"installed\": true, \"remote\": \"https://github.com/oven-sh/homebrew-bun\", \"formula_names\": [\"bun\"], \"cask_tokens\": [] }"
        "]";

    brew_inventory inv;
    brew_inventory_init(&inv);
    CHECK(brew_parse_services_json(svc_json, strlen(svc_json), &inv));
    CHECK(brew_parse_taps_json(tap_json, strlen(tap_json), &inv));
    brew_inventory_finalize(&inv);

    CHECK(inv.service_count == 3);
    CHECK(inv.running_service_count == 1);
    /* Running service sorted first */
    CHECK(strcmp(inv.services[0].name, "mariadb") == 0);
    CHECK(inv.services[0].status == BREW_SVC_STARTED);
    CHECK(strcmp(inv.services[1].name, "redis") == 0);
    CHECK(inv.services[1].status == BREW_SVC_ERROR);
    CHECK(inv.services[1].has_exit_code && inv.services[1].exit_code == 1);

    CHECK(inv.tap_count == 2);
    /* Non-official custom taps sorted before official */
    CHECK(strcmp(inv.taps[0].name, "oven-sh/bun") == 0);
    CHECK(inv.taps[0].installed_clone);
    CHECK(inv.taps[0].formula_count == 1);
    CHECK(strcmp(inv.taps[1].name, "homebrew/core") == 0);
    CHECK(inv.taps[1].official);
    CHECK(inv.taps[1].formula_count == 2);

    brew_inventory_free(&inv);
}

static void test_parse_search_and_validation(void) {
    const char *plain = "ripgrep\nripgrep-all\nWarning: ignore me\n";
    brew_search_results res = { 0 };
    CHECK(brew_parse_search_names(plain, strlen(plain), BREW_PKG_FORMULA, &res));
    CHECK(res.count == 2);
    CHECK(strcmp(res.items[0].name, "ripgrep") == 0);
    CHECK(res.items[0].kind == BREW_PKG_FORMULA);
    brew_search_results_free(&res);

    const char *desc =
        "==> Formulae\n"
        "jq: Lightweight and flexible command-line JSON processor\n"
        "==> Casks\n"
        "firefox: (Mozilla Firefox) Web browser\n";
    CHECK(brew_parse_search_desc(desc, strlen(desc), BREW_PKG_FORMULA, &res));
    CHECK(res.count == 2);
    CHECK(res.items[0].kind == BREW_PKG_FORMULA);
    CHECK(strcmp(res.items[0].name, "jq") == 0);
    CHECK(strstr(res.items[0].desc, "JSON processor") != NULL);
    CHECK(res.items[1].kind == BREW_PKG_CASK);
    CHECK(strcmp(res.items[1].name, "firefox") == 0);
    brew_search_results_free(&res);

    char ver[64];
    brew_parse_version_line("  Homebrew 6.0.11\nHomebrew/homebrew-core\n", ver, sizeof ver);
    CHECK(strcmp(ver, "Homebrew 6.0.11") == 0);

    CHECK(brew_validate_package_name("ripgrep"));
    CHECK(brew_validate_package_name("python@3.14"));
    CHECK(brew_validate_package_name("4k-video-downloader+"));
    CHECK(brew_validate_package_name("oven-sh/bun/bun"));
    CHECK(!brew_validate_package_name(""));
    CHECK(!brew_validate_package_name("-rf"));
    CHECK(!brew_validate_package_name("--force"));
    CHECK(!brew_validate_package_name("foo;rm -rf /"));
    CHECK(!brew_validate_package_name("foo bar"));
    CHECK(!brew_validate_package_name("../escape"));

    CHECK(brew_validate_tap_name("homebrew/core"));
    CHECK(brew_validate_tap_name("oven-sh/bun"));
    CHECK(!brew_validate_tap_name("noslash"));
    CHECK(!brew_validate_tap_name("a/b/c"));
    CHECK(!brew_validate_tap_name("-bad/tap"));
}

int main(void) {
    test_parse_info_and_rdeps();
    test_parse_single_uninstalled();
    test_parse_services_and_taps();
    test_parse_search_and_validation();
    if (failures > 0) {
        fprintf(stderr, "%d brew test(s) failed.\n", failures);
        return 1;
    }
    puts("All brew tests passed.");
    return 0;
}
