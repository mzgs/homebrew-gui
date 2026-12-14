#include "brew_parse.h"
#include <yyjson.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static char *dup_str(const char *src) {
    if (!src || !src[0]) return NULL;
    size_t len = strlen(src);
    char *copy = malloc(len + 1);
    if (!copy) return NULL;
    memcpy(copy, src, len + 1);
    return copy;
}

static int cmp_str_ci(const char *a, const char *b) {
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

static const char *json_str_or_empty(yyjson_val *val) {
    if (!val || !yyjson_is_str(val)) return "";
    const char *s = yyjson_get_str(val);
    return s ? s : "";
}

static bool json_bool_or_false(yyjson_val *val) {
    return val && yyjson_is_bool(val) && yyjson_get_bool(val);
}

static int64_t json_i64_or_zero(yyjson_val *val) {
    if (!val) return 0;
    if (yyjson_is_sint(val)) return yyjson_get_sint(val);
    if (yyjson_is_uint(val)) return (int64_t)yyjson_get_uint(val);
    return 0;
}

/* ---- brew_str_list ----------------------------------------------------- */

void brew_str_list_free(brew_str_list *list) {
    if (!list) return;
    for (int i = 0; i < list->count; ++i) free(list->items[i]);
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
}

bool brew_str_list_contains(const brew_str_list *list, const char *str) {
    if (!list || !str) return false;
    for (int i = 0; i < list->count; ++i) {
        if (strcmp(list->items[i], str) == 0) return true;
    }
    return false;
}

bool brew_str_list_push(brew_str_list *list, const char *str) {
    if (!list || !str || !str[0]) return false;
    if (brew_str_list_contains(list, str)) return true;
    if (list->count >= list->cap) {
        int next_cap = list->cap > 0 ? list->cap * 2 : 8;
        char **next = realloc(list->items, (size_t)next_cap * sizeof(char *));
        if (!next) return false;
        list->items = next;
        list->cap = next_cap;
    }
    char *copy = dup_str(str);
    if (!copy) return false;
    list->items[list->count++] = copy;
    return true;
}

static bool brew_str_list_copy(brew_str_list *dst, const brew_str_list *src) {
    memset(dst, 0, sizeof *dst);
    for (int i = 0; i < src->count; ++i) {
        if (!brew_str_list_push(dst, src->items[i])) {
            brew_str_list_free(dst);
            return false;
        }
    }
    return true;
}

/* ---- brew_package ------------------------------------------------------ */

void brew_package_free(brew_package *pkg) {
    if (!pkg) return;
    free(pkg->caveats);
    pkg->caveats = NULL;
    brew_str_list_free(&pkg->dependencies);
    brew_str_list_free(&pkg->build_dependencies);
    brew_str_list_free(&pkg->required_by);
}

bool brew_package_copy(brew_package *dst, const brew_package *src) {
    if (!dst || !src) return false;
    *dst = *src;
    dst->caveats = src->caveats ? dup_str(src->caveats) : NULL;
    if (src->caveats && !dst->caveats) {
        memset(&dst->dependencies, 0, sizeof dst->dependencies);
        memset(&dst->build_dependencies, 0, sizeof dst->build_dependencies);
        memset(&dst->required_by, 0, sizeof dst->required_by);
        return false;
    }
    if (!brew_str_list_copy(&dst->dependencies, &src->dependencies) ||
        !brew_str_list_copy(&dst->build_dependencies, &src->build_dependencies) ||
        !brew_str_list_copy(&dst->required_by, &src->required_by)) {
        brew_package_free(dst);
        return false;
    }
    return true;
}

/* ---- brew_inventory ---------------------------------------------------- */

void brew_inventory_init(brew_inventory *inv) {
    if (inv) memset(inv, 0, sizeof *inv);
}

void brew_inventory_free(brew_inventory *inv) {
    if (!inv) return;
    for (int i = 0; i < inv->package_count; ++i) {
        brew_package_free(&inv->packages[i]);
    }
    free(inv->packages);
    free(inv->services);
    free(inv->taps);
    memset(inv, 0, sizeof *inv);
}

static brew_package *inventory_push_package(brew_inventory *inv) {
    if (inv->package_count >= inv->package_cap) {
        int next_cap = inv->package_cap > 0 ? inv->package_cap * 2 : 64;
        brew_package *next = realloc(inv->packages, (size_t)next_cap * sizeof(brew_package));
        if (!next) return NULL;
        inv->packages = next;
        inv->package_cap = next_cap;
    }
    brew_package *slot = &inv->packages[inv->package_count++];
    memset(slot, 0, sizeof *slot);
    return slot;
}

static brew_service *inventory_push_service(brew_inventory *inv) {
    if (inv->service_count >= inv->service_cap) {
        int next_cap = inv->service_cap > 0 ? inv->service_cap * 2 : 16;
        brew_service *next = realloc(inv->services, (size_t)next_cap * sizeof(brew_service));
        if (!next) return NULL;
        inv->services = next;
        inv->service_cap = next_cap;
    }
    brew_service *slot = &inv->services[inv->service_count++];
    memset(slot, 0, sizeof *slot);
    return slot;
}

static brew_tap *inventory_push_tap(brew_inventory *inv) {
    if (inv->tap_count >= inv->tap_cap) {
        int next_cap = inv->tap_cap > 0 ? inv->tap_cap * 2 : 8;
        brew_tap *next = realloc(inv->taps, (size_t)next_cap * sizeof(brew_tap));
        if (!next) return NULL;
        inv->taps = next;
        inv->tap_cap = next_cap;
    }
    brew_tap *slot = &inv->taps[inv->tap_count++];
    memset(slot, 0, sizeof *slot);
    return slot;
}

static int cmp_packages(const void *pa, const void *pb) {
    const brew_package *a = pa;
    const brew_package *b = pb;
    int c = cmp_str_ci(a->name, b->name);
    if (c != 0) return c;
    return (int)a->kind - (int)b->kind;
}

static int cmp_services(const void *pa, const void *pb) {
    const brew_service *a = pa;
    const brew_service *b = pb;
    /* Running services first, then errors, then alphabetically. */
    int rank_a = a->status == BREW_SVC_STARTED ? 0 : (a->status == BREW_SVC_ERROR ? 1 : 2);
    int rank_b = b->status == BREW_SVC_STARTED ? 0 : (b->status == BREW_SVC_ERROR ? 1 : 2);
    if (rank_a != rank_b) return rank_a - rank_b;
    return cmp_str_ci(a->name, b->name);
}

static int cmp_taps(const void *pa, const void *pb) {
    const brew_tap *a = pa;
    const brew_tap *b = pb;
    if (a->official != b->official) return a->official ? 1 : -1;
    return cmp_str_ci(a->name, b->name);
}

static const char *short_dep_name(const char *dep) {
    if (!dep) return "";
    const char *slash = strrchr(dep, '/');
    return slash ? slash + 1 : dep;
}

static void recompute_counts_and_rdeps(brew_inventory *inv) {
    inv->formula_count = 0;
    inv->cask_count = 0;
    inv->outdated_count = 0;
    inv->leaf_count = 0;
    inv->running_service_count = 0;

    for (int i = 0; i < inv->package_count; ++i) {
        brew_package *p = &inv->packages[i];
        brew_str_list_free(&p->required_by);
        if (p->kind == BREW_PKG_FORMULA) inv->formula_count++;
        else inv->cask_count++;
        if (p->outdated) inv->outdated_count++;
    }

    /* Build reverse dependencies among installed formulae. */
    for (int i = 0; i < inv->package_count; ++i) {
        const brew_package *src = &inv->packages[i];
        if (!src->installed) continue;
        for (int d = 0; d < src->dependencies.count; ++d) {
            const char *dep = src->dependencies.items[d];
            const char *dep_short = short_dep_name(dep);
            for (int j = 0; j < inv->package_count; ++j) {
                brew_package *target = &inv->packages[j];
                if (target->kind != BREW_PKG_FORMULA || !target->installed) continue;
                if (strcmp(target->name, dep) == 0 ||
                    strcmp(target->full_name, dep) == 0 ||
                    strcmp(target->name, dep_short) == 0) {
                    brew_str_list_push(&target->required_by, src->name);
                    break;
                }
            }
        }
    }

    for (int i = 0; i < inv->package_count; ++i) {
        const brew_package *p = &inv->packages[i];
        if (p->kind == BREW_PKG_FORMULA && p->installed &&
            (p->installed_on_request || p->required_by.count == 0)) {
            inv->leaf_count++;
        }
    }

    for (int i = 0; i < inv->service_count; ++i) {
        if (inv->services[i].status == BREW_SVC_STARTED) {
            inv->running_service_count++;
        }
    }
}

void brew_inventory_finalize(brew_inventory *inv) {
    if (!inv) return;
    if (inv->package_count > 1) {
        qsort(inv->packages, (size_t)inv->package_count, sizeof(brew_package), cmp_packages);
    }
    if (inv->service_count > 1) {
        qsort(inv->services, (size_t)inv->service_count, sizeof(brew_service), cmp_services);
    }
    if (inv->tap_count > 1) {
        qsort(inv->taps, (size_t)inv->tap_count, sizeof(brew_tap), cmp_taps);
    }
    recompute_counts_and_rdeps(inv);
}

const brew_package *brew_inventory_find(const brew_inventory *inv,
                                        brew_pkg_kind kind, const char *name) {
    if (!inv || !name || !name[0]) return NULL;
    for (int i = 0; i < inv->package_count; ++i) {
        const brew_package *p = &inv->packages[i];
        if (p->kind != kind) continue;
        if (strcmp(p->name, name) == 0 || strcmp(p->full_name, name) == 0) return p;
    }
    return NULL;
}

const brew_service *brew_inventory_find_service(const brew_inventory *inv, const char *name) {
    if (!inv || !name || !name[0]) return NULL;
    for (int i = 0; i < inv->service_count; ++i) {
        if (strcmp(inv->services[i].name, name) == 0) return &inv->services[i];
    }
    return NULL;
}

/* ---- brew_search_results ----------------------------------------------- */

void brew_search_results_free(brew_search_results *res) {
    if (!res) return;
    free(res->items);
    res->items = NULL;
    res->count = 0;
    res->cap = 0;
}

bool brew_search_results_push(brew_search_results *res, const brew_search_item *item) {
    if (!res || !item || !item->name[0]) return false;
    for (int i = 0; i < res->count; ++i) {
        if (res->items[i].kind == item->kind && strcmp(res->items[i].name, item->name) == 0) {
            if (!res->items[i].desc[0] && item->desc[0]) {
                copy_str(res->items[i].desc, sizeof res->items[i].desc, item->desc);
            }
            return true;
        }
    }
    if (res->count >= res->cap) {
        int next_cap = res->cap > 0 ? res->cap * 2 : 32;
        brew_search_item *next = realloc(res->items, (size_t)next_cap * sizeof(brew_search_item));
        if (!next) return false;
        res->items = next;
        res->cap = next_cap;
    }
    res->items[res->count++] = *item;
    return true;
}

/* ---- JSON parsers ------------------------------------------------------ */

static void parse_str_array(yyjson_val *arr, brew_str_list *out) {
    if (!arr || !yyjson_is_arr(arr)) return;
    size_t idx = 0, max = 0;
    yyjson_val *v = NULL;
    yyjson_arr_foreach(arr, idx, max, v) {
        if (yyjson_is_str(v)) {
            const char *s = yyjson_get_str(v);
            if (s && s[0]) brew_str_list_push(out, s);
        }
    }
}

static bool parse_formula_obj(yyjson_val *obj, brew_package *pkg) {
    if (!obj || !yyjson_is_obj(obj) || !pkg) return false;
    memset(pkg, 0, sizeof *pkg);
    pkg->kind = BREW_PKG_FORMULA;

    const char *name = json_str_or_empty(yyjson_obj_get(obj, "name"));
    const char *full_name = json_str_or_empty(yyjson_obj_get(obj, "full_name"));
    if (!name[0]) name = full_name;
    if (!name[0]) return false;

    copy_str(pkg->name, sizeof pkg->name, name);
    copy_str(pkg->full_name, sizeof pkg->full_name, full_name[0] ? full_name : name);
    copy_str(pkg->display_name, sizeof pkg->display_name, name);
    copy_str(pkg->tap, sizeof pkg->tap, json_str_or_empty(yyjson_obj_get(obj, "tap")));
    copy_str(pkg->desc, sizeof pkg->desc, json_str_or_empty(yyjson_obj_get(obj, "desc")));
    copy_str(pkg->homepage, sizeof pkg->homepage, json_str_or_empty(yyjson_obj_get(obj, "homepage")));
    copy_str(pkg->license, sizeof pkg->license, json_str_or_empty(yyjson_obj_get(obj, "license")));

    /* Latest version = stable + optional _revision */
    yyjson_val *versions = yyjson_obj_get(obj, "versions");
    const char *stable = "";
    const char *head = "";
    if (yyjson_is_obj(versions)) {
        stable = json_str_or_empty(yyjson_obj_get(versions, "stable"));
        head = json_str_or_empty(yyjson_obj_get(versions, "head"));
    }
    int64_t revision = json_i64_or_zero(yyjson_obj_get(obj, "revision"));
    if (stable[0]) {
        if (revision > 0) {
            snprintf(pkg->latest_version, sizeof pkg->latest_version, "%s_%lld",
                     stable, (long long)revision);
        } else {
            copy_str(pkg->latest_version, sizeof pkg->latest_version, stable);
        }
    } else if (head[0]) {
        copy_str(pkg->latest_version, sizeof pkg->latest_version, head);
    }

    /* Installed entries array */
    yyjson_val *installed = yyjson_obj_get(obj, "installed");
    if (yyjson_is_arr(installed) && yyjson_arr_size(installed) > 0) {
        yyjson_val *entry = yyjson_arr_get_last(installed);
        if (yyjson_is_obj(entry)) {
            pkg->installed = true;
            copy_str(pkg->installed_version, sizeof pkg->installed_version,
                     json_str_or_empty(yyjson_obj_get(entry, "version")));
            pkg->installed_on_request = json_bool_or_false(yyjson_obj_get(entry, "installed_on_request"));
            pkg->built_as_bottle = json_bool_or_false(yyjson_obj_get(entry, "poured_from_bottle")) ||
                                   json_bool_or_false(yyjson_obj_get(entry, "built_as_bottle"));
            pkg->installed_time = json_i64_or_zero(yyjson_obj_get(entry, "time"));
        }
    }
    if (!pkg->latest_version[0] && pkg->installed_version[0]) {
        copy_str(pkg->latest_version, sizeof pkg->latest_version, pkg->installed_version);
    }

    pkg->outdated = json_bool_or_false(yyjson_obj_get(obj, "outdated"));
    pkg->pinned = json_bool_or_false(yyjson_obj_get(obj, "pinned"));
    pkg->deprecated = json_bool_or_false(yyjson_obj_get(obj, "deprecated"));
    pkg->disabled = json_bool_or_false(yyjson_obj_get(obj, "disabled"));
    pkg->keg_only = json_bool_or_false(yyjson_obj_get(obj, "keg_only"));
    pkg->has_service = yyjson_is_obj(yyjson_obj_get(obj, "service"));

    const char *caveats = json_str_or_empty(yyjson_obj_get(obj, "caveats"));
    if (caveats[0]) pkg->caveats = dup_str(caveats);

    parse_str_array(yyjson_obj_get(obj, "dependencies"), &pkg->dependencies);
    parse_str_array(yyjson_obj_get(obj, "build_dependencies"), &pkg->build_dependencies);
    return true;
}

static bool parse_cask_obj(yyjson_val *obj, brew_package *pkg) {
    if (!obj || !yyjson_is_obj(obj) || !pkg) return false;
    memset(pkg, 0, sizeof *pkg);
    pkg->kind = BREW_PKG_CASK;

    const char *token = json_str_or_empty(yyjson_obj_get(obj, "token"));
    const char *full_token = json_str_or_empty(yyjson_obj_get(obj, "full_token"));
    if (!token[0]) token = full_token;
    if (!token[0]) return false;

    copy_str(pkg->name, sizeof pkg->name, token);
    copy_str(pkg->full_name, sizeof pkg->full_name, full_token[0] ? full_token : token);

    const char *display = token;
    yyjson_val *names = yyjson_obj_get(obj, "name");
    if (yyjson_is_arr(names) && yyjson_arr_size(names) > 0) {
        const char *first = json_str_or_empty(yyjson_arr_get_first(names));
        if (first[0]) display = first;
    }
    copy_str(pkg->display_name, sizeof pkg->display_name, display);
    copy_str(pkg->tap, sizeof pkg->tap, json_str_or_empty(yyjson_obj_get(obj, "tap")));
    copy_str(pkg->desc, sizeof pkg->desc, json_str_or_empty(yyjson_obj_get(obj, "desc")));
    copy_str(pkg->homepage, sizeof pkg->homepage, json_str_or_empty(yyjson_obj_get(obj, "homepage")));
    copy_str(pkg->latest_version, sizeof pkg->latest_version,
             json_str_or_empty(yyjson_obj_get(obj, "version")));

    const char *installed_ver = json_str_or_empty(yyjson_obj_get(obj, "installed"));
    if (installed_ver[0]) {
        pkg->installed = true;
        copy_str(pkg->installed_version, sizeof pkg->installed_version, installed_ver);
    }
    pkg->installed_time = json_i64_or_zero(yyjson_obj_get(obj, "installed_time"));
    pkg->outdated = json_bool_or_false(yyjson_obj_get(obj, "outdated"));
    pkg->pinned = json_bool_or_false(yyjson_obj_get(obj, "pinned"));
    pkg->auto_updates = json_bool_or_false(yyjson_obj_get(obj, "auto_updates"));
    pkg->deprecated = json_bool_or_false(yyjson_obj_get(obj, "deprecated"));
    pkg->disabled = json_bool_or_false(yyjson_obj_get(obj, "disabled"));
    pkg->installed_on_request = pkg->installed;

    const char *caveats = json_str_or_empty(yyjson_obj_get(obj, "caveats"));
    if (caveats[0]) pkg->caveats = dup_str(caveats);

    /* Extract primary app/binary target path from artifacts if available. */
    yyjson_val *artifacts = yyjson_obj_get(obj, "artifacts");
    if (yyjson_is_arr(artifacts)) {
        size_t idx = 0, max = 0;
        yyjson_val *art = NULL;
        yyjson_arr_foreach(artifacts, idx, max, art) {
            if (!yyjson_is_obj(art)) continue;
            yyjson_val *app_arr = yyjson_obj_get(art, "app");
            const char *target = json_str_or_empty(yyjson_obj_get(art, "target"));
            if (yyjson_is_arr(app_arr) && yyjson_arr_size(app_arr) > 0) {
                if (target[0]) {
                    copy_str(pkg->artifact_path, sizeof pkg->artifact_path, target);
                } else {
                    const char *app_name = json_str_or_empty(yyjson_arr_get_first(app_arr));
                    if (yyjson_arr_size(app_arr) > 1) {
                        yyjson_val *opts = yyjson_arr_get(app_arr, 1);
                        if (yyjson_is_obj(opts)) {
                            const char *renamed = json_str_or_empty(yyjson_obj_get(opts, "target"));
                            if (renamed[0]) app_name = renamed;
                        }
                    }
                    if (app_name[0]) {
                        if (app_name[0] == '/') {
                            copy_str(pkg->artifact_path, sizeof pkg->artifact_path, app_name);
                        } else {
                            snprintf(pkg->artifact_path, sizeof pkg->artifact_path, "/Applications/%s", app_name);
                        }
                    }
                }
                break;
            }
            if (!pkg->artifact_path[0] && target[0] && yyjson_obj_get(art, "prefpane")) {
                copy_str(pkg->artifact_path, sizeof pkg->artifact_path, target);
            }
            if (!pkg->artifact_path[0] && target[0] && yyjson_obj_get(art, "binary")) {
                copy_str(pkg->artifact_path, sizeof pkg->artifact_path, target);
            }
        }
    }

    yyjson_val *depends_on = yyjson_obj_get(obj, "depends_on");
    if (yyjson_is_obj(depends_on)) {
        parse_str_array(yyjson_obj_get(depends_on, "formula"), &pkg->dependencies);
        parse_str_array(yyjson_obj_get(depends_on, "cask"), &pkg->dependencies);
    }
    return true;
}

bool brew_parse_info_json(const char *json, size_t len, brew_inventory *inv) {
    if (!json || len == 0 || !inv) return false;
    yyjson_doc *doc = yyjson_read(json, len, 0);
    if (!doc) return false;
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (!yyjson_is_obj(root)) {
        yyjson_doc_free(doc);
        return false;
    }

    yyjson_val *formulae = yyjson_obj_get(root, "formulae");
    if (yyjson_is_arr(formulae)) {
        size_t idx = 0, max = 0;
        yyjson_val *item = NULL;
        yyjson_arr_foreach(formulae, idx, max, item) {
            brew_package tmp;
            if (parse_formula_obj(item, &tmp)) {
                brew_package *slot = inventory_push_package(inv);
                if (slot) *slot = tmp;
                else brew_package_free(&tmp);
            }
        }
    }

    yyjson_val *casks = yyjson_obj_get(root, "casks");
    if (yyjson_is_arr(casks)) {
        size_t idx = 0, max = 0;
        yyjson_val *item = NULL;
        yyjson_arr_foreach(casks, idx, max, item) {
            brew_package tmp;
            if (parse_cask_obj(item, &tmp)) {
                brew_package *slot = inventory_push_package(inv);
                if (slot) *slot = tmp;
                else brew_package_free(&tmp);
            }
        }
    }

    yyjson_doc_free(doc);
    return true;
}

bool brew_parse_single_info_json(const char *json, size_t len,
                                 brew_pkg_kind preferred_kind, brew_package *out) {
    if (!json || len == 0 || !out) return false;
    yyjson_doc *doc = yyjson_read(json, len, 0);
    if (!doc) return false;
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (!yyjson_is_obj(root)) {
        yyjson_doc_free(doc);
        return false;
    }

    yyjson_val *formulae = yyjson_obj_get(root, "formulae");
    yyjson_val *casks = yyjson_obj_get(root, "casks");
    bool ok = false;

    if (preferred_kind == BREW_PKG_CASK && yyjson_is_arr(casks) && yyjson_arr_size(casks) > 0) {
        ok = parse_cask_obj(yyjson_arr_get_first(casks), out);
    } else if (preferred_kind == BREW_PKG_FORMULA && yyjson_is_arr(formulae) && yyjson_arr_size(formulae) > 0) {
        ok = parse_formula_obj(yyjson_arr_get_first(formulae), out);
    }

    if (!ok) {
        if (yyjson_is_arr(formulae) && yyjson_arr_size(formulae) > 0) {
            ok = parse_formula_obj(yyjson_arr_get_first(formulae), out);
        } else if (yyjson_is_arr(casks) && yyjson_arr_size(casks) > 0) {
            ok = parse_cask_obj(yyjson_arr_get_first(casks), out);
        }
    }

    yyjson_doc_free(doc);
    return ok;
}

static void merge_outdated_array(yyjson_val *arr, brew_pkg_kind kind, brew_inventory *inv) {
    if (!arr || !yyjson_is_arr(arr)) return;
    size_t idx = 0, max = 0;
    yyjson_val *entry = NULL;
    yyjson_arr_foreach(arr, idx, max, entry) {
        if (!yyjson_is_obj(entry)) continue;
        const char *name = json_str_or_empty(yyjson_obj_get(entry, "name"));
        const char *current = json_str_or_empty(yyjson_obj_get(entry, "current_version"));
        bool pinned = json_bool_or_false(yyjson_obj_get(entry, "pinned"));
        if (!name[0]) continue;

        const char *inst_ver = "";
        yyjson_val *inst_arr = yyjson_obj_get(entry, "installed_versions");
        if (yyjson_is_arr(inst_arr) && yyjson_arr_size(inst_arr) > 0) {
            inst_ver = json_str_or_empty(yyjson_arr_get_last(inst_arr));
        }

        for (int i = 0; i < inv->package_count; ++i) {
            brew_package *p = &inv->packages[i];
            if (p->kind != kind) continue;
            if (strcmp(p->name, name) == 0 || strcmp(p->full_name, name) == 0) {
                p->outdated = true;
                if (current[0]) copy_str(p->latest_version, sizeof p->latest_version, current);
                if (!p->installed_version[0] && inst_ver[0]) {
                    copy_str(p->installed_version, sizeof p->installed_version, inst_ver);
                }
                if (pinned) p->pinned = true;
                break;
            }
        }
    }
}

bool brew_parse_outdated_json(const char *json, size_t len, brew_inventory *inv) {
    if (!json || len == 0 || !inv) return false;
    yyjson_doc *doc = yyjson_read(json, len, 0);
    if (!doc) return false;
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (!yyjson_is_obj(root)) {
        yyjson_doc_free(doc);
        return false;
    }
    merge_outdated_array(yyjson_obj_get(root, "formulae"), BREW_PKG_FORMULA, inv);
    merge_outdated_array(yyjson_obj_get(root, "casks"), BREW_PKG_CASK, inv);
    yyjson_doc_free(doc);

    inv->outdated_count = 0;
    for (int i = 0; i < inv->package_count; ++i) {
        if (inv->packages[i].outdated) inv->outdated_count++;
    }
    return true;
}

static brew_service_status parse_service_status(const char *s) {
    if (!s || !s[0] || strcmp(s, "none") == 0) return BREW_SVC_NONE;
    if (strcmp(s, "started") == 0) return BREW_SVC_STARTED;
    if (strcmp(s, "stopped") == 0) return BREW_SVC_STOPPED;
    if (strcmp(s, "error") == 0) return BREW_SVC_ERROR;
    if (strcmp(s, "scheduled") == 0) return BREW_SVC_SCHEDULED;
    return BREW_SVC_UNKNOWN;
}

bool brew_parse_services_json(const char *json, size_t len, brew_inventory *inv) {
    if (!json || len == 0 || !inv) return false;
    yyjson_doc *doc = yyjson_read(json, len, 0);
    if (!doc) return false;
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (!yyjson_is_arr(root)) {
        yyjson_doc_free(doc);
        return false;
    }

    size_t idx = 0, max = 0;
    yyjson_val *item = NULL;
    yyjson_arr_foreach(root, idx, max, item) {
        if (!yyjson_is_obj(item)) continue;
        const char *name = json_str_or_empty(yyjson_obj_get(item, "name"));
        if (!name[0]) continue;
        brew_service *svc = inventory_push_service(inv);
        if (!svc) break;
        copy_str(svc->name, sizeof svc->name, name);
        const char *status_str = json_str_or_empty(yyjson_obj_get(item, "status"));
        copy_str(svc->status_text, sizeof svc->status_text, status_str[0] ? status_str : "none");
        svc->status = parse_service_status(status_str);
        copy_str(svc->user, sizeof svc->user, json_str_or_empty(yyjson_obj_get(item, "user")));
        copy_str(svc->file, sizeof svc->file, json_str_or_empty(yyjson_obj_get(item, "file")));
        yyjson_val *ec = yyjson_obj_get(item, "exit_code");
        if (ec && yyjson_is_int(ec)) {
            svc->has_exit_code = true;
            svc->exit_code = (int)yyjson_get_sint(ec);
        }
    }

    yyjson_doc_free(doc);
    return true;
}

bool brew_parse_taps_json(const char *json, size_t len, brew_inventory *inv) {
    if (!json || len == 0 || !inv) return false;
    yyjson_doc *doc = yyjson_read(json, len, 0);
    if (!doc) return false;
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (!yyjson_is_arr(root)) {
        yyjson_doc_free(doc);
        return false;
    }

    size_t idx = 0, max = 0;
    yyjson_val *item = NULL;
    yyjson_arr_foreach(root, idx, max, item) {
        if (!yyjson_is_obj(item)) continue;
        const char *name = json_str_or_empty(yyjson_obj_get(item, "name"));
        if (!name[0]) continue;
        brew_tap *tap = inventory_push_tap(inv);
        if (!tap) break;
        copy_str(tap->name, sizeof tap->name, name);
        copy_str(tap->remote, sizeof tap->remote, json_str_or_empty(yyjson_obj_get(item, "remote")));
        copy_str(tap->path, sizeof tap->path, json_str_or_empty(yyjson_obj_get(item, "path")));
        tap->official = json_bool_or_false(yyjson_obj_get(item, "official"));
        tap->trusted = json_bool_or_false(yyjson_obj_get(item, "trusted"));
        tap->installed_clone = json_bool_or_false(yyjson_obj_get(item, "installed"));

        yyjson_val *formulae = yyjson_obj_get(item, "formula_names");
        if (yyjson_is_arr(formulae)) tap->formula_count = (int)yyjson_arr_size(formulae);
        yyjson_val *casks = yyjson_obj_get(item, "cask_tokens");
        if (yyjson_is_arr(casks)) tap->cask_count = (int)yyjson_arr_size(casks);
    }

    yyjson_doc_free(doc);
    return true;
}

bool brew_parse_taps_lines(const char *text, size_t len, brew_inventory *inv) {
    if (!text || !inv) return false;
    const char *p = text;
    const char *end = text + len;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        const char *line_end = nl ? nl : end;
        while (p < line_end && isspace((unsigned char)*p)) ++p;
        while (line_end > p && isspace((unsigned char)line_end[-1])) --line_end;
        size_t l = (size_t)(line_end - p);
        if (l > 0 && l < sizeof(inv->taps[0].name)) {
            brew_tap *tap = inventory_push_tap(inv);
            if (!tap) break;
            memcpy(tap->name, p, l);
            tap->name[l] = '\0';
            tap->official = (strncmp(tap->name, "homebrew/", 9) == 0);
            tap->trusted = tap->official;
            tap->installed_clone = true;
        }
        if (!nl) break;
        p = nl + 1;
    }
    return true;
}

bool brew_parse_search_names(const char *text, size_t len, brew_pkg_kind kind,
                             brew_search_results *out) {
    if (!text || !out) return false;
    const char *p = text;
    const char *end = text + len;
    brew_pkg_kind cur_kind = kind;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        const char *line_end = nl ? nl : end;
        while (p < line_end && isspace((unsigned char)*p)) ++p;
        while (line_end > p && isspace((unsigned char)line_end[-1])) --line_end;
        size_t l = (size_t)(line_end - p);
        if (l > 0) {
            if (l >= 4 && memcmp(p, "==> ", 4) == 0) {
                if (l >= 9 && memcmp(p + 4, "Casks", 5) == 0) cur_kind = BREW_PKG_CASK;
                else if (l >= 12 && memcmp(p + 4, "Formulae", 8) == 0) cur_kind = BREW_PKG_FORMULA;
            } else if (memcmp(p, "Warning:", 8) != 0 && memcmp(p, "Error:", 6) != 0) {
                /* Skip any non-package hint lines containing spaces */
                bool has_space = false;
                for (size_t i = 0; i < l; ++i) {
                    if (isspace((unsigned char)p[i])) {
                        has_space = true;
                        break;
                    }
                }
                if (!has_space && l < sizeof(out->items[0].name)) {
                    brew_search_item item;
                    memset(&item, 0, sizeof item);
                    item.kind = cur_kind;
                    memcpy(item.name, p, l);
                    item.name[l] = '\0';
                    brew_search_results_push(out, &item);
                }
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    return true;
}

bool brew_parse_search_desc(const char *text, size_t len, brew_pkg_kind default_kind,
                            brew_search_results *out) {
    if (!text || !out) return false;
    const char *p = text;
    const char *end = text + len;
    brew_pkg_kind cur_kind = default_kind;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        const char *line_end = nl ? nl : end;
        while (p < line_end && isspace((unsigned char)*p)) ++p;
        while (line_end > p && isspace((unsigned char)line_end[-1])) --line_end;
        size_t l = (size_t)(line_end - p);
        if (l > 0) {
            if (l >= 4 && memcmp(p, "==> ", 4) == 0) {
                if (l >= 9 && memcmp(p + 4, "Casks", 5) == 0) cur_kind = BREW_PKG_CASK;
                else if (l >= 12 && memcmp(p + 4, "Formulae", 8) == 0) cur_kind = BREW_PKG_FORMULA;
            } else if (memcmp(p, "Warning:", 8) != 0 && memcmp(p, "Error:", 6) != 0) {
                const char *colon = memchr(p, ':', l);
                if (colon && colon > p) {
                    size_t name_len = (size_t)(colon - p);
                    bool valid = name_len > 0 && name_len < sizeof(out->items[0].name);
                    for (size_t i = 0; valid && i < name_len; ++i) {
                        if (isspace((unsigned char)p[i])) valid = false;
                    }
                    if (valid) {
                        brew_search_item item;
                        memset(&item, 0, sizeof item);
                        item.kind = cur_kind;
                        memcpy(item.name, p, name_len);
                        item.name[name_len] = '\0';
                        const char *desc = colon + 1;
                        while (desc < line_end && isspace((unsigned char)*desc)) ++desc;
                        size_t dlen = (size_t)(line_end - desc);
                        if (dlen >= sizeof item.desc) dlen = sizeof(item.desc) - 1;
                        memcpy(item.desc, desc, dlen);
                        item.desc[dlen] = '\0';
                        brew_search_results_push(out, &item);
                    }
                }
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    return true;
}

void brew_parse_version_line(const char *text, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!text) return;
    while (*text && isspace((unsigned char)*text)) ++text;
    const char *end = text;
    while (*end && *end != '\n' && *end != '\r') ++end;
    while (end > text && isspace((unsigned char)end[-1])) --end;
    size_t n = (size_t)(end - text);
    if (n >= cap) n = cap - 1;
    memcpy(out, text, n);
    out[n] = '\0';
}

bool brew_validate_package_name(const char *name) {
    if (!name || !name[0] || name[0] == '-' || name[0] == '/') return false;
    if (strstr(name, "..") != NULL) return false;
    size_t len = strlen(name);
    if (len >= 180) return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)name[i];
        bool ok = isalnum(c) || c == '-' || c == '_' || c == '.' ||
                  c == '@' || c == '+' || c == '/';
        if (!ok) return false;
    }
    return name[len - 1] != '/';
}

bool brew_validate_tap_name(const char *tap) {
    if (!tap || !tap[0] || tap[0] == '-') return false;
    const char *slash = strchr(tap, '/');
    if (!slash || slash == tap || !slash[1] || strchr(slash + 1, '/') != NULL) return false;
    return brew_validate_package_name(tap);
}
