/* Unit tests for the websocket Origin check (ws_origin.c). */

#include <stdio.h>

#include "ws_origin.h"

static int failures;

static void expect(int want, const char *origin, const char *host)
{
	int got = ws_origin_allowed(origin, host);

	if (got != want) {
		printf("FAIL: Origin \"%s\", Host \"%s\": %s, want %s\n", origin,
		       host, got ? "allowed" : "rejected",
		       want ? "allowed" : "rejected");
		failures++;
	}
}

static void test_same_origin(void)
{
	expect(1, "http://localhost:8080", "localhost:8080");
	expect(1, "http://10.0.0.5:8080", "10.0.0.5:8080");
	expect(1, "http://[::1]:8080", "[::1]:8080");
	expect(1, "https://jt.example.com", "jt.example.com");
	/* Host names are case-insensitive */
	expect(1, "http://JT.example.com:8080", "jt.EXAMPLE.com:8080");
	/* Browsers omit the default port from Origin; clients may send it
	 * in Host */
	expect(1, "http://jt.example.com", "jt.example.com:80");
	expect(1, "https://jt.example.com", "jt.example.com:443");
}

static void test_no_origin(void)
{
	/* Non-browser clients (scripts, tests) send no Origin */
	expect(1, "", "localhost:8080");
	expect(1, "", "");
}

static void test_cross_origin(void)
{
	expect(0, "http://evil.example", "localhost:8080");
	expect(0, "http://localhost:9000", "localhost:8080");
	expect(0, "http://localhost", "localhost:8080");
	/* A different scheme's default port is a different origin */
	expect(0, "https://jt.example.com", "jt.example.com:80");
	expect(0, "http://jt.example.com", "jt.example.com:443");
	/* Prefix and suffix look-alikes */
	expect(0, "http://localhost:8080.evil.example", "localhost:8080");
	expect(0, "http://jt.example.com", "jt.example.com.evil");
	/* Sandboxed iframes, file:// pages and other schemes */
	expect(0, "null", "localhost:8080");
	expect(0, "file://", "localhost:8080");
	expect(0, "chrome-extension://abc", "localhost:8080");
	/* Origin without Host can't be checked */
	expect(0, "http://localhost:8080", "");
}

static void test_allow_list(void)
{
	ws_origin_set_allowed("https://jt.example.com:8443,http://other");
	expect(1, "https://jt.example.com:8443", "127.0.0.1:8080");
	expect(1, "HTTP://OTHER", "127.0.0.1:8080");
	expect(0, "https://jt.example.com", "127.0.0.1:8080");
	expect(0, "http://other:1", "127.0.0.1:8080");
	expect(0, "http://othe", "127.0.0.1:8080");
	/* The server's own origin is still allowed */
	expect(1, "http://127.0.0.1:8080", "127.0.0.1:8080");

	ws_origin_set_allowed(NULL);
	expect(0, "https://jt.example.com:8443", "127.0.0.1:8080");
}

int main(void)
{
	test_same_origin();
	test_no_origin();
	test_cross_origin();
	test_allow_list();

	if (failures) {
		printf("test-ws-origin: %d failure(s)\n", failures);
		return 1;
	}
	printf("test-ws-origin: all tests passed\n");
	return 0;
}
