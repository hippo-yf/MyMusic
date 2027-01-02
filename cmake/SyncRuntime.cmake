cmake_minimum_required(VERSION 3.21)

if(NOT EXISTS "${PLAYER}" OR NOT BIN_DIR)
    message(FATAL_ERROR "Expected a built PLAYER and a BIN_DIR for MyMusic")
endif()

file(MAKE_DIRECTORY "${BIN_DIR}" "${BIN_DIR}/cache/covers")
set(root "${CMAKE_CURRENT_LIST_DIR}/..")
file(COPY_FILE "${root}/README.md" "${BIN_DIR}/README.md" ONLY_IF_DIFFERENT)

file(MAKE_DIRECTORY "${BIN_DIR}/docs" "${BIN_DIR}/artwork")
file(COPY_FILE "${root}/third_party/7zip/7z.dll" "${BIN_DIR}/7z.dll" ONLY_IF_DIFFERENT)
foreach(asset IN ITEMS LICENSE docs/guide.md docs/navidrome.md docs/performance.md docs/MonkeyAudio-LICENSE.txt docs/7-Zip.txt docs/zlib.txt
                       artwork/mymusic.png artwork/封面2.png artwork/screenshot.png
                       artwork/mini.png artwork/equalizer.png artwork/themes.png artwork/navidrome.png)
    file(COPY_FILE "${root}/${asset}" "${BIN_DIR}/${asset}" ONLY_IF_DIFFERENT)
endforeach()

# An empty sidecar enables portable mode. Its contents belong to the user.
if(NOT EXISTS "${BIN_DIR}/MyMusic.playlist")
    file(TOUCH "${BIN_DIR}/MyMusic.playlist")
endif()

# Deploy the executable last. Both POST_BUILD and MyMusicBin can run in one
# build, so a second pass (including documentation-only changes) must be idle.
set(installed "${BIN_DIR}/MyMusic.exe")
if(NOT EXISTS "${installed}")
    file(COPY_FILE "${PLAYER}" "${installed}")
    return()
endif()
file(SHA256 "${PLAYER}" built_hash)
file(SHA256 "${installed}" installed_hash)
if(built_hash STREQUAL installed_hash)
    return()
endif()

if(NOT SYNC_PLAYER)
    get_filename_component(player_dir "${PLAYER}" DIRECTORY)
    set(SYNC_PLAYER "${player_dir}/sync_player.exe")
endif()
execute_process(COMMAND "${SYNC_PLAYER}" "${PLAYER}" "${installed}"
                COMMAND_ERROR_IS_FATAL ANY)
