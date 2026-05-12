cmake_minimum_required(VERSION 3.16)

# ------------------------------------------------------------------------------
# Project Setup
# ------------------------------------------------------------------------------
project(GeminiOrderBook LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ------------------------------------------------------------------------------
# Global Compilation Tweaks
# ------------------------------------------------------------------------------

# NOTE:
# - This is a workaround for missing includes in some environments
# - Ideally should be fixed at dependency level, not globally
if(NOT MSVC)
    add_compile_options(-include cstdint)
endif()

# ------------------------------------------------------------------------------
# Compiler Optimization Flags
# ------------------------------------------------------------------------------

if(MSVC)
    add_compile_options(/W4 /O2 /favor:blend)
else()
    add_compile_options(-Wno-deprecated-declarations)
endif()

# ------------------------------------------------------------------------------
# Dependencies (FetchContent)
# ------------------------------------------------------------------------------

include(FetchContent)

# -------------------------
# nlohmann_json (header-only)
# -------------------------
FetchContent_Declare(
    nlohmann_json
    URL https://github.com/nlohmann/json/releases/download/v3.11.3/include.zip
)

# -------------------------
# ixwebsocket (network layer)
# -------------------------
FetchContent_Declare(
    ixwebsocket
    GIT_REPOSITORY https://github.com/machinezone/IXWebSocket.git
    GIT_TAG        v11.4.3
)

set(USE_TLS ON CACHE BOOL "" FORCE)

# -------------------------
# fast_float (fast parsing)
# -------------------------
FetchContent_Declare(
    fast_float
    GIT_REPOSITORY https://github.com/fastfloat/fast_float.git
    GIT_TAG        v5.0.0
)

FetchContent_MakeAvailable(
    nlohmann_json
    ixwebsocket
    fast_float
)

# ------------------------------------------------------------------------------
# Executable
# ------------------------------------------------------------------------------

add_executable(gemini_l2_orderbook
    src/main.cpp
    src/orderbook/OrderBook.cpp
    src/util/JsonParser.cpp
    src/websocket/GeminiClient.cpp
)

# ------------------------------------------------------------------------------
# Include Paths
# ------------------------------------------------------------------------------

target_include_directories(gemini_l2_orderbook PRIVATE
    src
    ${nlohmann_json_SOURCE_DIR}/include
    ${fast_float_SOURCE_DIR}/include
)

# ------------------------------------------------------------------------------
# Link Dependencies
# ------------------------------------------------------------------------------

target_link_libraries(gemini_l2_orderbook PRIVATE
    ixwebsocket::ixwebsocket
    fast_float
)

# NOTE:
# nlohmann_json is header-only and does NOT define a CMake target in FetchContent mode
# so we include it via include_directories instead of linking

# ------------------------------------------------------------------------------
# Performance Flags (HFT-oriented)
# ------------------------------------------------------------------------------

if(NOT MSVC)
    target_compile_options(gemini_l2_orderbook PRIVATE
        -O3
        -fno-math-errno
        -fno-trapping-math
        -fno-signed-zeros
        # -fno-semantic-interposition
    )
endif()