/**
 * main.cpp - Gemini OrderBook HFT Orchestrator
 * -------------------------------------------
 * This orchestrator manages the high-level life-cycle of the application.
 * * DESIGN PATTERN: Infinite Session Loop
 * To ensure 24/7 uptime, the application uses a nested loop structure:
 * 1. Outer Loop: Manages the 'Arena' memory resource. If a session fails, 
 *    the Arena is reset to the start of the 1 MB (configurable) buffer to eliminate fragmentation.
 * 2. Inner Loop: Manages the 'Trading Session'. It monitors network health and telemetry, 
 *    breaking only on fatal errors or 5-minute disconnects (which can be configured).
 * * MEMORY STRATEGY: 
 * We use PMR to keep the order-book map allocations within a pre-allocated 1 MB block. 
 * WebSocket and JSON processing still use their own allocation mechanisms. This reduces the non-deterministic 
 * latency spikes associated with heap allocations (malloc/free).
 */

 #include <csignal>
 #include <atomic>
 #include <thread>
 #include <iostream>
 #include <chrono>
 #include <iomanip>
 #include <format>
 
 // Project Headers
 #include "types/Constants.hpp"
 #include "memory/Arena.hpp"
 #include "memory/MonitoredResource.hpp"
 #include "orderbook/OrderBook.hpp"
 #include "websocket/GeminiClient.hpp"
 #include "types/BestBidAsk.hpp"
 

 // Global signal flag for graceful shutdown (Ctrl+C)
 std::atomic<bool> terminate_g{false};
 
 /**
  * Signal Handler: Ensures that even if we are deep in a loop,
  * we can exit gracefully, stop threads, and release resources.
  */
 void handleSignal(int) { 
     terminate_g = true; 
 }
 
 int main() 
 {
     // Register OS signals for clean exit
     std::signal(SIGINT, handleSignal);
     std::signal(SIGTERM, handleSignal);
 
     /**
      * ARENA INITIALIZATION:
      * 1 MB Arena is sufficient for a high-churn L2 order book when paired with combined benefits of reusable UPR + MBR and 
      * the active techniques (Tier-1 to 6) to control unbound memory growth defined in OrderBook.cpp.
      */
     constexpr std::size_t ARENA_SIZE = Constants::ARENA_SIZE_MB * 1024 * 1024;
     Arena arena(ARENA_SIZE);
 
     // --- OUTER LOOP: Life-cycle / Memory Management ---
     while (!terminate_g) 
     {
         std::cout << "[SYSTEM] -------------Initializing Fresh Trading Session-------------" << std::endl;
 
         /**
          * SCOPED SESSION BLOCK:
          * We wrap the session in braces so that 'book' and 'client' are destroyed BEFORE arena.reset() is called. 
          * This is critical because their destructors may attempt to access the memory we are about to wipe.
          */
         try {
         {                   
             std::mutex mtx;
             std::atomic<bool> done{false};
             BestBidAsk tob;
 
             //Design 1: Monitoring + Monotonic Buffer 
             //OrderBook book(arena.getMonitoredResource());

             //Design 2: unsynchronized_pool_resource + Monitoring + Monotonic Buffer 
             //Much faster with least memory usage
             OrderBook book(arena.getMonitoredResource(), arena.getUnsynchronizedPoolResource());
             
             // Initialize WebSocket client
             GeminiClient client(book, tob, mtx, done);
             client.start();  //===> Will create thread T2 (T1 : Main thread)
 
             // Telemetry timers
             auto last_print = std::chrono::steady_clock::now();
             auto last_alive = std::chrono::steady_clock::now();
 
             // --- INNER LOOP: Active Monitoring & Watchdog ---
             while (!terminate_g && !done) 
             {
                 auto now = std::chrono::steady_clock::now();
 
                 // 1. Connection Watchdog Logic:
                 if (client.isConnected()) {
                     last_alive = now;
                 }
 
                 // If the gap between 'now' and 'last_alive' exceeds 5 minutes (in prod, we can configure).
                 // we assume the connection is unrecoverable and trigger a session reset.
                 if (now - last_alive > std::chrono::minutes(5)) {
                     std::cerr << "[WATCHDOG] Connection dead for > 5m. Restarting..." << std::endl;
                     break; 
                 }

                 // 2. Data heartbeat watchdog: no market data for too long
                 /*
                 * DATA‑HEARTBEAT WATCHDOG:
                 * ------------------------
                 * Some exchanges, including Gemini, may keep the WebSocket connection open(TCP + WebSocket ping/pong 
                 * remain active) while silently stopping the delivery of market‑data messages after long‑running sessions. 
                 * In this half‑open state, the connection appears “LIVE” but no updates arrive.
                 * If no market‑data message has arrived within a defined interval (30 seconds), the session is considered
                 * stalled even if the socket is still open. The orchestrator then restarts the session to restore a healthy 
                 * data stream. This mechanism complements the connection‑level watchdog and ensures
                 * continuous operation even when the feed becomes silent without formally disconnecting.
                 */

                if (now - client.lastMessageTime() > std::chrono::seconds(30)) {
                    std::cerr << "[WATCHDOG] No market data for 30 seconds. Restarting session..." << std::endl;
                    break;
                }

 
                 // 3. Heartbeat & Telemetry: Every 5 seconds (in prod, we can configure).
                 // Distinguishes between a crashed program and a quiet market.
                 if (now - last_print > std::chrono::seconds(5)) 
                 {
                     // Access the Monitor through the memory resource to get memory usage %
                     auto* monitor = arena.getMonitoredResource();
                     
                     std::cout << std::format("[{:%T}] | Status: {} | Arena Usage: {:.2f}%", 
                                  std::chrono::system_clock::now(),
                                  client.isConnected() ? "LIVE" : "DISCONNECTED",
                                  monitor->getUsagePercentage()) 
                               << std::endl; 
        

                    // Critical Watchdog:
                    // Watchdog: monotonic arena near full. Break to outer loop so the
                    // session can restart with a fresh arena and avoid std::bad_alloc.
                    if (monitor->getUsagePercentage() > Constants::TRIGGER_USAGE_TIER_6) {
                        std::cerr << "[WATCHDOG] Arena near full, restarting session..." << std::endl;
                        break;  
                    } 
                     
                     last_print = now;
                 }
 
                 // Loop frequency: 5Hz is plenty for monitoring without wasting CPU cycles
                 std::this_thread::sleep_for(std::chrono::milliseconds(200));
             }//Inner loop
 
             //Explicitly stop the client and WAIT for its thread to join
             // BEFORE leaving the { } scope where 'book' exists.
             client.stop();

            // Wait for the ixwebsocket background thread to finish its last callback
            // std::this_thread::sleep_for(std::chrono::milliseconds(100)); //Implemented in GeminiClient::stop() with mutex lock

             //The problem: book.clear() is called while T2 might still be running. book.clear() iterates over the maps 
             //to destroy nodes. If T2 is simultaneously trying to insert into those maps (via applyToSide), the map's 
             //internal red-black tree pointers will be corrupted, leading to a Segfault even before the Arena is reset.

             //Solution is to use a mutex to ensure that T2 has finished executing any callbacks before we call book.clear(), 
             //which is done in GeminiClient::stop(), which we call above
             book.clear(); // Explicitly destroy map nodes within the memory pool          
         }
        }
        catch (const std::exception& e)
        {
            std::cerr << "[FATAL] Uncaught exception in session: " << e.what() << std::endl;
        }
        catch (...)
        {
            std::cerr << "[FATAL] Unknown uncaught exception in session." << std::endl;
        }
         //Scoped block 
 
         /**
          * ARENA RESET:
          * Now that all maps(orderbook)/clients are destroyed, we can safely reset the 
          * Arena's monotonic pointer to the start of the buffer.
          */
         std::cout << "[SYSTEM] Session terminated. Performing Arena Reset..." << std::endl;
         arena.reset();
 
         //Cooldown to prevent rapid restart loops in case of persistent network failure.
         if (!terminate_g) {
             std::this_thread::sleep_for(std::chrono::seconds(5));
         }
     }//Outer loop
 
     std::cout << "[SYSTEM] Shutdown complete. Global resources released." << std::endl;
     return 0;
 }