// Arena.hpp
#pragma once
#include <memory_resource>
#include <vector>
#include <algorithm> 
#include <map>
#include "MonitoredResource.hpp"

/****************************************************************************************************
 * Arena with monitoring
 * Provides a pre-allocated memory region
****************************************************************************************************
 *  DESIGN CHOICE: Monotonic vs Pool (UPR) — Performance Rationale
 *  ---------------------------------------------------------------
 *
 *  This Arena supports two allocator chains:
 *
 *      Design‑1 (Monotonic + Monitor)
 *          std::pmr::map
 *              ↓
 *          MonitoredResource
 *              ↓
 *          monotonic_buffer_resource
 *              ↓
 *          Fixed aligned buffer
 *              ↓
 *          null_memory_resource (no heap fallback)
 *
 *      Design‑2 (unsynchronized_pool_resource + Monitored + Monotonic)
 *          std::pmr::map
 *              ↓
 *          unsynchronized_pool_resource (reuses small blocks)
 *              ↓
 *          MonitoredResource
 *              ↓
 *          monotonic_buffer_resource
 *              ↓
 *          Fixed aligned buffer
 *
 *  PERFORMANCE SUMMARY (based on real system behaviour):
 *  -----------------------------------------------------
 *  • Design‑1 (pure monotonic) is the *fastest per allocation* in isolation. It performs an O(1)
 *    pointer bump with zero metadata and zero free‑list overhead. However, monotonic allocators
 *    never reclaim memory. Under real market‑data churn, the upstream pointer advances continuously.
 *    In practice this causes the Arena to fill rapidly (e.g., 30% → 90% in seconds), triggering
 *    watchdog restarts.
 *
 *  • Design‑2 (UPR + Monotonic) introduces a small per‑allocation overhead (free‑list lookup,
 *    block‑size binning), but stabilises memory usage. Small, frequent allocations are recycled
 *    from UPR free‑lists, so the monotonic upstream is barely touched after warm‑up. In production
 *    runs this keeps Arena usage flat (≈5.88% in my test) indefinitely, eliminating forced restarts.
 *
 *  COMBINED DESIGN ADVANTAGE:
 *  ---------------------------
 *  While monotonic_buffer_resource (MBR) is faster than UPR in isolation, and UPR is more memory‑
 *  efficient than MBR in isolation, *combining* both overcomes the limitations of each:
 *
 *      • MBR provides deterministic, O(1) pointer‑bump upstream allocations.
 *      • UPR absorbs high‑churn small allocations via free‑lists, preventing monotonic runaway.
 *
 *  The result is a hybrid allocator that is *faster in real workloads* than either MBR‑only or
 *  UPR‑only designs. MBR‑only suffers from rapid memory exhaustion; UPR‑only suffers from heap
 *  fallback and unpredictable latency. The combined chain (UPR → Monitor → MBR → fixed buffer)
 *  delivers:
 *
 *      - deterministic latency (no heap)
 *      - stable memory footprint (no monotonic runaway)
 *      - high throughput (UPR reuse + MBR upstream)
 *      - safe long‑running behaviour without restarts
 *
 *  ENGINEERING DECISION:
 *  ---------------------
 *  For short‑lived sessions or micro‑benchmarks, Design‑1 is theoretically fastest.
 *  For *real* long‑running market‑data workloads, the combined Design‑2 chain is faster *overall*
 *  because it avoids monotonic exhaustion, prevents watchdog resets, and maintains a stable memory
 *  footprint while still benefiting from MBR’s deterministic upstream behaviour.
 *
 *  This Arena therefore defaults to Design‑2 for correctness, stability, and real‑world throughput,
 *  while still allowing Design‑1 for specialised scenarios where session restarts are acceptable and
 *  maximum raw allocation speed is required.
 ****************************************************************************************************/

 /* -----------------------------------------------------------------------------------------------
 *  HOW TO SWITCH BETWEEN DESIGN‑1 AND DESIGN‑2
 *  ----------------------------------------------------------------------------------------------
 *  Arena is intentionally designed so that *its own implementation never changes* when switching
 *  between allocator strategies. The choice of Design‑1 vs Design‑2 is made entirely by the client
 *  code when constructing the OrderBook.
 *
 *  DESIGN‑1 (Monotonic + Monitor)
 *      Usage:
 *          OrderBook book(arena.getMonitoredResource());
 *
 *      Allocator chain:
 *          std::pmr::map → MonitoredResource → monotonic_buffer_resource → fixed buffer
 *
 *
 *  DESIGN‑2 (UPR + Monitor + Monotonic)
 *      Usage:
 *          OrderBook book(arena.getMonitoredResource(),
 *                         arena.getUnsynchronizedPoolResource());
 *
 *      Allocator chain:
 *          std::pmr::map → unsynchronized_pool_resource → MonitoredResource
 *                        → monotonic_buffer_resource → fixed buffer
 *
 *
 *  IMPORTANT:
 *      • Arena does not need to be modified when switching designs.
 *      • The only change is which OrderBook constructor overload is selected.
 *
 *  This separation keeps Arena robust and allows the client to choose the optimal allocator
 *  strategy for the workload without touching the Arena implementation.
 * ----------------------------------------------------------------------------------------------*/

class Arena 
{

private:
    
    /*
    IMPORTANT: PMR upstream memory *must* be properly aligned.

    std::pmr::monotonic_buffer_resource assumes that the upstream buffer it receives
    is aligned to at least max_align_t (typically 16 bytes). However:

        • std::byte has alignment = 1
        • std::vector<std::byte> is NOT guaranteed to provide max_align_t alignment
        • std::unique_ptr<std::byte[]> also provides only 1‑byte alignment

    If a monotonic_buffer_resource is constructed on top of such a buffer, it may
    return misaligned pointers to downstream containers (e.g., std::pmr::map nodes).
    This results in undefined behaviour, often manifesting as segmentation faults
    under load.

    Therefore the Arena uses std::aligned_alloc() to obtain a buffer with guaranteed
    max_align_t (or cache‑line) alignment, ensuring that all PMR allocations are
    correctly aligned and safe on all platforms.
    */
    std::byte* _buffer;
    size_t _cacheAlignedSize {0};

    //Design 1: Monotonic Buffer with Monitoring 
    // 1. Raw Storage
    std::unique_ptr<std::pmr::monotonic_buffer_resource> _mbr;

    // 2. Monitor Storage: Monitoring Decorator: Tracks usage and triggers alerts for culling.
    //Member _monitor requires that it's constructed before starting Arena's constructor {} body as 
    //_monitor doesnt have default constructor and need _mbr which is not constructed yet.
    // _mbr is constructed in constructor {} body. As _monitor depend on other incomplete objects, 
    //it needs to delay construction by using unique_ptr or std::optional
    //MonitoredResource _monitor; 
    std::unique_ptr<MonitoredResource> _monitor;

    //Design 2
    // 3. Pool pulls from Monitor: 
    std::unique_ptr<std::pmr::unsynchronized_pool_resource> _uprPool; 

public:
    explicit Arena(size_t size)
        : _buffer(nullptr)
          /*
          _uprPool(std::pmr::pool_options{ 32, 128
                                           // Smaller chunks are safer for tiny Arenas and reduce fragmentation, but increase upstream calls and CPU overhead.
                                           //.max_blocks_per_chunk = 512, //Higher value fewer upstream calls, better throughput
                                          // .max_blocks_per_chunk = 32, //Higer value means risk of bad_alloc before Arena reset (our Arena is tiny 16MB)
                                           
                                           //Should be sized to fit the largest expected allocation (e.g., _bids/_asks map node size) to avoid fragmentation and ensure efficient use of the pool.
                                           //If sizeof(std::pmr::map<int64_t,double>::node_type) > 128, then:
                                           //unsynchronized_pool_resource does not manage those nodes.
                                           //All map node allocations go straight to upstream : _monitor → _mbr.
                                           //for any allocation ≤ 128 bytes, the pool reuse freed nodes
                                           //.largest_required_pool_block = 128 
                                        }, 
                                           &_monitor
                                           //std::pmr::new_delete_resource() // Ask memory from heap not Arena
                                           
                                        ) */
          
    {
        std::cout << "[SYSTEM] Initializing Arena with " 
          << static_cast<double>(size) / (1024 * 1024) 
          << " MB\n";
        
        using MapType = std::pmr::map<int64_t, double>;
        std::cout << "[SYSTEM] Pair Size: " << sizeof(MapType::value_type) << " bytes\n";
        std::cout << "[SYSTEM] Actual Node Size: " << sizeof(MapType::node_type) << " bytes\n\n";

        
        // aligned_alloc() requirements:
        //   - alignment must be a power of two (e.g., 64)
        //   - size must be a multiple of alignment
        // NOTE: size does NOT need to be a power of two.
        // We simply round the requested size UP to the next cache-line multiple.
        _cacheAlignedSize = nextMultipleOfCacheline(size);
        
        // Step 1: Allocate cache-line-aligned storage
        _buffer = static_cast<std::byte*>(std::aligned_alloc(Constants::CACHE_LINE, _cacheAlignedSize));
        if (!_buffer) throw std::bad_alloc{};

        // Step 2: Construct monotonic with real buffer
        //used std::pmr::null_memory_resource() instead of std::pmr::new_delete_resource() to avoid asking memory from heap 
        _mbr = std::make_unique<std::pmr::monotonic_buffer_resource>(_buffer, _cacheAlignedSize, std::pmr::null_memory_resource()); 


        // Step 3: THEN construct monitor (now valid upstream _mbr exists)
        _monitor = std::make_unique<MonitoredResource>(_mbr.get(), _cacheAlignedSize);

        // IMPORTANT: Warm the buffer BEFORE constructing unsynchronized_pool_resource.
        // The pool allocates internal metadata during its constructor(contrary to general
        // perception that "Pool allocates only when we allocate from it"). If we zero the
        // buffer afterwards, we overwrite the pool’s free-lists and bookkeeping blocks.
        // That corruption causes the pool to return invalid pointers → map node write → SEGV.

        // HFT Best Practice: Warm the memory to prevent page faults during the hot path.
        // This ensures the OS maps physical pages to our buffer before we start trading.
        std::fill(_buffer, _buffer + _cacheAlignedSize, std::byte{0});

        // Step 4: pool last
        std::pmr::pool_options poolOpt{};
        poolOpt.max_blocks_per_chunk = 0;          // let libstdc++ choose
        //Let libstdc++ choose the optimal upper bound bin size for small‑object bins based on observed allocation patterns.
        poolOpt.largest_required_pool_block = 0;   
        _uprPool = std::make_unique<std::pmr::unsynchronized_pool_resource>(poolOpt, _monitor.get());

        //fill(_buffer ...) => Danger
                
    }

    /**
     * Safely clears the arena for reuse. 
     * CRITICAL: Only call this when all objects using this memory (like OrderBook) have been cleared/destroyed.
     */
    void reset() {  

        /*
        Following 1, 2, 3 orders are important bcauese:
        Pool keeps internal free-lists → if we reset arena first, it may:
        -reuse invalid pointers
        -hit UB under load (rare but catastrophic)
        So order matters:  pool → _mbr (memory) → monitor
        */

        // 1. Destroy pool first (clears free lists)
        // Reset/clear the Pool's internal state (it might still hold pointers to released memory).
        //If we call _mbr.release() but don't re-initialize _uprPool, the pool will still believe it has valid nodes 
        //in its "free list". Next time we try to allocate, the pool will give us a pointer to memory that it thinks it owns, 
        //but that memory is now "outside" the new monotonic pointer range, leading to undefined behavior or a crash.
        _uprPool.reset(); //std::unique_ptr<>::reset() => Deletes the currently owned object

        // 2. Reset monotonic buffer to start of _buffer
        //_mbr.release(); //It's wrong. std::unique_ptr<>::release() => Pointer release (give up ownership WITHOUT deleting)
        _mbr->release();

        //No need to reconstruct _mbr, it just need to point to start of _buffer by release()

        // 3. Reconstruct monitor with fresh state
        _monitor.reset(); //std::unique_ptr<>::reset() => Deletes the currently owned object
        _monitor = std::make_unique<MonitoredResource>(_mbr.get(), _cacheAlignedSize);

        // 4. Reconstruct pool on top of fresh monitor
        _uprPool = std::make_unique<std::pmr::unsynchronized_pool_resource>(std::pmr::pool_options{}, _monitor.get());
                                           
    }

    static inline std::size_t nextMultipleOfCacheline(std::size_t alignedSize)
    {
        /*
        if (alignedSize % Constants::CACHE_LINE != 0)
        alignedSize += Constants::CACHE_LINE - (alignedSize % Constants::CACHE_LINE);
        */
        //Branchless, Faster approach
        alignedSize = (alignedSize + Constants::CACHE_LINE - 1) & ~(Constants::CACHE_LINE - 1); 
        return alignedSize;

    }


    ~Arena()
    {
        _uprPool.reset();
        _monitor.reset();
        _mbr.reset();

        std::free(_buffer);
        _buffer = nullptr;
    }

    /**
     * Returns the pointer to the MonitoredResource.
     * The OrderBook will use this to initialize its internal maps.
     */
    MonitoredResource* getMonitoredResource() { return _monitor.get(); }

    //Design 2.2: 
    //The OrderBook will use this to initialize its internal maps.
    std::pmr::unsynchronized_pool_resource* getUnsynchronizedPoolResource() { return _uprPool.get(); }

};


