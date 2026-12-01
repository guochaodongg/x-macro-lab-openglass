idf_component_register(SRCS "main.c" "lcd_st7789.c" "clock_ui.c" "net_clock.c"
                       INCLUDE_DIRS "."
                       REQUIRES esp_driver_gpio esp_driver_ledc esp_driver_spi
                                esp_lcd esp_system esp_hw_support log
                                esp_wifi esp_netif esp_event nvs_flash
                                esp_http_client mbedtls)
