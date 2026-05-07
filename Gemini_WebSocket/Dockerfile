# ------------------------------------------------------------
# Stage 1 — Build environment (architecture determined by build command)
# ------------------------------------------------------------
    FROM ubuntu:24.04 AS build

    ENV DEBIAN_FRONTEND=noninteractive
    
    # Toolchain + deps (separate layer, cached)
    RUN apt-get update && apt-get install -y \
        build-essential \
        cmake \
        git \
        libssl-dev \
        zlib1g-dev \
        && rm -rf /var/lib/apt/lists/*
    
    WORKDIR /app
    
    # Copy build metadata first for better caching
    COPY CMakeLists.txt .
    
    # Create build dir early (cached)
    #RUN rm -rf build && mkdir build
    
    # Now copy the rest of the source
    COPY . .
    
    # Clean stale deps/cache but keep layer cacheable
    RUN rm -rf /app/build/_deps /app/build/CMakeCache.txt
    
    # Configure + build
    #RUN cd build && cmake .. && cmake --build . -- -j$(nproc)
    
    #RUN cd build && cmake .. -DCMAKE_BUILD_TYPE=Release
    RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && \
    cmake --build build --parallel $(nproc)
    
    # ------------------------------------------------------------
    # Stage 2 — Runtime environment (minimal)
    # ------------------------------------------------------------
    FROM ubuntu:24.04 AS runtime
    
    ENV DEBIAN_FRONTEND=noninteractive
    
    RUN apt-get update && apt-get install -y \
        ca-certificates \
        libssl3 \
        zlib1g \
        curl \
        && rm -rf /var/lib/apt/lists/*

    
    WORKDIR /app
    
    COPY --from=build /app/build/gemini_l2_orderbook .
    
    CMD ["./gemini_l2_orderbook"]
    