/*
 * FHI - ForceDev's Hybrid Interface
 * Copyright (c) 2026 ForceDev (https://github.com/ForceDeve)
 * Licensed under the FHI License, see the LICENSE file.
 */

#include "links.h"

#include <string.h>

/* PCRE2's own header is not worth a dependency for these */
#define RE_CASELESS  0x00000008u
#define RE_MULTILINE 0x00000400u   /* VTE insists on it */

/*
 * An address goes on up to a space or quote, but does not end with punctuation: in
 * "see https://example.com/a." the dot belongs to the sentence. A ) only counts if its ( does too.
 */
#define IN_URL   "[^\\s\\x00-\\x1f<>\"'`{}|\\\\^()\\[\\]]"
#define END_URL  "[^\\s\\x00-\\x1f<>\"'`{}|\\\\^()\\[\\].,;:!?]"
#define TAIL     "(?:(?:" IN_URL "|\\(" IN_URL "*\\)|\\[" IN_URL "*\\])*(?:" END_URL "|\\(" IN_URL "*\\)|\\[" IN_URL "*\\]))"

static const char *const patterns[] = {
	"\\b(?:https?|ftps?)://" TAIL,
	"\\bfile:///" TAIL,
	"\\bmailto:[\\w.+-]+@[\\w-]+(?:\\.[\\w-]+)+",
	"(?<![\\w./@-])www\\.[\\w-]+\\.[a-z]{2,}(?:[/:?]" TAIL ")?",
};

typedef struct {
	FhiLinkFunc func;
	gpointer data;
} Links;

/* Only what is safe to open with a click: never, say, a settings: or a javascript: address */
static gboolean
may_open(const char *uri)
{
	static const char *const schemes[] = { "http", "https", "ftp", "ftps", "file", "mailto" };
	char *scheme = g_uri_parse_scheme(uri);
	gboolean yes = FALSE;
	for (guint i = 0; scheme && i < G_N_ELEMENTS(schemes) && !yes; i++) yes = g_ascii_strcasecmp(scheme, schemes[i]) == 0;
	g_free(scheme);
	return yes;
}

/* The link at this place (new string), NULL if there is none */
static char *
link_at(VteTerminal *t, double x, double y)
{
	char *uri = vte_terminal_check_hyperlink_at(t, x, y);
	if (uri == NULL) {
		int tag;
		uri = vte_terminal_check_match_at(t, x, y, &tag);
		if (uri && g_ascii_strncasecmp(uri, "www.", 4) == 0) {
			char *full = g_strconcat("https://", uri, NULL);
			g_free(uri);
			uri = full;
		}
	}
	if (uri && !may_open(uri)) g_clear_pointer(&uri, g_free);
	return uri;
}

static void
on_pressed(GtkGestureClick *gesture, int n, double x, double y, gpointer user_data)
{
	Links *l = user_data;
	GdkModifierType mods = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(gesture));
	if (n != 1 || !(mods & GDK_CONTROL_MASK)) return;
	char *uri = link_at(VTE_TERMINAL(gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(gesture))), x, y);
	if (uri == NULL) return;
	/* ours: no selection, and nothing for the program in the terminal */
	gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
	l->func(uri, l->data);
	g_free(uri);
}

/* Where it leads, which the text of a link need not say */
static gboolean
on_tooltip(GtkWidget *terminal, int x, int y, gboolean keyboard, GtkTooltip *tip, gpointer user_data)
{
	char *uri = keyboard ? NULL : link_at(VTE_TERMINAL(terminal), x, y);
	if (uri == NULL) return FALSE;
	gsize len = strlen(uri);
	char *valid = g_utf8_make_valid(uri, (gssize)MIN(len, 200));
	char *text = g_strdup_printf("%s%s\nCtrl+click to open", valid, len > 200 ? "…" : "");
	gtk_tooltip_set_text(tip, text);
	g_free(text);
	g_free(valid);
	g_free(uri);
	return TRUE;
}

static void
links_free(gpointer data, GClosure *closure)
{
	g_free(data);
}

void
fhi_links_attach(VteTerminal *terminal, FhiLinkFunc func, gpointer user_data)
{
	vte_terminal_set_allow_hyperlink(terminal, TRUE);
	for (guint i = 0; i < G_N_ELEMENTS(patterns); i++) {
		GError *error = NULL;
		VteRegex *re = vte_regex_new_for_match(patterns[i], -1, RE_CASELESS | RE_MULTILINE, &error);
		if (re == NULL) {
			g_printerr("fhi: links: %s\n", error->message);
			g_error_free(error);
			continue;
		}
		int tag = vte_terminal_match_add_regex(terminal, re, 0);
		vte_terminal_match_set_cursor_name(terminal, tag, "pointer");
		vte_regex_unref(re);
	}

	Links *l = g_new0(Links, 1);
	l->func = func;
	l->data = user_data;
	GtkGesture *click = gtk_gesture_click_new();
	gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), GDK_BUTTON_PRIMARY);
	gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(click), GTK_PHASE_CAPTURE);   /* before VTE sees it */
	g_signal_connect_data(click, "pressed", G_CALLBACK(on_pressed), l, links_free, 0);
	gtk_widget_add_controller(GTK_WIDGET(terminal), GTK_EVENT_CONTROLLER(click));
	gtk_widget_set_has_tooltip(GTK_WIDGET(terminal), TRUE);
	g_signal_connect(terminal, "query-tooltip", G_CALLBACK(on_tooltip), NULL);
}
