#include <string.h>
#include <strings.h>

#include "ws_origin.h"

static const char *allowed_origins;

void ws_origin_set_allowed(const char *origins)
{
	allowed_origins = origins;
}

/* Is origin one of the comma-separated entries of list? */
static int in_list(const char *origin, const char *list)
{
	size_t len = strlen(origin);

	while (list && *list) {
		const char *end = strchr(list, ',');
		size_t n = end ? (size_t)(end - list) : strlen(list);

		if (n == len && strncasecmp(list, origin, n) == 0)
			return 1;
		list = end ? end + 1 : NULL;
	}
	return 0;
}

/* Length of authority ("host[:port]") without a trailing default port
 * such as ":443", which browsers omit from Origin. */
static size_t without_port(const char *authority, const char *default_port)
{
	size_t len = strlen(authority);
	size_t plen = strlen(default_port);

	if (len > plen && strcmp(authority + len - plen, default_port) == 0)
		return len - plen;
	return len;
}

int ws_origin_allowed(const char *origin, const char *host)
{
	const char *authority, *default_port;
	size_t alen;

	if (!*origin || in_list(origin, allowed_origins))
		return 1;

	if (strncasecmp(origin, "http://", 7) == 0) {
		authority = origin + 7;
		default_port = ":80";
	} else if (strncasecmp(origin, "https://", 8) == 0) {
		authority = origin + 8;
		default_port = ":443";
	} else {
		return 0;
	}

	alen = without_port(authority, default_port);
	return *host && alen == without_port(host, default_port) &&
	       strncasecmp(authority, host, alen) == 0;
}
