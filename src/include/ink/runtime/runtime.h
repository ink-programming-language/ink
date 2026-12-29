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
        INK_TRAP_UNREACHABLE = 0,
        INK_TRAP_DIVIDE_BY_ZERO = 1,
        INK_TRAP_BOUNDS_CHECK = 2,
        INK_TRAP_NULL_DEREF = 3,
        INK_TRAP_NULL_FUNC_CALL = 4,
        INK_TRAP_NULL_FUNC_PTR_TO_FUNC = 5,
        INK_TRAP_FROM_RAW_PARTS_NULL = 6,
        INK_TRAP_CHECK_CAST_FAILED = 7,
        INK_TRAP_CAPACITY_OVERFLOW = 8,
        INK_TRAP_OUT_OF_MEMORY = 9,
        INK_TRAP_ALIGNMENT_VIOLATION = 10,
        INK_TRAP_CONTRACT_ASSERTION = 11,
        INK_TRAP_NEGATIVE_SHIFT = 12,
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
        INK_MUTEX_STORAGE_BYTES = 96,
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

    // Task handle and LocalExecutor runtime support for std.task.
    void __ink_task_destroy(void* frame, const void* dispatch);
    void* __ink_executor_create(void);
    void __ink_executor_destroy(void* executor);
    void __ink_executor_run(void* executor, void* frame, const void* dispatch, void* out);
    void __ink_executor_start(void* executor, void* frame, const void* dispatch);
    uint8_t __ink_executor_tick(void* executor);
    void __ink_executor_request_cancel(void* executor);

    // Built-in wait source task constructors for std.task.
    void __ink_yield_now_create(void** out_frame, const void** out_dispatch);
    void __ink_sleep_create(uint64_t milliseconds, void** out_frame, const void** out_dispatch);

    // TaskGroup and JoinHandle runtime support.
    void* __ink_group_create(void);
    void __ink_group_destroy(void* group);
    void* __ink_group_spawn(void* group, void* frame, const void* dispatch, size_t result_size, size_t result_align, void (*result_drop)(void*));
    void __ink_group_request_cancel(void* group);
    void __ink_group_finish_create(void* group, void** out_frame, const void** out_dispatch);
    void __ink_join_handle_request_cancel(void* handle);
    void __ink_join_handle_destroy(void* handle);
    void __ink_join_handle_wait_create(void* handle, void** out_frame, const void** out_dispatch);

    // Timeout runtime adapter.
    void __ink_timeout_create(void* frame, const void* dispatch, uint64_t milliseconds, size_t result_size, size_t result_align, void (*result_drop)(void*), void** out_frame, const void** out_dispatch);

    // CompletionSource / fromCallback runtime adapter.
    void* __ink_completion_source_retain(void* state);
    void __ink_completion_source_release(void* state);
    uint8_t __ink_completion_source_try_acquire_publish(void* state, void** out_slot);
    void __ink_completion_source_finish_publish(void* state);
    void __ink_completion_source_confirm_stopped(void* state);
    void __ink_callback_task_create(void* start_ctx, void (*start_trampoline)(void* ctx, void* source_state, void** out_cancel_ctx, void (**out_cancel_fn)(void*), void (**out_cancel_drop)(void*)), void (*start_drop)(void*), size_t result_size, size_t result_align, void (*result_drop)(void*), void** out_frame, const void** out_dispatch);

    // ThreadPool runtime adapter.
    void* __ink_threadpool_create(size_t workers);
    void __ink_threadpool_destroy(void* pool);
    void __ink_threadpool_submit_create(void* pool, void* entry_fn, void* input_ptr, size_t input_size, size_t input_align, void (*input_drop)(void*), size_t result_size, size_t result_align, void (*result_drop)(void*), void (*invoke_trampoline)(void* entry_fn, void* input_ptr, void* out_ptr), void** out_frame, const void** out_dispatch);

    // Synchronous Generator runtime support for std.iter.
    uint8_t __ink_generator_sync_next(void* frame, const void* dispatch, void* out);
    void __ink_generator_destroy(void* frame, const void* dispatch);

#ifdef __cplusplus
}
#endif

#endif
