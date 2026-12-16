# The "board" component of the p4v3_sdio family image: the boards themselves are the member components
# board_<id> (members.txt) that launcher/CMakeLists.txt makes from boards/<id>/board.
file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/../members.txt" lx_members REGEX "^[^#]")
set(lx_reqs "")
foreach(m ${lx_members})
    string(STRIP "${m}" m)
    list(APPEND lx_reqs "board_${m}")
endforeach()
idf_component_register(REQUIRES ${lx_reqs})
