idf_component_register(SRCS "podcast.c" "podcast_feed.c" "podcast_subs.c" "xml.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES esp_http_client mbedtls)
