set(srcs "src/ea_server.c" "src/ea_pb.c" "src/ea_platform_idf.c")
if(CONFIG_ESPHOME_API_NOISE)
    list(APPEND srcs "src/ea_noise.c" "src/ea_crypto_psa.c")
endif()

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "src"
    PRIV_REQUIRES esp_hw_support lwip pthread mdns mbedtls
)
