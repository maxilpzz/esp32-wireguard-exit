idf_component_register(
    SRCS "main.c" "config_store.c" "router.c" "status_led.c" "console_cmds.c"
         "bridge.c" "socks.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES nvs_flash esp_wifi esp_netif esp_event esp_timer console lwip mbedtls
                  esp_wireguard esp_http_client esp-tls
)

# Custom lwIP hook (forwarding filter, see lwip_hooks.h and router.c)
idf_component_get_property(lwip lwip COMPONENT_LIB)
target_compile_definitions(${lwip} PRIVATE "ESP_IDF_LWIP_HOOK_FILENAME=\"lwip_hooks.h\"")
target_include_directories(${lwip} PRIVATE "${CMAKE_CURRENT_LIST_DIR}")
