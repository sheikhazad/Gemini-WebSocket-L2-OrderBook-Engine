#pragma once
#include <iostream>
#include <iomanip>
#include "types/BestBidAsk.hpp"

/**
 * Prints a header once and then prints top-of-book rows.
 */
inline void printTopOfBook(const BestBidAsk& tob) {
    static bool headerPrinted = false;

    if (!headerPrinted) {
        std::cout << "\n" << std::left 
                  << std::setw(15) << "BidPrice" 
                  << std::setw(15) << "BidQty" << " | "
                  << std::setw(15) << "AskPrice" 
                  << std::setw(15) << "AskQty" << "\n";
        std::cout << std::string(56, '-') << "\n";
        
        headerPrinted = true;
    }

    std::cout << std::fixed;

    if (tob.bid.valid) 
    {
        // Convert fixed-point back to double for display
        double bidDisp = static_cast<double>(tob.bid.price) / Constants::PRICE_SCALE;
        std::cout << std::setprecision(2) << std::setw(15) << bidDisp;
        std::cout << std::setprecision(6) << std::setw(15) << tob.bid.quantity << " | ";
    } else {
        std::cout << "    -            -           |   ";
    }

    if (tob.ask.valid) 
    {
        // Convert fixed-point back to double for display
        double askDisp = static_cast<double>(tob.ask.price) / Constants::PRICE_SCALE;
        std::cout << std::setprecision(2) << std::setw(15) << askDisp;
        std::cout << std::setprecision(6) << std::setw(15) << tob.ask.quantity;
    } else {
        std::cout << "    -            -";
    }

    std::cout << "\n";
}
