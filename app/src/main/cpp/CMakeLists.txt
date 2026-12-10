cmake_minimum_required(VERSION 3.22.1)
project(knightforge C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(ANDROID)
    set(NATIVE_APP_GLUE_DIR "${ANDROID_NDK}/sources/android/native_app_glue")
    if(NOT EXISTS "${NATIVE_APP_GLUE_DIR}/android_native_app_glue.c")
        message(FATAL_ERROR "Android NDK native_app_glue was not found")
    endif()

    set(STOCKFISH_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../../third_party/stockfish-19/src")
    if(NOT EXISTS "${STOCKFISH_SOURCE_DIR}/engine.cpp")
        message(FATAL_ERROR "Vendored Stockfish 19 source was not found")
    endif()

    add_library(native_app_glue STATIC
        "${NATIVE_APP_GLUE_DIR}/android_native_app_glue.c")
    target_include_directories(native_app_glue PUBLIC "${NATIVE_APP_GLUE_DIR}")
    target_link_libraries(native_app_glue PUBLIC android log)

    add_library(stockfish STATIC
        "${STOCKFISH_SOURCE_DIR}/attacks.cpp"
        "${STOCKFISH_SOURCE_DIR}/benchmark.cpp"
        "${STOCKFISH_SOURCE_DIR}/bitboard.cpp"
        "${STOCKFISH_SOURCE_DIR}/evaluate.cpp"
        "${STOCKFISH_SOURCE_DIR}/misc.cpp"
        "${STOCKFISH_SOURCE_DIR}/movegen.cpp"
        "${STOCKFISH_SOURCE_DIR}/movepick.cpp"
        "${STOCKFISH_SOURCE_DIR}/position.cpp"
        "${STOCKFISH_SOURCE_DIR}/search.cpp"
        "${STOCKFISH_SOURCE_DIR}/thread.cpp"
        "${STOCKFISH_SOURCE_DIR}/timeman.cpp"
        "${STOCKFISH_SOURCE_DIR}/tt.cpp"
        "${STOCKFISH_SOURCE_DIR}/uci.cpp"
        "${STOCKFISH_SOURCE_DIR}/ucioption.cpp"
        "${STOCKFISH_SOURCE_DIR}/tune.cpp"
        "${STOCKFISH_SOURCE_DIR}/syzygy/tbprobe.cpp"
        "${STOCKFISH_SOURCE_DIR}/nnue/nnue_accumulator.cpp"
        "${STOCKFISH_SOURCE_DIR}/nnue/nnue_misc.cpp"
        "${STOCKFISH_SOURCE_DIR}/nnue/network.cpp"
        "${STOCKFISH_SOURCE_DIR}/nnue/features/half_ka_v2_hm.cpp"
        "${STOCKFISH_SOURCE_DIR}/nnue/features/full_threats.cpp"
        "${STOCKFISH_SOURCE_DIR}/nnue/features/pp_3wide.cpp"
        "${STOCKFISH_SOURCE_DIR}/engine.cpp"
        "${STOCKFISH_SOURCE_DIR}/score.cpp"
        "${STOCKFISH_SOURCE_DIR}/memory.cpp")
    target_include_directories(stockfish PUBLIC "${STOCKFISH_SOURCE_DIR}")
    target_compile_definitions(stockfish PRIVATE NNUE_EMBEDDING_OFF)
    target_compile_options(stockfish PRIVATE
        -Wall
        -Wextra
        -Wcast-qual
        -fno-exceptions
        -fno-strict-aliasing
        -fvisibility=hidden
        -ffunction-sections
        -fdata-sections
        $<$<CONFIG:Release>:-O3>
        $<$<CONFIG:Release>:-DNDEBUG>)
    set_target_properties(stockfish PROPERTIES POSITION_INDEPENDENT_CODE ON)

    if(ANDROID_ABI STREQUAL "arm64-v8a")
        target_compile_definitions(stockfish PRIVATE USE_NEON=8)
    elseif(ANDROID_ABI STREQUAL "armeabi-v7a")
        target_compile_definitions(stockfish PRIVATE USE_NEON=7)
        target_compile_options(stockfish PRIVATE -mfpu=neon)
    elseif(ANDROID_ABI STREQUAL "x86_64")
        target_compile_definitions(stockfish PRIVATE USE_SSE2)
        target_compile_options(stockfish PRIVATE -msse2)
    else()
        message(FATAL_ERROR "Stockfish build is not configured for ABI ${ANDROID_ABI}")
    endif()

    add_library(knightforge SHARED
        native_game.c
        game_view.c
        chess_engine.c
        stockfish_bridge.cpp)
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
        stockfish
        android
        log
        EGL
        GLESv2
        m)
    set_target_properties(knightforge PROPERTIES LINKER_LANGUAGE CXX)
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
