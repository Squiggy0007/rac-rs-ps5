// std::atomic_ref for the PS5 kit's C++ library (LLVM 18), which has none yet. SPDX-License-Identifier: GPL-3.0-or-later
// The parts OpenRAC uses: load, store and fetch_add, sequentially consistent, on integers and floating-point numbers.
#pragma once
#include <atomic>
#include <type_traits>
#ifndef __cpp_lib_atomic_ref
namespace std {
template <class T> class atomic_ref {
    static_assert(is_arithmetic_v<T> && sizeof(T) <= 8);
    T* m_at;
public:
    explicit atomic_ref(T& at) noexcept : m_at(&at) {}
    T load() const noexcept { T v; __atomic_load(m_at, &v, __ATOMIC_SEQ_CST); return v; }
    void store(T v) const noexcept { __atomic_store(m_at, &v, __ATOMIC_SEQ_CST); }
    T fetch_add(T add) const noexcept {
        T old = load(), sum;
        do { sum = static_cast<T>(old + add); } while (!__atomic_compare_exchange(m_at, &old, &sum, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST));
        return old;
    }
};
}  // namespace std
#endif
