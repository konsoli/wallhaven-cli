/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 github.com/konsoli */

#include "http.h"

#include <curl/curl.h>
#include <errno.h>
#include <string.h>

/* A whole wallpaper over a slow link; the API calls get far less. */
#define DOWNLOAD_TIMEOUT_SECS 300L

static void restrict_protocols(CURL *c)
{
	/* Neither the API nor the image host is ever anything but http(s), so
	 * a redirect cannot be used to reach file:// or anything else. */
#if LIBCURL_VERSION_NUM >= 0x075500
	curl_easy_setopt(c, CURLOPT_PROTOCOLS_STR, "http,https");
	curl_easy_setopt(c, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
#else
	curl_easy_setopt(c, CURLOPT_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
	curl_easy_setopt(c, CURLOPT_REDIR_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
#endif
}

static size_t to_buf(char *p, size_t size, size_t n, void *ud)
{
	buf_append(ud, p, size * n);
	return size * n;
}

int http_get(const char *url, const char *const *headers, long timeout_secs,
	     struct buf *body, long *status, struct err *e)
{
	char errbuf[CURL_ERROR_SIZE] = "";
	struct curl_slist *hdrs = NULL;
	CURLcode rc;
	CURL *c;

	c = curl_easy_init();
	if (!c)
		return errorf(e, ERR_FAIL, "could not initialise libcurl");
	for (; headers && *headers; headers++)
		hdrs = curl_slist_append(hdrs, *headers);

	curl_easy_setopt(c, CURLOPT_URL, url);
	curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdrs);
	curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
	curl_easy_setopt(c, CURLOPT_TIMEOUT, timeout_secs);
	curl_easy_setopt(c, CURLOPT_ERRORBUFFER, errbuf);
	curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, to_buf);
	curl_easy_setopt(c, CURLOPT_WRITEDATA, body);
	curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
	restrict_protocols(c);

	rc = curl_easy_perform(c);
	if (rc == CURLE_OK)
		curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, status);
	curl_slist_free_all(hdrs);
	curl_easy_cleanup(c);
	if (rc != CURLE_OK)
		return errorf(e, ERR_FAIL, "%s", *errbuf ? errbuf : curl_easy_strerror(rc));
	return 0;
}

struct sink {
	CURL *curl;
	FILE *dst;
	long long written;
	long status;    /* set once the first body bytes arrive */
	int write_errno; /* set when dst refused bytes */
};

static size_t to_file(char *p, size_t size, size_t n, void *ud)
{
	struct sink *s = ud;

	/* The status is final by the time body bytes arrive, redirects
	 * included. Refusing a non-200 body here keeps it out of dst. */
	if (s->status == 0)
		curl_easy_getinfo(s->curl, CURLINFO_RESPONSE_CODE, &s->status);
	if (s->status != 200)
		return 0;
	if (fwrite(p, size, n, s->dst) != n) {
		s->write_errno = errno ? errno : EIO;
		return 0;
	}
	s->written += (long long)(size * n);
	return size * n;
}

int http_download(const char *url, const char *user_agent, FILE *dst,
		  long long *written, struct err *e)
{
	char errbuf[CURL_ERROR_SIZE] = "";
	struct sink s = {0};
	CURLcode rc;

	s.curl = curl_easy_init();
	if (!s.curl)
		return errorf(e, ERR_FAIL, "could not initialise libcurl");
	s.dst = dst;

	curl_easy_setopt(s.curl, CURLOPT_URL, url);
	curl_easy_setopt(s.curl, CURLOPT_USERAGENT, user_agent);
	curl_easy_setopt(s.curl, CURLOPT_FOLLOWLOCATION, 1L);
	curl_easy_setopt(s.curl, CURLOPT_TIMEOUT, DOWNLOAD_TIMEOUT_SECS);
	curl_easy_setopt(s.curl, CURLOPT_ERRORBUFFER, errbuf);
	curl_easy_setopt(s.curl, CURLOPT_WRITEFUNCTION, to_file);
	curl_easy_setopt(s.curl, CURLOPT_WRITEDATA, &s);
	curl_easy_setopt(s.curl, CURLOPT_NOSIGNAL, 1L);
	restrict_protocols(s.curl);

	rc = curl_easy_perform(s.curl);
	/* An empty body never reaches the callback, so ask again. */
	if (s.status == 0)
		curl_easy_getinfo(s.curl, CURLINFO_RESPONSE_CODE, &s.status);
	curl_easy_cleanup(s.curl);
	*written = s.written;

	if (s.status != 0 && s.status != 200)
		return errorf(e, ERR_FAIL, "downloading %s: HTTP %ld", url, s.status);
	if (s.write_errno)
		return errorf(e, ERR_FAIL, "writing %s: %s", url, strerror(s.write_errno));
	if (rc != CURLE_OK)
		return errorf(e, ERR_FAIL, "downloading %s: %s", url,
			      *errbuf ? errbuf : curl_easy_strerror(rc));
	return 0;
}
