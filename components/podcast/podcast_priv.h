/* Internals shared by the podcast sources */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "podcast.h"

#define PODCAST_USER_AGENT  "CrowPanelPlayer/0.1"

/* Receives the body in pieces; return false to stop the download */
typedef bool (*podcast_chunk_cb_t)(void *ctx, const char *data, size_t len);

/* GET @p url (redirects followed) and pass the body to @p cb. True if the response was 200. */
bool podcast_http_stream(const char *url, podcast_chunk_cb_t cb, void *ctx);

/* GET @p url into a NUL-terminated PSRAM buffer of at most @p max bytes; free() it. NULL on error. */
char *podcast_http_get(const char *url, size_t max, size_t *len);

/* Download and parse a feed into @p out (items array allocated by the caller) */
bool podcast_feed_parse(const char *url, podcast_feed_t *out);

/* Load the subscriptions file */
void podcast_subs_load(const char *path);
