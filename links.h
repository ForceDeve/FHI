/*
 * FHI - ForceDev's Hybrid Interface
 * Copyright (c) 2026 ForceDev (https://github.com/ForceDeve)
 * Licensed under the FHI License, see the LICENSE file.
 */

/*
 * Links in the terminal: addresses in the text, and the ones programs mark (`ls --hyperlink`,
 * gcc, systemctl...). Ctrl+click opens one.
 */
#ifndef FHI_LINKS_H
#define FHI_LINKS_H

#include <vte/vte.h>

typedef void (*FhiLinkFunc)(const char *uri, gpointer user_data);

/* Make the links in `terminal` work; `func` is called with the one that is opened */
void fhi_links_attach(VteTerminal *terminal, FhiLinkFunc func, gpointer user_data);

#endif
