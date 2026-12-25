/*
 * RSS feed parser. Feeds of long-running podcasts reach several megabytes (show notes of every
 * episode), so the body is parsed while it downloads: complete <item> elements are taken out of
 * a window buffer, and the download stops once enough episodes are read (feeds list the newest
 * first).
 */
#include "podcast_priv.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "xml.h"

static const char *TAG = "podcast";

#define WINDOW_MAX      (512 * 1024)    /* one item (or the channel header) must fit */

typedef struct {
    podcast_feed_t *out;
    char *buf;
    size_t len, cap;
    bool header_done;   /* channel title taken */
    bool too_large;
} feed_ctx_t;

/* "Wed, 23 Dec 2026 05:00:00 +0000" -> "23.12.26" */
static void parse_date(const char *in, char *out, size_t size)
{
    static const char *months[] = { "jan", "feb", "mar", "apr", "may", "jun",
                                    "jul", "aug", "sep", "oct", "nov", "dec" };
    out[0] = '\0';
    int day = 0, month = 0, year = 0;
    const char *p = in;
    while (*p && !isdigit((unsigned char)*p)) {
        p++;
    }
    day = atoi(p);
    while (*p && isdigit((unsigned char)*p)) {
        p++;
    }
    while (*p == ' ') {
        p++;
    }
    for (int m = 0; m < 12; m++) {
        if (strncasecmp(p, months[m], 3) == 0) {
            month = m + 1;
            break;
        }
    }
    while (*p && !isdigit((unsigned char)*p)) {
        p++;
    }
    year = atoi(p);
    if (day >= 1 && day <= 31 && month && year >= 1970) {
        snprintf(out, size, "%02d.%02d.%02d", day, month, year % 100);
    }
}

/* "1:02:03", "62:03" or "3723" */
static uint32_t parse_duration(const char *in)
{
    uint32_t total = 0, part = 0;
    bool any = false;
    for (const char *p = in; *p; p++) {
        if (isdigit((unsigned char)*p)) {
            part = part * 10 + (uint32_t)(*p - '0');
            any = true;
        } else if (*p == ':') {
            total = (total + part) * 60;
            part = 0;
        } else {
            break;
        }
    }
    return any ? total + part : 0;
}

/* The player decodes MP3 and AAC (ADTS); MP4/M4A containers are not supported */
static bool playable(const char *type, const char *url)
{
    if (type[0]) {
        return strncasecmp(type, "audio/mpeg", 10) == 0 || strncasecmp(type, "audio/mp3", 9) == 0 ||
               strncasecmp(type, "audio/aac", 9) == 0;
    }
    const char *q = strchr(url, '?');
    const size_t n = q ? (size_t)(q - url) : strlen(url);
    return n > 4 && (strncasecmp(url + n - 4, ".mp3", 4) == 0 || strncasecmp(url + n - 4, ".aac", 4) == 0);
}

static void parse_item(feed_ctx_t *c, const char *s, const char *end)
{
    podcast_feed_t *f = c->out;
    if (f->count >= PODCAST_MAX_EPISODES) {
        return;
    }
    podcast_episode_t *ep = &f->items[f->count];
    memset(ep, 0, sizeof(*ep));

    const char *enc = xml_find_tag(s, end, "enclosure");
    const char *enc_end = enc ? xml_tag_end(enc, end) : NULL;
    char type[32] = "";
    if (!enc_end || !xml_attr(enc, enc_end, "url", ep->url, sizeof(ep->url))) {
        return;     /* no audio: text-only post */
    }
    xml_attr(enc, enc_end, "type", type, sizeof(type));
    if (strlen(ep->url) >= sizeof(ep->url) - 1 ||
        (strncasecmp(ep->url, "http://", 7) != 0 && strncasecmp(ep->url, "https://", 8) != 0) ||
        !playable(type, ep->url)) {
        f->skipped++;
        return;
    }
    if (!xml_text(s, end, "title", ep->title, sizeof(ep->title)) || ep->title[0] == '\0') {
        strlcpy(ep->title, "(untitled)", sizeof(ep->title));
    }
    char tmp[48];
    if (xml_text(s, end, "pubDate", tmp, sizeof(tmp))) {
        parse_date(tmp, ep->date, sizeof(ep->date));
    }
    if (xml_text(s, end, "itunes:duration", tmp, sizeof(tmp))) {
        ep->duration_s = parse_duration(tmp);
    }
    f->count++;
}

/* Take complete items out of the window; false once enough episodes are read */
static bool consume(feed_ctx_t *c)
{
    char *const end = c->buf + c->len;
    char *pos = c->buf;
    for (;;) {
        const char *item = xml_find_tag(pos, end, "item");
        if (!c->header_done) {
            /* The channel title is the first <title> before the first item */
            const char *limit = item ? item : end;
            if (item || c->len > WINDOW_MAX / 2) {
                xml_text(c->buf, limit, "title", c->out->title, sizeof(c->out->title));
                c->header_done = true;
            }
        }
        if (!item) {
            /* Keep a tail in case "<item" is split across chunks */
            if (c->header_done && end - pos > 16) {
                pos = end - 16;
            }
            break;
        }
        const char *close = xml_find(item, end, "</item>");
        if (!close) {
            pos = (char *)item;     /* incomplete: wait for more data */
            break;
        }
        parse_item(c, item, close);
        pos = (char *)close + 7;
        if (c->out->count >= PODCAST_MAX_EPISODES) {
            return false;
        }
    }
    const size_t keep = (size_t)(end - pos);
    memmove(c->buf, pos, keep);
    c->len = keep;
    c->buf[c->len] = '\0';
    return true;
}

static bool on_chunk(void *ctx, const char *data, size_t len)
{
    feed_ctx_t *c = ctx;
    if (c->len + len + 1 > c->cap) {
        size_t cap = c->cap ? c->cap * 2 : 64 * 1024;
        while (cap < c->len + len + 1) {
            cap *= 2;
        }
        if (cap > WINDOW_MAX) {
            c->too_large = true;    /* a single item larger than the window */
            return false;
        }
        char *p = heap_caps_realloc(c->buf, cap, MALLOC_CAP_SPIRAM);
        if (!p) {
            return false;
        }
        c->buf = p;
        c->cap = cap;
    }
    memcpy(c->buf + c->len, data, len);
    c->len += len;
    c->buf[c->len] = '\0';
    return consume(c);
}

bool podcast_feed_parse(const char *url, podcast_feed_t *out)
{
    strlcpy(out->feed, url, sizeof(out->feed));
    out->title[0] = '\0';
    out->count = 0;
    out->skipped = 0;
    feed_ctx_t c = { .out = out };
    const bool ok = podcast_http_stream(url, on_chunk, &c);
    free(c.buf);
    if (c.too_large) {
        ESP_LOGW(TAG, "feed item too large, stopped after %u episode(s)", (unsigned)out->count);
    }
    return ok && (out->count > 0 || out->skipped > 0 || out->title[0]);
}
