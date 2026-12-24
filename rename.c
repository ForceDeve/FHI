/*
 * FHI - ForceDev's Hybrid Interface
 * Copyright (c) 2026 ForceDev (https://github.com/ForceDeve)
 * Licensed under the FHI License, see the LICENSE file.
 */

#include "rename.h"

#include <string.h>

/* A pattern that backtracks forever must not freeze the window while it is being typed */
#define LIMITS "(*LIMIT_MATCH=20000)"

typedef struct {
	GRegex *regex;     /* s/regex/to/   (NULL: one of the other two) */
	char *to;          /* in GRegex's replacement syntax */
	gboolean all;      /* every match, not only the first */
	char *from_text;   /* plain text */
	gboolean last;
	guchar *map;       /* y/abc/xyz/: 256 bytes */
} Step;

struct FhiRenamer { GPtrArray *steps; };

static void
step_free(gpointer p)
{
	Step *s = p;
	if (s->regex) g_regex_unref(s->regex);
	g_free(s->to);
	g_free(s->from_text);
	g_free(s->map);
	g_free(s);
}

static FhiRenamer *
renamer_new(void)
{
	FhiRenamer *r = g_new0(FhiRenamer, 1);
	r->steps = g_ptr_array_new_with_free_func(step_free);
	return r;
}

void
fhi_renamer_free(FhiRenamer *r)
{
	if (r == NULL) return;
	g_ptr_array_unref(r->steps);
	g_free(r);
}

/* One more step. FALSE: the pattern or the replacement is wrong. */
static gboolean
add_regex(FhiRenamer *r, const char *pattern, char *to /* taken */, GRegexCompileFlags flags, gboolean all)
{
	char *limited = g_strconcat(LIMITS, pattern, NULL);
	GRegex *re = to && g_regex_check_replacement(to, NULL, NULL) ? g_regex_new(limited, flags, 0, NULL) : NULL;
	g_free(limited);
	if (re == NULL) {
		g_free(to);
		return FALSE;
	}
	Step *s = g_new0(Step, 1);
	s->regex = re;
	s->to = to;
	s->all = all;
	g_ptr_array_add(r->steps, s);
	return TRUE;
}

/* ---- perl: s/a/b/g  y/a/b/ ------------------------------------------------ */

/* The text up to the delimiter `close`; *p ends up behind it. NULL: it never comes. */
static char *
delimited(const char **p, char open, char close)
{
	GString *out = g_string_new(NULL);
	int depth = 0;
	for (const char *c = *p; *c; c++) {
		if (*c == '\\' && c[1]) {
			if (c[1] != close || g_ascii_isalnum(close)) g_string_append_c(out, '\\');
			g_string_append_c(out, *++c);
			continue;
		}
		if (*c == close && depth == 0) {
			*p = c + 1;
			return g_string_free(out, FALSE);
		}
		if (open != close && *c == open) depth++;
		if (open != close && *c == close) depth--;
		g_string_append_c(out, *c);
	}
	g_string_free(out, TRUE);
	return NULL;
}

/* Perl's replacement -> GRegex's: $1 ${1} $& become \g<1> \g<0>. NULL: holds a variable. */
static char *
perl_replacement(const char *s)
{
	GString *out = g_string_new(NULL);
	for (const char *c = s; *c; c++) {
		if (*c == '$') {
			gboolean brace = c[1] == '{';
			const char *d = c + 1 + brace;
			if (*d == '&' && !brace) {
				g_string_append(out, "\\g<0>");
				c = d;
			} else if (g_ascii_isdigit(*d)) {
				int n = 0;
				for (; g_ascii_isdigit(*d) && n < 100; d++) n = n * 10 + (*d - '0');
				if (brace && *d != '}') goto no;
				g_string_append_printf(out, "\\g<%d>", n);
				c = brace ? d : d - 1;
			} else goto no;
		} else if (*c == '@') {
			goto no;
		} else if (*c == '\\' && c[1]) {
			c++;
			if (strchr("ULEulnt0123456789", *c)) g_string_append_c(out, '\\');
			else if (*c == '\\') g_string_append_c(out, '\\');
			g_string_append_c(out, *c);
		} else if (*c == '\\') {
			goto no;
		} else {
			g_string_append_c(out, *c);
		}
	}
	return g_string_free(out, FALSE);
no:
	g_string_free(out, TRUE);
	return NULL;
}

/* "A-Z_" -> every character of it (at most 256), NULL if it is not plain ASCII */
static GString *
char_list(const char *s)
{
	GString *out = g_string_new(NULL);
	for (const char *c = s; *c; c++) {
		if (*c == '\\' && c[1]) c++;
		if ((guchar)*c >= 0x80) {
			g_string_free(out, TRUE);
			return NULL;
		}
		if (c[1] == '-' && c[2] && (guchar)c[2] >= (guchar)*c && (guchar)c[2] < 0x80) {
			for (int k = *c; k <= c[2]; k++) g_string_append_c(out, (char)k);
			c += 2;
		} else {
			g_string_append_c(out, *c);
		}
	}
	return out;
}

static gboolean
add_map(FhiRenamer *r, const char *from, const char *to)
{
	GString *a = char_list(from), *b = char_list(to);
	gboolean ok = a && b && a->len > 0;
	if (ok) {
		Step *s = g_new0(Step, 1);
		s->map = g_new(guchar, 256);
		for (int i = 0; i < 256; i++) s->map[i] = (guchar)i;
		for (gsize i = a->len; i-- > 0; )   /* the first mention counts, so it is written last */
			s->map[(guchar)a->str[i]] = b->len == 0 ? (guchar)a->str[i] : (guchar)b->str[MIN(i, b->len - 1)];
		g_ptr_array_add(r->steps, s);
	}
	if (a) g_string_free(a, TRUE);
	if (b) g_string_free(b, TRUE);
	return ok;
}

static char
closing(char open)
{
	return open == '{' ? '}' : open == '(' ? ')' : open == '[' ? ']' : open == '<' ? '>' : open;
}

FhiRenamer *
fhi_renamer_perl(const char *rule)
{
	FhiRenamer *r = renamer_new();
	const char *p = rule;
	gboolean ok = TRUE;
	while (ok) {
		while (g_ascii_isspace(*p) || *p == ';') p++;
		if (*p == '\0') break;
		gboolean map = *p == 'y' || g_str_has_prefix(p, "tr");
		if (!map && *p != 's') { ok = FALSE; break; }
		p += p[0] == 't' ? 2 : 1;
		char open = *p, close = closing(open);
		if (open == '\0' || g_ascii_isalnum(open) || g_ascii_isspace(open)) { ok = FALSE; break; }
		p++;
		char *a = delimited(&p, open, close), *b = NULL;
		if (a && open != close) {   /* s{a}{b} */
			while (g_ascii_isspace(*p)) p++;
			if (*p) {
				open = *p++;
				close = closing(open);
			}
		}
		if (a) b = delimited(&p, open, close);
		if (b == NULL) {
			ok = FALSE;
		} else {
			GRegexCompileFlags flags = 0;
			gboolean all = FALSE;
			for (; g_ascii_isalpha(*p); p++) {
				if (map) ok = FALSE;
				else if (*p == 'g') all = TRUE;
				else if (*p == 'i') flags |= G_REGEX_CASELESS;
				else if (*p == 'x') flags |= G_REGEX_EXTENDED;
				else if (*p == 's') flags |= G_REGEX_DOTALL;
				else if (*p == 'm') flags |= G_REGEX_MULTILINE;
				else ok = FALSE;   /* e: perl code */
			}
			if (ok) ok = map ? add_map(r, a, b) : add_regex(r, a, perl_replacement(b), flags, all);
		}
		g_free(a);
		g_free(b);
	}
	if (!ok || r->steps->len == 0) {
		fhi_renamer_free(r);
		return NULL;
	}
	return r;
}

FhiRenamer *
fhi_renamer_text(const char *from, const char *to, gboolean all, gboolean last)
{
	if (from[0] == '\0') return NULL;
	FhiRenamer *r = renamer_new();
	Step *s = g_new0(Step, 1);
	s->from_text = g_strdup(from);
	s->to = g_strdup(to);
	s->all = all;
	s->last = last;
	g_ptr_array_add(r->steps, s);
	return r;
}

/* ---- wildcards ------------------------------------------------------------- */

FhiRenamer *
fhi_renamer_glob(const char *from, const char *to, char mark, gboolean every, gboolean wild_to)
{
	GString *re = g_string_new("^");
	int groups = 0, depth = 0;
	gboolean ok = TRUE;
	for (const char *c = from; *c && ok; c++) {
		switch (*c) {
		case '(':
			if (every) { ok = FALSE; break; }
			g_string_append_c(re, '(');
			groups++;
			depth++;
			break;
		case ')':
			if (depth-- <= 0) { ok = FALSE; break; }
			g_string_append_c(re, ')');
			break;
		case '*':
			if (c[1] == '*') { ok = FALSE; break; }
			g_string_append(re, every ? "(.*)" : ".*");
			if (every) groups++;
			break;
		case '?':
			g_string_append(re, every ? "(.)" : ".");
			if (every) groups++;
			break;
		case '[': {
			const char *end = strchr(c + 2 > from + strlen(from) ? c : c + 2, ']');
			if (end == NULL) { ok = FALSE; break; }
			g_string_append(re, every ? "([" : "[");
			if (every) groups++;
			c++;
			if (*c == '!' || *c == '^') {
				g_string_append_c(re, '^');
				c++;
			}
			for (; c < end; c++) {
				if (*c == '\\' || *c == '[') g_string_append_c(re, '\\');
				g_string_append_c(re, *c);
			}
			g_string_append(re, every ? "])" : "]");
			c = end;
			break;
		}
		case '/': case '#': case '~': case '<': case '|':
			ok = FALSE;   /* other folders, zsh's extended globs */
			break;
		case '\\':
			if (c[1]) c++;
			/* fallthrough */
		default: {
			char one[2] = { *c, '\0' };
			char *esc = g_regex_escape_string(one, 1);
			g_string_append(re, (guchar)*c >= 0x80 ? one : esc);
			g_free(esc);
		}
		}
	}
	g_string_append(re, "$");

	GString *out = g_string_new(NULL);
	int next = 1;
	for (const char *c = to; *c && ok; c++) {
		gboolean brace = c[0] == mark && c[1] == '{';
		if (c[0] == mark && g_ascii_isdigit(c[1 + brace])) {
			c += 1 + brace;
			int n = 0;
			for (; g_ascii_isdigit(*c) && n < 100; c++) n = n * 10 + (*c - '0');
			if ((brace && *c != '}') || n > groups) ok = FALSE;
			g_string_append_printf(out, "\\g<%d>", n);
			if (!brace) c--;
			if (*c == '\0') break;
		} else if (mark == '$' && g_str_has_prefix(c, "$f") && !g_ascii_isalnum(c[2]) && c[2] != '_' && c[2] != ':') {
			g_string_append(out, "\\g<0>");
			c++;
		} else if (mark == '$' && *c == '$') {
			ok = FALSE;
		} else if (wild_to && (*c == '*' || *c == '?')) {
			if (next > groups) ok = FALSE;
			g_string_append_printf(out, "\\g<%d>", next++);
		} else {
			if (*c == '\\') g_string_append_c(out, '\\');
			g_string_append_c(out, *c);
		}
	}
	FhiRenamer *r = NULL;
	if (ok && depth == 0 && out->len > 0) {
		r = renamer_new();
		if (!add_regex(r, re->str, g_strdup(out->str), G_REGEX_DOTALL, FALSE)) {
			fhi_renamer_free(r);
			r = NULL;
		}
	}
	g_string_free(re, TRUE);
	g_string_free(out, TRUE);
	return r;
}

/* ---- applying it ----------------------------------------------------------- */

static char *
step_apply(const Step *s, const char *name)
{
	if (s->map) {
		char *out = g_strdup(name);
		for (char *c = out; *c; c++) *c = (char)s->map[(guchar)*c];
		return out;
	}
	if (s->from_text) {
		GString *out = g_string_new(name);
		if (s->all) {
			g_string_free(out, TRUE);
			char **parts = g_strsplit(name, s->from_text, -1);
			char *joined = g_strjoinv(s->to, parts);
			g_strfreev(parts);
			return joined;
		}
		char *at = s->last ? g_strrstr(out->str, s->from_text) : strstr(out->str, s->from_text);
		if (at) {
			gssize pos = at - out->str;
			g_string_erase(out, pos, (gssize)strlen(s->from_text));
			g_string_insert(out, pos, s->to);
		}
		return g_string_free(out, FALSE);
	}
	if (s->all) return g_regex_replace(s->regex, name, -1, 0, s->to, 0, NULL);

	GMatchInfo *mi = NULL;
	char *out = NULL;
	if (g_regex_match(s->regex, name, 0, &mi)) {
		int a, b;
		char *mid = g_match_info_expand_references(mi, s->to, NULL);
		if (mid && g_match_info_fetch_pos(mi, 0, &a, &b))
			out = g_strdup_printf("%.*s%s%s", a, name, mid, name + b);
		g_free(mid);
	}
	if (mi) g_match_info_unref(mi);
	return out ? out : g_strdup(name);
}

char *
fhi_renamer_apply(const FhiRenamer *r, const char *name)
{
	if (!g_utf8_validate(name, -1, NULL)) return NULL;
	char *now = g_strdup(name);
	for (guint i = 0; i < r->steps->len && now; i++) {
		char *next = step_apply(r->steps->pdata[i], now);
		g_free(now);
		now = next;
	}
	if (now && (strcmp(now, name) == 0 || *now == '\0' || !g_utf8_validate(now, -1, NULL))) g_clear_pointer(&now, g_free);
	return now;
}
