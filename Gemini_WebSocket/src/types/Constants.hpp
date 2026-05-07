//Constants.hpp
//#pragma message(">>> USING Constants.hpp FROM: " __FILE__)

#pragma once
#include <cstdint>
#include <cstddef>
#include <new> // For std::hardware_destructive_interference_size

#ifdef __cpp_lib_hardware_interference_size
    using std::hardware_destructive_interference_size;
#else
    // Default to 64 bytes, which is standard for most x86/ARM L1 cache lines
    constexpr std::size_t hardware_destructive_interference_size = 64;
#endif


namespace Constants 
{
    static constexpr size_t CACHE_LINE = std::hardware_destructive_interference_size;

    //Arena size
    static constexpr size_t ARENA_SIZE_MB = 1; //1 MB

    static constexpr size_t MAX_BLOCKS_PER_CHUNK = 32; // Number of blocks per chunk

    //Accuracy & Performancy:
    //Price Representation (Double vs. Fixed-Point):
    //Using double for prices can lead to precision issues (e.g., $0.1 + 0.2 is not equal to 0.3$)
    //Using fixed-point integers (e.g., int64_t representing price * 100,000,000) makes price comparisons perfectly accurate 
    //and improves the performance of std::pmr::map as integer comparisons are faster than floating-point comparisons
    // 10^8 for 8 decimal places of precision (Gemini BTC/USD standard)
    static constexpr int64_t PRICE_SCALE = 100'000'000;
    
    

    //For Memory management and performance optimisation:
    //---------------------------------------------------//
    //Tier 1 — Passive Filter (Always Active, configurable) 
    static constexpr double TRIGGER_USAGE_TIER_1 = 0.0; //0.0 = Always executed, we can change based on memory usage 
    static constexpr double THRESHOLD_TIER_1     = 0.01;//Filter Price levels that are 1% away from mid-price

    //Tier 2 — Standard Cull (> ~75% usage, configurable )  
    static constexpr double TRIGGER_USAGE_TIER_2 = 75.0; //It's the value when _alertTriggered is set from MonitoredResource
    static constexpr double THRESHOLD_TIER_2     = 0.002; //Cull Price levels that are 0.2% away from best-price
    static constexpr double HYSTERESIS_RESET     = 60.0; //To reset _alertTriggered, must be < TRIGGER_USAGE_TIER_2


    //Tier 3 — Aggressive Cull (> ~80% usage, configurable)  
    static constexpr double TRIGGER_USAGE_TIER_3 = 80.0;
    static constexpr double THRESHOLD_TIER_3     = 0.001; //Cull Price levels that are 0.1% away from best-price
    
    //Tier-4: Limit orderbook level ( = 1000, executed always, configurable)
    static constexpr double TRIGGER_USAGE_TIER_4        = 0.0; // 0.0 = Always executed, we can change based on memory usage 
    static constexpr std::size_t MAX_PRICE_LEVELS = 1000; 


    //Tier 4 — Compaction (> ~85% usage, configurable)  
    static constexpr double TRIGGER_USAGE_TIER_5 = 85.0;
    static constexpr int TOP_N = 100;  //Number of top levels orderbook to preserve during compaction

    //Tier-6: Last breath : Reset Arena and restart session so that system keeps running
    static constexpr double TRIGGER_USAGE_TIER_6 = 90.0;


}
