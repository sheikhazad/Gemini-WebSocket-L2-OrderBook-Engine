// TopOfBook.hpp
#pragma once

/**
 * Represents a single side of the top-of-book (best bid or best ask).
 * Contains:
 *   - price
 *   - total quantity at that price
 *   - validity flag (true if side exists)
 */
struct TopOfBook {
    //double price{0.0};
    int64_t price{0};    // Scaled by Constants::PRICE_SCALE
    double quantity{0.0};
    bool valid{false};
};
