cmake_minimum_required(VERSION 3.21)

if(NOT EXISTS "${PLAYER}" OR NOT BIN_DIR)
    message(FATAL_ERROR "Expected a built PLAYER and a BIN_DIR for MyMusic")
endif()

file(MAKE_DIRECTORY "${BIN_DIR}" "${BIN_DIR}/cache/covers")
file(COPY_FILE "${PLAYER}" "${BIN_DIR}/MyMusic.exe" ONLY_IF_DIFFERENT)
set(root "${CMAKE_CURRENT_LIST_DIR}/..")
file(COPY_FILE "${root}/README.md" "${BIN_DIR}/README.md" ONLY_IF_DIFFERENT)

file(MAKE_DIRECTORY "${BIN_DIR}/docs" "${BIN_DIR}/artwork")
foreach(asset IN ITEMS LICENSE docs/guide.md docs/performance.md
                       artwork/mymusic.png artwork/screenshot.png artwork/mini.png artwork/equalizer.png)
    file(COPY_FILE "${root}/${asset}" "${BIN_DIR}/${asset}" ONLY_IF_DIFFERENT)
endforeach()

# An empty sidecar enables portable mode. Its contents belong to the user.
if(NOT EXISTS "${BIN_DIR}/MyMusic.playlist")
    file(TOUCH "${BIN_DIR}/MyMusic.playlist")
endif()
