#pragma once
// C-swap, plan item IX: "C-base with ONLY the order index replaced by C-fast's"
// (PREREG.md "Configurations"). It is the arm that makes PREREG's E-P2 a mechanism test rather
// than a guess: if swapping the index alone recovers most of the C-base -> C-fast gap, the index
// is what dominates; if it recovers little, the level container is.
//
// It is an ALIAS, not a class. The base book's design made the order index a template parameter of MapBookT exactly
// so that "only the index differs" would be true at compile time instead of being a claim about
// two hand-maintained copies of the same 200 lines. A second class would make any accidental
// divergence between the copies part of the measured gap, with nothing in the record to say so.
#include <cstdint>

#include "lob/base_book.hpp"
#include "lob/open_index.hpp"

namespace lob {

using SwapBook = MapBookT<OpenIndex<uint32_t>>;

}  // namespace lob
