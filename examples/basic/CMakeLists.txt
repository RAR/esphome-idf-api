cmake_minimum_required(VERSION 3.16)

# Wi-Fi/Ethernet connection helper shipped with ESP-IDF (configured in menuconfig).
# The component is the repository root, two levels up. A component is named
# after its directory, which depends on where the repository was cloned.
get_filename_component(ESPHOME_API_DIR "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(EXTRA_COMPONENT_DIRS
    ${ESPHOME_API_DIR}
    $ENV{IDF_PATH}/examples/common_components/protocol_examples_common)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esphome_api_basic)
