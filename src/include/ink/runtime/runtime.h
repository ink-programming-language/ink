#ifndef INK_RUNTIME_RUNTIME_H
#define INK_RUNTIME_RUNTIME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

#if defined(__cplusplus)
#define INK_RUNTIME_NORETURN [[noreturn]]
#elif defined(_MSC_VER)
#define INK_RUNTIME_NORETURN __declspec(noreturn)
#else
#define INK_RUNTIME_NORETURN _Noreturn
#endif

    enum InkTrapCode
    {
#define INK_TRAP_CODE(Name, CName, Code, Spelling) INK_TRAP_##CName = Code,
#include "../core/support/trap_codes.def"
#undef INK_TRAP_CODE
    };

    enum InkPollStatus
    {
#define INK_POLL_STATUS(CName, CppName, Code) INK_POLL_##CName = Code,
#include "coroutine_abi.def"
#undef INK_POLL_STATUS
    };

    enum InkGeneratorStatus
    {
#define INK_GEN_STATUS(CName, CppName, Code) INK_GEN_##CName = Code,
#include "coroutine_abi.def"
#undef INK_GEN_STATUS
    };

    enum InkRunState
    {
#define INK_RUN_STATE(CName, CppName, Code) INK_RUN_STATE_##CName = Code,
#include "coroutine_abi.def"
#undef INK_RUN_STATE
    };

    enum
    {
        INK_MUTEX_STORAGE_BYTES = 160,
        INK_MUTEX_STORAGE_ALIGN = 8,
        INK_RWLOCK_STORAGE_BYTES = 224,
        INK_RWLOCK_STORAGE_ALIGN = 8,
        INK_CONDVAR_STORAGE_BYTES = 128,
        INK_CONDVAR_STORAGE_ALIGN = 8,
    };

#define INK_STRING_STATIC_TAG ((size_t)1U << (sizeof(size_t) * 8U - 1U))
#define INK_STRING_INLINE_TAG ((size_t)1U << (sizeof(size_t) * 8U - 2U))
#define INK_STRING_TAG_MASK (INK_STRING_STATIC_TAG | INK_STRING_INLINE_TAG)
#define INK_STRING_LEN_MASK (INK_STRING_INLINE_TAG - 1U)
#define INK_STRING_INLINE_LEN_SHIFT ((sizeof(size_t) - 1U) * 8U)

// Non-null sentinel written to TimeoutResult.state when a void task completes before timeout.
#define INK_TIMEOUT_VOID_READY_TOKEN ((void*)(uintptr_t)1U)

    typedef struct InkString
    {
            const uint8_t* ptr;
            size_t tagged_len;
    } InkString;

#define INK_STRING_INLINE_MAX (sizeof(InkString) - 2U)

    static inline bool inkStringIsStatic(const InkString* S)
    {
        return S != NULL && (S->tagged_len & INK_STRING_STATIC_TAG) != 0U;
    }

    static inline bool inkStringIsInline(const InkString* S)
    {
        return S != NULL && (S->tagged_len & INK_STRING_INLINE_TAG) != 0U;
    }

    static inline size_t inkStringLen(const InkString* S)
    {
        if (S == NULL)
        {
            return 0U;
        }
        if ((S->tagged_len & INK_STRING_INLINE_TAG) != 0U)
        {
            return (S->tagged_len >> INK_STRING_INLINE_LEN_SHIFT) & 0x3FU;
        }
        return S->tagged_len & INK_STRING_LEN_MASK;
    }

    static inline const uint8_t* inkStringData(const InkString* S)
    {
        if (S == NULL)
        {
            return NULL;
        }
        if ((S->tagged_len & INK_STRING_INLINE_TAG) != 0U)
        {
            return (const uint8_t*)S;
        }
        return S->ptr;
    }

    typedef struct InkPollContext
    {
            void* wake_token;
            void* owner;
            uint8_t cancel;
    } InkPollContext;

    typedef struct InkTaskDispatch
    {
            uint8_t (*poll)(void* frame, const InkPollContext* context, void* out);
            void (*destroy)(void* frame);
    } InkTaskDispatch;

    typedef struct InkGeneratorDispatch
    {
            uint8_t (*resume)(void* frame, const InkPollContext* context, void* out);
            void (*destroy)(void* frame);
            void (*set_active)(void* frame, uint8_t active);
    } InkGeneratorDispatch;

    typedef struct InkRaceResult
    {
            size_t index;
            void* state;
    } InkRaceResult;

    typedef struct InkNetWaitResult
    {
            uint32_t revents;
            int32_t os_err;
    } InkNetWaitResult;

#ifndef __cplusplus
    _Static_assert(offsetof(InkPollContext, wake_token) == 0U, "InkPollContext.wake_token offset");
    _Static_assert(offsetof(InkPollContext, owner) == sizeof(void*), "InkPollContext.owner offset");
    _Static_assert(offsetof(InkPollContext, cancel) == sizeof(void*) * 2U, "InkPollContext.cancel offset");
    _Static_assert(offsetof(InkTaskDispatch, poll) == 0U, "InkTaskDispatch.poll offset");
    _Static_assert(offsetof(InkTaskDispatch, destroy) == sizeof(void*), "InkTaskDispatch.destroy offset");
    _Static_assert(offsetof(InkGeneratorDispatch, resume) == 0U, "InkGeneratorDispatch.resume offset");
    _Static_assert(offsetof(InkGeneratorDispatch, destroy) == sizeof(void*), "InkGeneratorDispatch.destroy offset");
    _Static_assert(offsetof(InkGeneratorDispatch, set_active) == sizeof(void*) * 2U, "InkGeneratorDispatch.set_active offset");
    _Static_assert(offsetof(InkNetWaitResult, revents) == 0U, "InkNetWaitResult.revents offset");
    _Static_assert(offsetof(InkNetWaitResult, os_err) == 4U, "InkNetWaitResult.os_err offset");
    _Static_assert(sizeof(InkNetWaitResult) == 8U, "InkNetWaitResult size");
#endif

    // Heap allocation bridge (defined in dedicated heap.c archive member for #[globalAllocator] override).
    void* __ink_heap_alloc(size_t size, size_t align);
    void __ink_heap_free(void* ptr, size_t size, size_t align);

    // Traps and startup diagnostics.
    INK_RUNTIME_NORETURN void __ink_trap(uint32_t kind_code);
    void __ink_report_invalid_argv(size_t index);
    bool __ink_decode_argv_utf8(const uint8_t* raw, InkString* out);
    bool __ink_decode_argv_utf16(const uint16_t* raw, InkString* out);

    // Compiler-emitted global destructor registration.
    void __ink_register_global_dtor(void* obj, void (*drop_fn)(void*));

    // String and shortest round-trip floating-point formatting.
    void __ink_string_concat(InkString* out, const InkString* lhs, const InkString* rhs);
    void __ink_string_copy(InkString* out, const InkString* src);
    void __ink_string_from_utf8(InkString* out, const uint8_t* ptr, size_t len);
    void __ink_string_free(const InkString* s);
    void __ink_f32_to_string(InkString* out, float value);
    void __ink_f64_to_string(InkString* out, double value);

    // Non-recursive contract-checked Mutex operations.
    void __ink_mutex_init(void* raw_mutex);
    void __ink_mutex_destroy(void* raw_mutex);
    void __ink_mutex_lock(void* raw_mutex);
    bool __ink_mutex_try_lock(void* raw_mutex);
    void __ink_mutex_unlock(void* raw_mutex);

    // Compiler-emitted coroutine hooks (docs/architecture/runtime/README.md).
    uint8_t __ink_task_poll_child(void* owner, void* frame, const InkTaskDispatch* dispatch, uint8_t cancel, void* out);
    void __ink_groups_pending(void* owner);
    void __ink_groups_cancel(void* owner);
    uint8_t __ink_groups_drained(void* owner);
    void __ink_groups_check_exit(void* owner);

#define INK_RUNTIME_API(ReturnType, Name, Params) ReturnType Name Params;
#include "runtime_api.def"
#undef INK_RUNTIME_API

#define INK_TASK_API(ReturnType, Name, Params) ReturnType Name Params;
#include "task_api.def"
#undef INK_TASK_API

#define INK_PAL_API(ReturnType, Name, Params) ReturnType Name Params;
#define INK_PAL_API_NORETURN(ReturnType, Name, Params) INK_RUNTIME_NORETURN ReturnType Name Params;
#include "pal_api.def"
#undef INK_PAL_API_NORETURN
#undef INK_PAL_API

#ifdef __cplusplus
}
#endif

#endif
