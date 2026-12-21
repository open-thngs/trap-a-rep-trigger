idf_component_register(SRCS "tof_array.c"
                       INCLUDE_DIRS "include"
                       REQUIRES driver esp_timer rt_board rt_vl53 rt_detector)
