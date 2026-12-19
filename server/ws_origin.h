#ifndef WS_ORIGIN_H
#define WS_ORIGIN_H

/*
 * Cross-site websocket hijacking (CSWSH) protection.
 *
 * Browsers let any web page open a websocket to any host, sending the
 * page's origin in the Origin header. Without a check, a page on another
 * site, open in the browser of someone who can reach jt-server, could
 * drive it: change impairments, start captures.
 */

/* Origins accepted besides the server's own, comma-separated, e.g.
 * "https://jt.example.com:8443" for a proxy that rewrites Host. Not
 * copied: the string must outlive the server (argv does). NULL clears
 * the list. */
void ws_origin_set_allowed(const char *origins);

/* Whether a websocket handshake with these Origin and Host header values
 * (empty string if absent) may proceed:
 *  - no Origin: allowed. Browsers always send it, so this is a
 *    non-browser client, which no web page can impersonate.
 *  - Origin listed in ws_origin_set_allowed(): allowed.
 *  - an http(s) Origin naming the same host and port as Host, i.e. the
 *    page was loaded from this server: allowed.
 *  - anything else, including "null": rejected. */
int ws_origin_allowed(const char *origin, const char *host);

#endif
