#include "GeminiClient.hpp"
#include <ixwebsocket/IXWebSocket.h>
#include "util/JsonParser.hpp"
#include <nlohmann/json.hpp>
#include <iostream>
#include "util/PrintUtils.hpp"
#include "types/Constants.hpp"



GeminiClient::GeminiClient(OrderBook& book, BestBidAsk& tob, std::mutex& mtx, std::atomic<bool>& done)
    : _orderbook(book), _currentTob(tob), _mutex(mtx), _done(done) 
    {
        _lastMessageTime = std::chrono::steady_clock::now();
    }


std::chrono::steady_clock::time_point  GeminiClient::lastMessageTime() const {
        return _lastMessageTime.load();
    }
    

void GeminiClient::start() 
{
    //T1 = Main thread
    //T2 = WebSocket's internal network thread.
    //Startup phase: memory chain not yet ready for T2.
    //T2 should wait until memory chain is fully set up
    _ready.store(false, std::memory_order_release);

    _ixWs.setUrl("wss://api.gemini.com/v1/marketdata/btcusd");
    _ixWs.enableAutomaticReconnection();

    _ixWs.setOnMessageCallback(
        [this](const ix::WebSocketMessagePtr& ixWsMsg) {
            try{
                //This callback is executed on whenever the network loop receives a packet.
                onMessage(ixWsMsg);
            }
            catch(const std::bad_alloc& e)
            {
                std::cerr << "[WARN] std::bad_alloc in onMessage. "
                         "Compacting order book and dropping this message." << std::endl;
                _orderbook.compactOrderbookAndReleaseMemory(Constants::TOP_N);
                // Do NOT set _done = true.
                // The connection is still alive.
                // We only drop this message and continue the session.
               return; // drop this message
            }
            catch(const std::exception& e)
            {
                std::cerr << "[ERROR] Exception in onMessage callback: " << e.what() << std::endl;
            }
        }
    );
    
    // Keep-alive to prevent silent timeouts. Gemini may disconnect if it doesn't receive pings within a certain interval.
    _ixWs.setPingInterval(30);

    // All resources have already been constructed. After this line, T2 can enter onMessage() and proceed and touch orderbook
    // Allow callbacks before starting network activity.
    _ready.store(true, std::memory_order_release);

    _ixWs.start();

    // ix::WebSocket::start() is a not blocking call. 
    // So no need to Launch the background network thread from wrapper thread
    // _ixWsThread = std::thread([this]() { _ixWs.start(); });

   
}

bool GeminiClient::isConnected() const 
{ return _ixWs.getReadyState() == ix::ReadyState::Open; }


void GeminiClient::onMessage(const ix::WebSocketMessagePtr& ixWsMsg) 
{
    // Hold this lock throughout callback processing.
    // stop() cannot proceed until this callback finishes.

    /*
        - T1 (main thread) calls client.stop().
        - T1 waits to acquire _callbackMutex.
        - T2 (WebSocket thread) finishes its current onMessage() and releases the mutex _callbackMutex.
        - T1 acquires the mutex, sets _stopped = true, and releases the mutex.
        - T1 calls _ixWs.stop(). 
        */
    std::lock_guard<std::mutex> callbackLock(_callbackMutex);

    //When T1 (Main) call _ixWs.stop(), it sends a signal to its internal network thread (T2), but it's not guarantee 
    //that T2 has finished executing the current callback (onMessage) before returning.

    //_ready : If the start() function was called, T1 is signalling T2 to start
    // _stopped: If the stop() function was called, the main thread T1 is about to wipe memory.
    // We must abort this callback IMMEDIATELY.
    if (!_ready.load(std::memory_order_acquire) || _stopped.load(std::memory_order_acquire)) {
        return;
    }

    if (_done.load(std::memory_order_relaxed))
        return;  // ignore everything after fatal

    using ix::WebSocketMessageType;

    switch (ixWsMsg->type)
    {
        case WebSocketMessageType::Message:
            try
            {
                handleTextMessage(ixWsMsg->str);
            }
            catch (const std::exception& e)
            {
                std::cerr << "[ERROR] Exception in handleTextMessage: " << e.what() << std::endl;
                _done.store(true, std::memory_order_relaxed);
            }
            catch (...)
            {
                std::cerr << "[FATAL] Unknown exception in handleTextMessage" << std::endl;
                _done.store(true, std::memory_order_relaxed);
            }
            return;

        case WebSocketMessageType::Open:
            std::cout << "[WS] Open: connected to " << _ixWs.getUrl() << std::endl;
            return;       

        case WebSocketMessageType::Close:
            std::cerr << "[WS] Close: code=" << ixWsMsg->closeInfo.code
                      << " reason=" << ixWsMsg->closeInfo.reason << std::endl;
            // Log it, but do NOT set _done = true. 
            // IXWebSocket will try to reconnect based on its configuration.
            //_done = true;
            return;

        case WebSocketMessageType::Error:
            std::cerr << "[WS] Error: " << ixWsMsg->errorInfo.reason
                      << " http_status=" << ixWsMsg->errorInfo.http_status << std::endl;
            // Don't stop! Just log it. IXWebSocket will attempt to reconnect.
            return;

        case WebSocketMessageType::Ping:
        case WebSocketMessageType::Pong:
        case WebSocketMessageType::Fragment:
        default:
            return;
    }
}


void GeminiClient::handleTextMessage(const std::string& ixWsMsg) 
{
    try
    {
        nlohmann::json jsonMsg; 
        if(!JsonParser::parseGeminiMessage(ixWsMsg, jsonMsg))
        {
        return; // If message is not valid JSON or does not contain expected fields, we ignore it. 
                //In production, we should log this.
        }

        if (jsonMsg.contains("type") && jsonMsg["type"] == "update") {
            _lastMessageTime = std::chrono::steady_clock::now();
        }

        //As explained above, it's called by IXWebSocket internal threads, so we need to protect shared state (orderbook and current top-of-book).
        //In a real application, we can consider more sophisticated concurrency control or lock-free structures if needed for performance.
        //Currently, in this project, there is no contention, because:
        //1. only one thread writes (IXWebSocket thread)
        //2. main thread does not read the orderbook concurrently
        //std::lock_guard<std::mutex> lock(_mutex); 

        // 1. Apply all price-level updates
        JsonParser::processGeminiMessage(jsonMsg, _orderbook);

        // 2. Compute new top-of-book
        BestBidAsk newTob = _orderbook.bestBidAsk();

        // 3. Detect change and print only if changed
        if (newTob.bid.price != _currentTob.bid.price ||
            newTob.bid.quantity != _currentTob.bid.quantity ||
            newTob.ask.price != _currentTob.ask.price ||
            newTob.ask.quantity != _currentTob.ask.quantity) {

            _currentTob = newTob;

            printTopOfBook(_currentTob); 
        }
    }
    catch (const std::bad_alloc&)
    {
        std::cerr << "[FATAL] Memory exhausted — restarting session" << std::endl;
        // signal main loop to exit inner session and restart session
        _done.store(true, std::memory_order_relaxed);

        // Give IXWebSocket a moment to flush pending callbacks
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

GeminiClient::~GeminiClient(){ stop(); }

/*
//When T1 (Main) call _ixWs.stop(), it sends a signal to its internal network thread (T2), but it doesn't always guarantee 
//that T2 has finished executing the current callback (onMessage) before returning.
void GeminiClient::stop()
{   
    // 1. SIGNAL STOP FIRST:
    // This is the gate. We use compare_exchange to ensure we only stop once.
    bool expected = false;
    if (!_stopped.compare_exchange_strong(expected, true, std::memory_order_release))
        return;

    std::cout << "[SYSTEM] Signaling shutdown to WebSocket network threads..." << std::endl;

    // 2. STOP NETWORK:
    _ixWs.stop();
    _ixWs.close();
    
    // 3. WAIT: Give the internal T2 thread time to finish its current loop iteration
    //Note: Fixing this with a sleep is not ideal. 
    //A better approach would be to use a condition variable or 
    //some other synchronization mechanism to ensure that T2 has finished its work before proceeding. 
    //However, for simplicity, we will use a sleep here.
    std::this_thread::sleep_for(std::chrono::milliseconds(100));  // This reduces the chance of T2 re-entering callbacks, 
                                                                  // but does not guarantee termination.


} 
*/

void GeminiClient::stop()
{
    {
        /*
        - T1 (main thread) calls client.stop().
        - T1 waits to acquire _callbackMutex.
        - T2 (WebSocket thread) finishes its current onMessage() and releases the mutex _callbackMutex.
        - T1 acquires the mutex, sets _stopped = true, and releases the mutex.
        - T1 calls _ixWs.stop(). 
        */
        // Wait for any currently executing callback to finish.
        std::lock_guard<std::mutex> lock(_callbackMutex);

        bool expected = false;
        if (!_stopped.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
        {
            return;
        }
    }

    std::cout << "[SYSTEM] Stopping WebSocket..." << std::endl;

    // Stop the IXWebSocket background activity.
    _ixWs.stop();
    _ixWs.close();

    std::cout << "[SYSTEM] WebSocket stopped." << std::endl;
}


