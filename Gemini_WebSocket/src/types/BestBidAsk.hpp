#pragma once
#include "TopOfBook.hpp"

/**
 * Holds both best bid and best ask snapshots.
 * Used for change detection and printing.
 */
struct BestBidAsk {
    TopOfBook bid;
    TopOfBook ask;
};
