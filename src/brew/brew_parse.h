#ifndef BREW_PARSE_H
#define BREW_PARSE_H

#include "brew_types.h"
#include <stdbool.h>
#include <stddef.h>

/* Parse `brew info --json=v2 --installed` into inv (appends to inv). */
bool brew_parse_info_json(const char *json, size_t len, brew_inventory *inv);

/* Parse a single package from `brew info --json=v2 <pkg>` into out. */
bool brew_parse_single_info_json(const char *json, size_t len,
                                 brew_pkg_kind preferred_kind, brew_package *out);

/* Merge `brew outdated --json=v2 [--greedy]` into an existing inventory. */
bool brew_parse_outdated_json(const char *json, size_t len, brew_inventory *inv);

/* Parse `brew services list --json` into inv. */
bool brew_parse_services_json(const char *json, size_t len, brew_inventory *inv);

/* Parse `brew tap-info --installed --json` into inv. */
bool brew_parse_taps_json(const char *json, size_t len, brew_inventory *inv);

/* Fallback parser for newline-separated `brew tap` output. */
bool brew_parse_taps_lines(const char *text, size_t len, brew_inventory *inv);

/* Parse plain `brew search --formula` / `--cask` output (one name per line). */
bool brew_parse_search_names(const char *text, size_t len, brew_pkg_kind kind,
                             brew_search_results *out);

/* Parse `brew search --desc` output (`==> Formulae` / `==> Casks` + `name: desc`). */
bool brew_parse_search_desc(const char *text, size_t len, brew_pkg_kind default_kind,
                            brew_search_results *out);

/* Parse first line of `brew --version` into out (e.g. "Homebrew 6.0.11"). */
void brew_parse_version_line(const char *text, char *out, size_t cap);

/* Validate package / tap identifiers before passing them to brew CLI. */
bool brew_validate_package_name(const char *name);
bool brew_validate_tap_name(const char *tap);

#endif
