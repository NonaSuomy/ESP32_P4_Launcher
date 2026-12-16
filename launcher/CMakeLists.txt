# ESP32-P4 Launcher (factory app).
# Board selection:  idf.py -DLX_BOARD=<board_id> build   (default: guition_p4_43)
cmake_minimum_required(VERSION 3.16)

if(NOT DEFINED LX_BOARD)
    set(LX_BOARD "guition_p4_43")
endif()
set(LX_ROOT "${CMAKE_CURRENT_LIST_DIR}/..")
if(NOT EXISTS "${LX_ROOT}/boards/${LX_BOARD}/board/CMakeLists.txt")
    message(FATAL_ERROR "Unknown board '${LX_BOARD}' (no boards/${LX_BOARD}/board)")
endif()

set(EXTRA_COMPONENT_DIRS "${LX_ROOT}/components" "${LX_ROOT}/boards/${LX_BOARD}")
# Drivers only some boards have (the camera stack): boards/<id>/extra_components.txt names them
set(LX_EXTRA_LIST "${LX_ROOT}/boards/${LX_BOARD}/extra_components.txt")
if(EXISTS "${LX_EXTRA_LIST}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${LX_EXTRA_LIST}")
    file(STRINGS "${LX_EXTRA_LIST}" LX_EXTRA_DIRS REGEX "^[^#]")
    foreach(d ${LX_EXTRA_DIRS})
        string(STRIP "${d}" d)
        list(APPEND EXTRA_COMPONENT_DIRS "${LX_ROOT}/${d}")
    endforeach()
endif()
# The board's dependencies (its idf_component.yml), read for the esp_hosted checks below
file(READ "${LX_ROOT}/boards/${LX_BOARD}/board/idf_component.yml" LX_BOARD_DEPS)
# A family image (docs/MULTI_BOARD_PLAN.md): boards/<family>/members.txt names the boards linked into it.
# IDF names a component after its folder and every board's is "board", so each member gets a component of its
# own here, board_<id>, that includes the board's CMakeLists.txt (sources stay where they are) and carries a
# copy of its idf_component.yml (override_path made absolute). boards/<family>/board is the "board" component
# the core requires; it requires the members.
set(LX_MEMBERS_LIST "${LX_ROOT}/boards/${LX_BOARD}/members.txt")
if(EXISTS "${LX_MEMBERS_LIST}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${LX_MEMBERS_LIST}")
    file(STRINGS "${LX_MEMBERS_LIST}" LX_MEMBERS REGEX "^[^#]")
    get_filename_component(LX_ROOT_ABS "${LX_ROOT}" ABSOLUTE)
    foreach(m ${LX_MEMBERS})
        string(STRIP "${m}" m)
        set(md "${CMAKE_BINARY_DIR}/lx_members/board_${m}")
        file(MAKE_DIRECTORY "${md}")
        file(WRITE "${md}/CMakeLists.txt.new" "include(\"${LX_ROOT_ABS}/boards/${m}/board/CMakeLists.txt\")\n")
        file(READ "${LX_ROOT}/boards/${m}/board/idf_component.yml" myml)
        string(REPLACE "../../../third_party" "${LX_ROOT_ABS}/third_party" myml "${myml}")
        file(WRITE "${md}/idf_component.yml.new" "${myml}")
        foreach(f CMakeLists.txt idf_component.yml)       # rewritten only when changed: no needless reconfigure
            configure_file("${md}/${f}.new" "${md}/${f}" COPYONLY)
        endforeach()
        # (its CMakeLists.txt is tracked already: the member includes it)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${LX_ROOT}/boards/${m}/board/idf_component.yml")
        string(APPEND LX_BOARD_DEPS "${myml}")
    endforeach()
    list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_BINARY_DIR}/lx_members")
endif()
# A C6 on SDIO with esp_hosted 3.1 gets the shared network profile (boards/sdio_network.defaults):
# the C6's Wi-Fi buffers and a TCP window a stream fits in. SPI boards and boards on esp_hosted 2.x do not.
set(LX_SDKCONFIG_BOARD "${LX_ROOT}/boards/${LX_BOARD}/sdkconfig.board")
file(READ "${LX_SDKCONFIG_BOARD}" LX_BOARD_CFG)
set(LX_NET_DEFAULTS "")
if(LX_BOARD_CFG MATCHES "CONFIG_ESP_HOSTED_HOST_TRANSPORT_BUS_SDIO=y" AND LX_BOARD_DEPS MATCHES "third_party/espressif__esp_hosted")
    set(LX_NET_DEFAULTS "${LX_ROOT}/boards/sdio_network.defaults;")
endif()
set(SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults;${LX_NET_DEFAULTS}${LX_SDKCONFIG_BOARD}")
set(SDKCONFIG "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.${LX_BOARD}")
# The component manager's "newer versions?" check solves each manifest alone, so it sees
# esp_hosted releases beyond the board's pin; newer ones have dependencies under Kconfig
# options this project doesn't have (ESP_HOSTED_HOST_USB_*), and the configure step fails.
# Versions are pinned per board anyway (boards/<id>/board/idf_component.yml).
set(ENV{IDF_COMPONENT_CHECK_NEW_VERSION} 0)
# Boards on esp_hosted 3.x use a local copy (override_path in their idf_component.yml): the component
# manager can't unpack 3.x on Windows (examples with paths over 260 characters). tools/fetch_esp_hosted.py
# fills third_party/espressif__esp_hosted (not in git) and does nothing when it is already there.
if(LX_BOARD_DEPS MATCHES "third_party/espressif__esp_hosted")
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    execute_process(COMMAND ${Python3_EXECUTABLE} "${LX_ROOT}/tools/fetch_esp_hosted.py" RESULT_VARIABLE LX_EH_RES)
    if(NOT LX_EH_RES EQUAL 0)
        message(FATAL_ERROR "tools/fetch_esp_hosted.py failed")
    endif()
endif()
# The image's version is what the SD update compares
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${LX_ROOT}/components/lx_common/include/lx_common.h")
file(STRINGS "${LX_ROOT}/components/lx_common/include/lx_common.h" LX_VER_LINE REGEX "LX_LAUNCHER_VERSION")
string(REGEX MATCH "\"([^\"]+)\"" _ "${LX_VER_LINE}")
set(PROJECT_VER "${CMAKE_MATCH_1}")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# Releases are built and tested with this ESP-IDF; the components are pinned to match
# (boards/<id>/board/idf_component.yml). Another ESP-IDF still builds, with this warning.
set(LX_IDF_TESTED "5.5.6")
if(NOT IDF_VERSION_MAJOR STREQUAL "" AND
   NOT "${IDF_VERSION_MAJOR}.${IDF_VERSION_MINOR}.${IDF_VERSION_PATCH}" STREQUAL LX_IDF_TESTED)
    message(WARNING "ESP-IDF ${IDF_VERSION_MAJOR}.${IDF_VERSION_MINOR}.${IDF_VERSION_PATCH}: the launcher "
                    "is built and tested with ESP-IDF v${LX_IDF_TESTED}. If something fails, try that version.")
endif()
# The project name is in the image: an update refuses an image whose name differs,
# so each board only ever installs its own launcher (the first board keeps the old name)
if(LX_BOARD STREQUAL "guition_p4_43")
    project(launcher)
else()
    project(launcher_${LX_BOARD})
endif()
