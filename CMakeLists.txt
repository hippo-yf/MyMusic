cmake_minimum_required(VERSION 3.21)
project(MyMusic VERSION 1.7.0 LANGUAGES C CXX RC)
configure_file(src/mymusic_version.h.in generated/mymusic_version.h @ONLY)

if(NOT WIN32 OR NOT MSVC)
    message(FATAL_ERROR "MyMusic requires MSVC and the Windows 10/11 SDK (C++/WinRT).")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/utf-8;/W4;/permissive-;/EHsc;/MP>")

add_subdirectory(third_party/monkeys_audio)
add_library(archive_inflate STATIC third_party/zlib/inflate.c third_party/zlib/inffast.c
    third_party/zlib/inftrees.c third_party/zlib/adler32.c third_party/zlib/crc32.c third_party/zlib/zutil.c)
target_compile_definitions(archive_inflate PRIVATE DYNAMIC_CRC_TABLE _CRT_SECURE_NO_WARNINGS)
set(archive_dll "${CMAKE_CURRENT_SOURCE_DIR}/third_party/7zip/7z.dll")
add_custom_target(archive_runtime
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:music_core>"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${archive_dll}" "$<TARGET_FILE_DIR:music_core>/7z.dll"
    VERBATIM)
add_library(music_core STATIC src/player.cpp src/sound.cpp src/spectrum.cpp src/library.cpp src/playlist_binary.cpp src/cover_cache.cpp src/cover_image.cpp src/filename_order.cpp src/playlist_move.cpp src/levels.cpp src/pcm_reader.cpp src/seek_index.cpp src/names.cpp)
add_dependencies(music_core archive_runtime)
target_sources(music_core PRIVATE src/archive.cpp src/archive_cache.cpp src/archive_formats.cpp src/media_file.cpp src/navidrome.cpp)
target_include_directories(music_core PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(music_core PUBLIC winhttp)
target_sources(music_core PRIVATE src/archive_deflate.cpp src/archive_blocks.cpp)
target_link_libraries(music_core PRIVATE maclib archive_inflate)
target_sources(music_core PRIVATE src/ape_reader.cpp src/cue.cpp)
target_sources(music_core PRIVATE src/time_stretch.cpp src/lyrics.cpp src/lyrics_tags.cpp src/iir.cpp src/fir.cpp)
target_sources(music_core PRIVATE src/dsd_reader.cpp src/dsd_decoder.cpp src/id3.cpp src/media_tags.cpp src/cover_tags.cpp)
target_include_directories(music_core PUBLIC src)
target_link_libraries(music_core PUBLIC windowsapp cabinet shell32 ole32 oleaut32 propsys crypt32 bcrypt windowscodecs mfplat mfreadwrite mfuuid)

add_library(music_ui STATIC src/app.cpp src/view.cpp src/input.cpp src/layout.cpp src/search.cpp src/audio_info.cpp
    src/hotkeys.cpp src/ui_fonts.cpp src/catalog.cpp
    src/graphics.cpp src/mist.cpp src/imports.cpp src/messages.cpp src/monitor.cpp src/session.cpp src/tray.cpp src/lyrics_ui.cpp src/floating_panel.cpp
    src/popup.cpp src/format_filter.cpp src/updates.cpp src/picker.cpp src/visualizer.cpp src/drag.cpp src/equalizer.cpp src/eq_curve.cpp src/meter.cpp src/matching.cpp)
target_include_directories(music_ui PUBLIC "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(music_ui PUBLIC music_core winhttp d2d1 dwrite windowscodecs comctl32 shlwapi oleaut32)
add_executable(MyMusic WIN32 src/main.cpp src/MyMusic.rc src/MyMusic.ico)
set_property(SOURCE src/MyMusic.rc APPEND PROPERTY OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/MyMusic.ico")
target_link_libraries(MyMusic PRIVATE music_ui dwmapi)
set_property(DIRECTORY PROPERTY VS_STARTUP_PROJECT MyMusic)

# Keep the portable /MT runtime. Prefer size in control and UI code,
# while retaining speed optimization in audio, storage and animation loops.
# The player uses COM interfaces and no C++ run-time type queries. /GR-
# avoids unused RTTI without generating large link-time optimization objects.
foreach(target IN ITEMS MyMusic music_core music_ui)
    target_compile_options(${target} PRIVATE "$<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CONFIG:Release>>:/O1;/Gy;/Gw;/GR->")
endforeach()
set_source_files_properties(src/dsd_decoder.cpp src/dsd_reader.cpp src/time_stretch.cpp src/fir.cpp src/iir.cpp src/spectrum.cpp src/playlist_binary.cpp src/levels.cpp src/playlist_move.cpp src/filename_order.cpp
    src/mist.cpp
    PROPERTIES COMPILE_OPTIONS "$<$<CONFIG:Release>:/O2>")
target_link_options(MyMusic PRIVATE "$<$<CONFIG:Release>:/OPT:REF;/OPT:ICF>")

# Keep the portable copy separate from the linker output and CMake's clean rules.
add_executable(sync_player tools/sync_player.cpp)
add_dependencies(MyMusic sync_player)
set(sync_runtime
    "${CMAKE_COMMAND}" "-DPLAYER=$<TARGET_FILE:MyMusic>"
    "-DSYNC_PLAYER=$<TARGET_FILE:sync_player>"
    "-DBIN_DIR=${CMAKE_CURRENT_SOURCE_DIR}/bin"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/SyncRuntime.cmake")
# Cover building the application project directly in Visual Studio.
add_custom_command(TARGET MyMusic POST_BUILD COMMAND ${sync_runtime} VERBATIM)
# Also repair missing files and sync documentation when no relink is needed.
add_custom_target(MyMusicBin ALL
    COMMAND ${sync_runtime}
    DEPENDS MyMusic
    COMMENT "Checking portable MyMusic files in bin"
    VERBATIM)

add_executable(migrate_covers EXCLUDE_FROM_ALL tools/migrate_covers.cpp)
target_link_libraries(migrate_covers PRIVATE music_core)

include(CTest)
if(BUILD_TESTING)
    add_executable(runtime_tests tests/runtime_tests.cpp)
    target_link_libraries(runtime_tests PRIVATE music_core)
    add_dependencies(runtime_tests MyMusic)
    add_test(NAME portable_update COMMAND runtime_tests "${CMAKE_COMMAND}" "$<TARGET_FILE:sync_player>"
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/SyncRuntime.cmake" "$<TARGET_FILE:MyMusic>")
    set_tests_properties(portable_update PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77)
    add_executable(lyrics_tests tests/lyrics_tests.cpp)
    target_link_libraries(lyrics_tests PRIVATE music_core)
    add_test(NAME lyrics COMMAND lyrics_tests)
    add_executable(playlist_probe EXCLUDE_FROM_ALL tools/playlist_probe.cpp)
    target_link_libraries(playlist_probe PRIVATE music_core)
    add_executable(resource_probe EXCLUDE_FROM_ALL tools/resource_probe.cpp)
    target_link_libraries(resource_probe PRIVATE music_ui psapi)
    # Manual playback probe for Windows codecs and built-in DSD.
    add_executable(format_tests EXCLUDE_FROM_ALL tests/format_tests.cpp)
    target_link_libraries(format_tests PRIVATE music_ui)
    add_executable(dsd_tests tests/dsd_tests.cpp)
    target_link_libraries(dsd_tests PRIVATE music_core)
    add_test(NAME dsd COMMAND dsd_tests)
    add_executable(seek_tests EXCLUDE_FROM_ALL tests/seek_tests.cpp)
    target_link_libraries(seek_tests PRIVATE music_core)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/测试音频/01-AAC-LC.aac" AND
       EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/测试音频/11-FLAC-16bit.flac")
        set_property(TARGET seek_tests PROPERTY EXCLUDE_FROM_ALL FALSE)
        add_test(NAME indexed_seek COMMAND seek_tests
            "${CMAKE_CURRENT_SOURCE_DIR}/测试音频/01-AAC-LC.aac"
            "${CMAKE_CURRENT_SOURCE_DIR}/测试音频/11-FLAC-16bit.flac")
        set_tests_properties(indexed_seek PROPERTIES TIMEOUT 30)
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/测试音频/03-Ogg-Vorbis.ogg" AND
       EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/测试音频/04-Ogg-Opus.opus" AND
       EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/测试音频/05-Ogg-Vorbis.oga")
        set_property(TARGET seek_tests PROPERTY EXCLUDE_FROM_ALL FALSE)
        add_test(NAME ogg_seek COMMAND seek_tests
            "${CMAKE_CURRENT_SOURCE_DIR}/测试音频/03-Ogg-Vorbis.ogg"
            "${CMAKE_CURRENT_SOURCE_DIR}/测试音频/04-Ogg-Opus.opus"
            "${CMAKE_CURRENT_SOURCE_DIR}/测试音频/05-Ogg-Vorbis.oga")
        set_tests_properties(ogg_seek PROPERTIES TIMEOUT 30)
    endif()
    add_executable(time_stretch_tests tests/time_stretch_tests.cpp)
    target_link_libraries(time_stretch_tests PRIVATE music_core)
    add_test(NAME time_stretch COMMAND time_stretch_tests)
    add_executable(spectrum_tests tests/spectrum_tests.cpp)
    target_link_libraries(spectrum_tests PRIVATE music_core)
    add_test(NAME spectrum COMMAND spectrum_tests)
    set_tests_properties(spectrum PROPERTIES TIMEOUT 25)
    add_executable(binary_tests tests/binary_tests.cpp)
    target_link_libraries(binary_tests PRIVATE music_core)
    add_test(NAME binary_playlist COMMAND binary_tests)
    add_executable(navidrome_tests tests/navidrome_tests.cpp)
    target_link_libraries(navidrome_tests PRIVATE music_core)
    add_test(NAME navidrome_playlist COMMAND navidrome_tests)
    add_executable(cover_tests tests/cover_tests.cpp)
    target_link_libraries(cover_tests PRIVATE music_core)
    add_test(NAME cover_cache COMMAND cover_tests)
    add_executable(cue_tests tests/cue_tests.cpp)
    target_link_libraries(cue_tests PRIVATE music_ui maclib)
    add_test(NAME cue_ape COMMAND cue_tests)
    add_executable(archive_tests tests/archive_tests.cpp)
    target_link_libraries(archive_tests PRIVATE music_ui maclib)
    add_test(NAME archives COMMAND archive_tests)
    add_test(NAME archive_cache COMMAND archive_tests --cache)
    add_test(NAME archive_index COMMAND archive_tests --index "${CMAKE_CURRENT_SOURCE_DIR}/tests/archive_index")
    set_tests_properties(archive_index PROPERTIES TIMEOUT 90)
    set_tests_properties(archive_cache PROPERTIES TIMEOUT 90)
    add_test(NAME archive_formats COMMAND "${CMAKE_COMMAND}" "-DPROBE=$<TARGET_FILE:archive_tests>"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/archive_formats.cmake")
    set_tests_properties(archive_formats PROPERTIES TIMEOUT 120)
    add_executable(session_tests tests/session_tests.cpp)
    target_link_libraries(session_tests PRIVATE music_ui)
    add_test(NAME collections_audio COMMAND session_tests)
    set_tests_properties(collections_audio PROPERTIES TIMEOUT 45)
    add_executable(update_tests tests/update_tests.cpp)
    target_link_libraries(update_tests PRIVATE music_ui)
    add_test(NAME update_check COMMAND update_tests)
    add_executable(view_tests tests/view_tests.cpp)
    target_link_libraries(view_tests PRIVATE music_ui)
    add_test(NAME views COMMAND view_tests)
    add_executable(taskbar_tests tests/taskbar_tests.cpp)
    target_link_libraries(taskbar_tests PRIVATE music_ui dwmapi)
    add_test(NAME taskbar_autohide COMMAND taskbar_tests)
    set_tests_properties(taskbar_autohide PROPERTIES TIMEOUT 20)
    add_executable(interaction_tests tests/interaction_tests.cpp)
    target_link_libraries(interaction_tests PRIVATE music_ui)
    add_test(NAME interactions COMMAND interaction_tests)
    set_tests_properties(interactions PROPERTIES TIMEOUT 35)
    add_executable(match_tests tests/match_tests.cpp)
    target_link_libraries(match_tests PRIVATE music_ui)
    add_test(NAME volume_match COMMAND match_tests)
    set_tests_properties(volume_match PROPERTIES TIMEOUT 45)
    add_executable(effect_tests tests/effect_tests.cpp)
    target_link_libraries(effect_tests PRIVATE music_core)
    add_test(NAME equalizer COMMAND effect_tests)
    add_executable(filter_tests tests/filter_tests.cpp)
    target_link_libraries(filter_tests PRIVATE music_core)
    add_test(NAME eq_filters COMMAND filter_tests)
    set_tests_properties(equalizer PROPERTIES TIMEOUT 75)
    add_executable(stream_tests tests/stream_tests.cpp)
    target_link_libraries(stream_tests PRIVATE music_core psapi)
    add_test(NAME large_stream COMMAND stream_tests)
    set_tests_properties(large_stream PROPERTIES TIMEOUT 60)
    add_executable(player_tests tests/player_tests.cpp)
    target_link_libraries(player_tests PRIVATE music_core)
    add_test(NAME playlist COMMAND player_tests)
    add_test(NAME playlist_moves COMMAND player_tests --moves)
    add_test(NAME eq_presets COMMAND player_tests --presets)
    add_test(NAME filename_order COMMAND player_tests --filenames)
    add_test(NAME windows_audio COMMAND player_tests --audio)
    set_tests_properties(windows_audio PROPERTIES TIMEOUT 35)
endif()
