cmake_minimum_required(VERSION 3.22.1)
project(knightforge C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

if(ANDROID)
    set(NATIVE_APP_GLUE_DIR "${ANDROID_NDK}/sources/android/native_app_glue")
    if(NOT EXISTS "${NATIVE_APP_GLUE_DIR}/android_native_app_glue.c")
        message(FATAL_ERROR "Android NDK native_app_glue was not found")
    endif()

    add_library(native_app_glue STATIC
        "${NATIVE_APP_GLUE_DIR}/android_native_app_glue.c")
    target_include_directories(native_app_glue PUBLIC "${NATIVE_APP_GLUE_DIR}")
    target_link_libraries(native_app_glue PUBLIC android log)

    add_library(knightforge SHARED
        native_game.c
        game_view.c
        chess_engine.c)
    target_include_directories(knightforge PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_compile_options(knightforge PRIVATE
        -Wall
        -Wextra
        -Wshadow
        -fstack-protector-strong
        -fvisibility=hidden
        -ffunction-sections
        -fdata-sections
        $<$<CONFIG:Release>:-O2>)
    target_compile_definitions(knightforge PRIVATE
        $<$<CONFIG:Release>:NDEBUG>
        $<$<CONFIG:Release>:_FORTIFY_SOURCE=2>)
    target_link_options(knightforge PRIVATE
        $<$<CONFIG:Release>:-Wl,--gc-sections>
        $<$<CONFIG:Release>:-Wl,-z,relro>
        $<$<CONFIG:Release>:-Wl,-z,now>)
    target_link_libraries(knightforge PRIVATE
        native_app_glue
        android
        log
        EGL
        GLESv2
        m)
else()
    enable_testing()
    add_executable(chess_engine_tests
        chess_engine.c
        tests/chess_engine_test.c)
    target_include_directories(chess_engine_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}")
    target_compile_options(chess_engine_tests PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Wconversion
        -Wshadow
        -Werror
        -fstack-protector-strong)
    add_test(NAME chess_engine_tests COMMAND chess_engine_tests)
endif()
