//GeminiClient.hpp

#pragma once

#include <ixwebsocket/IXWebSocket.h>
#include <mutex>
#include <atomic>
#include "orderbook/OrderBook.hpp"
#include "types/BestBidAsk.hpp"

/**
 * GeminiClient
 *
 * Wraps IXWebSocket to:
 *   - Connect to Gemini
 *   - Receive JSON messages
 *   - Update OrderBook
 *   - Print top-of-book only when changed
 */
class GeminiClient {

private:
    ix::WebSocket _ixWs;
    //std::thread _ixWsThread; //Wrapper Thread-2 started by main thread-1

    OrderBook& _orderbook;
    BestBidAsk& _currentTob;
    std::mutex& _mutex;
    std::atomic<bool>& _done;

    //Websockt doesnt send disconnection message after long running while connection is alive but stop sending market data.
    //If Gemini stop sending message while connection is still alive, we need to restart 
    std::atomic<std::chrono::steady_clock::time_point> _lastMessageTime;


    //T1 = Main thread
    //T2 = WebSocket's internal network thread.

    //Prevents T2 from touching the order book before the memory chain is fully constructed.
    std::atomic<bool> _ready{false};// Set by Main thread T1 to Signal to T2 (WebSocket's internal thread) to proceed

    //Prevents T2 from touching the order book after shutdown begins.
    std::atomic<bool> _stopped{false}; //Set by Main thread T1 to Signal to T2 (WebSocket's internal thread) to stop 

    // Protects callback execution against shutdown.
    std::mutex _callbackMutex;

public:
    GeminiClient(OrderBook& book, BestBidAsk& tob, std::mutex& mtx, std::atomic<bool>& done);


    void start();
    void stop();
    bool isConnected() const;
    std::chrono::steady_clock::time_point lastMessageTime() const;
    
   ~GeminiClient();

    void onMessage(const ix::WebSocketMessagePtr& ixWsMsg);
    void handleTextMessage(const std::string& ixWsMsg);
};
