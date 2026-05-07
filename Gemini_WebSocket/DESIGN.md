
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
2. Order Book Data Structure
--------------------------------------------------------------------------------

### 2.1 Container Choice — std::pmr::map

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

### 2.2 Why not flat_map?

Vector‑backed sorted containers suffer from:

• O(N) insertion due to shifting  
• unpredictable reallocations  
• latency spikes under high churn  

For real‑time market‑data workloads, consistency and tail‑latency stability are
more important than peak throughput. `std::pmr::map` provides that stability.

--------------------------------------------------------------------------------
3. Memory Architecture — Layered PMR Allocator Stack
--------------------------------------------------------------------------------

### 3.1 Motivation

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

This design eliminates heap allocations on the hot path for order book updates (including std::pmr::map node allocations) by serving them from a pre-allocated arena.
Memory usage becomes stable and allocation latency deterministic, with no dependence on the system allocator during steady-state operation.

### 3.2 Design‑1 vs Design‑2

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

### 3.3 Combined Design Advantage

While monotonic_buffer_resource (MBR) is the fastest per allocation and
unsynchronized_pool_resource (UPR) is more memory‑efficient in isolation,
combining them overcomes the limitations of each:

• MBR provides deterministic, O(1) pointer‑bump upstream allocations.  
• UPR absorbs high‑churn small allocations via free‑lists, preventing monotonic
  runaway.  
• MonitoredResource exposes usage metrics and high‑water marks.

The combined chain delivers:

• deterministic latency (no heap)  
• stable memory footprint (no monotonic exhaustion)  
• high throughput (UPR reuse + MBR upstream)  
• safe long‑running behaviour without restarts  

Heap allocations may still occur during initialization (e.g., container setup or library internals), 
but the steady-state hot path remains fully arena-backed.

### 3.4 Alignment Requirements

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

### 3.5 Warm‑Buffer Behaviour

Before constructing the pool resource, the arena buffer is zero‑filled:

    std::fill(_buffer, _buffer + _cacheAlignedSize, std::byte{0});

Rationale:

• ensures physical pages are mapped before the hot path  
• avoids page faults during trading  
• prevents overwriting pool metadata (the pool allocates internal structures
  during its constructor; zeroing after pool construction would corrupt them)

### 3.6 Reset Ordering (Critical)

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
4. Update Processing Model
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
5. WebSocket Layer
--------------------------------------------------------------------------------

### 5.1 Library Choice — IXWebSocket

IXWebSocket is used for market‑data ingestion because it provides:

• a clean threading model (dedicated network thread)  
• built‑in reconnection logic  
• correct handling of TLS, fragmentation, and keep‑alive  
• minimal boilerplate for a client‑only use case  

### 5.2 Threading Model

• IXWebSocket runs its own internal network thread (T2).  
• Incoming messages are delivered to a callback on that thread.  
• All message parsing, order book updates, and top-of-book output are performed on this single thread.  
• The main thread handles process lifecycle, orchestration, and telemetry.

In the current implementation, output is performed on the same thread to preserve strict ordering and avoid synchronization overhead.  
In production, output could be decoupled to isolate I/O from the hot path if needed.

This single-writer model avoids mutexes on the hot path and keeps the update flow deterministic.

--------------------------------------------------------------------------------
6. Memory Control & Defense‑in‑Depth
--------------------------------------------------------------------------------

The engine operates within a fixed‑size arena (I tested with 1 MB. It's configurable in Constants::ARENA_SIZE_MB). 
To maintain predictable behaviour over long‑running sessions, it uses a tiered memory‑pressure strategy.

### 6.1 Tiered Strategy Overview  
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

Tier 5 — Compaction (> `TRIGGER_USAGE_TIER_5`%, top‑N configurable)  
• Trigger: `TRIGGER_USAGE_TIER_5` (default = 85%)  
• Mechanism: compaction + arena rebuild  
• Action:
  - snapshot top `TOP_N` levels (default = 100)  
  - call `pool->release()` to drop internal structures  
  - rebuild the book into a fresh contiguous region  
• Purpose: eliminate fragmentation and restore a clean memory layout

Tier 6 — Fail‑Safe Restart (> `TRIGGER_USAGE_TIER_6`%, configurable)  
• Trigger: `TRIGGER_USAGE_TIER_6` (default = 90%)  
• Mechanism: full session restart  
• Action:
  - break out of the processing loop  
  - destroy OrderBook + WebSocket  
  - reset the Arena  
  - start a fresh session  
• Purpose: guarantee deterministic recovery and prevent `std::bad_alloc` in the hot path


### 6.2 Hysteresis and Stability

Hysteresis is applied to prevent rapid oscillation (“chatter”) around memory‑usage
thresholds. All hysteresis behaviour is fully configurable via `Constants.hpp`.

• Tier‑2 and Tier‑3 culling activate when usage exceeds  
  `TRIGGER_USAGE_TIER_2` (75%) and `TRIGGER_USAGE_TIER_3` (80%) respectively.

• The alert state (`_alertTriggered`) is only cleared once usage falls below  
  `HYSTERESIS_RESET` (default = 60%), ensuring a safe margin before returning to
  normal operation.

This hysteresis window (`HYSTERESIS_RESET` < `TRIGGER_USAGE_TIER_2`) ensures that
once memory‑pressure logic is engaged, it has room to work without repeatedly
toggling on/off as usage fluctuates.


### 6.3 Reference Anchors

Different tiers use different reference anchors:

• Mid‑price anchor:
  - used for Tier 1 filtering  
  - provides a symmetric, fair‑value boundary that remains stable even when
    the spread widens  

• Best‑price anchor:
  - used for Tier 2 and Tier 3 culling  
  - protects the levels most likely to trade while discarding deep, low‑value
    depth  

### 6.4 Deterministic Recovery (Tier 5)

Tier 5 compaction addresses potential fragmentation inside the pool resource:

• snapshot the top N levels  
• call pool->release() to force the underlying MonitoredResource to provide a
  fresh contiguous block  
• rebuild the book from the snapshot  

This ensures that even after long periods of high‑frequency “flickering”
updates, the memory layout remains suitable for cache‑friendly traversals.

### 6.5 Stress Test Note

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
7. Orchestration & Session Lifecycle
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
8. File Structure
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
9. Summary
--------------------------------------------------------------------------------

The engine combines:

• std::pmr::map for stable, sorted price‑level storage  
• a layered PMR allocator stack for deterministic allocation behaviour  
• a single‑writer update path with no mutexes on the hot path  
• tiered memory‑pressure handling for long‑running stability  
• a simple, robust WebSocket client layer via IXWebSocket  

The result is a deterministic, allocator‑aware, production‑grade design aligned
with real‑world market‑data engineering practices.
