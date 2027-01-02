#ifndef INK_LIB_RUNTIME_OS_ATOMIC_H
#define INK_LIB_RUNTIME_OS_ATOMIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(_MSC_VER)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <intrin.h>
#include <windows.h>

#define INK_CACHELINE_ALIGN __declspec(align(64))

typedef struct InkAtomicU32
{
        volatile LONG Value;
} InkAtomicU32;

typedef struct InkAtomicU64
{
        volatile LONG64 Value;
} InkAtomicU64;

typedef struct InkAtomicSize
{
#if defined(_WIN64)
        volatile LONG64 Value;
#else
        volatile LONG Value;
#endif
} InkAtomicSize;

typedef struct InkAtomicPtr
{
        void* volatile Value;
} InkAtomicPtr;

static inline void inkCpuRelax(void)
{
#if defined(_M_IX86) || defined(_M_X64)
    _mm_pause();
#elif defined(_M_ARM64)
    __yield();
#endif
}

static inline void inkAtomicInitU32(InkAtomicU32* A, uint32_t V)
{
    A->Value = (LONG)V;
}

static inline uint32_t inkAtomicLoadU32Relaxed(const InkAtomicU32* A)
{
    return (uint32_t)A->Value;
}

static inline uint32_t inkAtomicLoadU32Acquire(const InkAtomicU32* A)
{
#if defined(_M_ARM64)
    return (uint32_t)__ldar32((unsigned __int32 volatile*)&A->Value);
#elif defined(_M_ARM)
    const LONG V = A->Value;
    __dmb(_ARM_BARRIER_ISH);
    return (uint32_t)V;
#else
    const LONG V = A->Value;
    _ReadWriteBarrier();
    return (uint32_t)V;
#endif
}

static inline uint32_t inkAtomicLoadU32SeqCst(const InkAtomicU32* A)
{
#if defined(_M_ARM64)
    return (uint32_t)__ldar32((unsigned __int32 volatile*)&A->Value);
#elif defined(_M_ARM)
    __dmb(_ARM_BARRIER_ISH);
    const LONG V = A->Value;
    __dmb(_ARM_BARRIER_ISH);
    return (uint32_t)V;
#else
    // On x86/x64 TSO, all SeqCst stores use locked RMW/MemoryBarrier, so a plain load with compiler barrier is SeqCst without write-dirtying the cache line.
    const LONG V = A->Value;
    _ReadWriteBarrier();
    return (uint32_t)V;
#endif
}

static inline void inkAtomicStoreU32Relaxed(InkAtomicU32* A, uint32_t V)
{
    A->Value = (LONG)V;
}

static inline void inkAtomicStoreU32Release(InkAtomicU32* A, uint32_t V)
{
#if defined(_M_ARM64)
    __stlr32((unsigned __int32 volatile*)&A->Value, V);
#elif defined(_M_ARM)
    __dmb(_ARM_BARRIER_ISH);
    A->Value = (LONG)V;
#else
    _ReadWriteBarrier();
    A->Value = (LONG)V;
#endif
}

static inline uint32_t inkAtomicExchangeU32AcqRel(InkAtomicU32* A, uint32_t V)
{
    return (uint32_t)InterlockedExchange(&A->Value, (LONG)V);
}

static inline bool inkAtomicCasU32AcqRel(InkAtomicU32* A, uint32_t* Expected, uint32_t Desired)
{
    const LONG Exp = (LONG)*Expected;
    const LONG Prev = InterlockedCompareExchange(&A->Value, (LONG)Desired, Exp);
    if (Prev == Exp)
    {
        return true;
    }
    *Expected = (uint32_t)Prev;
    return false;
}

static inline uint32_t inkAtomicFetchAddU32AcqRel(InkAtomicU32* A, uint32_t Delta)
{
    return (uint32_t)InterlockedExchangeAdd(&A->Value, (LONG)Delta);
}

static inline uint32_t inkAtomicFetchSubU32AcqRel(InkAtomicU32* A, uint32_t Delta)
{
    return (uint32_t)InterlockedExchangeAdd(&A->Value, (LONG)(0U - Delta));
}

static inline void inkAtomicFenceSeqCst(void)
{
    MemoryBarrier();
}

static inline uint32_t inkAtomicFetchOrU32AcqRel(InkAtomicU32* A, uint32_t Mask)
{
    return (uint32_t)_InterlockedOr(&A->Value, (LONG)Mask);
}

static inline uint32_t inkAtomicFetchAddU32SeqCst(InkAtomicU32* A, uint32_t Delta)
{
    return (uint32_t)InterlockedExchangeAdd(&A->Value, (LONG)Delta);
}

static inline void inkAtomicInitU64(InkAtomicU64* A, uint64_t V)
{
    A->Value = (LONG64)V;
}

static inline uint64_t inkAtomicLoadU64Relaxed(const InkAtomicU64* A)
{
#if defined(_WIN64)
    return (uint64_t)A->Value;
#else
    return (uint64_t)InterlockedCompareExchange64((volatile LONG64*)&A->Value, 0, 0);
#endif
}

static inline uint64_t inkAtomicLoadU64Acquire(const InkAtomicU64* A)
{
#if defined(_M_ARM64)
    return (uint64_t)__ldar64((unsigned __int64 volatile*)&A->Value);
#elif defined(_WIN64)
    const LONG64 V = A->Value;
    _ReadWriteBarrier();
    return (uint64_t)V;
#else
    return (uint64_t)InterlockedCompareExchange64((volatile LONG64*)&A->Value, 0, 0);
#endif
}

static inline void inkAtomicStoreU64Relaxed(InkAtomicU64* A, uint64_t V)
{
#if defined(_WIN64)
    A->Value = (LONG64)V;
#else
    InterlockedExchange64(&A->Value, (LONG64)V);
#endif
}

static inline void inkAtomicStoreU64Release(InkAtomicU64* A, uint64_t V)
{
#if defined(_M_ARM64)
    __stlr64((unsigned __int64 volatile*)&A->Value, V);
#elif defined(_WIN64)
    _ReadWriteBarrier();
    A->Value = (LONG64)V;
#else
    InterlockedExchange64(&A->Value, (LONG64)V);
#endif
}

static inline uint64_t inkAtomicFetchAddU64Relaxed(InkAtomicU64* A, uint64_t Delta)
{
    return (uint64_t)InterlockedExchangeAdd64(&A->Value, (LONG64)Delta);
}

static inline bool inkAtomicCasU64AcqRel(InkAtomicU64* A, uint64_t* Expected, uint64_t Desired)
{
    const LONG64 Exp = (LONG64)*Expected;
    const LONG64 Prev = InterlockedCompareExchange64(&A->Value, (LONG64)Desired, Exp);
    if (Prev == Exp)
    {
        return true;
    }
    *Expected = (uint64_t)Prev;
    return false;
}

static inline void inkAtomicInitSize(InkAtomicSize* A, size_t V)
{
#if defined(_WIN64)
    A->Value = (LONG64)V;
#else
    A->Value = (LONG)V;
#endif
}

static inline size_t inkAtomicLoadSizeRelaxed(const InkAtomicSize* A)
{
    return (size_t)A->Value;
}

static inline size_t inkAtomicLoadSizeAcquire(const InkAtomicSize* A)
{
#if defined(_M_ARM64)
    return (size_t)__ldar64((unsigned __int64 volatile*)&A->Value);
#elif defined(_M_ARM)
    const size_t V = (size_t)A->Value;
    __dmb(_ARM_BARRIER_ISH);
    return V;
#else
    const size_t V = (size_t)A->Value;
    _ReadWriteBarrier();
    return V;
#endif
}

static inline void inkAtomicStoreSizeRelease(InkAtomicSize* A, size_t V)
{
#if defined(_M_ARM64)
    __stlr64((unsigned __int64 volatile*)&A->Value, (uint64_t)V);
#elif defined(_M_ARM)
    __dmb(_ARM_BARRIER_ISH);
    A->Value = (LONG)V;
#elif defined(_WIN64)
    _ReadWriteBarrier();
    A->Value = (LONG64)V;
#else
    _ReadWriteBarrier();
    A->Value = (LONG)V;
#endif
}

static inline size_t inkAtomicFetchAddSizeRelaxed(InkAtomicSize* A, size_t Delta)
{
#if defined(_WIN64)
    return (size_t)InterlockedExchangeAdd64(&A->Value, (LONG64)Delta);
#else
    return (size_t)InterlockedExchangeAdd(&A->Value, (LONG)Delta);
#endif
}

static inline size_t inkAtomicFetchSubSizeAcqRel(InkAtomicSize* A, size_t Delta)
{
#if defined(_WIN64)
    return (size_t)InterlockedExchangeAdd64(&A->Value, (LONG64)(0ULL - (uint64_t)Delta));
#else
    return (size_t)InterlockedExchangeAdd(&A->Value, (LONG)(0U - (uint32_t)Delta));
#endif
}

static inline void inkAtomicInitPtr(InkAtomicPtr* A, void* V)
{
    A->Value = V;
}

static inline void* inkAtomicLoadPtrRelaxed(const InkAtomicPtr* A)
{
    return A->Value;
}

static inline void inkAtomicStorePtrRelaxed(InkAtomicPtr* A, void* V)
{
    A->Value = V;
}

static inline void* inkAtomicLoadPtrAcquire(const InkAtomicPtr* A)
{
#if defined(_M_ARM64)
    return (void*)__ldar64((unsigned __int64 volatile*)&A->Value);
#elif defined(_M_ARM)
    void* V = A->Value;
    __dmb(_ARM_BARRIER_ISH);
    return V;
#else
    void* V = A->Value;
    _ReadWriteBarrier();
    return V;
#endif
}

static inline void inkAtomicStorePtrRelease(InkAtomicPtr* A, void* V)
{
#if defined(_M_ARM64)
    __stlr64((unsigned __int64 volatile*)&A->Value, (uintptr_t)V);
#elif defined(_M_ARM)
    __dmb(_ARM_BARRIER_ISH);
    A->Value = V;
#else
    _ReadWriteBarrier();
    A->Value = V;
#endif
}

static inline void* inkAtomicExchangePtrAcqRel(InkAtomicPtr* A, void* V)
{
    return InterlockedExchangePointer(&A->Value, V);
}

static inline bool inkAtomicCasPtrAcqRel(InkAtomicPtr* A, void** Expected, void* Desired)
{
    void* Exp = *Expected;
    void* Prev = InterlockedCompareExchangePointer(&A->Value, Desired, Exp);
    if (Prev == Exp)
    {
        return true;
    }
    *Expected = Prev;
    return false;
}
#else
#include <stdatomic.h>

#define INK_CACHELINE_ALIGN _Alignas(64)

typedef struct InkAtomicU32
{
        _Atomic uint32_t Value;
} InkAtomicU32;

typedef struct InkAtomicU64
{
        _Atomic uint64_t Value;
} InkAtomicU64;

typedef struct InkAtomicSize
{
        _Atomic size_t Value;
} InkAtomicSize;

typedef struct InkAtomicPtr
{
        void* _Atomic Value;
} InkAtomicPtr;

static inline void inkCpuRelax(void)
{
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#elif defined(__aarch64__)
    __asm__ volatile("yield" ::: "memory");
#endif
}

static inline void inkAtomicInitU32(InkAtomicU32* A, uint32_t V)
{
    atomic_init(&A->Value, V);
}

static inline uint32_t inkAtomicLoadU32Relaxed(const InkAtomicU32* A)
{
    return atomic_load_explicit(&((InkAtomicU32*)A)->Value, memory_order_relaxed);
}

static inline uint32_t inkAtomicLoadU32Acquire(const InkAtomicU32* A)
{
    return atomic_load_explicit(&((InkAtomicU32*)A)->Value, memory_order_acquire);
}

static inline uint32_t inkAtomicLoadU32SeqCst(const InkAtomicU32* A)
{
    return atomic_load_explicit(&((InkAtomicU32*)A)->Value, memory_order_seq_cst);
}

static inline void inkAtomicStoreU32Relaxed(InkAtomicU32* A, uint32_t V)
{
    atomic_store_explicit(&A->Value, V, memory_order_relaxed);
}

static inline void inkAtomicStoreU32Release(InkAtomicU32* A, uint32_t V)
{
    atomic_store_explicit(&A->Value, V, memory_order_release);
}

static inline uint32_t inkAtomicExchangeU32AcqRel(InkAtomicU32* A, uint32_t V)
{
    return atomic_exchange_explicit(&A->Value, V, memory_order_acq_rel);
}

static inline bool inkAtomicCasU32AcqRel(InkAtomicU32* A, uint32_t* Expected, uint32_t Desired)
{
    return atomic_compare_exchange_strong_explicit(&A->Value, Expected, Desired, memory_order_acq_rel, memory_order_acquire);
}

static inline uint32_t inkAtomicFetchAddU32AcqRel(InkAtomicU32* A, uint32_t Delta)
{
    return atomic_fetch_add_explicit(&A->Value, Delta, memory_order_acq_rel);
}

static inline uint32_t inkAtomicFetchSubU32AcqRel(InkAtomicU32* A, uint32_t Delta)
{
    return atomic_fetch_sub_explicit(&A->Value, Delta, memory_order_acq_rel);
}

static inline void inkAtomicFenceSeqCst(void)
{
    atomic_thread_fence(memory_order_seq_cst);
}

static inline uint32_t inkAtomicFetchOrU32AcqRel(InkAtomicU32* A, uint32_t Mask)
{
    return atomic_fetch_or_explicit(&A->Value, Mask, memory_order_acq_rel);
}

static inline uint32_t inkAtomicFetchAddU32SeqCst(InkAtomicU32* A, uint32_t Delta)
{
    return atomic_fetch_add_explicit(&A->Value, Delta, memory_order_seq_cst);
}

static inline void inkAtomicInitU64(InkAtomicU64* A, uint64_t V)
{
    atomic_init(&A->Value, V);
}

static inline uint64_t inkAtomicLoadU64Relaxed(const InkAtomicU64* A)
{
    return atomic_load_explicit(&((InkAtomicU64*)A)->Value, memory_order_relaxed);
}

static inline uint64_t inkAtomicLoadU64Acquire(const InkAtomicU64* A)
{
    return atomic_load_explicit(&((InkAtomicU64*)A)->Value, memory_order_acquire);
}

static inline void inkAtomicStoreU64Relaxed(InkAtomicU64* A, uint64_t V)
{
    atomic_store_explicit(&A->Value, V, memory_order_relaxed);
}

static inline void inkAtomicStoreU64Release(InkAtomicU64* A, uint64_t V)
{
    atomic_store_explicit(&A->Value, V, memory_order_release);
}

static inline uint64_t inkAtomicFetchAddU64Relaxed(InkAtomicU64* A, uint64_t Delta)
{
    return atomic_fetch_add_explicit(&A->Value, Delta, memory_order_relaxed);
}

static inline bool inkAtomicCasU64AcqRel(InkAtomicU64* A, uint64_t* Expected, uint64_t Desired)
{
    return atomic_compare_exchange_strong_explicit(&A->Value, Expected, Desired, memory_order_acq_rel, memory_order_acquire);
}

static inline void inkAtomicInitSize(InkAtomicSize* A, size_t V)
{
    atomic_init(&A->Value, V);
}

static inline size_t inkAtomicLoadSizeRelaxed(const InkAtomicSize* A)
{
    return atomic_load_explicit(&((InkAtomicSize*)A)->Value, memory_order_relaxed);
}

static inline size_t inkAtomicLoadSizeAcquire(const InkAtomicSize* A)
{
    return atomic_load_explicit(&((InkAtomicSize*)A)->Value, memory_order_acquire);
}

static inline void inkAtomicStoreSizeRelease(InkAtomicSize* A, size_t V)
{
    atomic_store_explicit(&A->Value, V, memory_order_release);
}

static inline size_t inkAtomicFetchAddSizeRelaxed(InkAtomicSize* A, size_t Delta)
{
    return atomic_fetch_add_explicit(&A->Value, Delta, memory_order_relaxed);
}

static inline size_t inkAtomicFetchSubSizeAcqRel(InkAtomicSize* A, size_t Delta)
{
    return atomic_fetch_sub_explicit(&A->Value, Delta, memory_order_acq_rel);
}

static inline void inkAtomicInitPtr(InkAtomicPtr* A, void* V)
{
    atomic_init(&A->Value, V);
}

static inline void* inkAtomicLoadPtrRelaxed(const InkAtomicPtr* A)
{
    return atomic_load_explicit(&((InkAtomicPtr*)A)->Value, memory_order_relaxed);
}

static inline void inkAtomicStorePtrRelaxed(InkAtomicPtr* A, void* V)
{
    atomic_store_explicit(&A->Value, V, memory_order_relaxed);
}

static inline void* inkAtomicLoadPtrAcquire(const InkAtomicPtr* A)
{
    return atomic_load_explicit(&((InkAtomicPtr*)A)->Value, memory_order_acquire);
}

static inline void inkAtomicStorePtrRelease(InkAtomicPtr* A, void* V)
{
    atomic_store_explicit(&A->Value, V, memory_order_release);
}

static inline void* inkAtomicExchangePtrAcqRel(InkAtomicPtr* A, void* V)
{
    return atomic_exchange_explicit(&A->Value, V, memory_order_acq_rel);
}

static inline bool inkAtomicCasPtrAcqRel(InkAtomicPtr* A, void** Expected, void* Desired)
{
    return atomic_compare_exchange_strong_explicit(&A->Value, Expected, Desired, memory_order_acq_rel, memory_order_acquire);
}
#endif

#endif
