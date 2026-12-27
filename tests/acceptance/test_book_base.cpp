#include "book_cases.hpp"
#include "lob/base_book.hpp"
using BaseTypes = ::testing::Types<lob::BaseBook>;
INSTANTIATE_TYPED_TEST_SUITE_P(Base, BookCases, BaseTypes);
