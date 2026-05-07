// OrderBook.hpp
#pragma once

#include <map>
#include <memory_resource>
#include <cstdint> 
#include <string>

#include "types/Constants.hpp"
#include "memory/MonitoredResource.hpp"
#include "types/BestBidAsk.hpp"
#include "types/Side.hpp"


/**
 * OrderBook
 *
 * Maintains a price-level order book using:
 *  - bids: descending map
 *  - asks: ascending map
 *  - Memory Observer: MonitoredResource to track memory usage and trigger Tier-1 to Tier-6 memory control techniques when needed.
 *    Backed by a monotonic memory resource for deterministic allocation.
 */
class OrderBook 
{

 private: 

    //Accuracy & Performance Optimization:
    //Use int64_t for price to achieve fixed-point representation, which is more accurate and faster for comparisons than double.
    using PmrMapDesc = std::pmr::map<int64_t, double, std::greater<int64_t>>; //{price, qty}, sorted descending by price (for bids)
    using PmrMapAsc  = std::pmr::map<int64_t, double>; //{price, qty}, sorted ascending by price (for asks)
    
    // Hot Path: Constantly updated maps
    // Cache line away from other variables
    alignas(std::hardware_destructive_interference_size) PmrMapDesc _bids;
    alignas(std::hardware_destructive_interference_size) PmrMapAsc  _asks;
   
    // For memory management:
    // Ensure the monitor pointer doesn't sit on the same cacheline as frequently changing data to avoid cache invalidation
    // Control Path: But here, it's read only once initialised changed pointers, no  need to align
    MonitoredResource* _monitor{nullptr};

    // For monitoring the frequency of Memory management tiers(1-6) actions (for logging or adaptive tuning).
    bool _tier1ActionLogged {false};
    bool _tier2ActionLogged {false};
    bool _tier3ActionLogged {false};
    bool _tier4ActionLogged {false};
    bool _tier5ActionLogged {false};

public:

    //Supports both Design 1 & 2:
    //If we want to bypass std::pmr::unsynchronized_pool_resource, Orchestrator does not need to pass uprPool
    OrderBook(MonitoredResource* monitor, std::pmr::unsynchronized_pool_resource* uprPool = nullptr);

    
    void applyPriceLevelUpdate(const Side& side, int64_t price, double qty);

    BestBidAsk bestBidAsk() const;

    void clear();

    //Memory Managment: Tier-5
    //For extreme cases where we need to aggressively free up memory, we can snapshot the top N levels, 
    //clear the maps to free all memory, and then re-insert the saved levels.
    void compactOrderbookAndReleaseMemory(int topN = Constants::TOP_N);


private:

    static void applyToSide(auto& sideMap, double price, double qty);

    double computeMidPrice() const;
    
    //--------------------------------------------------------------------------//
    // ** Tier-1: Passive Filtering (Gatekeeping) *
    // -------------------------------------------------------------------------//
    //Passive filtering acts as a pre-filter. It prevents the "trash" data—price levels X% 
    //or more away from the mid-price—from ever entering the memory pool.

    //Pros: It significantly slows down the rate at which the Arena fills up.

    //Cons: It doesn't help with the data already inside the book. If the market price moves significantly, 
    //levels that were once "valid" become "stale," but they will stay in the maps forever because the WebSocket 
    //only sends updates for active levels, not deletions for every far-away level.
    bool shouldIgnoreIncomingPrice(double price, double thresholdPercent = Constants::THRESHOLD_TIER_1); 


    //--------------------------------------------------------------------------//
    // ** Tier-2 & 3:  Active Culling (Emergency Housekeeping) **
    // -------------------------------------------------------------------------//
    //Culls (remove/erase) existing price levels when memory usage threshold TRIGGER_USAGE_TIER_2/3 is breached. 
    //For Gemini BTC/USD aggressive market, we can expect a lot of updates at deep levels that are far from best price, 
    //which can quickly fill up our Arena. 
    //By culling levels that are more than THRESHOLD_TIER_2% and THRESHOLD_TIER_3% away from the best bid/ask, 
    //we can free up memory while still keeping the most relevant price levels for trading decisions.
    void cullDeepLevelsActively(double thresholdPercent);
    
    //----------------------------------------------------------------------------------//
    // ** Tier-4:  Limit orderbook depth **
    // At high TRIGGER_USAGE_TIER_4% memory usage, Erase nodes beyond MAX_PRICE_LEVELS
    // ---------------------------------------------------------------------------------//
    //A less expensive alternative than compaction that simply enforces a hard cap on the number of 
    //price levels in the book, keeping only the top N levels on each side.
    void enforceMaxLevels();
};
