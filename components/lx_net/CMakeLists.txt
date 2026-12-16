idf_component_register(SRCS "lx_net.c" "lx_c6.c" "lx_espnow.c" "lx_hosted.c" INCLUDE_DIRS "include"
                       PRIV_REQUIRES bsp esp_wifi esp_netif esp_event nvs_flash lwip esp_timer espressif__esp_hosted)

# The esp_hosted version this board's launcher speaks (each board pins its own): a C6 image must match it
idf_component_get_property(hosted_dir espressif__esp_hosted COMPONENT_DIR)
file(STRINGS "${hosted_dir}/idf_component.yml" hosted_line REGEX "^version:")
string(REGEX MATCH "[0-9]+[.][0-9]+[.][0-9]+" hosted_ver "${hosted_line}")
string(REGEX MATCHALL "[0-9]+" hosted_parts "${hosted_ver}")
list(GET hosted_parts 0 hosted_major)
list(GET hosted_parts 1 hosted_minor)
# The C6 firmware it installs: the same version, but a 3.x launcher keeps the 2.12 C6 firmware for now
# (3.x speaks to 2.x co-processors; the launcher's "-lx1" ESP-NOW extension is built on 2.12.13)
if(hosted_major GREATER_EQUAL 3)
    set(c6_fw "2.12.13")
else()
    set(c6_fw "${hosted_ver}")
endif()
# Test builds: -DLX_C6_FW_OVERRIDE=3.1.0 makes the launcher install that C6 firmware instead
if(DEFINED LX_C6_FW_OVERRIDE)
    set(c6_fw "${LX_C6_FW_OVERRIDE}")
endif()
target_compile_definitions(${COMPONENT_LIB} PRIVATE LX_HOSTED_VERSION="${hosted_ver}" LX_C6_FW_VERSION="${c6_fw}"
                           LX_HOSTED_MAJOR=${hosted_major} LX_HOSTED_MINOR=${hosted_minor})
