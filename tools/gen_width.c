/* gen_width.c - generates src/width_table.c from the Unicode Character
 * Database (same tables as worktrees/go/term/gen_width.go, plus the
 * Mn/Me/Cf table that Go takes from its unicode package):
 *
 *	cc -std=c17 -O2 -o build/gen_width tools/gen_width.c
 *	build/gen_width [EastAsianWidth.txt emoji-data.txt UnicodeData.txt] > src/width_table.c
 *
 * Defaults: /usr/share/unicode/{EastAsianWidth.txt,emoji/emoji-data.txt,
 * UnicodeData.txt} (Debian/Ubuntu package unicode-data). Go's unicode
 * package is Unicode 15.0.0, so for identical widths the committed table
 * is generated with the system 14.0.0 EastAsianWidth/emoji-data (as Go's
 * gen_width.go) and
 * https://www.unicode.org/Public/15.0.0/ucd/UnicodeData.txt saved as
 * UnicodeData-15.0.0.txt (the file name goes into the banner).
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NCP 0x110000

static unsigned char wide[NCP], emoji[NCP], zero[NCP];

static FILE *open_or_die(const char *path)
{
	FILE *f = fopen(path, "r");
	if (!f) {
		perror(path);
		exit(1);
	}
	return f;
}

static char *trim(char *s)
{
	while (*s == ' ' || *s == '\t')
		s++;
	size_t n = strlen(s);
	while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\n' || s[n - 1] == '\r'))
		s[--n] = '\0';
	return s;
}

/* Calls f(lo, hi, value) for every "XXXX..YYYY ; value # ..." line; the
 * file's version ("# Name-V.txt" header) goes to version. */
static void parse(const char *path, void (*f)(uint32_t, uint32_t, const char *), char *version, size_t vn)
{
	FILE *file = open_or_die(path);
	char line[1024];
	if (version)
		version[0] = '\0';
	while (fgets(line, sizeof line, file)) {
		size_t n = strlen(line);
		while (n && (line[n - 1] == '\n' || line[n - 1] == '\r'))
			line[--n] = '\0';
		if (version && !version[0] && !strncmp(line, "# ", 2) && n > 6 && !strcmp(line + n - 4, ".txt"))
			snprintf(version, vn, "%.100s", line + 2);
		char *hash = strchr(line, '#');
		if (hash)
			*hash = '\0';
		char *semi = strchr(line, ';');
		if (!semi)
			continue;
		*semi = '\0';
		char *cp = trim(line), *val = trim(semi + 1);
		char *end;
		unsigned long lo = strtoul(cp, &end, 16), hi = lo;
		if (end == cp)
			continue;
		if (!strncmp(end, "..", 2)) {
			char *b = end + 2;
			hi = strtoul(b, &end, 16);
			if (end == b)
				continue;
		}
		if (*trim(end) || lo > hi || hi >= NCP)
			continue;
		f((uint32_t)lo, (uint32_t)hi, val);
	}
	fclose(file);
}

static void on_eaw(uint32_t lo, uint32_t hi, const char *v)
{
	if (!strcmp(v, "W") || !strcmp(v, "F"))
		memset(wide + lo, 1, hi - lo + 1);
}

static void on_emoji(uint32_t lo, uint32_t hi, const char *v)
{
	if (!strcmp(v, "Emoji_Presentation"))
		memset(wide + lo, 1, hi - lo + 1);
	else if (!strcmp(v, "Emoji"))
		memset(emoji + lo, 1, hi - lo + 1);
}

/* UnicodeData.txt: "XXXX;name;Gc;..."; ranges are "<..., First>" then
 * "<..., Last>" lines. */
static void parse_unicode_data(const char *path)
{
	FILE *file = open_or_die(path);
	char line[1024];
	long first = -1;
	while (fgets(line, sizeof line, file)) {
		char *f1 = strchr(line, ';');
		char *f2 = f1 ? strchr(f1 + 1, ';') : NULL;
		char *f3 = f2 ? strchr(f2 + 1, ';') : NULL;
		if (!f3)
			continue;
		unsigned long cp = strtoul(line, NULL, 16);
		if (cp >= NCP)
			continue;
		*f2 = '\0';
		*f3 = '\0';
		const char *name = f1 + 1, *gc = f2 + 1;
		size_t nl = strlen(name);
		unsigned long lo = cp;
		if (nl > 6 && !strcmp(name + nl - 6, "First>")) {
			first = (long)cp;
			continue;
		}
		if (nl > 5 && !strcmp(name + nl - 5, "Last>") && first >= 0)
			lo = (unsigned long)first;
		first = -1;
		bool z = !strcmp(gc, "Mn") || !strcmp(gc, "Me") || !strcmp(gc, "Cf");
		if (z)
			for (unsigned long r = lo; r <= cp; r++)
				zero[r] = r != 0xad;
	}
	fclose(file);
}

static void emit(const char *name, const char *doc, const unsigned char *set)
{
	printf("/* %s */\nconst st_width_range %s[] = {\n", doc, name);
	size_t count = 0;
	for (uint32_t r = 0; r < NCP;) {
		if (!set[r]) {
			r++;
			continue;
		}
		uint32_t lo = r;
		while (r < NCP && set[r])
			r++;
		printf("%s{0x%04x, 0x%04x},%s", count % 4 == 0 ? "\t" : "", (unsigned)lo, (unsigned)(r - 1),
		       count % 4 == 3 ? "\n" : " ");
		count++;
	}
	if (count % 4)
		printf("\n");
	printf("};\nconst size_t %s_len = %zu;\n\n", name, count);
}

int main(int argc, char **argv)
{
	const char *eaw = "/usr/share/unicode/EastAsianWidth.txt";
	const char *emo = "/usr/share/unicode/emoji/emoji-data.txt";
	const char *ucd = "/usr/share/unicode/UnicodeData.txt";
	if (argc > 3) {
		eaw = argv[1];
		emo = argv[2];
		ucd = argv[3];
	}
	char v1[128], v2[128];
	parse(eaw, on_eaw, v1, sizeof v1);
	parse(emo, on_emoji, v2, sizeof v2);
	parse_unicode_data(ucd);
	/* Regional indicators are East Asian Width N, yet terminals draw a flag
	 * (a pair) in 2 cells or each indicator in 2: counting 2 each is never
	 * narrower than the terminal. */
	memset(wide + 0x1f1e6, 1, 0x1f1ff - 0x1f1e6 + 1);
	/* Text-default emoji: non-ASCII Emoji=Yes that are not wide. */
	for (uint32_t r = 0; r < NCP; r++)
		emoji[r] = emoji[r] && !wide[r] && r >= 0x80;

	const char *ucd_name = strrchr(ucd, '/') ? strrchr(ucd, '/') + 1 : ucd;
	printf("/* Code generated by tools/gen_width.c from %s, %s and %s; DO NOT EDIT. */\n\n", v1, v2, ucd_name);
	printf("#include \"width_table.h\"\n\n");
	emit("st_wide_table", "East Asian Width W and F, Emoji_Presentation=Yes, regional indicators.", wide);
	emit("st_text_emoji_table",
	     "non-ASCII Emoji=Yes characters drawn in 1 cell by default; U+FE0F after one selects the 2-cell emoji "
	     "presentation.",
	     emoji);
	emit("st_zero_table", "General_Category Mn, Me and Cf (except U+00AD): no cell of their own.", zero);
	return 0;
}
