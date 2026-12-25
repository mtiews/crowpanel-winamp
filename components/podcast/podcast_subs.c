/*
 * Subscriptions, stored as OPML - the format podcast apps import and export:
 *   <outline type="rss" text="Title" xmlUrl="https://..."/>
 */
#include "podcast_priv.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "xml.h"

static const char *TAG = "podcast";

#define MAX_SUBS        200
#define MAX_FILE        (256 * 1024)

static podcast_info_t *s_subs;
static size_t s_count;
static char s_path[128];

void podcast_subs_load(const char *path)
{
    s_subs = heap_caps_calloc(MAX_SUBS, sizeof(*s_subs), MALLOC_CAP_SPIRAM);
    s_count = 0;
    s_path[0] = '\0';
    if (!path || !s_subs) {
        return;
    }
    strlcpy(s_path, path, sizeof(s_path));
    FILE *f = fopen(path, "rb");
    if (!f) {
        ESP_LOGI(TAG, "no %s yet", path);
        return;
    }
    char *buf = heap_caps_malloc(MAX_FILE + 1, MALLOC_CAP_SPIRAM);
    const size_t len = buf ? fread(buf, 1, MAX_FILE, f) : 0;
    fclose(f);
    if (!buf) {
        return;
    }
    buf[len] = '\0';
    const char *end = buf + len;
    for (const char *p = buf; s_count < MAX_SUBS && (p = xml_find_tag(p, end, "outline")) != NULL;) {
        const char *tag_end = xml_tag_end(p, end);
        if (!tag_end) {
            break;
        }
        podcast_info_t *s = &s_subs[s_count];
        memset(s, 0, sizeof(*s));
        if (xml_attr(p, tag_end, "xmlUrl", s->feed, sizeof(s->feed)) && s->feed[0]) {
            if (!xml_attr(p, tag_end, "text", s->title, sizeof(s->title)) || !s->title[0]) {
                xml_attr(p, tag_end, "title", s->title, sizeof(s->title));
            }
            if (!s->title[0]) {
                strlcpy(s->title, s->feed, sizeof(s->title));
            }
            xml_attr(p, tag_end, "author", s->author, sizeof(s->author));
            if (podcast_sub_find(s->feed) < 0) {
                s_count++;
            }
        }
        p = tag_end;
    }
    free(buf);
    ESP_LOGI(TAG, "%u subscription(s) from %s", (unsigned)s_count, path);
}

size_t podcast_sub_count(void)
{
    return s_count;
}

const podcast_info_t *podcast_sub_get(size_t index)
{
    return index < s_count ? &s_subs[index] : NULL;
}

int podcast_sub_find(const char *feed_url)
{
    for (size_t i = 0; i < s_count; i++) {
        if (strcmp(s_subs[i].feed, feed_url) == 0) {
            return (int)i;
        }
    }
    return -1;
}

bool podcast_sub_add(const podcast_info_t *info)
{
    if (!s_subs || s_count >= MAX_SUBS || podcast_sub_find(info->feed) >= 0) {
        return false;
    }
    s_subs[s_count++] = *info;
    return podcast_sub_save();
}

void podcast_sub_delete(size_t index)
{
    if (index >= s_count) {
        return;
    }
    memmove(&s_subs[index], &s_subs[index + 1], (s_count - index - 1) * sizeof(*s_subs));
    s_count--;
}

void podcast_sub_swap(size_t a, size_t b)
{
    if (a >= s_count || b >= s_count) {
        return;
    }
    const podcast_info_t t = s_subs[a];
    s_subs[a] = s_subs[b];
    s_subs[b] = t;
}

/* Write a temporary file, then replace the old one */
bool podcast_sub_save(void)
{
    if (!s_path[0]) {
        return false;
    }
    char tmp[sizeof(s_path) + 4];
    snprintf(tmp, sizeof(tmp), "%s.tmp", s_path);
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        ESP_LOGW(TAG, "cannot write %s", tmp);
        return false;
    }
    fputs("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
          "<opml version=\"2.0\">\n"
          "  <head><title>CrowPanel Player podcasts</title></head>\n"
          "  <body>\n", f);
    static char title[sizeof(s_subs->title) * 6], feed[sizeof(s_subs->feed) * 6];   /* UI task stack */
    for (size_t i = 0; i < s_count; i++) {
        xml_escape(s_subs[i].title, title, sizeof(title));
        xml_escape(s_subs[i].feed, feed, sizeof(feed));
        fprintf(f, "    <outline type=\"rss\" text=\"%s\" xmlUrl=\"%s\"/>\n", title, feed);
    }
    fputs("  </body>\n</opml>\n", f);
    const bool ok = fflush(f) == 0 && !ferror(f);
    fclose(f);
    if (!ok || (remove(s_path) != 0 && errno != ENOENT) || rename(tmp, s_path) != 0) {
        ESP_LOGW(TAG, "cannot save %s", s_path);
        return false;
    }
    ESP_LOGI(TAG, "%u subscription(s) saved", (unsigned)s_count);
    return true;
}
