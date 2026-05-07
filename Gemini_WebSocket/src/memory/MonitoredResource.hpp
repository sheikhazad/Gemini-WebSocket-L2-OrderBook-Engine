//MonitoredResource.hpp
//#pragma message(">>> USING MonitoredResource.hpp FROM: " __FILE__)

#pragma once
#include <memory_resource>
#include <iostream>
#include <atomic>
#include "types/Constants.hpp"

/*
 * std::pmr::map
    ↓
std::pmr::unsynchronized_pool_resource   (reuse, free-lists)
    ↓
MonitoredResource                        (telemetry only)
    ↓
pmr::monotonic_buffer                    (REAL allocator of fixed arena memory)
    ↓
std::byte _buffer[N]                     ( fixed memory)


 * MonitoredResource
 * -----------------
 * A decorator for std::pmr::memory_resource that tracks allocation metrics.
 * We use this to monitor "Hot Path" memory health without modifying the business logic (OrderBook).
 */
class MonitoredResource : public std::pmr::memory_resource {

private:

    //std::pmr::monotonic_buffer_resource is derived class of std::prm::memory_resource
    std::pmr::memory_resource* _upstream; //(upstream = mbr)
    size_t _totalSize;
    std::atomic<size_t> _usedBytes;
    std::atomic<bool> _alertTriggered;

public:
    explicit MonitoredResource(std::pmr::memory_resource* upstream, size_t totalSize)
        : _upstream(upstream), _totalSize(totalSize), _usedBytes(0), _alertTriggered(false) {}

    /**
     * Returns current memory usage as a percentage (0.0 to 100.0).
     * Used to decide when to trigger memory management Tiers-1 to Tiers-6
     */
    double getUsagePercentage() const {
        return (static_cast<double>(_usedBytes.load()) / _totalSize) * 100.0;
    }

    bool isAlertTriggered() const {
        return _alertTriggered.load(std::memory_order_relaxed);
    }

    /**
     * Reset after all memory management Tiers-1 to Tiers-5 are complete. This allows the system to alert again 
     * if memory usage drops and then climbs back to say X% (say 80%).
     */
    void resetAlert() {
        _alertTriggered.store(false, std::memory_order_relaxed);
    }

    
    /**
     * Resets the byte counter to zero. Must be called only when the 
     * underlying upstream resource (MBR) has also been released.
     */
    void resetUsage() {
        _usedBytes.store(0, std::memory_order_relaxed);
        _alertTriggered.store(false, std::memory_order_relaxed);
    }
    

protected:
   
    // The core of the monitoring logic is in do_allocate, which is called for every allocation request by the pool.
    void* do_allocate(size_t requested_bytes, size_t alignment) override {
       
        // Goal: Alerting when TRIGGER_USAGE_TIER_2% threshold is crossed.
        // In real HFT, this would push to a lock-free ring buffer for an external 
        // monitoring thread to handle, avoiding I/O latency in the market data thread.
        //When memory usage exceeds TRIGGER_USAGE_TIER_2% we can handle the situation in many ways depending on the requirements like:
        //1. Cull price passively 
        //2. Cull price actively 
        //3. Log the event and increase pre-allocation Arena size for next session.
        //4. Switch failover to a secondary system with more memory (if we have one).
        //5. Limit orderbook depth etc
        if (!_alertTriggered && getUsagePercentage() > Constants::TRIGGER_USAGE_TIER_2)
        {
            std::cerr << "[ALERT] OrderBook Arena usage: "
                      << getUsagePercentage()
                      << " > threshold of " 
                      << Constants::TRIGGER_USAGE_TIER_2 
                      << "% (" 
                      << _usedBytes.load() << "/" << _totalSize << " requested_bytes). "
                      << "Action: Triggering emergency culling." << std::endl; // std::endl forces a flush

            _alertTriggered.store(true, std::memory_order_relaxed); 
        }

        //To stop the alerts from screaming, don't reset the alert immediately. 
        //Only reset it if usage drops below a safe threshold (like 70%).
        //i.e. Only reset if we have actually cleared significant space
        //Will ever become false for a monotonic buffer? True only if we reset the Arena and the Monitor together
        if (_alertTriggered && getUsagePercentage() < Constants::HYSTERESIS_RESET) 
        {
            _alertTriggered.store(false, std::memory_order_relaxed);  
        }


        try {
            //Delegate the actual allocation to the upstream (Buffer resource like the monotonic buffer) 
            //and return to the downstream (pmr::map for Design-1, uprPool for Design-2).
             void* ptr = _upstream->allocate(requested_bytes, alignment);  

            if (!ptr) {
                std::cerr << "[FATAL] MonitoredResource::do_allocate got nullptr from upstream: "
                          << "requested=" << requested_bytes
                          << " alignment=" << alignment << "\n";
                std::abort();
            }


            // requested_bytes may not be the actual allocated size.
            //MonitoredResource cannot know the true allocated size. 
            // Estimate the actual allocated size. PMR does not expose the true block size,
            // so this rounds the request up to the alignment boundary for monitoring purposes.
            size_t estimate_allocated = (requested_bytes + (alignment - 1)) & ~(alignment - 1);
            
            //Update the byte counter: Atomic increment to track usage safely across threads
            //Do not pre-add as allocation can be failed and exception can be thrown      
            _usedBytes.fetch_add(estimate_allocated, std::memory_order_relaxed);
            
            return ptr;

        } catch (const std::bad_alloc& e) {
            std::cerr << "[FATAL] Allocation of " << requested_bytes << " requested_bytes x "
                      << Constants::MAX_BLOCKS_PER_CHUNK 
                      << " max_blocks_per_chunk  = "
                      << static_cast<double>(requested_bytes * Constants::MAX_BLOCKS_PER_CHUNK) / (1024*1024)
                      << "MB (minimum) failed at " 
                      << getUsagePercentage() << "% usage." << std::endl;
            throw; 
        }
    }

    // Monotonic buffers do not deallocate individually, but we pass the call 
    // to maintain the decorator contract.
    void do_deallocate(void* p, size_t requested_bytes, size_t alignment) override 
    {
        //_usedBytes.fetch_sub(requested_bytes); // Monotonic buffers don't actually free memory, 
        //so we don't decrement the counter here.
        _upstream->deallocate(p, requested_bytes, alignment);
    }

    bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override {
        return this == &other;
    }

};