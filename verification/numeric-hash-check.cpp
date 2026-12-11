#include "jinja/value.h"
#include <cstdlib>
#include <new>
#include <iostream>

namespace { thread_local size_t allocations = 0; }

void *operator new(size_t n) {
    ++allocations;
    if (void *ptr = std::malloc(n ? n : 1)) return ptr;
    throw std::bad_alloc();
}
void operator delete(void *ptr) noexcept { std::free(ptr); }
void operator delete(void *ptr, size_t) noexcept { std::free(ptr); }

int main() {
    using namespace jinja;
    for (int64_t n : {-2000000000LL, 0LL, 1LL, 2000000000LL}) {
        value_int_t integer(n);
        value_float_t real(n == 0 ? -0.0 : double(n));
        value_bool_t boolean(n != 0);
        auto before = allocations;
        const auto expected = integer.unique_hash().digest();
        if (real.unique_hash().digest() != expected ||
            ((n == 0 || n == 1) && boolean.unique_hash().digest() != expected) ||
            allocations != before) return 1;
    }
    std::cout << "Numeric hashes match without allocations\n";
}
