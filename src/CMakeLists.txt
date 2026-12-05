add_executable(badger)

# Default definitions
set(TZ "GMT0BST,M3.5.0/1,M10.5.0/2" CACHE STRING "Specify the explicit timezone string") # default is BST
set(NTP_SERVER "pool.ntp.org" CACHE STRING "Specify the NTP server")
set(DEBUG_PRINT 0 CACHE STRING "Enable debug printing to configured serial outputs")

set(WIFI_CHANNEL 0 CACHE STRING "AP channel hint (0 = scan all channels)")
set(WIFI_BSSID "" CACHE STRING "Optional AP MAC address (aa:bb:cc:dd:ee:ff)")
set(WIFI_STATIC_IP "" CACHE STRING "Device IPv4 address; empty enables DHCP")
set(IP_ADDRESS "" CACHE STRING "Legacy alias for WIFI_STATIC_IP (device address)")
if(IP_ADDRESS)
    if(WIFI_STATIC_IP AND NOT WIFI_STATIC_IP STREQUAL IP_ADDRESS)
        message(FATAL_ERROR "IP_ADDRESS and WIFI_STATIC_IP specify different device addresses")
    endif()
    set(WIFI_STATIC_IP "${IP_ADDRESS}")
endif()
set(WIFI_NETMASK "255.255.255.0" CACHE STRING "Static IPv4 netmask")
set(WIFI_GATEWAY "" CACHE STRING "Static IPv4 gateway")
set(WIFI_DNS_SERVER "" CACHE STRING "DNS server for static addressing")
option(WIFI_DISABLE_DNS "Compile out DNS; API_IP and numeric NTP_SERVER required" OFF)
option(WIFI_NO_POWERSAVE "Disable radio power saving while awake" ON)
set(WIFI_JOIN_TIMEOUT_MS 10000 CACHE STRING "Timeout per join before fallback/retry")
if(NOT WIFI_CHANNEL MATCHES "^([0-9]|1[0-4])$")
    message(FATAL_ERROR "WIFI_CHANNEL must be 0..14 (subject to country restrictions)")
endif()
if(WIFI_BSSID AND NOT WIFI_BSSID MATCHES "^[0-9a-fA-F][0-9a-fA-F](:[0-9a-fA-F][0-9a-fA-F])(:[0-9a-fA-F][0-9a-fA-F])(:[0-9a-fA-F][0-9a-fA-F])(:[0-9a-fA-F][0-9a-fA-F])(:[0-9a-fA-F][0-9a-fA-F])$")
    message(FATAL_ERROR "WIFI_BSSID must be aa:bb:cc:dd:ee:ff")
endif()
if(WIFI_JOIN_TIMEOUT_MS LESS 1000)
    message(FATAL_ERROR "WIFI_JOIN_TIMEOUT_MS must be at least 1000")
endif()
function(ipv4_number name)
    if(NOT "${${name}}" MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+\\.[0-9]+$")
        message(FATAL_ERROR "${name} must be an IPv4 address")
    endif()
    string(REPLACE "." ";" octets "${${name}}")
    set(value 0)
    foreach(octet IN LISTS octets)
        if(octet GREATER 255 OR (octet MATCHES "^0[0-9]+$"))
            message(FATAL_ERROR "Invalid IPv4 octet in ${name}")
        endif()
        math(EXPR value "(${value} << 8) | ${octet}")
    endforeach()
    set(${name}_NUMBER ${value} PARENT_SCOPE)
endfunction()
set(WIFI_USE_STATIC_IP 0)
if(WIFI_STATIC_IP)
    set(WIFI_USE_STATIC_IP 1)
    foreach(name WIFI_STATIC_IP WIFI_NETMASK WIFI_GATEWAY)
        ipv4_number(${name})
    endforeach()
    if(NOT WIFI_DISABLE_DNS AND NOT WIFI_DNS_SERVER)
        message(FATAL_ERROR "Static addressing with DNS requires WIFI_DNS_SERVER")
    endif()
endif()
if(WIFI_DNS_SERVER)
    ipv4_number(WIFI_DNS_SERVER)
else()
    set(WIFI_DNS_SERVER_NUMBER 0)
endif()
if(WIFI_DISABLE_DNS)
    ipv4_number(API_IP)
    ipv4_number(NTP_SERVER)
endif()
configure_file(startup_config.h.in ${CMAKE_CURRENT_BINARY_DIR}/startup_config.h @ONLY)

set(JSON_FILEPATH "${PROJECT_SOURCE_DIR}/config/tiles.json" CACHE STRING "Location of tiles json")

execute_process(COMMAND "${PROJECT_SOURCE_DIR}/tools/json_to_c_array.py" "-f" "${JSON_FILEPATH}" OUTPUT_VARIABLE "TILES_DATA")

# CYW43 reads its defaults before lwipopts.h, so load network settings first.
target_compile_options(badger PRIVATE -Wall -include ${CMAKE_CURRENT_BINARY_DIR}/startup_config.h)
target_compile_definitions(badger PRIVATE 
    WIFI_SSID=\"${WIFI_SSID}\"
    WIFI_PASSWORD=\"${WIFI_PASSWORD}\"
    API_SERVER=\"${API_SERVER}\"
    API_IP=\"${API_IP}\"
    TZ=\"${TZ}\"
    NTP_SERVER=\"${NTP_SERVER}\"
    TILES_DATA=${TILES_DATA}
    DEBUG_PRINT=${DEBUG_PRINT}
)
add_subdirectory(modules)

target_sources(badger PRIVATE 
    badger.cpp 
)

target_include_directories(badger PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}
    ${CMAKE_CURRENT_BINARY_DIR}
)

include(${PIMORONI_PICO_PATH}/libraries/badger2040w/badger2040w.cmake)
include(${PIMORONI_PICO_PATH}/common/pimoroni_bus.cmake)

target_link_libraries(badger
    hardware_adc
    badger2040w
    pimoroni_bus
    pico_stdlib
    pico_cyw43_arch_lwip_threadsafe_background
)

pico_enable_stdio_usb(badger 0)
pico_enable_stdio_uart(badger 1)

pico_add_extra_outputs(badger)
