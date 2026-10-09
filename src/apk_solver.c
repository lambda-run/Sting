/* apk_solver.c - literal port of apk-tools v3.0.8 src/solver.c (the up-
 * and down-propagating dependency solver and generate_changeset) via
 * go/env/alpine/solver.go. */
#include <stdlib.h>

#include "apk_internal.h"

struct apk_list {
	struct apk_list_node head;
};

struct solver_state {
	st_apk_db *db;
	struct apk_changeset *changeset;
	struct apk_list dirty_head, unresolved_head, selectable_head, resolvenow_head;
	int errors;
	uint16_t solver_flags_inherit, pinning_inherit;
	uint32_t default_repos;
	uint32_t order_id;
	bool ignore_conflict;
};

static bool node_hashed(const struct apk_list_node *n) { return n->next != NULL && n->next != n; }
static void list_init(struct apk_list *l) { l->head.prev = l->head.next = &l->head; }
static bool list_empty(const struct apk_list *l) { return l->head.next == &l->head; }
static void list_add_between(struct apk_list_node *n, struct apk_list_node *prev, struct apk_list_node *next)
{
	next->prev = n;
	n->next = next;
	n->prev = prev;
	prev->next = n;
}
static void list_add_tail(struct apk_list *l, struct apk_list_node *n) { list_add_between(n, l->head.prev, &l->head); }
static void list_add_before(struct apk_list_node *n, struct apk_list_node *other)
{
	list_add_between(n, other->prev, other);
}
static void list_del(struct apk_list_node *n)
{
	n->next->prev = n->prev;
	n->prev->next = n->next;
	n->next = n->prev = NULL;
}
static st_apk_name *list_pop(struct apk_list *l)
{
	struct apk_list_node *n = l->head.next;
	list_del(n);
	return n->name;
}

static const struct apk_provider provider_none = {NULL, ""};

static inline bool is_null(const char *v) { return v[0] == '\0'; }

void apk_solver_set_name_flags(st_apk_name *name, uint16_t flags, uint16_t inheritable)
{
	name->solver_flags_set = true;
	for (uint32_t i = 0; i < name->providers.n; i++) {
		st_apk_pkg *pkg = name->providers.v[i].pkg;
		pkg->ss.solver_flags |= flags;
		pkg->ss.solver_flags_inheritable |= inheritable;
	}
}

static int get_tag(const st_apk_db *db, uint16_t pinning_mask, uint32_t repos)
{
	for (int i = 0; i < db->ntags; i++) {
		if (!(pinning_mask & (1u << i)))
			continue;
		if (db->repo_tags[i].allowed_repos & repos)
			return i;
	}
	return 0;
}

static uint32_t get_pkg_repos(const st_apk_db *db, const st_apk_pkg *pkg)
{
	uint32_t r = pkg->repos;
	if (pkg->ipkg) {
		int t = pkg->ipkg->repository_tag;
		r |= t >= 0 && t < db->ntags ? db->repo_tags[t].allowed_repos : 0;
	}
	return r;
}

uint32_t apk_db_pinning_mask_repos(const st_apk_db *db, uint16_t mask)
{
	uint32_t repos = 0;
	for (int i = 0; i < db->ntags && mask; i++) {
		if (!(mask & (1u << i)))
			continue;
		mask &= (uint16_t)~(1u << i);
		repos |= db->repo_tags[i].allowed_repos;
	}
	return repos;
}

static void mark_error(struct solver_state *ss, st_apk_pkg *pkg)
{
	if (!pkg || pkg->ss.error)
		return;
	pkg->ss.error = true;
	ss->errors++;
}

static void queue_dirty(struct solver_state *ss, st_apk_name *name)
{
	if (node_hashed(&name->ss.dirty_list) || name->ss.locked ||
	    (name->ss.requirers == 0 && !name->ss.reevaluate_iif))
		return;
	name->ss.dirty_list.name = name;
	list_add_tail(&ss->dirty_head, &name->ss.dirty_list);
}

static bool queue_resolvenow(const st_apk_name *name)
{
	return name->ss.reverse_deps_done && name->ss.requirers && name->ss.has_auto_selectable &&
	       !name->ss.has_options;
}

static void queue_insert(struct apk_list *head, st_apk_name *name)
{
	for (struct apk_list_node *n = head->head.next; n != &head->head; n = n->next) {
		if (name->ss.order_id < n->name->ss.order_id)
			continue;
		list_add_before(&name->ss.unresolved_list, n);
		return;
	}
	list_add_tail(head, &name->ss.unresolved_list);
}

static void queue_unresolved(struct solver_state *ss, st_apk_name *name, bool reevaluate)
{
	if (name->ss.locked)
		return;
	name->ss.unresolved_list.name = name;
	if (node_hashed(&name->ss.unresolved_list)) {
		if (name->ss.resolvenow)
			return;
		if (queue_resolvenow(name))
			name->ss.resolvenow = true;
		else if (!reevaluate)
			return;
		list_del(&name->ss.unresolved_list);
	} else {
		if (name->ss.requirers == 0 && !name->ss.has_iif && !name->ss.iif_needed)
			return;
		name->ss.resolvenow = queue_resolvenow(name);
	}
	if (name->ss.resolvenow) {
		list_add_tail(&ss->resolvenow_head, &name->ss.unresolved_list);
		return;
	}
	if (name->ss.has_auto_selectable)
		queue_insert(&ss->selectable_head, name);
	else
		queue_insert(&ss->unresolved_head, name);
}

static void reevaluate_reverse_deps(struct solver_state *ss, st_apk_name *name)
{
	struct apk_name_vec *v = apk_name_rdepends(name);
	for (uint32_t i = 0; i < v->n; i++) {
		st_apk_name *name0 = v->v[i];
		if (!name0->ss.seen)
			continue;
		name0->ss.reevaluate_deps = true;
		queue_dirty(ss, name0);
	}
}

static void reevaluate_reverse_installif(struct solver_state *ss, st_apk_name *name)
{
	struct apk_name_vec *v = apk_name_rinstall_if(name);
	for (uint32_t i = 0; i < v->n; i++) {
		st_apk_name *name0 = v->v[i];
		if (!name0->ss.seen || name0->ss.no_iif)
			continue;
		name0->ss.reevaluate_iif = true;
		queue_dirty(ss, name0);
	}
}

static void reevaluate_reverse_installif_pkg(struct solver_state *ss, st_apk_pkg *pkg)
{
	reevaluate_reverse_installif(ss, pkg->name);
	for (size_t i = 0; i < pkg->provides.n; i++)
		reevaluate_reverse_installif(ss, pkg->provides.v[i].name);
}

static void disqualify_package(struct solver_state *ss, st_apk_pkg *pkg)
{
	pkg->ss.pkg_selectable = false;
	reevaluate_reverse_deps(ss, pkg->name);
	for (size_t i = 0; i < pkg->provides.n; i++)
		reevaluate_reverse_deps(ss, pkg->provides.v[i].name);
	reevaluate_reverse_installif_pkg(ss, pkg);
}

static bool dependency_satisfiable(struct solver_state *ss, st_apk_pkg *dpkg, st_apk_dep *dep)
{
	st_apk_name *name = dep->name;
	if (apk_dep_conflict(dep) && ss->ignore_conflict)
		return true;
	if (name->ss.locked)
		return apk_dep_is_provided(dpkg, dep, &name->ss.chosen);
	if (name->ss.requirers == 0 && apk_dep_is_provided(dpkg, dep, &provider_none))
		return true;
	for (uint32_t i = 0; i < name->providers.n; i++) {
		struct apk_provider *p = &name->providers.v[i];
		if (p->pkg->ss.pkg_selectable && apk_dep_is_provided(dpkg, dep, p))
			return true;
	}
	return false;
}

static void discover_name(struct solver_state *ss, st_apk_name *name)
{
	st_apk_db *db = ss->db;
	if (name->ss.seen)
		return;
	name->ss.seen = true;
	name->ss.no_iif = true;
	uint32_t num_virtual = 0;
	for (uint32_t k = 0; k < name->providers.n; k++) {
		struct apk_provider *p = &name->providers.v[k];
		st_apk_pkg *pkg = p->pkg;
		if (!pkg->ss.seen) {
			pkg->ss.seen = true;
			pkg->ss.pinning_allowed = APK_DEFAULT_PINNING_MASK;
			pkg->ss.pinning_preferred = APK_DEFAULT_PINNING_MASK;
			pkg->ss.pkg_available = pkg->filename_ndx != 0 || apk_pkg_available(db, pkg);
			pkg->ss.pkg_selectable = !pkg->uninstallable && ((1u << pkg->layer) & db->active_layers) &&
						 (pkg->ss.pkg_available || pkg->cached || pkg->filename_ndx != 0 ||
						  pkg->cached_non_repository || pkg->installed_size == 0 || pkg->ipkg);
			pkg->ss.iif_failed = pkg->install_if.n == 0 ||
					     ((ss->solver_flags_inherit & APK_SOLVERF_AVAILABLE) && !pkg->ss.pkg_available);
			uint32_t repos = get_pkg_repos(db, pkg);
			pkg->ss.tag_preferred = pkg->filename_ndx != 0 || pkg->installed_size == 0 ||
						(repos & ss->default_repos);
			pkg->ss.tag_ok = pkg->ss.tag_preferred || pkg->cached_non_repository || pkg->ipkg;
			for (size_t i = 0; i < pkg->depends.n; i++)
				discover_name(ss, pkg->depends.v[i].name);
		}
		name->ss.no_iif = name->ss.no_iif && pkg->ss.iif_failed;
		if (p->pkg->name != name)
			num_virtual++;
	}
	struct apk_name_vec *riif = apk_name_rinstall_if(name);
	for (uint32_t i = 0; i < riif->n; i++)
		discover_name(ss, riif->v[i]);
	for (uint32_t k = 0; k < name->providers.n; k++) {
		st_apk_pkg *pkg = name->providers.v[k].pkg;
		struct apk_name_vec *r = apk_name_rinstall_if(pkg->name);
		for (uint32_t i = 0; i < r->n; i++)
			discover_name(ss, r->v[i]);
		for (size_t i = 0; i < pkg->provides.n; i++)
			discover_name(ss, pkg->provides.v[i].name);
	}
	uint32_t order_flags = 0;
	if (!name->solver_flags_set)
		order_flags |= 1u << 31;
	if (name->providers.n != num_virtual)
		order_flags |= 1u << 30;
	ss->order_id++;
	name->ss.order_id = (int32_t)(order_flags | ss->order_id);
	for (uint32_t k = 0; k < name->providers.n; k++) {
		st_apk_pkg *pkg = name->providers.v[k].pkg;
		for (size_t i = 0; i < pkg->install_if.n; i++)
			discover_name(ss, pkg->install_if.v[i].name);
	}
}

static void name_requirers_changed(struct solver_state *ss, st_apk_name *name)
{
	queue_unresolved(ss, name, false);
	reevaluate_reverse_installif(ss, name);
	queue_dirty(ss, name);
}

static void inherit_pinning_and_flags(struct solver_state *ss, st_apk_pkg *pkg, st_apk_pkg *ppkg)
{
	uint32_t repos = get_pkg_repos(ss->db, pkg);
	if (ppkg) {
		pkg->ss.solver_flags |= ppkg->ss.solver_flags_inheritable;
		pkg->ss.solver_flags_inheritable |= ppkg->ss.solver_flags_inheritable;
		pkg->ss.pinning_allowed |= ppkg->ss.pinning_allowed;
	} else {
		pkg->ss.solver_flags |= ss->solver_flags_inherit;
		pkg->ss.solver_flags_inheritable |= ss->solver_flags_inherit;
		pkg->ss.pinning_allowed |= ss->pinning_inherit;
		pkg->ss.pinning_preferred = ss->pinning_inherit;
		pkg->ss.tag_preferred = (repos & apk_db_pinning_mask_repos(ss->db, pkg->ss.pinning_preferred)) != 0;
	}
	if (repos & apk_db_pinning_mask_repos(ss->db, pkg->ss.pinning_allowed))
		pkg->ss.tag_ok = true;
}

static void apply_constraint(struct solver_state *ss, st_apk_pkg *ppkg, st_apk_dep *dep)
{
	st_apk_name *name = dep->name;
	if (apk_dep_conflict(dep) && ss->ignore_conflict)
		return;
	if (!apk_dep_conflict(dep)) {
		name->ss.requirers++;
		if (name->ss.requirers == 1)
			name_requirers_changed(ss, name);
	}
	for (uint32_t i = 0; i < name->providers.n; i++) {
		struct apk_provider *p0 = &name->providers.v[i];
		st_apk_pkg *pkg0 = p0->pkg;
		bool is_provided = apk_dep_is_provided(ppkg, dep, p0);
		if (!is_provided)
			pkg0->ss.conflicts++;
		if (pkg0->ss.pkg_selectable && pkg0->ss.conflicts)
			disqualify_package(ss, pkg0);
		if (is_provided)
			inherit_pinning_and_flags(ss, pkg0, ppkg);
	}
}

static void exclude_non_providers(struct solver_state *ss, st_apk_name *name, st_apk_name *must_provide,
				  bool skip_virtuals)
{
	if (name == must_provide || ss->ignore_conflict)
		return;
	for (uint32_t k = 0; k < name->providers.n; k++) {
		struct apk_provider *p = &name->providers.v[k];
		if (p->pkg->name == must_provide || !p->pkg->ss.pkg_selectable || (skip_virtuals && is_null(p->version)))
			continue;
		bool skip = false;
		for (size_t i = 0; i < p->pkg->provides.n; i++) {
			st_apk_dep *d = &p->pkg->provides.v[i];
			if (d->name == must_provide || (skip_virtuals && is_null(d->version))) {
				skip = true;
				break;
			}
		}
		if (skip)
			continue;
		disqualify_package(ss, p->pkg);
	}
}

static bool merge_index(int *index, int num_options)
{
	if (*index != num_options)
		return false;
	*index = num_options + 1;
	return true;
}

static bool merge_index_complete(int *index, int num_options)
{
	bool ret = *index == num_options;
	*index = 0;
	return ret;
}

static bool is_provider_auto_selectable(const struct apk_provider *p)
{
	if (!is_null(p->version))
		return true;
	if (p->pkg->provider_priority)
		return true;
	return p->pkg->name->ss.requirers != 0;
}

static void reconsider_name(struct solver_state *ss, st_apk_name *name)
{
	st_apk_pkg *first_candidate = NULL;
	int num_options = 0, num_tag_not_ok = 0;
	bool has_iif = false, no_iif = true, reevaluate = false;
	bool reevaluate_deps = name->ss.reevaluate_deps;
	bool reevaluate_iif = name->ss.reevaluate_iif;
	name->ss.reevaluate_deps = false;
	name->ss.reevaluate_iif = false;
	bool has_auto_selectable = false;

	for (uint32_t pi = 0; pi < name->providers.n; pi++) {
		struct apk_provider *p = &name->providers.v[pi];
		st_apk_pkg *pkg = p->pkg;
		pkg->ss.dependencies_merged = false;
		if (reevaluate_deps) {
			if (!pkg->ss.pkg_selectable)
				continue;
			for (size_t i = 0; i < pkg->depends.n; i++) {
				if (!dependency_satisfiable(ss, pkg, &pkg->depends.v[i])) {
					disqualify_package(ss, pkg);
					break;
				}
			}
		}
		if (!pkg->ss.pkg_selectable)
			continue;
		if (reevaluate_iif && !pkg->ss.iif_triggered && !pkg->ss.iif_failed) {
			pkg->ss.iif_triggered = true;
			pkg->ss.iif_failed = false;
			for (size_t i = 0; i < pkg->install_if.n; i++) {
				st_apk_dep *dep = &pkg->install_if.v[i];
				if (!dep->name->ss.locked) {
					if (apk_dep_conflict(dep)) {
						dep->name->ss.iif_needed = true;
						queue_unresolved(ss, dep->name, false);
					}
					pkg->ss.iif_triggered = false;
					pkg->ss.iif_failed = false;
					break;
				}
				if (!apk_dep_is_provided(pkg, dep, &dep->name->ss.chosen)) {
					pkg->ss.iif_triggered = false;
					pkg->ss.iif_failed = true;
					break;
				}
			}
		}
		if (reevaluate_iif && pkg->ss.iif_triggered) {
			for (size_t i = 0; i < pkg->install_if.n; i++)
				inherit_pinning_and_flags(ss, pkg, pkg->install_if.v[i].name->ss.chosen.pkg);
		}
		has_iif = has_iif || pkg->ss.iif_triggered;
		no_iif = no_iif && pkg->ss.iif_failed;
		has_auto_selectable = has_auto_selectable || pkg->ss.iif_triggered;

		if (name->ss.requirers == 0)
			continue;

		pkg->ss.dependencies_merged = true;
		if (!first_candidate)
			first_candidate = pkg;
		for (size_t i = 0; i < pkg->depends.n; i++) {
			st_apk_dep *dep = &pkg->depends.v[i];
			if (!apk_dep_conflict(dep))
				merge_index(&dep->name->ss.merge_depends, num_options);
		}
		if (merge_index(&pkg->name->ss.merge_provides, num_options) && is_null(p->version))
			pkg->name->ss.has_virtual_provides = true;
		for (size_t i = 0; i < pkg->provides.n; i++) {
			st_apk_dep *dep = &pkg->provides.v[i];
			if (merge_index(&dep->name->ss.merge_provides, num_options) && is_null(dep->version))
				dep->name->ss.has_virtual_provides = true;
		}
		if (!pkg->ss.tag_ok)
			num_tag_not_ok++;
		num_options++;
		if (!has_auto_selectable && is_provider_auto_selectable(p))
			has_auto_selectable = true;
	}
	name->ss.has_options = num_options > 1 || num_tag_not_ok > 0;
	name->ss.has_iif = has_iif;
	name->ss.no_iif = no_iif;
	if (has_auto_selectable != name->ss.has_auto_selectable) {
		name->ss.has_auto_selectable = has_auto_selectable;
		reevaluate = true;
	}

	if (first_candidate) {
		st_apk_pkg *pkg = first_candidate;
		for (uint32_t k = 0; k < name->providers.n; k++) {
			st_apk_pkg *pk = name->providers.v[k].pkg;
			pk->ss.dependencies_used = pk->ss.dependencies_merged;
		}
		if (num_options == 1) {
			for (size_t i = 0; i < pkg->depends.n; i++) {
				st_apk_dep *dep = &pkg->depends.v[i];
				if (merge_index_complete(&dep->name->ss.merge_depends, num_options))
					apply_constraint(ss, pkg, dep);
			}
		} else {
			for (size_t i = 0; i < pkg->depends.n; i++) {
				st_apk_name *name0 = pkg->depends.v[i].name;
				if (merge_index_complete(&name0->ss.merge_depends, num_options) &&
				    name0->ss.requirers == 0) {
					name0->ss.requirers++;
					name_requirers_changed(ss, name0);
					for (uint32_t k = 0; k < name0->providers.n; k++)
						inherit_pinning_and_flags(ss, name0->providers.v[k].pkg, pkg);
				}
			}
		}
		if (merge_index_complete(&pkg->name->ss.merge_provides, num_options))
			exclude_non_providers(ss, pkg->name, name, pkg->name->ss.has_virtual_provides);
		for (size_t i = 0; i < pkg->provides.n; i++) {
			st_apk_dep *dep = &pkg->provides.v[i];
			if (merge_index_complete(&dep->name->ss.merge_provides, num_options))
				exclude_non_providers(ss, dep->name, name, dep->name->ss.has_virtual_provides);
		}
		pkg->name->ss.has_virtual_provides = false;
		for (size_t i = 0; i < pkg->provides.n; i++)
			pkg->provides.v[i].name->ss.has_virtual_provides = false;
	}

	name->ss.reverse_deps_done = true;
	struct apk_name_vec *rd = apk_name_rdepends(name);
	for (uint32_t i = 0; i < rd->n; i++) {
		st_apk_name *name0 = rd->v[i];
		if (name0->ss.seen && !name0->ss.locked) {
			name->ss.reverse_deps_done = false;
			break;
		}
	}
	queue_unresolved(ss, name, reevaluate);
}

static int ffs32(uint32_t x) { return x ? __builtin_ctz(x) + 1 : 0; }

static int compare_providers(struct solver_state *ss, const struct apk_provider *pA, const struct apk_provider *pB)
{
	st_apk_db *db = ss->db;
	st_apk_pkg *pkgA = pA->pkg, *pkgB = pB->pkg;
	if (!pkgA || !pkgB)
		return (pkgA != NULL) - (pkgB != NULL);
	uint16_t solver_flags = pkgA->ss.solver_flags | pkgB->ss.solver_flags;
	int r;

	if ((solver_flags & APK_SOLVERF_LATEST) && pkgA->ss.pinning_allowed == APK_DEFAULT_PINNING_MASK &&
	    pkgB->ss.pinning_allowed == APK_DEFAULT_PINNING_MASK) {
		r = (int)pkgA->ss.tag_ok - (int)pkgB->ss.tag_ok;
		if (r)
			return r;
		if (solver_flags & APK_SOLVERF_AVAILABLE) {
			r = (int)pkgA->ss.pkg_available - (int)pkgB->ss.pkg_available;
			if (r)
				return r;
		} else if (solver_flags & APK_SOLVERF_REINSTALL) {
			r = (int)pkgA->ss.pkg_selectable - (int)pkgB->ss.pkg_selectable;
			if (r)
				return r;
		}
	} else {
		r = (int)pkgA->ss.pkg_selectable - (int)pkgB->ss.pkg_selectable;
		if (r)
			return r;
		r = (int)pkgA->ss.dependencies_used - (int)pkgB->ss.dependencies_used;
		if (r)
			return r;
		r = (int)(int32_t)((uint32_t)pkgB->ss.conflicts - (uint32_t)pkgA->ss.conflicts);
		if (r)
			return r;
		if ((db->performing_preupgrade && !(solver_flags & APK_SOLVERF_UPGRADE)) ||
		    (solver_flags & APK_SOLVERF_INSTALLED)) {
			r = (pkgA->ipkg != NULL) - (pkgB->ipkg != NULL);
			if (r)
				return r;
		}
		r = (int)pkgA->ss.tag_ok - (int)pkgB->ss.tag_ok;
		if (r)
			return r;
		if (solver_flags & APK_SOLVERF_AVAILABLE) {
			r = (int)pkgA->ss.pkg_available - (int)pkgB->ss.pkg_available;
			if (r)
				return r;
		}
		r = (int)pkgA->ss.tag_preferred - (int)pkgB->ss.tag_preferred;
		if (r)
			return r;
		if (!(solver_flags & (APK_SOLVERF_REMOVE | APK_SOLVERF_UPGRADE)) &&
		    (pkgA->name == pkgB->name || !is_null(pA->version) || !is_null(pB->version))) {
			r = (pkgA->ipkg != NULL) - (pkgB->ipkg != NULL);
			if (r)
				return r;
		}
	}

	switch (st_apk_version_compare(pA->version, pB->version)) {
	case ST_APK_VERSION_LESS: return -1;
	case ST_APK_VERSION_GREATER: return 1;
	}
	if (pkgA->name == pkgB->name) {
		switch (st_apk_version_compare(pkgA->version, pkgB->version)) {
		case ST_APK_VERSION_LESS: return -1;
		case ST_APK_VERSION_GREATER: return 1;
		}
	}
	r = (int)pkgA->provider_priority - (int)pkgB->provider_priority;
	if (r)
		return r;
	if (!(solver_flags & APK_SOLVERF_REMOVE)) {
		r = (pkgA->ipkg != NULL) - (pkgB->ipkg != NULL);
		if (r)
			return r;
	}
	r = (int)pkgA->ss.pkg_selectable - (int)pkgB->ss.pkg_selectable;
	if (r)
		return r;
	return ffs32(pkgB->repos) - ffs32(pkgA->repos);
}

static void assign_name(struct solver_state *ss, st_apk_name *name, struct apk_provider p)
{
	if (name->ss.locked) {
		if (is_null(p.version) && is_null(name->ss.chosen.version))
			return;
		if (ss->ignore_conflict)
			return;
		mark_error(ss, p.pkg);
		mark_error(ss, name->ss.chosen.pkg);
		return;
	}
	name->ss.locked = true;
	name->ss.chosen = p;
	if (node_hashed(&name->ss.unresolved_list))
		list_del(&name->ss.unresolved_list);
	if (node_hashed(&name->ss.dirty_list))
		list_del(&name->ss.dirty_list);
	if (p.pkg && name->ss.requirers == 0 && p.pkg->ss.iif_triggered) {
		for (size_t i = 0; i < p.pkg->install_if.n; i++) {
			st_apk_dep *dep = &p.pkg->install_if.v[i];
			if (!dep->name->ss.locked)
				apply_constraint(ss, p.pkg, dep);
		}
	}
	if (!ss->ignore_conflict) {
		for (uint32_t k = 0; k < name->providers.n; k++) {
			struct apk_provider *p0 = &name->providers.v[k];
			if (p0->pkg == p.pkg)
				continue;
			if (is_null(p.version) && is_null(p0->version))
				continue;
			disqualify_package(ss, p0->pkg);
		}
	}
	reevaluate_reverse_deps(ss, name);
	if (p.pkg)
		reevaluate_reverse_installif_pkg(ss, p.pkg);
	else
		reevaluate_reverse_installif(ss, name);
}

static void select_package(struct solver_state *ss, st_apk_name *name)
{
	struct apk_provider chosen = provider_none;
	if (name->ss.requirers || name->ss.has_iif) {
		for (uint32_t i = 0; i < name->providers.n; i++) {
			struct apk_provider *p = &name->providers.v[i];
			if (name->ss.requirers == 0 &&
			    (!p->pkg->ss.iif_triggered || !p->pkg->ss.tag_ok || !p->pkg->ss.pkg_selectable))
				continue;
			if (!is_provider_auto_selectable(p))
				continue;
			if (compare_providers(ss, p, &chosen) > 0)
				chosen = *p;
		}
	}
	st_apk_pkg *pkg = chosen.pkg;
	if (pkg) {
		if (!pkg->ss.pkg_selectable || !pkg->ss.tag_ok)
			mark_error(ss, pkg);
		assign_name(ss, pkg->name, (struct apk_provider){pkg, pkg->version});
		for (size_t i = 0; i < pkg->provides.n; i++) {
			st_apk_dep *d = &pkg->provides.v[i];
			assign_name(ss, d->name, (struct apk_provider){pkg, d->version});
		}
		for (size_t i = 0; i < pkg->depends.n; i++)
			apply_constraint(ss, pkg, &pkg->depends.v[i]);
	} else {
		assign_name(ss, name, provider_none);
		if (name->ss.requirers > 0)
			ss->errors++;
	}
}

static void record_change(struct solver_state *ss, st_apk_pkg *opkg, st_apk_pkg *npkg)
{
	struct apk_changeset *cs = ss->changeset;
	st_apk_change c = {.old_pkg = opkg, .new_pkg = npkg};
	if (opkg)
		c.old_repository_tag = opkg->ipkg->repository_tag;
	if (npkg) {
		c.new_repository_tag = get_tag(ss->db, npkg->ss.pinning_allowed, get_pkg_repos(ss->db, npkg));
		c.reinstall = (npkg->ss.solver_flags & APK_SOLVERF_REINSTALL) != 0;
	}
	if (cs->n == cs->cap) {
		cs->cap = cs->cap ? 2 * cs->cap : 64;
		cs->v = st_xrealloc(cs->v, cs->cap * sizeof *cs->v);
	}
	cs->v[cs->n++] = c;
	if (!npkg)
		cs->num_remove++;
	else if (!opkg)
		cs->num_install++;
	else if (npkg != opkg || c.reinstall || c.new_repository_tag != c.old_repository_tag)
		cs->num_adjust++;
}

static void cset_gen_name_remove(struct solver_state *ss, st_apk_pkg *pkg);
static void cset_gen_name_change(struct solver_state *ss, st_apk_name *name);

static void cset_track_deps_added(st_apk_pkg *pkg)
{
	for (size_t i = 0; i < pkg->depends.n; i++) {
		st_apk_dep *d = &pkg->depends.v[i];
		if (apk_dep_conflict(d) || !d->name->ss.installed_name)
			continue;
		d->name->ss.installed_name->ss.requirers++;
	}
}

static void cset_track_deps_removed(struct solver_state *ss, st_apk_pkg *pkg)
{
	for (size_t i = 0; i < pkg->depends.n; i++) {
		st_apk_dep *d = &pkg->depends.v[i];
		if (apk_dep_conflict(d) || !d->name->ss.installed_name)
			continue;
		d->name->ss.installed_name->ss.requirers--;
		if (d->name->ss.installed_name->ss.requirers > 0)
			continue;
		st_apk_pkg *pkg0 = d->name->ss.installed_pkg;
		if (pkg0)
			cset_gen_name_remove(ss, pkg0);
	}
}

static void cset_check_removal_by_deps(struct solver_state *ss, st_apk_pkg *pkg)
{
	if (pkg->name->ss.requirers == 0 && !pkg->name->ss.chosen.pkg)
		cset_gen_name_remove(ss, pkg);
}

static void cset_check_install_by_iif(struct solver_state *ss, st_apk_name *name)
{
	st_apk_pkg *pkg = name->ss.chosen.pkg;
	if (!pkg || !name->ss.seen || name->ss.changeset_processed)
		return;
	for (size_t i = 0; i < pkg->install_if.n; i++) {
		st_apk_dep *dep0 = &pkg->install_if.v[i];
		st_apk_name *name0 = dep0->name;
		if (!apk_dep_conflict(dep0) && !name0->ss.changeset_processed)
			return;
		if (!apk_dep_is_provided(pkg, dep0, &name0->ss.chosen))
			return;
	}
	cset_gen_name_change(ss, name);
}

static void cset_check_removal_by_iif(struct solver_state *ss, st_apk_name *name)
{
	st_apk_pkg *pkg = name->ss.installed_pkg;
	if (!pkg || name->ss.chosen.pkg)
		return;
	if (name->ss.changeset_processed || name->ss.changeset_removed)
		return;
	for (size_t i = 0; i < pkg->install_if.n; i++) {
		st_apk_name *name0 = pkg->install_if.v[i].name;
		if (name0->ss.changeset_removed && !name0->ss.chosen.pkg) {
			cset_check_removal_by_deps(ss, pkg);
			return;
		}
	}
}

static void cset_check_by_reverse_iif(struct solver_state *ss, st_apk_pkg *pkg,
				      void (*cb)(struct solver_state *, st_apk_name *))
{
	if (!pkg)
		return;
	struct apk_name_vec *v = apk_name_rinstall_if(pkg->name);
	for (uint32_t i = 0; i < v->n; i++)
		cb(ss, v->v[i]);
	for (size_t k = 0; k < pkg->provides.n; k++) {
		v = apk_name_rinstall_if(pkg->provides.v[k].name);
		for (uint32_t i = 0; i < v->n; i++)
			cb(ss, v->v[i]);
	}
}

static void cset_gen_name_preprocess(struct solver_state *ss, st_apk_name *name)
{
	if (name->ss.changeset_processed)
		return;
	name->ss.changeset_processed = true;
	if (name->ss.installed_pkg && (!name->ss.chosen.pkg || name->ss.chosen.pkg->name != name))
		cset_gen_name_remove(ss, name->ss.installed_pkg);
	for (uint32_t k = 0; k < name->providers.n; k++) {
		st_apk_pkg *pkg0 = name->providers.v[k].pkg;
		st_apk_name *name0 = pkg0->name;
		if (name0->ss.installed_pkg == pkg0 && !name0->ss.chosen.pkg)
			cset_gen_name_remove(ss, pkg0);
	}
}

static void cset_gen_dep(struct solver_state *ss, st_apk_pkg *ppkg, st_apk_dep *dep)
{
	st_apk_name *name = dep->name;
	st_apk_pkg *pkg = name->ss.chosen.pkg;
	if (apk_dep_conflict(dep) && ss->ignore_conflict)
		return;
	if (!apk_dep_is_provided(ppkg, dep, &name->ss.chosen))
		mark_error(ss, ppkg);
	cset_gen_name_change(ss, name);
	if (pkg && pkg->ss.error)
		mark_error(ss, ppkg);
}

static void cset_gen_name_change(struct solver_state *ss, st_apk_name *name)
{
	if (name->ss.changeset_processed)
		return;
	cset_gen_name_preprocess(ss, name);
	st_apk_pkg *pkg = name->ss.chosen.pkg;
	if (!pkg || pkg->ss.in_changeset)
		return;
	pkg->ss.in_changeset = true;
	cset_gen_name_preprocess(ss, pkg->name);
	for (size_t i = 0; i < pkg->provides.n; i++)
		cset_gen_name_preprocess(ss, pkg->provides.v[i].name);
	st_apk_pkg *opkg = pkg->name->ss.installed_pkg;
	cset_check_by_reverse_iif(ss, opkg, cset_check_removal_by_iif);
	for (size_t i = 0; i < pkg->depends.n; i++)
		cset_gen_dep(ss, pkg, &pkg->depends.v[i]);
	record_change(ss, opkg, pkg);
	cset_check_by_reverse_iif(ss, pkg, cset_check_install_by_iif);
	cset_track_deps_added(pkg);
	if (opkg)
		cset_track_deps_removed(ss, opkg);
}

static void remove_cb(void *ctx, st_apk_pkg *pkg0, st_apk_dep *dep0, st_apk_pkg *pkg)
{
	cset_gen_name_remove(ctx, pkg0);
}

static void cset_gen_name_remove(struct solver_state *ss, st_apk_pkg *pkg)
{
	st_apk_name *name = pkg->name;
	if (pkg->ss.in_changeset || (name->ss.chosen.pkg && name->ss.chosen.pkg->name == name))
		return;
	name->ss.changeset_removed = true;
	pkg->ss.in_changeset = true;
	apk_pkg_foreach_reverse_dependency(pkg, APK_FOREACH_INSTALLED | APK_DEP_SATISFIES, remove_cb, ss);
	cset_check_by_reverse_iif(ss, pkg, cset_check_removal_by_iif);
	record_change(ss, pkg, NULL);
	cset_track_deps_removed(ss, pkg);
}

static void generate_changeset(struct solver_state *ss, st_apk_dep *world, size_t nworld)
{
	st_apk_db *db = ss->db;
	struct apk_changeset *cs = ss->changeset;
	cs->n = 0;
	for (size_t i = 0; i < db->nnames; i++) {
		st_apk_name *name = db->names[i];
		name->ss.installed_pkg = NULL;
		name->ss.installed_name = NULL;
		name->ss.requirers = 0;
	}
	for (size_t k = 0; k < db->ninstalled; k++) {
		st_apk_pkg *pkg = db->installed[k]->pkg;
		pkg->name->ss.installed_pkg = pkg;
		pkg->name->ss.installed_name = pkg->name;
		for (size_t i = 0; i < pkg->provides.n; i++) {
			st_apk_dep *d = &pkg->provides.v[i];
			if (!is_null(d->version))
				d->name->ss.installed_name = pkg->name;
		}
	}
	for (size_t k = 0; k < db->ninstalled; k++)
		cset_track_deps_added(db->installed[k]->pkg);
	for (size_t k = 0; k < db->ninstalled; k++)
		cset_check_removal_by_deps(ss, db->installed[k]->pkg);
	for (size_t i = 0; i < nworld; i++)
		cset_gen_dep(ss, NULL, &world[i]);
	for (size_t k = 0; k < db->ninstalled; k++)
		cset_gen_name_change(ss, db->installed[k]->pkg->name);
	cs->num_total_changes = cs->num_install + cs->num_remove + cs->num_adjust;
}

static void reset_solver_state(st_apk_db *db)
{
	for (size_t i = 0; i < db->nnames; i++) {
		memset(&db->names[i]->ss, 0, sizeof db->names[i]->ss);
		db->names[i]->ss.chosen.version = "";
	}
	for (size_t i = 0; i < db->npkgs; i++)
		memset(&db->pkgs[i]->ss, 0, sizeof db->pkgs[i]->ss);
}

int apk_solver_solve(st_apk_db *db, uint16_t solver_flags, st_apk_dep *world, size_t nworld, struct apk_changeset *cs)
{
	apk_sort_deps_by_name(world, nworld);
	struct solver_state ss_store, *ss = &ss_store;
	for (;;) {
		memset(ss, 0, sizeof *ss);
		ss->db = db;
		ss->changeset = cs;
		ss->default_repos = apk_db_pinning_mask_repos(db, APK_DEFAULT_PINNING_MASK);
		ss->ignore_conflict = solver_flags & APK_SOLVERF_IGNORE_CONFLICT;
		list_init(&ss->dirty_head);
		list_init(&ss->unresolved_head);
		list_init(&ss->selectable_head);
		list_init(&ss->resolvenow_head);
		ss->solver_flags_inherit = solver_flags;
		for (size_t i = 0; i < nworld; i++)
			if (!world[i].broken)
				discover_name(ss, world[i].name);
		for (size_t i = 0; i < nworld; i++) {
			if (!world[i].broken) {
				ss->pinning_inherit = (uint16_t)(1u << (world[i].repository_tag & 31));
				if (world[i].repository_tag < 0 || world[i].repository_tag >= 16)
					ss->pinning_inherit = 0;
				apply_constraint(ss, NULL, &world[i]);
			}
		}
		ss->solver_flags_inherit = 0;
		ss->pinning_inherit = 0;
		for (;;) {
			while (!list_empty(&ss->dirty_head))
				reconsider_name(ss, list_pop(&ss->dirty_head));
			st_apk_name *name = NULL;
			if (!list_empty(&ss->resolvenow_head))
				name = list_pop(&ss->resolvenow_head);
			else if (!list_empty(&ss->selectable_head))
				name = list_pop(&ss->selectable_head);
			else if (!list_empty(&ss->unresolved_head))
				name = list_pop(&ss->unresolved_head);
			if (!name)
				break;
			select_package(ss, name);
		}
		generate_changeset(ss, world, nworld);
		if (ss->errors && db->force_broken_world) {
			for (size_t i = 0; i < nworld; i++) {
				st_apk_pkg *pkg = world[i].name->ss.chosen.pkg;
				if (!pkg || pkg->ss.error)
					world[i].broken = true;
			}
			reset_solver_state(db);
			continue;
		}
		break;
	}
	for (size_t i = 0; i < nworld; i++) {
		if (!world[i].name->ss.chosen.pkg)
			continue;
		world[i].layer = world[i].name->ss.chosen.pkg->layer;
	}
	reset_solver_state(db);
	return ss->errors;
}

void apk_changeset_free(struct apk_changeset *cs)
{
	free(cs->v);
	memset(cs, 0, sizeof *cs);
}

uint32_t apk_foreach_genid(st_apk_db *db)
{
	db->genid += (~APK_FOREACH_GENID_MASK) + 1;
	return db->genid;
}

bool apk_pkg_match_genid(st_apk_pkg *pkg, uint32_t match)
{
	uint32_t genid = match & APK_FOREACH_GENID_MASK;
	if (pkg && genid) {
		if (pkg->foreach_genid >= genid)
			return true;
		pkg->foreach_genid = genid;
	}
	return false;
}

void apk_pkg_foreach_matching_dependency(st_apk_pkg *pkg, st_apk_dep *deps, size_t n, uint32_t match,
					 st_apk_pkg *mpkg, apk_foreach_cb cb, void *ctx)
{
	bool one_dep_only = (match & APK_FOREACH_GENID_MASK) && !(match & APK_FOREACH_DEP);
	if (apk_pkg_match_genid(pkg, match))
		return;
	for (size_t i = 0; i < n; i++) {
		st_apk_dep *d = &deps[i];
		if ((uint32_t)apk_dep_analyze(pkg, d, mpkg) & match) {
			cb(ctx, pkg, d, mpkg);
			if (one_dep_only)
				break;
		}
	}
}

static void foreach_reverse_dependency_in(st_apk_pkg *pkg, struct apk_name_vec *rdepends, uint32_t match,
					  apk_foreach_cb cb, void *ctx)
{
	bool marked = match & APK_FOREACH_MARKED;
	bool installed = match & APK_FOREACH_INSTALLED;
	bool one_dep_only = (match & APK_FOREACH_GENID_MASK) && !(match & APK_FOREACH_DEP);
	bool no_conflicts = match & APK_FOREACH_NO_CONFLICTS;
	for (uint32_t k = 0; k < rdepends->n; k++) {
		st_apk_name *name0 = rdepends->v[k];
		for (uint32_t j = 0; j < name0->providers.n; j++) {
			st_apk_pkg *pkg0 = name0->providers.v[j].pkg;
			if (installed && !pkg0->ipkg)
				continue;
			if (marked && !pkg0->marked)
				continue;
			if (apk_pkg_match_genid(pkg0, match))
				continue;
			for (size_t i = 0; i < pkg0->depends.n; i++) {
				st_apk_dep *d0 = &pkg0->depends.v[i];
				if (no_conflicts && apk_dep_conflict(d0))
					continue;
				if ((uint32_t)apk_dep_analyze(pkg0, d0, pkg) & match) {
					cb(ctx, pkg0, d0, pkg);
					if (one_dep_only)
						break;
				}
			}
		}
	}
}

void apk_pkg_foreach_reverse_dependency(st_apk_pkg *pkg, uint32_t match, apk_foreach_cb cb, void *ctx)
{
	foreach_reverse_dependency_in(pkg, apk_name_rdepends(pkg->name), match, cb, ctx);
	for (size_t i = 0; i < pkg->provides.n; i++)
		foreach_reverse_dependency_in(pkg, apk_name_rdepends(pkg->provides.v[i].name), match, cb, ctx);
}

st_apk_pkg *apk_pkg_get_installed(st_apk_name *name)
{
	for (uint32_t i = 0; i < name->providers.n; i++) {
		st_apk_pkg *p = name->providers.v[i].pkg;
		if (p->name == name && p->ipkg)
			return p;
	}
	return NULL;
}

int apk_pkg_version_compare(const st_apk_pkg *a, const st_apk_pkg *b)
{
	if (!strcmp(a->version, b->version))
		return ST_APK_VERSION_EQUAL;
	return st_apk_version_compare(a->version, b->version);
}

int apk_pkg_cmp_display(const st_apk_pkg *a, const st_apk_pkg *b)
{
	if (a->name != b->name)
		return apk_name_cmp_display(a->name, b->name);
	switch (apk_pkg_version_compare(a, b)) {
	case ST_APK_VERSION_LESS: return -1;
	case ST_APK_VERSION_GREATER: return 1;
	}
	return 0;
}
