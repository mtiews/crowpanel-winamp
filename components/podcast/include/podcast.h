/*
 * Podcasts: directory search (Apple's free iTunes Search API and podcast charts, no account),
 * RSS feeds with their episodes, and the subscriptions (an OPML file on the SD card, so they
 * can be exchanged with podcast apps).
 *
 * Network requests run in an own task; poll podcast_get_results() / podcast_get_feed() from
 * the UI. The subscription functions are not thread safe: call them from one task (the UI).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PODCAST_MAX_RESULTS     50
#define PODCAST_MAX_EPISODES    100     /* newest episodes of a feed */

typedef struct {
    char title[96];
    char author[64];
    char feed[256];             /* RSS feed URL */
} podcast_info_t;

typedef struct {
    char title[128];
    char url[384];              /* audio file */
    char date[12];              /* "23.12.26", may be empty */
    uint32_t duration_s;        /* 0 if unknown */
} podcast_episode_t;

typedef struct {
    char feed[256];             /* the feed these episodes belong to */
    char title[96];             /* channel title from the feed */
    podcast_episode_t *items;   /* newest first */
    size_t count;
    size_t skipped;             /* episodes in a format the player cannot play */
} podcast_feed_t;

typedef enum {
    PODCAST_IDLE,
    PODCAST_BUSY,
    PODCAST_DONE,
    PODCAST_ERROR,
} podcast_state_t;

/**
 * @brief Start the request task and load the subscriptions.
 *
 * @param opml_path  subscription file, NULL when there is no SD card (nothing is saved)
 */
esp_err_t podcast_init(const char *opml_path);

/* ---------- directory ---------- */

/** @brief Search podcasts by name or author. Needs Wi-Fi. */
esp_err_t podcast_search(const char *term);

/** @brief The most popular podcasts of a country (ISO code, e.g. "de"). Needs Wi-Fi. */
esp_err_t podcast_top(const char *country);

/**
 * @brief State of the last search or top request. On DONE, @p list / @p count point to the
 *        results; they stay valid until the next request. @p seq changes with every result.
 */
podcast_state_t podcast_get_results(const podcast_info_t **list, size_t *count, uint32_t *seq);

/* ---------- episodes ---------- */

/** @brief Load the newest episodes of a feed. Needs Wi-Fi. */
esp_err_t podcast_load_feed(const char *feed_url);

/**
 * @brief State of the last feed request. On DONE, @p feed points to the result; it stays valid
 *        until the next podcast_load_feed(). @p seq changes with every result.
 */
podcast_state_t podcast_get_feed(const podcast_feed_t **feed, uint32_t *seq);

/* ---------- subscriptions (one task only) ---------- */

size_t podcast_sub_count(void);
const podcast_info_t *podcast_sub_get(size_t index);
int podcast_sub_find(const char *feed_url);                 /* index, -1 if not subscribed */
bool podcast_sub_add(const podcast_info_t *info);           /* false: not saved (no SD card) */
void podcast_sub_delete(size_t index);                      /* call podcast_sub_save() after */
void podcast_sub_swap(size_t a, size_t b);                  /* call podcast_sub_save() after */
bool podcast_sub_save(void);

#ifdef __cplusplus
}
#endif
