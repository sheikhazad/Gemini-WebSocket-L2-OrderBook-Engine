================================================================================
Gemini BTCUSD Order Book — Real-Time L2 Engine (C++20)
================================================================================

A real-time Level 2 order book reconstruction engine for BTCUSD built in
modern C++20. The system consumes Gemini WebSocket L2 market data and maintains
a deterministic in-memory order book.

--------------------------------------------------------------------------------
FEATURES
--------------------------------------------------------------------------------

• Real-time L2 order book reconstruction (BTCUSD)
• Event-driven top-of-book updates (only on state change)
• Efficient in-memory price-level aggregation
• PMR-based memory management using a layered allocator stack (monotonic buffer → unsynchronized_pool_resource) with 
  an external  monitoring decorator for usage tracking
• WebSocket market data ingestion (IXWebSocket)

--------------------------------------------------------------------------------
TECHNOLOGIES
--------------------------------------------------------------------------------

• C++20
• IXWebSocket
• nlohmann::json
• fast_float
• CMake (FetchContent-based dependency management)

--------------------------------------------------------------------------------
BUILD & RUN (LOCAL)
--------------------------------------------------------------------------------

Requirements:
• C++20 compiler (clang++ / g++)
• CMake ≥ 3.16

Run:
    ./run.sh

Clean rebuild:
    rm -rf build && ./run.sh

--------------------------------------------------------------------------------
BUILD & RUN (DOCKER)
--------------------------------------------------------------------------------

    ./docker_run.sh

Multi-stage Docker build:
• Builder stage (full toolchain)
• Runtime stage (minimal image)

--------------------------------------------------------------------------------
EXAMPLE OUTPUT
--------------------------------------------------------------------------------

BidPrice   BidQty        | AskPrice   AskQty
------------------------------------------------
6748.70    0.03700000    | 6748.71    4.27506690

--------------------------------------------------------------------------------
PLATFORM NOTES
--------------------------------------------------------------------------------

Linux:
    sudo apt install libssl-dev zlib1g-dev

macOS:
    Uses system OpenSSL / zlib headers

--------------------------------------------------------------------------------
END
================================================================================