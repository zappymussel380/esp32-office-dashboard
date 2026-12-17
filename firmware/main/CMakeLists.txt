idf_component_register(
    SRCS "app_main.c" "board.c" "display.c" "config.c" "net.c" "ui.c" "power.c" "console_cmds.c" "ota.c" "lv_mem_psram.c"
         "assets/inter_12.c" "assets/inter_14.c" "assets/inter_16.c" "assets/inter_20.c" "assets/inter_28.c"
         "assets/inter_44.c" "assets/inter_96.c" "assets/img_a1.c"
    INCLUDE_DIRS "."
    EMBED_TXTFILES "mock_dash.json" "isrg_roots.pem"
    REQUIRES lvgl__lvgl heap esp_psram spi_flash esp_lcd esp_driver_gpio esp_driver_i2c esp_driver_tsens esp_wifi esp_netif esp_event
             nvs_flash esp_http_client esp-tls mbedtls json console esp_timer app_update esp_app_format esp_https_ota esp_partition)

# Rollback test builds only: DASH_BREAK_FETCH=1 makes /dash fetches fail so the image never validates.
if(DEFINED ENV{DASH_BREAK_FETCH})
    target_compile_definitions(${COMPONENT_LIB} PRIVATE DASH_BREAK_FETCH=1)
endif()

# lv_mem_psram.c implements LVGL's allocator hooks; lvgl links after main, so pull the object in explicitly.
foreach(sym lv_mem_init lv_mem_deinit lv_malloc_core lv_realloc_core lv_free_core lv_mem_monitor_core lv_mem_test_core
            lv_mem_add_pool lv_mem_remove_pool)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-u ${sym}")
endforeach()
