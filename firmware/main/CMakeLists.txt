idf_component_register(
    SRCS "app_main.c" "app.c" "cmds.c" "ble.c"
    INCLUDE_DIRS "."
    REQUIRES rt_board rt_vl53 rt_tof rt_detector rt_camera rt_led rt_config rt_triglog rt_power rt_events
             console bt nvs_flash esp_timer esp_system esp_rom driver
)
