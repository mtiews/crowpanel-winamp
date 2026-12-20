idf_component_register(SRCS "player.c" "source_file.c" "source_http.c" "spectrum.c"
                       INCLUDE_DIRS "include"
                       REQUIRES board usb_audio
                       PRIV_REQUIRES esp_audio_codec esp_http_client mbedtls)
