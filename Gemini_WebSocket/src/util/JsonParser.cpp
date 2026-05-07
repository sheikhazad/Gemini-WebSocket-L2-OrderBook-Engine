#include <fast_float/fast_float.h>
#include "JsonParser.hpp"

bool JsonParser::parseGeminiMessage(const std::string& ixWsMsg, nlohmann::json& jsonMsg)
{
    try { 
        jsonMsg = nlohmann::json::parse(ixWsMsg); 
        return true;
    }
    catch (...) { return false; } // Ignore parse errors for simplicity. In production, we should log or handle this properly.
}

void JsonParser::processGeminiMessage(const nlohmann::json& jsonMsg, OrderBook& book) {

    //Filters out heartbeat messages, subscription acks, etc. 
    //We only want messages that contain price-level updates, which are in the "events" array.
    if (!jsonMsg.contains("events") || !jsonMsg["events"].is_array())
        return;

    for (const auto& ev : jsonMsg["events"]) 
    {
         //Gemini sends different event types: "change", "trade", "auction", etc.
        //We care only "change" events because they update the order book.
        if (ev.value("type", "") != "change")
            continue;

        if (!ev.contains("side") || !ev["side"].is_string())
            continue;

        if (!ev.contains("price") || !ev["price"].is_string())
            continue;

        if (!ev.contains("remaining") || !ev["remaining"].is_string())
            continue;


        // --- Side ---
        std::string side = ev.value("side", "");
        bool isBid = (side == "bid" || side == "BID");
        bool isAsk = (side == "ask" || side == "ASK");

        if (!isBid && !isAsk)
            continue; // ignore non-book events
        
        Side s = isBid ? Side::BID : Side::ASK;
        
        // --- Price ---
        //stod() is expensive. value("price","0") allocates a temporary string; use get_ptr<const std::string*>()
        //double rawPrice = std::stod(ev.value("price", "0"));
        double rawPrice = 0.0;    

        /* i) UB: May be Segmentation based on machine
        We call ev.value("price", "0") 3 times and each time it returns "different" temporary strings, not same 
        and we apply iterator begin() and end() as if same string. So may crash
        fast_float::from_chars(ev.value("price", "0").data(), ev.value("price", "0").data() + ev.value("price", "0").size(), 
                            rawPrice); */

        //ii) Slower: Following works because of C++ lifetime extension rules. When we bind a temporary to a const std::string&, 
        //it creates a new temporary string and the temporary’s lifetime is extended to the end of the full scope of the reference.
        //It allocates a new string every time.
        //const std::string& priceStr = ev.value("price", "0");
        //fast_float::from_chars(priceStr.data(), priceStr.data() + priceStr.size(), rawPrice);

        //iii) Best option: zero‑copy, no temporary string at all. Returns a reference to the internal JSON string — zero‑copy 
        const std::string& priceStr = ev["price"].get_ref<const std::string&>();
        fast_float::from_chars(priceStr.data(), priceStr.data() + priceStr.size(), rawPrice);
                
        if (rawPrice <= 0.0 || rawPrice > 1e9) {
            continue;    // Ignore invalid or out-of-range prices to prevent polluting the order book.
        }
        
        // Convert Price to Fixed-Point (int64_t) for accuracy and performance.
        int64_t fixedPrice = static_cast<int64_t>(std::round(rawPrice * Constants::PRICE_SCALE));
        
        // --- Quantity ---
        // Fixed-point conversion applies only to price. Quantities remain double for partial fills and VWAP calculations.
        //stod() is expensive. value("remaining","0") allocates a temporary string; use get_ptr<const std::string*>()
        //double qty = std::stod(ev.value("remaining", "0"));
        double qty = 0.0;
        const std::string& remStr = ev["remaining"].get_ref<const std::string&>();
        fast_float::from_chars(remStr.data(),
                            remStr.data() + remStr.size(),
                            qty);

        book.applyPriceLevelUpdate(s, fixedPrice, qty);      
    }
}
