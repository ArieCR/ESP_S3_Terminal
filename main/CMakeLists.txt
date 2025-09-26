idf_component_register(
    SRCS
        "main.c"
        "display.c"
        "shell.c"
        "font8x8_basic.c"
    INCLUDE_DIRS "."
    REQUIRES esp_wifi esp_timer esp_event esp_netif nvs_flash driver
)
