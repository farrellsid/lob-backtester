#pragma once
// `winstd`: the fourth arm of PREREG.md E-P2's 2x2, added by the follow-up pass (finding M4).
// It is C-fast's flat price window over C-base's std::unordered_map order index:
//
//        index:        std::unordered_map        OpenIndex
//   levels: std::map   C-base                    C-swap
//   levels: window     winstd  (this file)       C-fast
//
// WHY IT EXISTS. E-P2 predicts that the order index explains most of the C-base -> C-fast gap.
// With three arms the index share could be measured only one way -- (base - swap) / (base - fast),
// swapping the index while the levels are still a std::map -- and the level share was then whatever
// was left over, which absorbed any interaction between the two changes silently. The fourth cell
// gives the other order, (winstd - fast) / (base - fast), and their difference measures the
// interaction directly: (base - swap - winstd + fast) / (base - fast). Rule 5.3
// fixes, before the run, what each outcome is allowed to say.
//
// IT IS AN ALIAS, NOT A CLASS, for the same reason C-swap is (swap_book.hpp): FastBookT takes its
// order index as a template parameter, so the only difference between this arm and C-fast is one
// type argument resolved at compile time. A second hand-written window book would put any
// accidental divergence between two copies of 500 lines inside the measured gap, with nothing in
// the record to say so.
//
// StdOrderIndex is reached in `lob::detail` where base_book.hpp already defines it, rather than
// hoisted into `lob` (decided during the follow-up pass): C-base is the arm that owns it, the
// name is unchanged for every existing reader, and base_book.hpp -- a file two locked acceptance
// tests compile against -- did not have to be edited to add an arm.
#include <cstdint>

#include "lob/base_book.hpp"
#include "lob/fast_book.hpp"

namespace lob {

using WinStdBook = FastBookT<detail::StdOrderIndex>;

}  // namespace lob
