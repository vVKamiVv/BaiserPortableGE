/* SPDX-License-Identifier: MPL-2.0 */
/* 64-bit values shared with a host's window thread (psp_display_read runs there). */
#ifndef BAISER_GE_ATOMIC64_H
#define BAISER_GE_ATOMIC64_H

#include <stdint.h>

#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
static __inline uint64_t a64_load(volatile uint64_t *p) {
    return (uint64_t)_InterlockedCompareExchange64((volatile __int64 *)p, 0, 0);
}
static __inline void a64_store(volatile uint64_t *p, uint64_t v) {
    _InterlockedExchange64((volatile __int64 *)p, (__int64)v);
}
static __inline uint64_t a64_add(volatile uint64_t *p, uint64_t v) {   /* returns the old value */
    return (uint64_t)_InterlockedExchangeAdd64((volatile __int64 *)p, (__int64)v);
}
#else
static inline uint64_t a64_load(volatile uint64_t *p) { return __atomic_load_n(p, __ATOMIC_ACQUIRE); }
static inline void a64_store(volatile uint64_t *p, uint64_t v) { __atomic_store_n(p, v, __ATOMIC_RELEASE); }
static inline uint64_t a64_add(volatile uint64_t *p, uint64_t v) { return __atomic_fetch_add(p, v, __ATOMIC_ACQ_REL); }
#endif

#endif
