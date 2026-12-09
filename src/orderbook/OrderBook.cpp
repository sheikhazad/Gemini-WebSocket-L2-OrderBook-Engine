//OrderBook.cpp
#include <cmath>
#include "OrderBook.hpp"
#include "types/Constants.hpp"


OrderBook::OrderBook(MonitoredResource* monitor, std::pmr::unsynchronized_pool_resource* uprPool) : 
                    _bids(uprPool ? static_cast<std::pmr::memory_resource*>(uprPool)
                    : static_cast<std::pmr::memory_resource*>(monitor)),
                    _asks(uprPool ? static_cast<std::pmr::memory_resource*>(uprPool)
                    : static_cast<std::pmr::memory_resource*>(monitor)),
                    _monitor(monitor)
{
    if (!monitor) {
        std::cerr << "[FATAL] monitor is null in OrderBook\n";
        std::abort();
    }
    if (!uprPool) {
        std::cout << "[ALLOC] Design‑1 active: std::pmr::map -> MonitoredResource -> MBR -> FixedBuffer (no UPR layer)\n\n";
    }
    else{
        std::cout << "[ALLOC] Design‑2 active: std::pmr::map -> UPR -> MonitoredResource -> MBR -> FixedBuffer (hybrid allocator stack)\n\n";
    }
}


void OrderBook::applyPriceLevelUpdate(const Side& side, int64_t price, double qty) 
{
    // Price must be positive and finite
    if (!std::isfinite(price) || price <= 0)
        return;

    // Reject invalid or corrupted inputs
    if (!std::isfinite(qty))
        return;

    //--------------------------------------------------------------------------//
    //Memory & Performance Optimization:
    //--------------------------------------------------------------------------//

    //--------------------------------------------------------------------------//
    // ** Tier-1: Passive Filtering (Gatekeeping) *
    // -------------------------------------------------------------------------//
    //Skip updates for price levels that are thresholdPercent% away from the mid-price
    if (_monitor->getUsagePercentage() > Constants::TRIGGER_USAGE_TIER_1) 
    {
        if(shouldIgnoreIncomingPrice(price, Constants::THRESHOLD_TIER_1)) 
        {
            return; 
        }
    }
    


    //Triggerred from MonitoredResource::do_allocate() when usage exceeds TRIGGER_USAGE_TIER_2%
    if (_monitor && _monitor->isAlertTriggered()) 
    {
        //--------------------------------------------------------------------------//
        // ** Tier-2:  Active Culling (Emergency Housekeeping) **
        // -------------------------------------------------------------------------//
        //Culls (remove/erase) existing price levels when memory usage threshold TRIGGER_USAGE_TIER_2 is breached. 
        //For Gemini BTC/USD aggressive market, we can expect a lot of updates at deep levels that are far from best price, 
        //which can quickly fill up our Arena. 
        //By culling levels that are more than THRESHOLD_TIER_2% away from the best bid/ask, 
        //we can free up memory while still keeping the most relevant price levels for trading decisions.

        // Culling Attempt 1: At TRIGGER_USAGE_TIER_2% memory usage, cull threshold = THRESHOLD_TIER_2%
        if (_monitor->getUsagePercentage() > Constants::TRIGGER_USAGE_TIER_2) 
        {
            if(!_tier2ActionLogged)
            {
                std::cout << "[SYSTEM] Tier-2:  Culling Attempt 1: Current Arena usage = "
                    << _monitor->getUsagePercentage() << "%, cull threshold = " 
                    << Constants::THRESHOLD_TIER_2*100 
                    << "% from best price." 
                    << std::endl;
            }

            size_t beforeB = _bids.size();
            size_t beforeA = _asks.size();
             
            cullDeepLevelsActively(Constants::THRESHOLD_TIER_2); 

            size_t afterB = _bids.size();
            size_t afterA = _asks.size();

            if(!_tier2ActionLogged)
            {
                std::cout << "[SYSTEM] Tier-2: Levels culled: Bids-" << (beforeB - afterB) << ", Asks-" << (beforeA - afterA)<< std::endl;
                _tier2ActionLogged = true; 
            }
        }
        else{
            _tier2ActionLogged = false; 
        }

        // Tier-3: Culling Attempt 2: At TRIGGER_USAGE_TIER_3% memory usage, cull threshold = THRESHOLD_TIER_3%
        if (_monitor->getUsagePercentage() > Constants::TRIGGER_USAGE_TIER_3) 
        { 
            if(!_tier3ActionLogged)
            {
                std::cout << "[SYSTEM] Tier-3:  Culling Attempt 2: Current Arena usage = "
                      << _monitor->getUsagePercentage()
                      << " > "
                      << Constants::TRIGGER_USAGE_TIER_3
                      << "% memory usage, cull threshold = " 
                      << Constants::THRESHOLD_TIER_3*100 
                      << "% from best price." << std::endl;
            }

            size_t beforeB = _bids.size();
            size_t beforeA = _asks.size();
            cullDeepLevelsActively(Constants::THRESHOLD_TIER_3); 
            size_t afterB = _bids.size();
            size_t afterA = _asks.size();
            
            if(!_tier3ActionLogged)
            {
                std::cout << "[SYSTEM] Tier-3: Levels culled: Bids-" << (beforeB - afterB) << ", Asks-" << (beforeA - afterA)<< std::endl;
                _tier3ActionLogged = true;
            }
        }
        else{
            _tier3ActionLogged = false; 
        }

        //------------------------------------------------------------------------------------------------------//
        // ** Tier-5:  At high TRIGGER_USAGE_TIER_5% memory usage, compact Orderbook at limit = TOP_N **
        // -----------------------------------------------------------------------------------------------------//
        //Compaction is expensive—it pauses processing for a few milliseconds. 
        //We only do this when we suspect fragmentation (when we've deleted nodes, but the memory usage won't go down). 
        //It is the "do or die" point. Without this, we will eventually hit automatic restart session.
        if (_monitor->getUsagePercentage() > Constants::TRIGGER_USAGE_TIER_5) 
        {
            if (_bids.size() + _asks.size() > Constants::TOP_N)
            {
                if(!_tier5ActionLogged)
                {
                    std::cout << "[SYSTEM] Tier-5: Current Arena usage = "
                            << _monitor->getUsagePercentage()
                            << " > "
                            << Constants::TRIGGER_USAGE_TIER_5
                            << "% memory usage, compact Orderbook and ReleaseMemory to Arena, preserving existing top "
                            << Constants::TOP_N << " price levels" << std::endl;   
                    
                    compactOrderbookAndReleaseMemory(Constants::TOP_N);
                    _tier5ActionLogged = true;    
                }
           }

                    
        }
        else{
            _tier5ActionLogged = false; 
        }
        
    }


    //----------------------------------------------------------------------------------//
    // ** Tier-4:  Limit orderbook depth **
    // At high TRIGGER_USAGE_TIER_4% memory usage, Erase nodes beyond MAX_PRICE_LEVELS
    // ---------------------------------------------------------------------------------//
    //A less expensive alternative than compaction that simply enforces a hard cap on the number of 
    //price levels in the book, keeping only the top N levels on each side.
    if (_monitor->getUsagePercentage() > Constants::TRIGGER_USAGE_TIER_4) 
    {

        if (_bids.size() + _asks.size() > Constants::MAX_PRICE_LEVELS){
            if(!_tier4ActionLogged)
            {
                std::cout << "[SYSTEM] Tier-4: Arena usage before enforcing MaxLevels " 
                << Constants::MAX_PRICE_LEVELS << " "
                << _monitor->getUsagePercentage() << "%" << std::endl;
                _tier4ActionLogged = true;
            }
            enforceMaxLevels(); 
        }
    }
    else{
        _tier4ActionLogged = false; 
    }

    //All the culling and memory management logic is done before this point.
    if (_monitor && _monitor->isAlertTriggered() && _monitor->getUsagePercentage() < Constants::TRIGGER_USAGE_TIER_2) {
        std::cout << "[ALERT] Memory usage after Pool & Monitor reset : " << _monitor->getUsagePercentage() << "%. Alert reset." << std::endl;
        _monitor->resetAlert();
    }

    // 1. Apply the update to the correct side of the book.
    /* 
    if (side == Side::BID) {
        applyToSide(_bids, price, qty);
    } else if (side == Side::ASK) {
        applyToSide(_asks, price, qty);
    } */

    // 2. Branchless side dispatch (The Hot Path)
    //To avoid branching, we can use an array of pointers to the bid and ask maps indexed by the side enum. 
    //static auto* maps[] = { &_bids, &_asks }; //auto doesnt work as _bids and _asks are of different types (different comparators). 
    //We can use void* and cast inside applyToSide, but that would be unsafe and less readable.
    //applyToSide(*maps[static_cast<int>(side)], price, qty);


    //For lower latency:
    // Branchless side dispatch: use a table of function pointers (lambdas decayed to function pointers)
    // indexed by Side. This avoids if/else and works even though _bids and _asks have different types.
    using Fn = void(*)(OrderBook*, double, double);

    static constexpr Fn fns[] = {
        [](OrderBook* ob, double p, double q){ applyToSide(ob->_bids, p, q); },
        [](OrderBook* ob, double p, double q){ applyToSide(ob->_asks, p, q); }
    };

    fns[static_cast<int>(side)](this, price, qty);

}


void OrderBook::applyToSide(auto& sideMap, double price, double qty) {
    /*
    if (qty == 0.0) {
        sideMap.erase(price);
    } else {
        sideMap[price] = qty;
    }*/

    // Branchless erase/update dispatch:
    // We build a table of non‑capturing lambdas (decayed to function pointers) indexed by whether qty is zero or not. 
    using Fn = void(*)(decltype(sideMap)&, int64_t, double);

    static constexpr Fn fns[] = {
        // index 0 → qty == 0 → erase(price)
        [](auto& m, int64_t p, double){ m.erase(p); },

        // index 1 → qty != 0 → update(price, qty)
        [](auto& m, int64_t p, double q){ m[p] = q; }
    };

    const int idx = (qty != 0.0);   // 0 or 1, branchless
    fns[idx](sideMap, price, qty);
    
}



BestBidAsk OrderBook::bestBidAsk() const 
{
    BestBidAsk res;
    if (!_bids.empty()) {
        const auto& [price, qty] = *_bids.begin();
        res.bid = {price, qty, true};
    }

    if (!_asks.empty()) {
        const auto& [price, qty] = *_asks.begin();
        res.ask = {price, qty, true};
    }

    return res;
}

void OrderBook::clear() {
    _bids.clear();
    _asks.clear();
}

/********************************* For memory management ***************************************/
////////////////////////////////////////////////////////////////////////////////////////////////
double OrderBook::computeMidPrice() const {
    // Check if both sides exist to avoid division by zero or invalid results
    if (_bids.empty() || _asks.empty()) {
        return 0.0; 
    }

    double bestBid = _bids.begin()->first; // Map is sorted descending
    double bestAsk = _asks.begin()->first; // Map is sorted ascending

    return (bestBid + bestAsk) / 2.0;
}

//-----------------------------------------------------------------------------------------------//
// ** Tier-1: Passive Filtering (Gatekeeping) *
// ----------------------------------------------------------------------------------------------//
/* A preventative "Gatekeeper" check used to filter out market noise.
 * Ignore price levels that are too far from the mid-price to save memory and improve performance.
 * * We use the Mid-Price as a symmetric anchor to ensure the book remains balanced. 
 * If an incoming price is more than a defined thresholdPercent (e.g., 10%) from the fair value (Mid), 
 * we drop it to save CPU cycles and prevent Arena pollution.
 * 
 * * * Note: While Mid-Price is used here for symmetry, we use Best Bid/Ask in cullDeepLevelsActively() to 
 * handle scenarios where a 'Wide Spread' might skew the mid-price, ensuring a side-specific safety buffer.
 */
bool OrderBook::shouldIgnoreIncomingPrice(double price, double thresholdPercent)  
{
    // Tracks the creation time of the OrderBook instance. Used to suppress Tier‑1 logs
    // during the initial snapshot phase when the book is still empty.
    static const auto startTime = std::chrono::steady_clock::now();

    double midPrice = computeMidPrice();
    if (midPrice > 0.0) //Most of the time (except inital start up) will be true. Branch predictor will learn this pattern and optimize for it.
    {
        //Low-latency optimization: 
        //Avoid expensive division and std::abs for the check.
        //if ( (std::abs(price - midPrice) / midPrice) > thresholdPercent) 

        // Pre-calculate the 'Valid' range boundaries
        double delta = midPrice * thresholdPercent;
        double lowerBound = midPrice - delta;
        double upperBound = midPrice + delta;

        // Optimized O(1) Branching check: No division, no std::abs
        if (price < lowerBound || price > upperBound) 
        {
            // Log only after the initial snapshot is fully loaded, check if the book has a minimum amount of data 
            //(e.g., 50 levels) (to avoid logging during initial empty state)
            if (!_tier1ActionLogged && 
                (std::chrono::steady_clock::now() - startTime > std::chrono::seconds(2)) && //Snapshot sends huge amount of data, so use timer
                _bids.size() > 50 && _asks.size() > 50) 
            { 
                std::cout << "[SYSTEM] Tier-1: Passive Filtering (Gatekeeping) Active: Ignoring price levels > " << thresholdPercent*100 << "% from Mid." << std::endl;
                _tier1ActionLogged = true;
            }

            return true;  
        }
    }

    return false; // Price is within acceptable range, do not ignore
}


// Culls (remove/erase) existing price levels when memory usage thresholdPercent is breached. 
void OrderBook::cullDeepLevelsActively(double thresholdPercent) {
    if (_bids.empty() || _asks.empty()) return;

    double bestBid = _bids.begin()->first;
    double bestAsk = _asks.begin()->first;

    // 1. Cull Bids that are too low (far from the best bid)
    // _bids is descending: rbegin() is the lowest price
    // Using std::prev(end()) avoids constructing a reverse_iterator and is faster.
    while (!_bids.empty()) {
        if ((bestBid - std::prev(_bids.end())->first) / bestBid > thresholdPercent) {
            _bids.erase(std::prev(_bids.end()));
        } else {
            break; 
        }
    }

    // 2. Cull Asks that are too high (far from the best ask)
    // _asks is ascending: rbegin() is the highest price
    while (!_asks.empty()) {
        if ((std::prev(_asks.end())->first - bestAsk) / bestAsk > thresholdPercent) {
            _asks.erase(std::prev(_asks.end()));
        } else {
            break; 
        }
    }
}



void OrderBook::enforceMaxLevels()
{
    while (_bids.size() + _asks.size() > Constants::MAX_PRICE_LEVELS)
    {
        // Case 1: both sides have levels → prune the farther one
        if (!_bids.empty() && !_asks.empty()) {
            // Compare farthest bid vs farthest ask
            auto farBid  = std::prev(_bids.end())->first;
            auto farAsk  = std::prev(_asks.end())->first;

            // Remove the farther level 
            if (farBid < farAsk) {
                _bids.erase(std::prev(_bids.end()));
            } else {
                _asks.erase(std::prev(_asks.end()));
            }
        }
        // Case 2: only bids exist
        else if (!_bids.empty()) {
            _bids.erase(std::prev(_bids.end()));
        }
        // Case 3: only asks exist
        else if (!_asks.empty()) {
            _asks.erase(std::prev(_asks.end()));
        }
        // Case 4: nothing to prune (should never happen)
        else {
            break;
        }
    }
}



void OrderBook::compactOrderbookAndReleaseMemory(int topN) 
{
    // 1. Snapshot the "Active" part of the book (e.g., topN = top 100 levels)
    // We use standard vectors (heap) to hold data while we wipe the PMR Arena.
    std::vector<std::pair<int64_t, double>> savedBids;
    std::vector<std::pair<int64_t, double>> savedAsks;
    savedBids.reserve(topN);
    savedAsks.reserve(topN);

    auto itB = _bids.begin();
    for(int i=0; i<topN && itB != _bids.end(); ++i, ++itB){
        savedBids.push_back(*itB);
    }

    auto itA = _asks.begin();
    for(int i=0; i<topN && itA != _asks.end(); ++i, ++itA) {
        savedAsks.push_back(*itA);
    }

    // 2. Clear the maps. 
    //This calls destructors, but memory stays inside the pool.
    _bids.clear();
    _asks.clear();

    // 3. Re-populate the book.
    // The maps will now ask the pool for memory, and the pool will ask the 
    // MonitoredResource for a FRESH, contiguous block from the start of the Arena.

    //Performance Optimization: 
    //As savedBids and savedAsks are already sorted we can use HINTED INSERTION. 
    //Normally, map::insert starts searching from the root of the tree O(log N). 
    //With a hint, we tell the map: "Try looking right next to this iterator first." 
    //If the hint is correct (which it will be, since we are inserting in order), the complexity drops to O(1) amortized.

    //Insertion (without hint):  - O(log N) for each insert, total O(N log N)
    //for(const auto& p : savedBids) _bids.insert(p); //Use hinted insertion below
    //for(const auto& p : savedAsks) _asks.insert(p); //Use hinted insertion below

    // HINTED INSERTION : O(1) amortized
    // We use the 'end()' of the map as hint because we are inserting values that are already in the correct sort order.
    auto hintB = _bids.end();
    for(const auto& p : savedBids) {
        hintB = _bids.insert(hintB, p); 
    }

    auto hintA = _asks.end();
    for(const auto& p : savedAsks) {
        hintA = _asks.insert(hintA, p);
    }

    std::cout << "[SYSTEM] Compaction of orderbook and Release memory to Arena finished. Memory reclaimed." << std::endl;
}


