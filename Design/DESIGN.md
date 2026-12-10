# Design — Gemini BTCUSD Order Book Reconstruction Engine (C++20)

## Project Overview

A real-time Level-2 order-book reconstruction engine for BTCUSD, built in C++20.

The engine consumes Gemini WebSocket market data, processes snapshots and incremental updates, and maintains a sorted in-memory order book. It uses a single-writer architecture and a layered PMR allocator stack to provide predictable allocation behaviour and controlled memory usage.

The Arena supports two allocator configurations:

- **Design-1:** MonitoredResource + Monotonic Buffer Resource.
- **Design-2:** Unsynchronized Pool Resource + MonitoredResource + Monotonic Buffer Resource.

Design-2 is the production configuration.

**Observed memory usage with a 1 MB Arena:**

- Docker: approximately 5.88%.
- macOS: approximately 6.42%.

These figures remained stable during 1-week continuous test run. They demonstrate the effectiveness of pool-based allocation under the tested workload, rather than guaranteeing the same footprint for every workload or environment.

---

## 1. System Requirements

The engine is designed to:

- Connect to Gemini's WebSocket market-data feed.
- Subscribe to BTCUSD.
- Reconstruct a live Level-2 price-level order book.
- Process incremental insertions, updates and deletions.
- Maintain sorted bid and ask sides.
- Calculate and emit top-of-book only when bid, bid quantity, ask or ask quantity changes.
- Process all events in a message before evaluating top-of-book.
- Run continuously with controlled memory usage.

Gemini provides an initial snapshot followed by incremental updates. The engine applies these updates in order to maintain its local representation of the market.

---

## 2. System Architecture

The engine follows a **single-writer architecture**. The WebSocket network thread handles incoming market data and performs all order-book operations. The main thread manages application lifecycle, monitoring and recovery.

### 2.1 High-Level Architecture

Refer to `Design/Architecture_Diagram.png`.

                Start
                   ↓
          Initialise Memory
                   ↓
          Connect to Gemini
                   ↓
          WebSocket Client
                   ↓
              JSON Parser
                   ↓
           Maintain Order Book
       (Insert, Update, Delete
          Bid/Ask Price Levels)
                   ↓
         Top-of-Book Calculation
        (Best Bid/Ask + Change Detection)
                   ↓
          Market Data Output

### 2.2 Thread Responsibilities

**T1 — Main Thread**
- Initialises Arena, OrderBook and GeminiClient.
- Starts Websocket client (Calls client.start()).
- Runs the watchdog and memory-monitoring loop, sleeping approximately 200 ms between checks.
- Monitors connection health and decides when to stop or restart the session.

**T2 — WebSocket Network Thread**

- Receives Gemini WebSocket messages.
- Executes the registered message callback (onMessage())
- Parses JSON and processes events 
- Updates orderbook (insert, update, delete)
- Calculates and compares top-of-book.
- Emits output when top-of-book change.

**Memory Subsystem**

- Provides a fixed-capacity, aligned Arena.
- Uses UPR to recycle small allocations.
- Uses MonitoredResource to track upstream allocation usage.
- Uses MBR to allocate from the fixed Arena.

Only T2 modifies the order book while a WebSocket session is active. This avoids mutex contention on the normal order-book update path.

---

## 3. Order Book Design

### 3.1 Container Choice — `std::pmr::map`

The order book uses two `std::pmr::map` containers: one for bids and one for asks.

A Level-2 order book requires:

- Strict price ordering.
- Efficient insertion, update and deletion.
- Stable iterators.
- Predictable behaviour under frequent updates.

A map is a node-based red-black tree that provides:

- O(log N) insertion and deletion.
- Stable iterators, except for erased elements.
- No element shifting during insertion or deletion.
- Efficient access to the best bid and ask through the ordered ends of the maps.

### 3.2 Why Not `flat_map`?

Vector-backed sorted containers can provide good cache locality, but insertion and deletion may require O(N) element movement.

Under high update churn, this can introduce latency spikes. The node-based map is therefore preferred for this workload, where predictable update behaviour and iterator stability are important.

---

## 4. Memory Architecture — Layered PMR Allocator Stack

Refer to `Design/Memory_Architecture_Diagram.png`.

### 4.1 Motivation

Node-based containers allocate memory for individual elements. Frequent insertion and deletion can introduce allocator overhead, fragmentation and unpredictable allocation latency.

The engine uses a layered PMR allocator stack to manage order-book node allocations through a pre-allocated Arena.

**Production allocation chain — Design-2:**

```text
std::pmr::map
      |
      v
std::pmr::unsynchronized_pool_resource
      |
      v
MonitoredResource
      |
      v
std::pmr::monotonic_buffer_resource
      |
      v
Fixed aligned 1 MB Arena
      |
      v
std::pmr::null_memory_resource
```

The pool reuses suitable blocks for small allocations, reducing the need to request additional memory from the monotonic upstream resource.

The null upstream resource prevents the MBR from falling back to general-purpose heap allocation when the fixed Arena is exhausted. An exhausted allocation therefore fails rather than silently allocating from the heap.

This guarantee applies to the PMR order-book allocation path, not necessarily to every operation in the application.

### 4.2 Design-1 vs Design-2

#### Design-1 — Monotonic + Monitor

```text
std::pmr::map
      |
      v
MonitoredResource
      |
      v
std::pmr::monotonic_buffer_resource
      |
      v
Fixed aligned Arena
      |
      v
std::pmr::null_memory_resource
```

Characteristics:

- Very fast O(1) bump-pointer allocation.
- Minimal allocator overhead.
- Individual deallocations do not reclaim memory.
- The upstream allocation position only moves forward until the resource is reset.

Under frequent order-book churn, erased map nodes do not return memory to the monotonic resource. New insertions continue consuming Arena capacity, potentially leading to exhaustion.

#### Design-2 — Pool + Monitor + Monotonic

```text
std::pmr::map
      |
      v
std::pmr::unsynchronized_pool_resource
      |
      v
MonitoredResource
      |
      v
std::pmr::monotonic_buffer_resource
      |
      v
Fixed aligned Arena
```

Characteristics:

- UPR manages small allocations through size-based pools and free-lists.
- Deallocated map nodes can be reused by subsequent allocations.
- MBR supplies additional memory to the pool when required.
- Upstream allocation can stabilise once the pool has sufficient capacity for the workload.

**Observed results with a 1 MB Arena:**

| Environment | Observed Arena usage |
|---|---:|
| Docker | ~5.88% |
| macOS | ~6.42% |

Design-2 is the production configuration because it combines fast upstream allocation with reusable pool blocks, providing stable memory consumption under the tested workload.

### 4.3 Combined Design Advantage

**Why use MBR beneath UPR?**

Although UPR manages its own pools, it still needs an upstream resource when it requires additional blocks. MBR provides that resource by allocating from the fixed Arena, without requiring custom allocation and alignment logic.

The three allocator layers have distinct responsibilities:

- **UPR:** Reuses small allocations through its pools and free-lists.
- **MonitoredResource:** Tracks cumulative upstream allocation usage requested from the MBR. It does not measure live order-book nodes or currently occupied pool blocks.
- **MBR:** Provides fast bump-pointer allocation from the fixed Arena.

Because MBR does not reclaim individual allocations, memory returned by the order book is not returned to the Arena. UPR reduces this growth by recycling blocks internally. Once its pools have sufficient capacity, upstream Arena consumption can stabilise.

**Key benefits:**

- Fast, low-overhead allocation.
- Efficient reuse of small memory blocks.
- Predictable memory usage within the configured Arena capacity.
- No general-heap fallback when the Arena is exhausted.

JSON parsing, logging and other library operations may still allocate from the general heap.

### 4.4 Alignment Requirements

The Arena must provide a suitably aligned starting address for the PMR allocations it supports.

The implementation uses:

```cpp
std::aligned_alloc(Constants::CACHE_LINE, alignedSize);
```

The allocation size is rounded up to a multiple of the requested alignment, as required by `std::aligned_alloc`.

Using an explicitly aligned Arena provides a known alignment boundary for the allocator stack and downstream map-node allocations.

### 4.5 Warm-Buffer Behaviour

Before constructing the pool resource, the Arena buffer is zero-filled:

```cpp
std::fill(_buffer,
          _buffer + _cacheAlignedSize,
          std::byte{0});
```

This:

- Touches the buffer pages before the hot path, helping avoid first-touch page faults during normal processing.
- Ensures the buffer is initialised before allocator construction.
- Avoids overwriting pool metadata, which may be created during pool construction.

The buffer must not be zero-filled again after constructing the pool.

### 4.6 Allocator Reset Ordering

The allocator resources must be reset in dependency order:

1. Destroy the pool: `_uprPool.reset()`.
2. Release the monotonic buffer: `_mbr->release()`.
3. Reconstruct `MonitoredResource`.
4. Reconstruct the pool on top of the fresh monitoring resource.

The pool must be destroyed before releasing the memory beneath it. Otherwise, it may retain internal references to memory that has already been reset.

All containers using these resources must also be destroyed before the underlying Arena is reset.

---

## 5. Market Data Processing

Each WebSocket message may contain multiple price-level events.

**Processing sequence:**

1. Parse the JSON message and extract its events.
2. Process every event:
   - Quantity greater than zero: insert or update the price level.
   - Quantity equal to zero: erase the price level.
3. After all events have been applied:
   - Calculate the new best bid and best ask.
   - Compare them with the cached previous values.
   - Emit output only if bid, bid quantity, ask or ask quantity has changed.

This message-level processing avoids reporting intermediate states and prevents unnecessary output.

---

## 6. WebSocket and Session Lifecycle

### 6.1 Library Choice — IXWebSocket

IXWebSocket handles market-data ingestion and provides:

- A dedicated network thread.
- Built-in reconnection support.
- TLS and WebSocket fragmentation handling.
- Ping and keep-alive functionality.
- A straightforward client API.

### 6.2 Threading and Synchronisation

IXWebSocket delivers incoming messages through its registered callback on its internal network thread (T2).

The main thread (T1) manages lifecycle operations, while T2 remains the sole writer to the order book.

The callback mutex (`_callbackMutex`) is used exclusively for lifecycle synchronisation. It is not used to protect normal order-book updates between multiple writers.

**Callback execution — T2:**

1. Acquire `_callbackMutex`.
2. Check `_ready`, `_stopped` and `_done`.
3. Return if the client is not ready or processing has stopped.
4. Otherwise, process the message while holding the mutex.
5. Release the mutex when processing completes.

**Shutdown — T1:**

1. Acquire `_callbackMutex`.
2. Set `_stopped = true`.
3. Release `_callbackMutex`.
4. Call `IXWebSocket::stop()` and `IXWebSocket::close()`.
5. Ensure callback and network-thread activity has terminated before destroying dependent objects.

This prevents shutdown from racing with an already-running callback. Subsequent callbacks that acquire the mutex see `_stopped` and return without processing market data.

The callback mutex alone does not guarantee termination of the IXWebSocket network thread. The library's shutdown semantics must also ensure that callbacks have finished before the client and its dependencies are destroyed.

Output is currently performed on T2 to preserve message ordering and avoid introducing another processing thread. If output becomes a measurable source of latency, it can be decoupled later.

### 6.3 Reconnection and Order-Book Recovery

IXWebSocket supports automatic reconnection, but reconnecting the transport does not by itself guarantee that the local order book is synchronised with the exchange.

A disconnection may result in missed incremental updates. Recovery must therefore restore a known book state before normal processing resumes.

**Recovery sequence:**

1. Detect the WebSocket disconnection.
2. Re-establish the connection.
3. Obtain a fresh exchange snapshot.
4. Rebuild the local bid and ask maps.
5. Resume incremental update processing from the synchronised state.

The local order book must not be treated as authoritative after an interruption until synchronisation has been restored.

### 6.4 Destruction Order

Before a session is reset, dependent objects must be destroyed in the correct order:

1. Stop WebSocket processing and ensure callback/thread termination.
2. Destroy the WebSocket client.
3. Destroy the OrderBook and its PMR containers.
4. Destroy or reset the allocator resources in dependency order.
5. Reset the Arena only when no object can still access its memory.

This prevents callbacks or containers from accessing destroyed objects or invalid memory resources.

---

## 7. Memory Management and Recovery

The engine uses a configurable fixed-size Arena. The current test configuration uses 1 MB, controlled by `Constants::ARENA_SIZE_MB`.

A tiered strategy manages order-book depth and responds to increasing monitored Arena usage. Thresholds and limits are configurable through `Constants.hpp`.

### 7.1 Tiered Memory-Pressure Strategy

| Tier | Trigger (default) | Action |
|---|---:|---|
| 1 — Passive Filter | Always active (0%) | Reject price levels more than 1% from the mid-price. |
| 2 — Standard Cull | Above 75% | Remove levels more than 0.2% from the best bid or ask. |
| 3 — Aggressive Cull | Above 80% | Remove levels more than 0.1% from the best bid or ask. |
| 4 — Hard Level Cap | Always active (0%) | Enforce a maximum of 1,000 price levels across both sides. |
| 5 — Order-Book Compaction | Above 85% | Retain the top 100 levels on each side, clear the maps and reinsert them. |
| 6 — Fail-Safe Restart | Above 90% | Stop the session, destroy dependent objects, reset the Arena and start a fresh session. |

The thresholds, distance limits, maximum depth and top-N retention values are configurable.

**Tier 1 — Mid-price filtering**

Uses the mid-price as a symmetric reference to reject deep price levels before they enter the order book.

**Tiers 2 and 3 — Best-price culling**

Use the best bid and best ask as reference points. The progressively tighter thresholds retain the most relevant market depth as memory pressure increases.

**Tier 4 — Hard level cap**

Limits the total number of bid and ask price levels. The farthest levels are pruned until the combined depth is within `MAX_PRICE_LEVELS`.

**Tier 5 — Logical compaction**

Snapshots the top N levels from both sides, clears the existing maps and reinserts the retained levels.

Because UPR can reuse deallocated map nodes, reinsertion may be satisfied from existing pool capacity. However, Tier 5 does not release the pool or reclaim memory from MBR. It reduces active book depth, not the underlying Arena allocation footprint.

**Tier 6 — Fail-safe restart**

Performs a complete session reset when monitored usage reaches the configured critical threshold. This is the mechanism that reconstructs the allocator chain and resets cumulative monitoring usage.

### 7.2 Hysteresis and Monitoring

Monitored usage represents cumulative upstream allocation consumption, not live memory usage.

Individual map-node deallocations and order-book culling do not reduce the counter because MBR does not reclaim individual allocations.

Consequently, the configured `HYSTERESIS_RESET` value controls monitoring or tier-reset behaviour; it does not indicate that Arena memory has been reclaimed.

The cumulative monitoring counter is reset when the monitoring resource is reconstructed during session recovery.

### 7.3 Reference Anchors

The memory-control tiers use two different reference points:

- **Mid-price:** Used by Tier 1 to apply a symmetric boundary around the market midpoint.
- **Best bid / best ask:** Used by Tiers 2 and 3 to preserve the most actionable price levels near the top of the book.

### 7.4 Stress-Test Observations

With Design-1 (Monotonic + Monitor, without UPR), frequent allocation churn continually advances the monotonic upstream allocation position. Under a small Arena configuration, usage can rise rapidly and eventually cause allocation failure.

A Tier-6 threshold set too high, such as 90%, may not leave sufficient headroom for a large allocation or burst of new price levels before the watchdog can initiate a restart. Design-1 therefore requires a more conservative restart threshold under constrained memory conditions.

With Design-2 (Pool → Monitor → Monotonic), UPR reuses small allocations and upstream Arena consumption stabilised around 5.88% in Docker and 6.42% on macOS during 1-week test run.

This significantly reduces the observed risk of monotonic growth under the tested workload. However, the fixed Arena limit and fail-safe recovery remain important safeguards.

---

## 8. Project Structure

```text
│
├── src/
│   ├── main.cpp
│   │
│   ├── websocket/
│   │   ├── GeminiClient.hpp
│   │   └── GeminiClient.cpp
│   │
│   ├── orderbook/
│   │   ├── OrderBook.hpp
│   │   └── OrderBook.cpp
│   │
│   ├── types/
│   │   ├── TopOfBook.hpp
│   │   ├── BestBidAsk.hpp
│   │   ├── Side.hpp
│   │   └── Constants.hpp
│   │
│   ├── util/
│   │   ├── JsonParser.hpp
│   │   ├── JsonParser.cpp
│   │   └── PrintUtils.hpp
│   │
│   └── memory/
│       ├── Arena.hpp
│       └── MonitoredResource.hpp
│
├── Design/
│   ├── DESIGN.md
│   ├── Architecture_Diagram.png
│   ├── Memory_Architecture_Diagram.png
│   └── Shutdown_Sequence_Diagram.png
│
├── CMakeLists.txt
├── run.sh
├── docker_run.sh
├── Dockerfile
└── .dockerignore
```
**Top-level files:**

- `CMakeLists.txt`
- `run.sh`
- `docker_run.sh`
- `Dockerfile`
- `.dockerignore`

---

## Conclusion

The engine combines a sorted, node-based order book with a layered PMR allocator stack and a single-writer WebSocket processing model.

Design-2 uses UPR to recycle frequent small allocations, MBR to allocate from a fixed Arena, and MonitoredResource to track upstream consumption. A tiered memory-control strategy and coordinated session lifecycle provide additional safeguards for continuous operation.

The result is a C++20 market-data engine designed for predictable allocation behaviour, controlled memory usage and reliable Level-2 order-book reconstruction.