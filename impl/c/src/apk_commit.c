/* apk_commit.c - output side of apk-tools v3.0.8 src/commit.c (change
 * lines, summaries, the "unable to select packages" analysis) for a
 * simulated commit, the apk_out/apk_indent printers of src/print.c,
 * apk_db_check_world and InstallWorld; port of go/env/alpine/commit.go. */
#include <stdio.h>
#include <stdlib.h>

#include "apk_internal.h"

/* ---- apk_out ---- */

static void out_line(st_buf *w, const char *prefix, const char *fmt, va_list ap)
{
	st_buf_puts(w, prefix);
	char small[512];
	va_list cp;
	va_copy(cp, ap);
	int n = vsnprintf(small, sizeof small, fmt, cp);
	va_end(cp);
	if (n >= 0 && (size_t)n < sizeof small) {
		st_buf_put(w, small, (size_t)n);
	} else if (n >= 0) {
		char *big = st_xmalloc((size_t)n + 1);
		vsnprintf(big, (size_t)n + 1, fmt, ap);
		st_buf_put(w, big, (size_t)n);
		free(big);
	}
	st_buf_putc(w, '\n');
}

void apk_err(apk_out *o, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	out_line(o->err, "ERROR: ", fmt, ap);
	va_end(ap);
}

void apk_warn(apk_out *o, const char *fmt, ...)
{
	if (o->verbosity < 0)
		return;
	va_list ap;
	va_start(ap, fmt);
	out_line(o->err, "WARNING: ", fmt, ap);
	va_end(ap);
}

void apk_msg(apk_out *o, const char *fmt, ...)
{
	if (o->verbosity < 1)
		return;
	va_list ap;
	va_start(ap, fmt);
	out_line(o->out, "", fmt, ap);
	va_end(ap);
}

void apk_print(apk_out *o, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	out_line(o->out, "", fmt, ap);
	va_end(ap);
}

/* ---- apk_indent ---- */

static int ind_print(struct apk_indent *i, const char *s, size_t n)
{
	st_buf_put(i->err ? i->out->err : i->out->out, s, n);
	return (int)n;
}

static void ind_line(struct apk_indent *i, const char *s)
{
	ind_print(i, s, strlen(s));
	i->x = i->indent = 0;
}

void apk_indent_group(struct apk_indent *i, int ind, const char *s)
{
	size_t n = strlen(s);
	i->x = ind_print(i, s, n);
	i->indent = ind ? ind : i->x + 1;
	if (n && s[n - 1] == '\n')
		i->x = 0;
}

void apk_indent_end(struct apk_indent *i)
{
	if (i->x != 0) {
		ind_print(i, "\n", 1);
		i->x = i->indent = 0;
	}
}

static void ind_spaces(struct apk_indent *i, int n)
{
	for (int k = 0; k < n; k++)
		ind_print(i, " ", 1);
}

void apk_indent_item(struct apk_indent *i, const char *s, size_t n)
{
	if (i->x <= i->indent) {
		int sp = i->indent - i->x;
		ind_spaces(i, sp);
		i->x += sp + ind_print(i, s, n);
	} else if (i->x + (int)n + 1 >= i->out->width) {
		ind_print(i, "\n", 1);
		ind_spaces(i, i->indent);
		i->x = 1 + i->indent + (int)n - 1;
		ind_print(i, s, n);
	} else {
		ind_print(i, " ", 1);
		i->x += 1 + ind_print(i, s, n);
	}
}

static void ind_item_str(struct apk_indent *i, const char *s) { apk_indent_item(i, s, strlen(s)); }

static void ind_item_buf(struct apk_indent *i, st_buf *b)
{
	apk_indent_item(i, b->p ? b->p : "", b->n);
	st_buf_reset(b);
}

static bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r'; }

static void ind_words(struct apk_indent *i, const char *text)
{
	const char *p = text;
	while (*p) {
		while (*p && is_space(*p))
			p++;
		const char *s = p;
		while (*p && !is_space(*p))
			p++;
		if (p > s)
			apk_indent_item(i, s, (size_t)(p - s));
	}
}

/* apk_fmt_human_size(..., 1). */
static void human_size(uint64_t val, char *buf, size_t n)
{
	static const char *const units[] = {"B", "KiB", "MiB", "GiB", "TiB"};
	float s = (float)val;
	int i = 0;
	for (; i < 4 && s >= 10000; i++) {
		s /= 1024;
		val /= 1024;
	}
	if (i < 2)
		snprintf(buf, n, "%llu %s", (unsigned long long)val, units[i]);
	else
		snprintf(buf, n, "%.1f %s", (double)s, units[i]);
}

void apk_pkg_str(const st_apk_pkg *p, st_buf *out)
{
	st_buf_put(out, p->name->name, p->name->len);
	st_buf_putc(out, '-');
	st_buf_puts(out, p->version);
}

int apk_db_check_world(st_apk_db *db, apk_out *out, st_apk_dep *world, size_t n)
{
	if (db->force_broken_world)
		return 0;
	int bad = 0;
	for (size_t i = 0; i < n; i++) {
		st_apk_dep *dep = &world[i];
		int tag = dep->repository_tag;
		if (tag == 0 || (tag > 0 && db->repo_tags[tag].allowed_repos))
			continue;
		if (tag < 0)
			tag = 0;
		apk_warn(out, "The repository tag for world dependency '%s%s' does not exist", dep->name->name,
			 db->repo_tags[tag].tag);
		bad++;
	}
	return bad;
}

static bool pkg_available_for_commit(const st_apk_db *db, const st_apk_pkg *pkg)
{
	return pkg->cached || pkg->filename_ndx != 0 || apk_pkg_available(db, pkg);
}

struct commit_stats {
	uint64_t bytes;
	int changes, packages;
};

static uint64_t change_size(const st_apk_change *c) { return c->new_pkg ? c->new_pkg->size : c->old_pkg->size / 16; }

static void count_change(const st_apk_change *c, struct commit_stats *st)
{
	if (c->new_pkg != c->old_pkg || c->reinstall)
		st->bytes += change_size(c);
	else if (c->new_repository_tag == c->old_repository_tag)
		return;
	st->packages++;
	st->changes++;
}

static int calc_precision(int num)
{
	int p = 1;
	while (num >= 10) {
		p++;
		num /= 10;
	}
	return p;
}

static bool print_change(st_apk_db *db, apk_out *out, const st_apk_change *c, int done, int total, int digits)
{
	st_apk_pkg *oldpkg = c->old_pkg, *newpkg = c->new_pkg;
	st_buf sb = {0};
	st_buf_printf(&sb, "(%*d/%d)", digits, done + 1, total);
	const char *status = sb.p;
	st_apk_name *name = newpkg ? newpkg->name : oldpkg->name;
	const char *msg = NULL, *oneversion = NULL;
	if (!oldpkg) {
		msg = "Installing";
		oneversion = newpkg->version;
	} else if (!newpkg) {
		msg = "Purging";
		oneversion = oldpkg->version;
	} else if (newpkg == oldpkg) {
		if (c->reinstall)
			msg = pkg_available_for_commit(db, newpkg) ? "Reinstalling" : "[APK unavailable, skipped] Reinstalling";
		else if (c->old_repository_tag != c->new_repository_tag)
			msg = "Updating pinning";
		oneversion = newpkg->version;
	} else {
		switch (apk_pkg_version_compare(newpkg, oldpkg)) {
		case ST_APK_VERSION_LESS: msg = "Downgrading"; break;
		case ST_APK_VERSION_EQUAL: msg = "Replacing"; break;
		case ST_APK_VERSION_GREATER: msg = "Upgrading"; break;
		}
	}
	if (!msg) {
		st_buf_free(&sb);
		return false;
	}
	const char *tag = db->repo_tags[c->new_repository_tag].tag;
	if (oneversion)
		apk_msg(out, "%s %s %s%s (%s)", status, msg, name->name, tag, oneversion);
	else
		apk_msg(out, "%s %s %s%s (%s -> %s)", status, msg, name->name, tag, oldpkg->version, newpkg->version);
	st_buf_free(&sb);
	return true;
}

typedef bool (*change_cmp)(const st_apk_change *c);

static int dump_packages(st_apk_db *db, apk_out *out, const st_apk_change *changes, size_t n, change_cmp cmp,
			 bool details, const char *msg)
{
	struct apk_indent ind = {.out = out};
	int match = 0;
	for (size_t k = 0; k < n; k++) {
		const st_apk_change *c = &changes[k];
		if (!cmp(c))
			continue;
		if (match == 0) {
			st_buf g = {0};
			st_buf_printf(&g, "%s:\n", msg);
			apk_indent_group(&ind, 2, g.p);
			st_buf_free(&g);
		}
		st_apk_name *name = c->new_pkg ? c->new_pkg->name : c->old_pkg->name;
		const char *tag = db->repo_tags[c->new_repository_tag].tag;
		if (details) {
			if (!c->reinstall && c->new_pkg && c->old_pkg)
				apk_print(out, "  %s%s (%s -> %s)", name->name, tag, c->old_pkg->version, c->new_pkg->version);
			else
				apk_print(out, "  %s%s (%s)", name->name, tag,
					  c->old_pkg ? c->old_pkg->version : c->new_pkg->version);
		} else {
			apk_indent_item(&ind, name->name, name->len);
		}
		match++;
	}
	apk_indent_end(&ind);
	return match;
}

static st_apk_name *change_name(const st_apk_change *c) { return c->old_pkg ? c->old_pkg->name : c->new_pkg->name; }

static bool cmp_non_repository_verbose(const st_apk_change *c)
{
	return c->new_pkg && !c->new_pkg->name->has_repository_providers;
}
static bool cmp_non_repository(const st_apk_change *c)
{
	return cmp_non_repository_verbose(c) && c->new_pkg->name->name[0] != '.';
}
static bool cmp_remove(const st_apk_change *c) { return !c->new_pkg; }
static bool cmp_new(const st_apk_change *c) { return !c->old_pkg; }
static bool cmp_reinstall(const st_apk_change *c) { return c->reinstall; }
static bool cmp_downgrade(const st_apk_change *c)
{
	if (!c->new_pkg || !c->old_pkg)
		return false;
	return apk_pkg_version_compare(c->new_pkg, c->old_pkg) & ST_APK_VERSION_LESS;
}
static bool cmp_upgrade(const st_apk_change *c)
{
	if (!c->new_pkg || !c->old_pkg)
		return false;
	return (apk_pkg_version_compare(c->new_pkg, c->old_pkg) & (ST_APK_VERSION_GREATER | ST_APK_VERSION_EQUAL)) &&
	       c->new_pkg != c->old_pkg;
}

static void set_world(st_apk_db *db, const st_apk_dep *world, size_t n)
{
	struct apk_dep_vec v = {0};
	if (n) {
		v.v = st_arena_alloc(db->arena, n * sizeof *v.v);
		memcpy(v.v, world, n * sizeof *v.v);
	}
	v.n = v.cap = n;
	db->world = v;
}

int apk_commit_changeset(st_apk_db *db, apk_out *out, struct apk_changeset *cs, st_apk_dep *world, size_t nworld)
{
	if (apk_db_check_world(db, out, world, nworld)) {
		apk_err(out, "Not committing changes due to missing repository tags.");
		return -1;
	}
	struct commit_stats total = {0}, done = {0};
	int64_t size_diff = 0;
	uint64_t download_size = 0;
	int pkg_diff = 0, errors = 0;
	for (size_t k = 0; k < cs->n; k++) {
		st_apk_change *c = &cs->v[k];
		count_change(c, &total);
		if (c->new_pkg) {
			size_diff += (int64_t)c->new_pkg->installed_size;
			pkg_diff++;
			if (c->new_pkg != c->old_pkg && !(c->new_pkg->repos & db->local_repos))
				download_size += c->new_pkg->size;
		}
		if (c->old_pkg) {
			size_diff -= (int64_t)c->old_pkg->installed_size;
			pkg_diff--;
		}
	}
	int digits = calc_precision(total.changes);
	char hs[64];

	if (out->verbosity > 1) {
		size_t n = cs->n;
		st_apk_change *sorted = st_xmalloc((n ? n : 1) * sizeof *sorted);
		if (n)
			memcpy(sorted, cs->v, n * sizeof *sorted);
		for (size_t i = 1; i < n; i++) {
			st_apk_change t = sorted[i];
			size_t j = i;
			while (j > 0 && apk_name_cmp_display(change_name(&t), change_name(&sorted[j - 1])) < 0) {
				sorted[j] = sorted[j - 1];
				j--;
			}
			sorted[j] = t;
		}
		bool details = out->verbosity >= 2;
		dump_packages(db, out, sorted, n, details ? cmp_non_repository_verbose : cmp_non_repository, false,
			      "NOTE: Consider running apk upgrade with --prune and/or --available.\n"
			      "The following packages are no longer available from a repository");
		int r = dump_packages(db, out, sorted, n, cmp_remove, details, "The following packages will be REMOVED");
		r += dump_packages(db, out, sorted, n, cmp_downgrade, details, "The following packages will be DOWNGRADED");
		if (r || out->verbosity > 2) {
			dump_packages(db, out, sorted, n, cmp_new, details, "The following NEW packages will be installed");
			dump_packages(db, out, sorted, n, cmp_upgrade, details, "The following packages will be upgraded");
			dump_packages(db, out, sorted, n, cmp_reinstall, details, "The following packages will be reinstalled");
			if (download_size) {
				human_size(download_size, hs, sizeof hs);
				apk_msg(out, "Need to download %s of packages.", hs);
			}
			int64_t abs = size_diff;
			const char *what = "additional disk space will be used";
			if (size_diff < 0) {
				abs = -size_diff;
				what = "disk space will be freed";
			}
			human_size((uint64_t)abs, hs, sizeof hs);
			apk_msg(out, "After this operation, %s of %s.", hs, what);
		}
		free(sorted);
	}

	for (size_t k = 0; k < cs->n; k++) {
		st_apk_change *c = &cs->v[k];
		int r = 0;
		if (c->old_pkg && (c->old_pkg->ipkg->broken_files || c->old_pkg->ipkg->broken_script))
			r = 1;
		if (print_change(db, out, c, done.changes, total.changes, digits)) {
			if (c->new_pkg && c->new_pkg->ipkg)
				c->new_pkg->ipkg->repository_tag = c->new_repository_tag;
		}
		errors += r;
		count_change(c, &done);
	}

	set_world(db, world, nworld);

	if (!db->performing_preupgrade) {
		char msg[64];
		if (errors)
			snprintf(msg, sizeof msg, "%d error%s;", errors, errors > 1 ? "s" : "");
		else
			snprintf(msg, sizeof msg, "OK:");
		uint64_t installed_bytes = (uint64_t)((int64_t)db->installed_bytes + size_diff);
		int installed_packages = db->installed_pkgs + pkg_diff;
		human_size(installed_bytes, hs, sizeof hs);
		if (out->verbosity > 1)
			apk_msg(out, "%s %d packages, %zu dirs, %zu files, %s", msg, installed_packages, db->dirs.n,
				db->files.n, hs);
		else
			apk_msg(out, "%s %s in %d packages", msg, hs, installed_packages);
	}
	return errors;
}

int apk_solver_commit(st_apk_db *db, apk_out *out, uint16_t flags, st_apk_dep *world, size_t n)
{
	if (apk_db_check_world(db, out, world, n)) {
		apk_err(out, "Not committing changes due to missing repository tags.");
		return -1;
	}
	struct apk_changeset cs = {0};
	int r = apk_solver_solve(db, flags, world, n, &cs);
	if (r == 0)
		r = apk_commit_changeset(db, out, &cs, world, n);
	else
		apk_print_errors(db, out, &cs, world, n);
	apk_changeset_free(&cs);
	return r;
}

/* ---- error analysis ---- */

#define STATE_PRESENT 0x80000000u
#define STATE_MISSING 0x40000000u
#define STATE_VIRTUAL_ONLY 0x20000000u
#define STATE_INSTALL_IF 0x10000000u
#define STATE_COUNT_MASK 0x0000ffffu

struct print_state {
	st_apk_db *db;
	st_apk_dep *world;
	size_t nworld;
	struct apk_indent i;
	st_buf label;
	bool has_label;
	int num_labels;
	int match;
	st_buf tmp;
};

static void label_start(struct print_state *ps, const char *text)
{
	if (ps->has_label) {
		st_buf l = {0};
		st_buf_printf(&l, "  %s:\n", ps->label.p ? ps->label.p : "");
		ind_line(&ps->i, l.p);
		st_buf_free(&l);
		ps->has_label = false;
		ps->num_labels++;
	}
	if (ps->i.x == 0) {
		st_buf g = {0};
		st_buf_printf(&g, "    %s", text);
		apk_indent_group(&ps->i, 0, g.p);
		st_buf_free(&g);
	}
}

static void label_end(struct print_state *ps) { apk_indent_end(&ps->i); }

static void print_pinning_errors(struct print_state *ps, st_apk_pkg *pkg, int tag)
{
	st_apk_db *db = ps->db;
	if (pkg->ipkg)
		return;
	if (!apk_pkg_available(db, pkg) && !pkg->cached && pkg->filename_ndx == 0) {
		label_start(ps, "masked in:");
		ind_item_str(&ps->i, "--no-network");
	} else if (!((1u << pkg->layer) & db->active_layers)) {
		label_start(ps, "masked in:");
		ind_item_str(&ps->i, "layer");
	} else if (pkg->repos == 0 && pkg->cached) {
		label_start(ps, "masked in:");
		ind_item_str(&ps->i, "cache");
	} else {
		uint16_t mask = (uint16_t)(APK_DEFAULT_PINNING_MASK | (tag >= 0 && tag < 16 ? 1u << tag : 0));
		if (pkg->repos & apk_db_pinning_mask_repos(db, mask))
			return;
		for (int i = 0; i < db->ntags; i++) {
			if (pkg->repos & db->repo_tags[i].allowed_repos) {
				label_start(ps, "masked in:");
				ind_item_str(&ps->i, db->repo_tags[i].tag);
			}
		}
	}
	label_end(ps);
}

static void print_conflicts(struct print_state *ps, st_apk_pkg *pkg)
{
	st_buf *b = &ps->tmp;
	for (uint32_t k = 0; k < pkg->name->providers.n; k++) {
		st_apk_pkg *p = pkg->name->providers.v[k].pkg;
		if (p == pkg || !p->marked)
			continue;
		label_start(ps, "conflicts:");
		apk_pkg_str(p, b);
		ind_item_buf(&ps->i, b);
	}
	for (size_t k = 0; k < pkg->provides.n; k++) {
		st_apk_dep *d = &pkg->provides.v[k];
		bool once = true;
		for (uint32_t j = 0; j < d->name->providers.n; j++) {
			struct apk_provider *p = &d->name->providers.v[j];
			if (!p->pkg->marked)
				continue;
			if (!*d->version && !*p->version)
				continue;
			if (once && p->pkg == pkg && !strcmp(p->version, d->version)) {
				once = false;
				continue;
			}
			label_start(ps, "conflicts:");
			apk_pkg_str(p->pkg, b);
			st_buf_putc(b, '[');
			st_apk_dep_string(d, b);
			st_buf_putc(b, ']');
			ind_item_buf(&ps->i, b);
		}
	}
	label_end(ps);
}

struct matched_dep {
	st_apk_pkg *pkg;
	st_apk_dep *dep;
};

struct mdeps {
	struct matched_dep *v;
	size_t n, cap;
};

static void mdeps_cb(void *ctx, st_apk_pkg *pkg0, st_apk_dep *d0, st_apk_pkg *pkg)
{
	struct mdeps *m = ctx;
	if (m->n == m->cap) {
		m->cap = m->cap ? 2 * m->cap : 16;
		m->v = st_xrealloc(m->v, m->cap * sizeof *m->v);
	}
	m->v[m->n++] = (struct matched_dep){pkg0, d0};
}

static bool mdep_less(const struct matched_dep *m1, const struct matched_dep *m2)
{
	if (m1->pkg && m2->pkg) {
		int r = apk_pkg_cmp_display(m1->pkg, m2->pkg);
		if (r)
			return r < 0;
	}
	return m1->dep->op < m2->dep->op;
}

static void print_mdeps(struct print_state *ps, const char *label, struct mdeps *deps)
{
	if (deps->n == 0)
		return;
	label_start(ps, label);
	/* sort.SliceStable: stable insertion sort. */
	for (size_t i = 1; i < deps->n; i++) {
		struct matched_dep t = deps->v[i];
		size_t j = i;
		while (j > 0 && mdep_less(&t, &deps->v[j - 1])) {
			deps->v[j] = deps->v[j - 1];
			j--;
		}
		deps->v[j] = t;
	}
	st_buf *b = &ps->tmp;
	for (size_t k = 0; k < deps->n; k++) {
		struct matched_dep *m = &deps->v[k];
		if (!m->pkg) {
			st_buf_puts(b, "world[");
			st_apk_dep_string(m->dep, b);
			st_buf_puts(b, ps->db->repo_tags[m->dep->repository_tag].tag);
			st_buf_putc(b, ']');
		} else {
			apk_pkg_str(m->pkg, b);
			st_buf_putc(b, '[');
			st_apk_dep_string(m->dep, b);
			st_buf_putc(b, ']');
		}
		ind_item_buf(&ps->i, b);
	}
	deps->n = 0;
}

static void print_deps(struct print_state *ps, st_apk_pkg *pkg, int match)
{
	const char *label = match & APK_DEP_SATISFIES ? "satisfies:" : "breaks:";
	struct mdeps deps = {0};
	ps->match = match;
	uint32_t m = (uint32_t)match | APK_FOREACH_MARKED | APK_FOREACH_DEP;
	apk_pkg_foreach_matching_dependency(NULL, ps->world, ps->nworld, m | apk_foreach_genid(ps->db), pkg, mdeps_cb,
					    &deps);
	print_mdeps(ps, label, &deps);
	apk_pkg_foreach_reverse_dependency(pkg, m | apk_foreach_genid(ps->db), mdeps_cb, &deps);
	print_mdeps(ps, label, &deps);
	label_end(ps);
	free(deps.v);
}

static void print_broken_deps(struct print_state *ps, struct apk_dep_vec *deps, const char *label)
{
	for (size_t k = 0; k < deps->n; k++) {
		if (!deps->v[k].broken)
			continue;
		label_start(ps, label);
		st_apk_dep_string(&deps->v[k], &ps->tmp);
		ind_item_buf(&ps->i, &ps->tmp);
	}
	label_end(ps);
}

static void set_label(struct print_state *ps, const char *s, size_t n, const char *suffix)
{
	st_buf_reset(&ps->label);
	st_buf_put(&ps->label, s, n);
	st_buf_puts(&ps->label, suffix);
	ps->has_label = true;
}

static void analyze_package(struct print_state *ps, st_apk_pkg *pkg, int tag)
{
	st_buf_reset(&ps->label);
	apk_pkg_str(pkg, &ps->label);
	ps->has_label = true;
	if (pkg->uninstallable) {
		label_start(ps, "error:");
		ind_item_str(&ps->i, "uninstallable");
		label_end(ps);
		if (!apk_db_arch_compatible(ps->db, pkg->arch)) {
			label_start(ps, "arch:");
			ind_item_str(&ps->i, pkg->arch);
			label_end(ps);
		}
		print_broken_deps(ps, &pkg->depends, "depends:");
		print_broken_deps(ps, &pkg->provides, "provides:");
		print_broken_deps(ps, &pkg->install_if, "install_if:");
	}
	print_pinning_errors(ps, pkg, tag);
	print_conflicts(ps, pkg);
	print_deps(ps, pkg, APK_DEP_CONFLICTS);
	if (!ps->has_label)
		print_deps(ps, pkg, APK_DEP_SATISFIES);
}

static void analyze_missing_name(struct print_state *ps, st_apk_name *name)
{
	st_apk_db *db = ps->db;
	st_buf *b = &ps->tmp;
	if (name->providers.n) {
		set_label(ps, name->name, name->len, " (virtual)");
		label_start(ps, "note:");
		ind_words(&ps->i, "please select one of the 'provided by' packages explicitly");
		label_end(ps);

		label_start(ps, "provided by:");
		for (uint32_t k = 0; k < name->providers.n; k++)
			name->providers.v[k].pkg->name->state_int++;
		for (uint32_t k = 0; k < name->providers.n; k++) {
			st_apk_pkg *p0 = name->providers.v[k].pkg;
			st_apk_name *name0 = p0->name;
			uint32_t refs = (uint32_t)name0->state_int & STATE_COUNT_MASK;
			if (refs == name0->providers.n) {
				apk_indent_item(&ps->i, name0->name, name0->len);
				name0->state_int = (int)((uint32_t)name0->state_int & ~STATE_COUNT_MASK);
			} else if (refs > 0) {
				apk_pkg_str(p0, b);
				ind_item_buf(&ps->i, b);
				name0->state_int--;
			}
		}
		label_end(ps);
	} else {
		set_label(ps, name->name, name->len, " (no such package)");
	}

	label_start(ps, "required by:");
	for (size_t k = 0; k < ps->nworld; k++) {
		st_apk_dep *d0 = &ps->world[k];
		if (d0->name != name || apk_dep_conflict(d0))
			continue;
		st_buf_puts(b, "world[");
		st_apk_dep_string(d0, b);
		st_buf_puts(b, db->repo_tags[d0->repository_tag].tag);
		st_buf_putc(b, ']');
		ind_item_buf(&ps->i, b);
	}
	uint32_t genid = apk_foreach_genid(db);
	struct apk_name_vec *rd = apk_name_rdepends(name);
	for (uint32_t r = 0; r < rd->n; r++) {
		st_apk_name *name0 = rd->v[r];
		bool next_name = false;
		for (uint32_t k = 0; k < name0->providers.n && !next_name; k++) {
			st_apk_pkg *p0 = name0->providers.v[k].pkg;
			if (!p0->marked)
				continue;
			if (p0->foreach_genid == genid)
				continue;
			p0->foreach_genid = genid;
			for (size_t j = 0; j < p0->depends.n; j++) {
				st_apk_dep *d0 = &p0->depends.v[j];
				if (d0->name != name || apk_dep_conflict(d0))
					continue;
				apk_pkg_str(p0, b);
				st_buf_putc(b, '[');
				st_apk_dep_string(d0, b);
				st_buf_putc(b, ']');
				ind_item_buf(&ps->i, b);
				next_name = true;
				break;
			}
		}
	}
	label_end(ps);
}

static void analyze_deps(struct print_state *ps, st_apk_dep *deps, size_t n)
{
	for (size_t k = 0; k < n; k++) {
		st_apk_dep *d0 = &deps[k];
		st_apk_name *name0 = d0->name;
		if (apk_dep_conflict(d0))
			continue;
		if ((uint32_t)name0->state_int & (STATE_INSTALL_IF | STATE_PRESENT | STATE_MISSING))
			continue;
		name0->state_int = (int)((uint32_t)name0->state_int | STATE_MISSING);
		analyze_missing_name(ps, name0);
	}
}

static void err_discover_name(st_apk_name *name, uint32_t pkg_state);

static void err_discover_deps(st_apk_dep *deps, size_t n)
{
	for (size_t k = 0; k < n; k++) {
		if (apk_dep_conflict(&deps[k]))
			continue;
		err_discover_name(deps[k].name, STATE_PRESENT);
	}
}

static void err_discover_reverse_iif(st_apk_name *name)
{
	struct apk_name_vec *ri = apk_name_rinstall_if(name);
	for (uint32_t r = 0; r < ri->n; r++) {
		st_apk_name *name0 = ri->v[r];
		for (uint32_t k = 0; k < name0->providers.n; k++) {
			st_apk_pkg *pkg = name0->providers.v[k].pkg;
			if (!pkg->marked || pkg->install_if.n == 0)
				continue;
			bool ok = true;
			for (size_t j = 0; j < pkg->install_if.n; j++) {
				st_apk_dep *d = &pkg->install_if.v[j];
				bool present = ((uint32_t)d->name->state_int & (STATE_PRESENT | STATE_INSTALL_IF)) != 0;
				if (apk_dep_conflict(d) == present) {
					ok = false;
					break;
				}
			}
			if (ok) {
				err_discover_name(pkg->name, STATE_INSTALL_IF);
				for (size_t j = 0; j < pkg->provides.n; j++)
					err_discover_name(pkg->provides.v[j].name, STATE_INSTALL_IF);
			}
		}
	}
}

static bool is_name_concrete(const st_apk_pkg *pkg, const st_apk_name *name)
{
	if (pkg->name == name)
		return true;
	for (size_t k = 0; k < pkg->provides.n; k++) {
		const st_apk_dep *d = &pkg->provides.v[k];
		if (d->name != name || !*d->version)
			continue;
		return true;
	}
	return false;
}

static void err_discover_name(st_apk_name *name, uint32_t pkg_state)
{
	for (uint32_t k = 0; k < name->providers.n; k++) {
		st_apk_pkg *pkg = name->providers.v[k].pkg;
		uint32_t state = pkg_state;
		if (!pkg->marked)
			continue;
		if ((state == STATE_PRESENT || state == STATE_INSTALL_IF) && pkg->provider_priority == 0 &&
		    !is_name_concrete(pkg, name))
			state = STATE_VIRTUAL_ONLY;
		if ((uint32_t)pkg->state_int & state)
			continue;
		pkg->state_int = (int)((uint32_t)pkg->state_int | state);
		pkg->name->state_int = (int)((uint32_t)pkg->name->state_int | state);
		for (size_t j = 0; j < pkg->provides.n; j++) {
			st_apk_dep *d = &pkg->provides.v[j];
			uint32_t dep_state = state;
			if (dep_state == STATE_INSTALL_IF && !*d->version)
				dep_state = STATE_VIRTUAL_ONLY;
			d->name->state_int = (int)((uint32_t)d->name->state_int | dep_state);
		}
		err_discover_deps(pkg->depends.v, pkg->depends.n);
		if (state == STATE_PRESENT || state == STATE_INSTALL_IF) {
			err_discover_reverse_iif(pkg->name);
			for (size_t j = 0; j < pkg->provides.n; j++)
				err_discover_reverse_iif(pkg->provides.v[j].name);
		}
	}
}

void apk_print_errors(st_apk_db *db, apk_out *out, struct apk_changeset *cs, st_apk_dep *world, size_t n)
{
	for (size_t k = 0; k < cs->n; k++)
		if (cs->v[k].new_pkg)
			cs->v[k].new_pkg->marked = true;
	err_discover_deps(world, n);
	struct print_state ps = {.db = db, .world = world, .nworld = n};
	apk_err(out, "unable to select packages:");
	ps.i = (struct apk_indent){.out = out, .err = true};
	analyze_deps(&ps, world, n);
	for (size_t k = 0; k < cs->n; k++) {
		st_apk_pkg *pkg = cs->v[k].new_pkg;
		if (!pkg)
			continue;
		analyze_package(&ps, pkg, cs->v[k].new_repository_tag);
		analyze_deps(&ps, pkg->depends.v, pkg->depends.n);
	}
	if (ps.num_labels == 0)
		ind_line(&ps.i, "Huh? Error reporter did not find the broken constraints.\n");
	st_buf_free(&ps.label);
	st_buf_free(&ps.tmp);
}

/* ---- InstallWorld ---- */

static st_apk_lines split_lines(const st_buf *b)
{
	st_apk_lines l = {0};
	size_t n = b->n;
	if (n && b->p[n - 1] == '\n')
		n--;
	if (n == 0)
		return l;
	const char *p = b->p, *end = b->p + n;
	for (;;) {
		const char *nl = memchr(p, '\n', (size_t)(end - p));
		size_t len = nl ? (size_t)(nl - p) : (size_t)(end - p);
		l.v = st_xrealloc(l.v, (l.n + 1) * sizeof *l.v);
		l.v[l.n++] = st_xstrndup(p, len);
		if (!nl)
			break;
		p = nl + 1;
	}
	return l;
}

void st_apk_install_world(st_apk_db *db, const char *const *world, size_t n, st_apk_install_result *res)
{
	memset(res, 0, sizeof *res);
	st_buf ob = {0}, eb = {0};
	apk_out out = {.verbosity = 1, .out = &ob, .err = &eb, .width = 50};
	struct apk_dep_vec deps = {0};
	for (size_t i = 0; i < db->world.n; i++)
		apk_dep_vec_push(db, &deps, &db->world.v[i]);
	for (size_t i = 0; i < n; i++) {
		st_apk_dep dep;
		if (!st_apk_db_parse_dep(db, world[i], true, &dep)) {
			apk_err(&out, "'%s' is not a valid world dependency, format is name(@tag)([<>~=]version)", world[i]);
			goto done;
		}
		apk_deps_add(db, &deps, &dep);
		apk_solver_set_name_flags(dep.name, 0, 0);
	}
	if (apk_db_check_world(db, &out, deps.v, deps.n)) {
		apk_err(&out, "Not committing changes due to missing repository tags.");
		goto done;
	}
	struct apk_changeset cs = {0};
	int r = apk_solver_solve(db, 0, deps.v, deps.n, &cs);
	if (r != 0) {
		apk_print_errors(db, &out, &cs, deps.v, deps.n);
		apk_changeset_free(&cs);
		goto done;
	}
	r = apk_commit_changeset(db, &out, &cs, deps.v, deps.n);
	res->changes = cs.v;
	res->nchanges = cs.n;
	if (deps.n) {
		res->world = st_xmalloc(deps.n * sizeof *res->world);
		memcpy(res->world, deps.v, deps.n * sizeof *res->world);
	}
	res->nworld = deps.n;
	res->out = split_lines(&ob);
	res->ok = r == 0;
done:
	res->err = split_lines(&eb);
	st_buf_free(&ob);
	st_buf_free(&eb);
}

void st_apk_install_result_free(st_apk_install_result *res)
{
	free(res->changes);
	free(res->world);
	st_apk_lines_free(&res->out);
	st_apk_lines_free(&res->err);
	memset(res, 0, sizeof *res);
}
