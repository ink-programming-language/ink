#ifndef INK_RUNTIME_RUNTIME_H
#define INK_RUNTIME_RUNTIME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

#if defined(_MSC_VER)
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
        INK_POLL_PENDING = 0,
        INK_POLL_READY = 1,
        INK_POLL_CANCELLED = 2,
    };

    enum InkGeneratorStatus
    {
        INK_GEN_PENDING = 0,
        INK_GEN_YIELDED = 1,
        INK_GEN_CANCELLED = 2,
        INK_GEN_EXHAUSTED = 3,
    };

    enum InkRunState
    {
        INK_RUN_STATE_PENDING = 0,
        INK_RUN_STATE_COMPLETED = 1,
        INK_RUN_STATE_CANCELLED = 2,
    };

    enum
    {
        INK_MUTEX_STORAGE_BYTES = 160,
        INK_MUTEX_STORAGE_ALIGN = 8,
    };

    typedef struct InkString
    {
            const uint8_t* ptr;
            size_t tagged_len;
    } InkString;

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

    // Heap allocation bridge (defined in dedicated heap.c archive member for #[globalAllocator] override).
    void* __ink_heap_alloc(size_t size, size_t align);
    void __ink_heap_free(void* ptr, size_t size, size_t align);

    // Traps and startup diagnostics.
    INK_RUNTIME_NORETURN void __ink_trap(uint32_t kind_code);
    void __ink_report_invalid_argv(size_t index);
    bool __ink_decode_argv_utf8(const uint8_t* raw, InkString* out);
    bool __ink_decode_argv_utf16(const uint16_t* raw, InkString* out);

    // Coordinated process exit service (shared by AOT programs and Stage 8 ProcessLoader).
    void __ink_register_global_dtor(void* obj, void (*drop_fn)(void*));
    void __ink_exit_service_drain(void);
    bool __ink_exit_service_is_draining(void);
    void __ink_exit_service_set_host_hooks(void (*pre_drain_fn)(void*), void (*post_drain_fn)(void*), void* user_data);

    // String and shortest round-trip floating-point formatting.
    void __ink_string_concat(InkString* out, const InkString* lhs, const InkString* rhs);
    void __ink_string_copy(InkString* out, const InkString* src);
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

    // Wait-source adapter primitives for std.task and runtime testing.
    void* __ink_wait_token_retain(void* wake_token);
    void __ink_wait_token_notify(void* wake_ref);
    void __ink_wait_token_release(void* wake_ref);
    uint64_t __ink_clock_now_ns(void);
    void* __ink_timer_register(void* wake_token, uint64_t start_ns, uint64_t delay_ms);
    void __ink_timer_unregister(void* timer_handle);
    void* __ink_current_driver(void);

#define INK_TASK_API(ReturnType, Name, Params) ReturnType Name Params;
#include "task_api.def"
#undef INK_TASK_API

    // Synchronous Generator runtime support for std.iter.
    uint8_t __ink_generator_sync_next(void* frame, const void* dispatch, void* out);
    void __ink_generator_destroy(void* frame, const void* dispatch);

#ifdef __cplusplus
}
#endif

#endif
