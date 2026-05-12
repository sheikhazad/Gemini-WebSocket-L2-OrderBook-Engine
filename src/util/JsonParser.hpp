// JsonParser.hpp
#pragma once
#include <nlohmann/json.hpp>
#include "orderbook/OrderBook.hpp"

/**
 * Parses Gemini JSON messages and applies all price-level updates.
 */
class JsonParser {
public:
    
    /*
    Incoming Gemini WebSocket messages (ixWsMsg->str), before json::parse() are JSON TEXT STRINGS like this:

    Example 1 — Initial Snapshot Message (raw text as received):
    {"type":"update","eventId":1234567890,"timestamp":1700000000,"timestampms":1700000000123,"socket_sequence":1,
     "events":[
        {"type":"change","side":"bid","price":"70640.01","remaining":"0.5"},
        {"type":"change","side":"ask","price":"70641.10","remaining":"1.2"},
        {"type":"change","side":"ask","price":"70642.00","remaining":"0.8"}
     ]
    }

    After json::parse() (C++ object), we get a nlohmann::json object (jsonMsg) with the following structure:

    jsonMsg["type"] == "update"
    jsonMsg["eventId"] == 1234567890
    jsonMsg["timestamp"] == 1700000000
    jsonMsg["socket_sequence"] == 1

    jsonMsg["events"] is an array of 3 elements:

    jsonMsg["events"][0]:
        "type"      → "change"
        "side"      → "bid"
        "price"     → "70640.01"
        "remaining" → "0.5"

    jsonMsg["events"][1]:
        "type"      → "change"
        "side"      → "ask"
        "price"     → "70641.10"
        "remaining" → "1.2"

    jsonMsg["events"][2]:
        "type"      → "change"
        "side"      → "ask"
        "price"     → "70642.00"
        "remaining" → "0.8"


    Example 2 — Incremental Update Message
    BEFORE json::parse() (raw WebSocket text):
    {"type":"update","eventId":1234567891,"timestamp":1700000001,"timestampms":1700000001123,"socket_sequence":2,
     "events":[
        {"type":"change","side":"bid","price":"70640.01","remaining":"0.3"},
        {"type":"change","side":"ask","price":"70641.10","remaining":"0"}
     ]
    }

    After json::parse() (C++ object), we get a nlohmann::json object (jsonMsg) with the following structure:

    jsonMsg["events"][0]:
        "type"      → "change"
        "side"      → "bid"
        "price"     → "70640.01"
        "remaining" → "0.3"

    jsonMsg["events"][1]:
        "type"      → "change"
        "side"      → "ask"
        "price"     → "70641.10"
        "remaining" → "0"
   */

    static bool parseGeminiMessage(const std::string& ixWsMsg, nlohmann::json& jsonMsg);

    //Extract "change" events from jsonMsg["events"] array and applies all price-level updates to the orderbook.
    static void processGeminiMessage(const nlohmann::json& jsonMsg, OrderBook& book);
};

