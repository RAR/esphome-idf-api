get_filename_component(esphome_api_dir "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
get_filename_component(esphome_api_name "${esphome_api_dir}" NAME)

idf_component_register(
    SRCS "main.c"
    PRIV_REQUIRES esp_event esp_netif esp_timer nvs_flash protocol_examples_common ${esphome_api_name}
)
