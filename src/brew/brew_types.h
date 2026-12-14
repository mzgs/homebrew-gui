#ifndef BREW_TYPES_H
#define BREW_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    BREW_PKG_FORMULA = 0,
    BREW_PKG_CASK,
} brew_pkg_kind;

typedef struct {
    char **items;
    int count;
    int cap;
} brew_str_list;

typedef struct {
    brew_pkg_kind kind;
    char name[128];
    char full_name[192];
    char display_name[192];
    char tap[128];
    char desc[384];
    char homepage[384];
    char license[128];
    char installed_version[96];
    char latest_version[96];
    char artifact_path[512];
    char *caveats;
    int64_t installed_time;
    bool installed;
    bool outdated;
    bool pinned;
    bool deprecated;
    bool disabled;
    bool keg_only;
    bool installed_on_request;
    bool built_as_bottle;
    bool auto_updates;
    bool has_service;
    brew_str_list dependencies;
    brew_str_list build_dependencies;
    brew_str_list required_by;
} brew_package;

typedef enum {
    BREW_SVC_NONE = 0,
    BREW_SVC_STARTED,
    BREW_SVC_STOPPED,
    BREW_SVC_ERROR,
    BREW_SVC_SCHEDULED,
    BREW_SVC_UNKNOWN,
} brew_service_status;

typedef struct {
    char name[128];
    char status_text[48];
    brew_service_status status;
    char user[96];
    char file[512];
    bool has_exit_code;
    int exit_code;
} brew_service;

typedef struct {
    char name[192];
    char remote[384];
    char path[512];
    bool official;
    bool trusted;
    bool installed_clone;
    int formula_count;
    int cask_count;
} brew_tap;

typedef struct {
    brew_pkg_kind kind;
    char name[192];
    char desc[384];
    bool installed;
} brew_search_item;

typedef struct {
    brew_search_item *items;
    int count;
    int cap;
} brew_search_results;

typedef struct {
    bool available;
    char executable[512];
    char version[96];
    char prefix[512];
    char cache_dir[512];
    char cache_size[48];
} brew_env_info;

typedef struct {
    brew_package *packages;
    int package_count;
    int package_cap;
    int formula_count;
    int cask_count;
    int outdated_count;
    int leaf_count;

    brew_service *services;
    int service_count;
    int service_cap;
    int running_service_count;

    brew_tap *taps;
    int tap_count;
    int tap_cap;
} brew_inventory;

void brew_str_list_free(brew_str_list *list);
bool brew_str_list_push(brew_str_list *list, const char *str);
bool brew_str_list_contains(const brew_str_list *list, const char *str);

void brew_package_free(brew_package *pkg);
bool brew_package_copy(brew_package *dst, const brew_package *src);

void brew_inventory_init(brew_inventory *inv);
void brew_inventory_free(brew_inventory *inv);
void brew_inventory_finalize(brew_inventory *inv);
const brew_package *brew_inventory_find(const brew_inventory *inv,
                                        brew_pkg_kind kind, const char *name);
const brew_service *brew_inventory_find_service(const brew_inventory *inv, const char *name);

void brew_search_results_free(brew_search_results *res);
bool brew_search_results_push(brew_search_results *res, const brew_search_item *item);

#endif
