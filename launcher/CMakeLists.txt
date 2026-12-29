# The launcher: a Dear ImGui window over SDL3 + OpenGL 3 that checks the
# install, sets the game's options, binds keys, shows RetroAchievements
# progress, checks GitHub for a newer release, starts mhfu_host and shows its
# log. It lands next to mhfu_host.exe.

enable_language(CXX)
include(FetchContent)

FetchContent_Declare(imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG        v1.91.8
    GIT_SHALLOW    TRUE)
FetchContent_MakeAvailable(imgui)

FetchContent_Declare(json
    URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz)
FetchContent_MakeAvailable(json)

add_executable(mhfu_launcher WIN32
    main.cpp config.cpp game.cpp http.cpp keys.cpp mods.cpp online.cpp image.cpp regions.cpp cloud.cpp
    ${CMAKE_SOURCE_DIR}/host/savekeep.c
    ${imgui_SOURCE_DIR}/imgui.cpp ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/imgui_demo.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp
    ${imgui_SOURCE_DIR}/misc/cpp/imgui_stdlib.cpp)
# MHFU_GEN_DIR: setup.ps1's mhfu_region_gen.h there makes it the USA launcher.
target_include_directories(mhfu_launcher PRIVATE "${MHFU_GEN_DIR}"
    ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends ${imgui_SOURCE_DIR}/misc/cpp ${CMAKE_SOURCE_DIR}/host)
target_link_libraries(mhfu_launcher PRIVATE SDL3::SDL3-static nlohmann_json::nlohmann_json)
if(UNIX AND NOT APPLE)
    # Linux / Steam Deck: HTTP through the system's libcurl (opened at run time),
    # PNG through stb, the crest beside the launcher.
    FetchContent_Declare(stb
        URL https://github.com/nothings/stb/archive/2c980bb59875b0d32144a71867fbdebb2f77cd20.tar.gz)
    FetchContent_MakeAvailable(stb)
    target_sources(mhfu_launcher PRIVATE ${CMAKE_SOURCE_DIR}/host/curl_dl.c)
    target_include_directories(mhfu_launcher PRIVATE "${stb_SOURCE_DIR}" ${CMAKE_SOURCE_DIR}/host)
    find_package(OpenGL REQUIRED)
    target_link_libraries(mhfu_launcher PRIVATE OpenGL::GL ${CMAKE_DL_LIBS})
    add_custom_command(TARGET mhfu_launcher POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${CMAKE_SOURCE_DIR}/assets/icon/mhfu.png $<TARGET_FILE_DIR:mhfu_launcher>/mhfu.png)
endif()
set_target_properties(mhfu_launcher PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/$<CONFIG>")
if(WIN32)
    # The crest: the exe's icon, and mhfu.png beside it for the About page.
    target_sources(mhfu_launcher PRIVATE ${CMAKE_SOURCE_DIR}/assets/icon/mhfu.rc)
    add_custom_command(TARGET mhfu_launcher POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${CMAKE_SOURCE_DIR}/assets/icon/mhfu.png $<TARGET_FILE_DIR:mhfu_launcher>/mhfu.png)
    target_link_libraries(mhfu_launcher PRIVATE opengl32 winhttp windowscodecs ole32 shell32 bcrypt crypt32)
    target_compile_definitions(mhfu_launcher PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
endif()
if(WIN32)
    # The cloud save's sign-in (cloud.cpp): this build's own Google client, kept out of the
    # sources in keys/google.txt (gitignored): its id on the first line, its secret on the
    # second. Without the file the launcher has no cloud save.
    set(MHFU_GOOGLE_ID "")
    set(MHFU_GOOGLE_SECRET "")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/keys")
    if(EXISTS "${CMAKE_SOURCE_DIR}/keys/google.txt")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/keys/google.txt")
        file(STRINGS "${CMAKE_SOURCE_DIR}/keys/google.txt" google_lines REGEX "[^ \t]")
        list(LENGTH google_lines google_count)
        if(google_count GREATER 1)
            list(GET google_lines 0 MHFU_GOOGLE_ID)
            list(GET google_lines 1 MHFU_GOOGLE_SECRET)
            string(STRIP "${MHFU_GOOGLE_ID}" MHFU_GOOGLE_ID)
            string(STRIP "${MHFU_GOOGLE_SECRET}" MHFU_GOOGLE_SECRET)
        endif()
        if(NOT MHFU_GOOGLE_ID MATCHES "\\.apps\\.googleusercontent\\.com$" OR NOT MHFU_GOOGLE_SECRET MATCHES "^[A-Za-z0-9_-]+$")
            message(FATAL_ERROR "keys/google.txt: the client id (it ends in .apps.googleusercontent.com) belongs on the first line, its secret on the second")
        endif()
        message(STATUS "launcher: with the cloud save (keys/google.txt)")
    else()
        message(STATUS "launcher: no keys/google.txt: without the cloud save")
    endif()
    file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/google/google_client.h" CONTENT
"#define MHFU_GOOGLE_ID \"@MHFU_GOOGLE_ID@\"\n#define MHFU_GOOGLE_SECRET \"@MHFU_GOOGLE_SECRET@\"\n" @ONLY)
    target_include_directories(mhfu_launcher PRIVATE "${CMAKE_BINARY_DIR}/google")

    # The cloud save without the launcher (tools/cloud_check.py drives it): not built by default.
    add_executable(mhfu_cloudcheck EXCLUDE_FROM_ALL ${CMAKE_SOURCE_DIR}/tools/mhfu_cloudcheck.cpp cloud.cpp http.cpp ${CMAKE_SOURCE_DIR}/host/savekeep.c)
    target_include_directories(mhfu_cloudcheck PRIVATE "${MHFU_GEN_DIR}" "${CMAKE_BINARY_DIR}/google" ${CMAKE_SOURCE_DIR}/launcher ${CMAKE_SOURCE_DIR}/host)
    target_link_libraries(mhfu_cloudcheck PRIVATE nlohmann_json::nlohmann_json winhttp bcrypt crypt32)
    target_compile_definitions(mhfu_cloudcheck PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
    set_target_properties(mhfu_cloudcheck PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
endif()
if(MSVC)
    target_compile_options(mhfu_launcher PRIVATE /utf-8)
    target_compile_options(mhfu_cloudcheck PRIVATE /utf-8)
endif()
