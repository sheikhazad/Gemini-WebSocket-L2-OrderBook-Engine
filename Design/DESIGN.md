
================================================================================
Design — Gemini BTCUSD Orderbook Reconstruction Engine (C++20)
================================================================================
A real-time Level-2 order book reconstruction engine for BTCUSD built in C++20,
designed for deterministic latency and stable memory usage under continuous
market data streams.

The system consumes Gemini WebSocket L2 data, applies incremental updates, and
maintains an allocator-aware in-memory order book optimized for real-time workloads.


Arena supports two allocator chains:

Design-1 (Monitor + Monotonic)  
Design-2 (unsynchronized_pool_resource + Monitor + Monotonic)

In production configuration (Design-2), memory usage stabilises at:

• ~5.88% in Docker  
• ~6.42% on macOS  

under continuous runtime (tested over 3 days with 1MB arena), demonstrating
that pool-based allocation eliminates monotonic growth and removes the need 
for forced restarts under observed workloads in this configuration.

--------------------------------------------------------------------------------
1. Requirements
--------------------------------------------------------------------------------

The engine:

• Connect to Gemini’s WebSocket feed  
• Subscribe to BTCUSD  
• Reconstruct a live price‑level order book from incremental updates  
• Insert, update, and delete price levels deterministically  
• Emit top‑of‑book only when any of the four values (bid/bid quantity/ask/ask quantity) change  
• Process all events in a message before evaluating top‑of‑book  
• Run continuously with stable memory usage  

Gemini sends an initial snapshot followed by incremental deltas. The system
applies these updates in order and maintains a sorted representation of the book.

--------------------------------------------------------------------------------
2. Overall System Architecture
--------------------------------------------------------------------------------
The engine follows a single-writer architecture. The WebSocket network thread handles incoming market data and performs all order-book operations, while the main thread manages application lifecycle, monitoring and recovery.

The engine follows a single-writer architecture. The WebSocket network thread handles incoming market data and performs all order-book operations, while the main thread manages application lifecycle, monitoring and recovery.

2.1 High-Level Architecture

Refer to Design/Architecture_Diagram.png

2.2 Architectural Responsibilities

T1 — Main Thread
- Starts and stops WebSocket sessions.
- Monitors application health and memory usage.
- Coordinates session recovery and Arena reset.
- Ensures dependent objects are destroyed in the correct order.

T2 — WebSocket Network Thread
- Receives Gemini WebSocket messages.
- Executes the message callback.
- Parses JSON and applies incremental order-book updates.
- Calculates and compares top-of-book.
- Emits output when the relevant values change.

Memory Subsystem
- Provides fixed-capacity, aligned memory for order-book allocations.
- Uses unsynchronized_pool_resource to recycle small allocations.
- Uses MonitoredResource to track upstream allocation usage.
- Uses monotonic_buffer_resource over the fixed Arena buffer.

The order book has a single writer: T2. The main thread does not directly modify the order book while the WebSocket session is active.

--------------------------------------------------------------------------------
3. Order Book Data Structure
--------------------------------------------------------------------------------

### 3.1 Container Choice — std::pmr::map

A Level‑2 order book requires:

• strict price ordering  
• fast insert/update/delete  
• stable iterators  
• predictable behaviour under bursty update patterns  

`std::pmr::map` (red‑black tree) satisfies these constraints:

• O(log N) insertion and deletion  
• iterator stability (critical for best‑bid/best‑ask tracking)  
• no O(N) shifting as in vector‑backed containers  
• predictable tail latency during high‑volatility bursts  

### 3.2 Why not flat_map?

Vector‑backed sorted containers suffer from:

• O(N) insertion due to shifting  
• unpredictable reallocations  
• latency spikes under high churn  

For real‑time market‑data workloads, consistency and tail‑latency stability are
more important than peak throughput. `std::pmr::map` provides that stability.

--------------------------------------------------------------------------------
4. Memory Architecture — Layered PMR Allocator Stack
--------------------------------------------------------------------------------
- Diagram: Refer to Design/Memory_Architecture_Diagram.png
### 4.1 Motivation

Node‑based containers allocate one heap node per element. Under high update
rates this leads to:

• fragmentation  
• allocator jitter  
• unpredictable latency  
• degraded cache locality  

To avoid this, the engine uses a layered PMR allocator stack:

    std::pmr::monotonic_buffer_resource
        ↑
    MonitoredResource (usage tracking)
        ↑
    std::pmr::unsynchronized_pool_resource (optional)
        ↑
    std::pmr::map

This design serves `std::pmr::map` node allocations from a pre-allocated Arena through the layered PMR resource stack. The pool resource recycles small allocations, reducing dependence on the general-purpose allocator during steady-state order-book updates.

The allocator design provides predictable allocation behaviour within the configured Arena capacity. Other operations, including JSON parsing and output, may still perform allocations outside the Arena.

### 4.2 Design‑1 vs Design‑2

#### Design‑1 — Monotonic + Monitor

Fastest per allocation in isolation:

    std::pmr::map
        ↓
    MonitoredResource
        ↓
    std::pmr::monotonic_buffer_resource
        ↓
    fixed aligned buffer
        ↓
    std::pmr::null_memory_resource (no heap fallback)

Characteristics:

• O(1) bump‑pointer allocation  
• zero free‑list overhead  
• no reclamation: upstream pointer only moves forward  

Under real market-data churn, the monotonic upstream advances continuously with
no reclamation. Arena usage increases steadily (e.g., 30% → 90%), eventually
forcing compaction or restart due to lack of available space.

#### Design‑2 — Pool + Monitor + Monotonic

Hybrid chain:

    std::pmr::map
        ↓
    std::pmr::unsynchronized_pool_resource
        ↓
    MonitoredResource
        ↓
    std::pmr::monotonic_buffer_resource
        ↓
    fixed aligned buffer

Characteristics:

• small, frequent allocations are recycled from pool free‑lists  
• monotonic upstream is barely touched after warm‑up  
• arena usage remains effectively flat over time under sustained real-world workloads, 
  after initial order book construction from the snapshot  

Real‑world behaviour:

• Under Docker, the engine stabilises at ~5.88% arena usage.  
• Under native execution, it stabilises at ~6.42% arena usage.  

The small variance reflects normal differences in allocator metadata layout and
platform alignment. In both environments, the footprint remains effectively
constant, confirming that the pool layer absorbs high‑churn allocation patterns
and prevents monotonic upstream growth.

Design-2 is therefore the default configuration for long-running market-data
workloads, as it provides stable memory usage without sacrificing deterministic
allocation behaviour.

### 4.3 Combined Design Advantage

The combination of std::pmr::monotonic_buffer_resource (MBR) and std::pmr::unsynchronized_pool_resource (UPR) provides fast allocation and efficient memory reuse.

# Why use MBR beneath UPR? #
Although UPR manages its own pools, it still needs an upstream memory resource when it requires additional blocks. MBR provides that resource, allocating memory efficiently from our fixed Arena without requiring us to implement custom allocation and alignment logic.

- MBR provides fast bump-pointer allocation from the fixed Arena.
- UPR manages small allocations using size-based pools and free-lists, reusing previously allocated blocks instead of repeatedly requesting new memory.
- MonitoredResource tracks cumulative memory requested from the MBR, providing visibility into Arena consumption since the last reset. It does not measure live allocations or currently occupied pool blocks.

Because MBR does not reclaim individual allocations, memory returned by the order book is not returned to the Arena. UPR helps control this growth by recycling blocks within its pools. Once the pools have sufficient capacity for the workload, upstream memory consumption can stabilise.

# Key benefits: 
- Fast, low-overhead allocation.
- Efficient reuse of small memory blocks.
- Predictable memory usage within the fixed Arena capacity.
- No general-heap fallback when the Arena is exhausted.

The PMR order-book allocation path remains Arena-backed during steady-state operation. This does not imply that every part of the application is heap-free; JSON parsing, logging and other library operations may still allocate from the general heap.- 

### 4.4 Alignment Requirements

PMR upstream memory must be properly aligned.

• std::byte has alignment = 1  
• std::vector<std::byte> and new[] do not guarantee max_align_t alignment  

If a monotonic_buffer_resource is constructed on top of such a buffer, it may
return misaligned pointers to downstream containers (e.g., map nodes), leading
to undefined behaviour and potential crashes under load.

Arena therefore uses:

    std::aligned_alloc(Constants::CACHE_LINE, alignedSize);

where alignedSize is rounded up to a cache‑line multiple. This guarantees
alignment suitable for all PMR allocations.

### 4.5 Warm‑Buffer Behaviour

Before constructing the pool resource, the arena buffer is zero‑filled:

    std::fill(_buffer, _buffer + _cacheAlignedSize, std::byte{0});

Rationale:

• ensures physical pages are mapped before the hot path  
• avoids page faults during trading  
• prevents overwriting pool metadata (the pool allocates internal structures
  during its constructor; zeroing after pool construction would corrupt them)

### 4.6 Reset Ordering (Critical)

Reset must occur in this order:

1. destroy pool (`_uprPool.reset()`)  
2. release monotonic buffer (`_mbr->release()`)  
3. reconstruct monitor (`_monitor = std::make_unique<MonitoredResource>(...)`)  
4. reconstruct pool on top of the fresh monitor  

If the monotonic buffer is reset before destroying the pool, the pool may retain 
pointers into the old address range and later reuse them, causing undefined behaviour.

This design represents a trade-off: a small increase in allocation overhead
in exchange for long-term memory stability and predictable behaviour under
continuous high-frequency updates.

--------------------------------------------------------------------------------
5. Update Processing Model
--------------------------------------------------------------------------------

Each WebSocket message may contain multiple price‑level updates.

Processing steps:

1. Parse the message JSON and extract the events array.  
2. For each event:
   • If quantity > 0: insert or update the price level.  
   • If quantity == 0: erase the price level.  
3. After all events in the message are applied:
   • compute new best bid and best ask from the maps  
   • compare against cached previous best bid/ask  
   • emit a line only if any of the four values changed  

This ensures:

• no redundant printing  
• output reflects message‑level state, not intermediate noise  
• top‑of‑book updates are event‑driven and minimal  

--------------------------------------------------------------------------------
6. WebSocket Layer
--------------------------------------------------------------------------------

### 6.1 Library Choice — IXWebSocket

IXWebSocket is used for market‑data ingestion because it provides:

• a clean threading model (dedicated network thread)  
• built‑in reconnection logic  
• correct handling of TLS, fragmentation, and keep‑alive  
• minimal boilerplate for a client‑only use case  

### 6.2 Threading Model

IXWebSocket runs its own internal network thread (T2). Incoming messages are delivered to the registered callback on that thread.
The application uses two primary threads:

T1 — Main Thread
- Handles application lifecycle and session orchestration.
- Monitors memory usage and application health.
- Initiates graceful WebSocket shutdown.
- Coordinates OrderBook destruction and Arena reset.

T2 — WebSocket Network Thread
- Receives incoming WebSocket messages.
- Executes the message callback.
- Parses JSON and processes all events in each message.
- Updates the bid and ask maps.
- Calculates and compares top-of-book.
- Produces output when the relevant values change.

All order-book modifications are performed by T2. T1 does not access or modify the order book while the WebSocket session is active.
This single-writer model avoids mutex contention on the normal order-book update path. Synchronisation is required only for coordinating callback execution and application shutdown.

Output is currently performed on T2 to preserve message ordering and avoid introducing another processing thread. If output becomes a measurable source of latency, it can be decoupled later.

### 6.3 Callback Synchronisation and Shutdown

- Refer to Design/Shutdown_Sequence_Diagram.png

The application uses a callback mutex (`_callbackMutex`) to coordinate WebSocket callback execution with shutdown initiated by the main thread.

The mutex is not used to protect normal order-book operations between multiple writers. It is used exclusively as a lifecycle synchronisation mechanism.

**Callback execution (T2):**

1. Acquire `_callbackMutex`.
2. Check `_ready`, `_stopped` and `_done`.
3. Return immediately if the client is not ready, shutdown has started, or processing has stopped.
4. Otherwise, process the message while holding the mutex.
5. Release the mutex when the callback completes.

**Shutdown (T1):**

1. Acquire `_callbackMutex`.
2. Atomically set `_stopped = true`.
3. Release `_callbackMutex`.
4. Call `IXWebSocket::stop()` and `IXWebSocket::close()`.
5. Ensure WebSocket callback/thread activity has terminated before destroying dependent objects.

This coordination ensures that an already-running callback completes before shutdown is initiated. Callbacks that subsequently acquire the mutex observe `_stopped` and return without processing market data.

The callback mutex alone does not guarantee termination of the IXWebSocket network thread. The WebSocket library's shutdown semantics must also ensure that callback execution has finished before the client and its dependent resources are destroyed.

**Destruction order:**

1. Stop WebSocket processing and ensure callback/thread termination.
2. Destroy the WebSocket client.
3. Destroy the OrderBook and its PMR containers.
4. Reset the Arena only after all objects using its memory resources have been destroyed.

This prevents callbacks from accessing destroyed application objects or memory resources.

### 6.4 Reconnection and Order-Book Recovery

The WebSocket client supports automatic reconnection.
A network interruption can invalidate the local order-book state if updates were missed while disconnected. Therefore, reconnection must be treated as a potential loss of synchronisation.

The recovery process is:

1. Detect WebSocket disconnection.
2. Allow the WebSocket client to reconnect.
3. Obtain a fresh order-book snapshot from the exchange.
4. Rebuild the local bid and ask maps from the snapshot.
5. Resume processing incremental updates.

The local order book must not be treated as authoritative after a connection interruption until it has been synchronised with a fresh exchange snapshot.

This ensures that the reconstructed order book reflects the exchange state rather than continuing from potentially incomplete data.

--------------------------------------------------------------------------------
7. Memory Control & Defense‑in‑Depth
--------------------------------------------------------------------------------

The engine operates within a fixed‑size arena (I tested with 1 MB. It's configurable in Constants::ARENA_SIZE_MB). 
To maintain predictable behaviour over long‑running sessions, it uses a tiered memory‑pressure strategy.

### 7.1 Tiered Strategy Overview  
All memory‑management tiers are fully configurable via `Constants.hpp`.

Tier 1 — Passive Filter (Always Active, configurable)  
• Trigger: `TRIGGER_USAGE_TIER_1` (default = 0.0 → always active)  
• Mechanism: passive filter  
• Reference: mid‑price  
• Action: reject price levels more than `THRESHOLD_TIER_1` (default = 1%) away from mid  
• Purpose: prevent deep, non‑actionable levels from entering the Arena and reduce noise

Tier 2 — Standard Cull (> `TRIGGER_USAGE_TIER_2`%, configurable)  
• Trigger: `TRIGGER_USAGE_TIER_2` (default = 75%)  
• Mechanism: standard culling  
• Reference: best bid / best ask  
• Action: remove levels farther than `THRESHOLD_TIER_2` (default = 0.2%) from best price  
• Purpose: maintain a focused book around the top of book when memory usage rises

Tier 3 — Aggressive Cull (> `TRIGGER_USAGE_TIER_3`%, configurable)  
• Trigger: `TRIGGER_USAGE_TIER_3` (default = 80%)  
• Mechanism: aggressive culling  
• Reference: best bid / best ask  
• Action: remove levels farther than `THRESHOLD_TIER_3` (default = 0.1%) from best price  
• Purpose: preserve only the most actionable levels under high pressure

Tier 4 — Hard Level Cap (> `TRIGGER_USAGE_TIER_4`%, both threshold and cap configurable)  
• Trigger: `TRIGGER_USAGE_TIER_4` (default = 0.0 → always active unless changed)  
• Mechanism: memory‑aware structural pruning  
• Action:
  - enforce a maximum total number of price levels across both sides combined  
    (`bids + asks > MAX_PRICE_LEVELS`, default = 1000)  
  - prune the farthest levels until depth ≤ `MAX_PRICE_LEVELS`  
• Purpose: lightweight alternative to compaction; bounds structural size when memory usage begins to rise

Tier 5 — Order-Book Compaction (> `TRIGGER_USAGE_TIER_5`%, top-N configurable)  
• Trigger: `TRIGGER_USAGE_TIER_5` (default = 85%)  
• Mechanism: logical order-book compaction  
• Action:
  - snapshot the top `TOP_N` levels (default = 100) from both sides
  - clear the existing bid and ask maps
  - reinsert the retained price levels  
• Purpose: reduce the number of active price levels and retain the most relevant market depth.

This operation does not release the underlying pool resource or reset the Arena. The pool may reuse previously allocated nodes, but the upstream Arena allocation is not reclaimed by this operation.

Tier 6 — Fail‑Safe Restart (> `TRIGGER_USAGE_TIER_6`%, configurable)  
• Trigger: `TRIGGER_USAGE_TIER_6` (default = 90%)  
• Mechanism: full session restart  
• Action:
  - break out of the processing loop  
  - destroy OrderBook + WebSocket  
  - reset the Arena  
  - start a fresh session  
• Purpose: guarantee deterministic recovery and prevent `std::bad_alloc` in the hot path


### 7.2 Hysteresis and Stability

Hysteresis thresholds are configured to prevent repeated activation of memory-pressure actions.

The monitored usage is cumulative upstream Arena allocation usage. Individual map-node deallocations and order-book culling do not reduce this counter because the monotonic resource does not reclaim individual allocations.

The configured `HYSTERESIS_RESET` threshold is therefore a reset condition for the monitoring state, not a measurement of reclaimed live memory.

A full reset of the monitoring counter occurs when the Arena monitoring resources are reconstructed during session recovery.

### 7.3 Reference Anchors

Different tiers use different reference anchors:

• Mid‑price anchor:
  - used for Tier 1 filtering  
  - provides a symmetric, fair‑value boundary that remains stable even when
    the spread widens  

• Best‑price anchor:
  - used for Tier 2 and Tier 3 culling  
  - protects the levels most likely to trade while discarding deep, low‑value
    depth  


### 7.4 Order-Book Compaction (Tier 5)

Tier 5 reduces the active order-book depth when memory pressure crosses the configured threshold.

The operation:

1. Snapshots the top N bid and ask levels.
2. Clears the existing order-book maps.
3. Reinserts the retained levels.

Because the order book uses `unsynchronized_pool_resource`, deallocated map nodes can be reused by subsequent insertions.

However, this operation does not release the pool's internal allocations or reclaim memory from the monotonic upstream resource. It is therefore a reduction in active order-book size, not a full Arena compaction or memory reset.

Full memory reclamation requires destroying all containers using the resource, followed by resetting or reconstructing the allocator chain.

### 7.5 Stress Test Note

During stress testing with a very small arena (e.g., 1MB) under **Design‑1
(Monotonic + Monitor, no pool)**, triggering the Tier‑6 fail‑safe restart too
late (e.g., above ~90% usage) can lead to allocation failures. In this mode,
all allocations advance the monotonic upstream pointer, and there is no pool
reuse to absorb churn. Once the remaining headroom is too small, even a single
large allocation (e.g., a burst of new price levels) can exhaust the arena
before the watchdog threshold is reached.

For such constrained environments when running Design‑1, the Tier‑6 trigger
must be configured lower to preserve enough breathing room for safe operation.

Under **Design‑2 (Pool → Monitor → Monotonic)**, the allocator stack stabilises
around a low steady‑state usage (≈5.88% in Docker, ≈6.42% native), and this
pathological behaviour does not occur in practice. The pool layer recycles
small allocations, preventing monotonic runaway and keeping the arena usage
effectively flat over long‑running sessions.


--------------------------------------------------------------------------------
8. Orchestration & Session Lifecycle
--------------------------------------------------------------------------------

The application is wrapped in an outer orchestrator loop. If a session exceeds
critical memory limits or encounters unrecoverable network issues, the
orchestrator performs a hard reset:

1. graceful shutdown of the WebSocket client  
2. destruction of the OrderBook (releasing map nodes)  
3. reset of the arena pointer to the start of the buffer  
4. re‑initialization of a fresh trading session  

This design favours deterministic recovery over partial, ad‑hoc repair.

--------------------------------------------------------------------------------
9. File Structure
--------------------------------------------------------------------------------

src/
│
├── main.cpp
│
├── websocket/
│   ├── GeminiClient.hpp
│   └── GeminiClient.cpp
│
├── orderbook/
│   ├── OrderBook.hpp
│   └── OrderBook.cpp
│
├── types/
│   ├── TopOfBook.hpp
│   ├── BestBidAsk.hpp
│   └── Side.hpp
│   └── Constants.hpp
│ 
│
├── util/
│   ├── JsonParser.hpp
│   ├── JsonParser.cpp
│   └── PrintUtils.hpp
│
└── memory/
    ├── Arena.hpp
    └── MonitoredResource.hpp

Top‑level:
• CMakeLists.txt  
• run.sh  
• docker_run.sh  
• Dockerfile  
• .dockerignore  

--------------------------------------------------------------------------------
10. Summary
--------------------------------------------------------------------------------

The engine combines:

• std::pmr::map for stable, sorted price‑level storage  
• a layered PMR allocator stack for deterministic allocation behaviour  
• a single‑writer update path with no mutexes on the hot path  
• tiered memory‑pressure handling for long‑running stability  
• a simple, robust WebSocket client layer via IXWebSocket  

The result is an allocator-aware, single-writer market-data engine designed for predictable memory usage, controlled resource management and continuous WebSocket-based order-book reconstruction.
