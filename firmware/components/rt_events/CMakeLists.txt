idf_component_register(SRCS "events_time.c" "events_flash.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_partition nvs_flash)
