#include "ink/core/support/float_text.h"
#include "ink/runtime/runtime.h"

#include <atomic>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

namespace ink::runtime::test
{
    namespace
    {
        constexpr std::size_t StringStaticTag = std::size_t{1U} << (sizeof(std::size_t) * 8U - 1U);

        std::string_view inkStringView(const InkString& Str)
        {
            const std::size_t Len = inkStringLen(&Str);
            return Len == 0U ? std::string_view{} : std::string_view(reinterpret_cast<const char*>(inkStringData(&Str)), Len);
        }

        InkString makeStaticInkString(std::string_view Text)
        {
            InkString Out{};
            Out.ptr = reinterpret_cast<const std::uint8_t*>(Text.data());
            Out.tagged_len = Text.size() | StringStaticTag;
            return Out;
        }

        struct YieldThenReturnFrame
        {
                int State = 0;
                int Value = 0;
                void* ChildFrame = nullptr;
                const InkTaskDispatch* ChildDispatch = nullptr;
                std::atomic<int>* DestroyCount = nullptr;
        };

        std::uint8_t yieldThenReturnPoll(void* RawFrame, const InkPollContext* Ctx, void* Out)
        {
            auto* F = static_cast<YieldThenReturnFrame*>(RawFrame);
            if (Ctx != nullptr && Ctx->cancel != 0U)
            {
                if (F->ChildFrame != nullptr && F->ChildDispatch != nullptr)
                {
                    __ink_task_destroy(F->ChildFrame, F->ChildDispatch);
                    F->ChildFrame = nullptr;
                    F->ChildDispatch = nullptr;
                }
                return INK_POLL_CANCELLED;
            }
            if (F->State == 0)
            {
                __ink_yield_now_create(&F->ChildFrame, &F->ChildDispatch);
                F->State = 1;
            }
            if (F->State == 1)
            {
                const auto Status = __ink_task_poll_child(Ctx->owner, F->ChildFrame, F->ChildDispatch, Ctx->cancel, nullptr);
                if (Status == INK_POLL_PENDING)
                {
                    return INK_POLL_PENDING;
                }
                __ink_task_destroy(F->ChildFrame, F->ChildDispatch);
                F->ChildFrame = nullptr;
                F->ChildDispatch = nullptr;
                if (Status == INK_POLL_CANCELLED)
                {
                    return INK_POLL_CANCELLED;
                }
                if (Out != nullptr)
                {
                    *static_cast<int*>(Out) = F->Value;
                }
                F->State = 2;
                return INK_POLL_READY;
            }
            return INK_POLL_READY;
        }

        void yieldThenReturnDestroy(void* RawFrame)
        {
            auto* F = static_cast<YieldThenReturnFrame*>(RawFrame);
            if (F->ChildFrame != nullptr && F->ChildDispatch != nullptr)
            {
                __ink_task_destroy(F->ChildFrame, F->ChildDispatch);
            }
            if (F->DestroyCount != nullptr)
            {
                F->DestroyCount->fetch_add(1);
            }
            __ink_heap_free(F, sizeof(YieldThenReturnFrame), alignof(YieldThenReturnFrame));
        }

        const InkTaskDispatch YieldThenReturnDispatch = {
            &yieldThenReturnPoll,
            &yieldThenReturnDestroy,
        };

        struct SleepFrame
        {
                void* ChildFrame = nullptr;
                const InkTaskDispatch* ChildDispatch = nullptr;
                int Result = 0;
        };

        std::uint8_t sleepTaskPoll(void* RawFrame, const InkPollContext* Ctx, void* Out)
        {
            auto* F = static_cast<SleepFrame*>(RawFrame);
            const auto Status = __ink_task_poll_child(Ctx->owner, F->ChildFrame, F->ChildDispatch, Ctx->cancel, nullptr);
            if (Status == INK_POLL_PENDING)
            {
                return INK_POLL_PENDING;
            }
            if (Status == INK_POLL_READY && Out != nullptr)
            {
                *static_cast<int*>(Out) = F->Result;
            }
            return Status;
        }

        void sleepTaskDestroy(void* RawFrame)
        {
            auto* F = static_cast<SleepFrame*>(RawFrame);
            if (F->ChildFrame != nullptr && F->ChildDispatch != nullptr)
            {
                __ink_task_destroy(F->ChildFrame, F->ChildDispatch);
            }
            __ink_heap_free(F, sizeof(SleepFrame), alignof(SleepFrame));
        }

        const InkTaskDispatch SleepTaskDispatch = {
            &sleepTaskPoll,
            &sleepTaskDestroy,
        };

        struct SimpleGenFrame
        {
                int Next = 1;
                int Limit = 4;
                std::uint8_t Active = 0U;
                bool* Destroyed = nullptr;
        };

        std::uint8_t simpleGenResume(void* RawFrame, const InkPollContext* Ctx, void* Out)
        {
            auto* F = static_cast<SimpleGenFrame*>(RawFrame);
            if (Ctx != nullptr && Ctx->cancel != 0U)
            {
                return INK_GEN_CANCELLED;
            }
            if (F->Next >= F->Limit)
            {
                return INK_GEN_EXHAUSTED;
            }
            *static_cast<int*>(Out) = F->Next++;
            return INK_GEN_YIELDED;
        }

        void simpleGenDestroy(void* RawFrame)
        {
            auto* F = static_cast<SimpleGenFrame*>(RawFrame);
            if (F->Destroyed != nullptr)
            {
                *F->Destroyed = true;
            }
            __ink_heap_free(F, sizeof(SimpleGenFrame), alignof(SimpleGenFrame));
        }

        void simpleGenSetActive(void* RawFrame, std::uint8_t Active)
        {
            static_cast<SimpleGenFrame*>(RawFrame)->Active = Active;
        }

        const InkGeneratorDispatch SimpleGenDispatch = {
            &simpleGenResume,
            &simpleGenDestroy,
            &simpleGenSetActive,
        };

        std::vector<int>* ExitEventLog = nullptr;

        void recordPreDrain(void*)
        {
            if (ExitEventLog != nullptr)
            {
                ExitEventLog->push_back(100);
            }
        }

        void recordPostDrain(void*)
        {
            if (ExitEventLog != nullptr)
            {
                ExitEventLog->push_back(200);
            }
        }

        void recordGlobalDtor(void* Obj)
        {
            if (ExitEventLog != nullptr)
            {
                ExitEventLog->push_back(*static_cast<int*>(Obj));
            }
        }

        struct ThreadPoolSquareInput
        {
                int Value = 0;
        };

        void threadPoolSquareTrampoline(void* InPtr, void* OutPtr)
        {
            const auto* In = static_cast<const ThreadPoolSquareInput*>(InPtr);
            *static_cast<int*>(OutPtr) = In->Value * In->Value;
        }

        struct CallbackStartCtx
        {
                int Payload = 0;
        };

        struct GroupOwnerFrame
        {
                int State = 0;
                void* Group = nullptr;
                void* Handle = nullptr;
                void* ChildTaskFrame = nullptr;
                const InkTaskDispatch* ChildTaskDispatch = nullptr;
                int JoinedVal = 0;
                std::atomic<int>* DestroyCount = nullptr;
        };

        std::uint8_t groupOwnerPoll(void* RawFrame, const InkPollContext* Ctx, void* Out)
        {
            auto* F = static_cast<GroupOwnerFrame*>(RawFrame);
            if (F->State == 0)
            {
                F->Group = __ink_group_create();
                auto* ChildFrame = static_cast<YieldThenReturnFrame*>(__ink_heap_alloc(sizeof(YieldThenReturnFrame), alignof(YieldThenReturnFrame)));
                *ChildFrame = YieldThenReturnFrame{0, 123, nullptr, nullptr, F->DestroyCount};
                F->Handle = __ink_group_spawn(F->Group, ChildFrame, &YieldThenReturnDispatch, sizeof(int), alignof(int), nullptr);
                __ink_join_handle_wait_create(F->Handle, &F->ChildTaskFrame, &F->ChildTaskDispatch);
                F->Handle = nullptr;
                F->State = 1;
            }
            if (F->State == 1)
            {
                const auto St = __ink_task_poll_child(Ctx->owner, F->ChildTaskFrame, F->ChildTaskDispatch, Ctx->cancel, &F->JoinedVal);
                if (St == INK_POLL_PENDING)
                {
                    return INK_POLL_PENDING;
                }
                __ink_task_destroy(F->ChildTaskFrame, F->ChildTaskDispatch);
                F->ChildTaskFrame = nullptr;
                F->ChildTaskDispatch = nullptr;
                __ink_group_finish_create(F->Group, &F->ChildTaskFrame, &F->ChildTaskDispatch);
                F->State = 2;
            }
            if (F->State == 2)
            {
                const auto St = __ink_task_poll_child(Ctx->owner, F->ChildTaskFrame, F->ChildTaskDispatch, Ctx->cancel, nullptr);
                if (St == INK_POLL_PENDING)
                {
                    return INK_POLL_PENDING;
                }
                __ink_task_destroy(F->ChildTaskFrame, F->ChildTaskDispatch);
                F->ChildTaskFrame = nullptr;
                F->ChildTaskDispatch = nullptr;
                __ink_join_handle_destroy(F->Handle);
                F->Handle = nullptr;
                __ink_group_destroy(F->Group);
                F->Group = nullptr;
                if (Out != nullptr)
                {
                    *static_cast<int*>(Out) = F->JoinedVal;
                }
                F->State = 3;
                return INK_POLL_READY;
            }
            return INK_POLL_READY;
        }

        void groupOwnerDestroy(void* RawFrame)
        {
            auto* F = static_cast<GroupOwnerFrame*>(RawFrame);
            if (F->ChildTaskFrame != nullptr && F->ChildTaskDispatch != nullptr)
            {
                __ink_task_destroy(F->ChildTaskFrame, F->ChildTaskDispatch);
            }
            if (F->Handle != nullptr)
            {
                __ink_join_handle_destroy(F->Handle);
            }
            if (F->Group != nullptr)
            {
                __ink_group_destroy(F->Group);
            }
            __ink_heap_free(F, sizeof(GroupOwnerFrame), alignof(GroupOwnerFrame));
        }

        const InkTaskDispatch GroupOwnerDispatch = {
            &groupOwnerPoll,
            &groupOwnerDestroy,
        };

        void callbackStartTrampoline(void* Ctx, void* SourceState, void** OutCancelCtx, void (**OutCancelFn)(void*), void (**OutCancelDrop)(void*))
        {
            const auto* Start = static_cast<const CallbackStartCtx*>(Ctx);
            *OutCancelCtx = nullptr;
            *OutCancelFn = nullptr;
            *OutCancelDrop = nullptr;
            void* Retained = __ink_completion_source_retain(SourceState);
            const int Payload = Start->Payload;
            std::thread Worker([Retained, Payload]()
                               {
                                   void* Slot = nullptr;
                                   if (__ink_completion_source_try_acquire_publish(Retained, &Slot) != 0U)
                                   {
                                       *static_cast<int*>(Slot) = Payload;
                                       __ink_completion_source_finish_publish(Retained);
                                   }
                                   __ink_completion_source_release(Retained);
                               });
            Worker.detach();
        }
    } // namespace

    // A queued wake and a worker's retained reference survive root shutdown without pinning the executor.
    TEST(RuntimeC11Test, RetainedWakeCanBeNotifiedAndReleasedAfterExecutorDestruction)
    {
        const InkTaskDispatch Dispatch = {
            [](void* Frame, const InkPollContext* Ctx, void*) -> std::uint8_t
            {
                auto& Ref = *static_cast<void**>(Frame);
                Ref = __ink_wait_token_retain(Ctx->wake_token);
                __ink_wait_token_notify(Ref);
                return INK_POLL_READY;
            },
            nullptr,
        };
        void* Exec = __ink_executor_create();
        void* Ref = nullptr;
        __ink_executor_run(Exec, &Ref, &Dispatch, nullptr);
        ASSERT_NE(Ref, nullptr);
        void* OtherRef = __ink_wait_token_retain(Ref);
        __ink_executor_destroy(Exec);
        std::thread Worker([Ref]()
                           {
                               __ink_wait_token_notify(Ref);
                               __ink_wait_token_release(Ref);
                           });
        __ink_wait_token_notify(OtherRef);
        __ink_wait_token_release(OtherRef);
        Worker.join();
    }

    // Verify C11 runtime Dragon4 __ink_f32_to_string and __ink_f64_to_string match ink::core::formatFloat across edge values, subnormals, and halfway cases.
    TEST(RuntimeC11Test, FloatFormattingMatchesCoreDragon4)
    {
        const float F32Samples[] = {
            0.0F,
            -0.0F,
            1.0F,
            -1.0F,
            0.1F,
            0.25F,
            0.5F,
            1.5F,
            1e-4F,
            1e-5F,
            1e-38F,
            std::numeric_limits<float>::denorm_min(),
            std::numeric_limits<float>::min(),
            std::numeric_limits<float>::max(),
            1e16F,
            123456.75F,
            std::numeric_limits<float>::infinity(),
            -std::numeric_limits<float>::infinity(),
            std::numeric_limits<float>::quiet_NaN(),
        };
        for (const float Val : F32Samples)
        {
            InkString Out{};
            __ink_f32_to_string(&Out, Val);
            const std::string Actual(inkStringView(Out));
            const std::string Expected = core::formatFloat(Val);
            EXPECT_EQ(Actual, Expected);
            __ink_string_free(&Out);
        }

        const double F64Samples[] = {
            0.0,
            -0.0,
            1.0,
            -1.0,
            0.1,
            0.2,
            0.3,
            0.5,
            1e-4,
            1e-5,
            1e15,
            1e16,
            1e23,
            1.7976931348623157e+308,
            std::numeric_limits<double>::denorm_min(),
            std::numeric_limits<double>::min(),
            std::numeric_limits<double>::max(),
            3.141592653589793,
            std::numeric_limits<double>::infinity(),
            -std::numeric_limits<double>::infinity(),
            std::numeric_limits<double>::quiet_NaN(),
        };
        for (const double Val : F64Samples)
        {
            InkString Out{};
            __ink_f64_to_string(&Out, Val);
            const std::string Actual(inkStringView(Out));
            const std::string Expected = core::formatFloat(Val);
            EXPECT_EQ(Actual, Expected);
            __ink_string_free(&Out);
        }
    }

    // Verify C11 runtime string concatenation, copying, SSO inline storage, and freeing across static, inline, heap, empty, and UTF-8 payloads.
    TEST(RuntimeC11Test, StringConcatCopyAndFree)
    {
        const InkString Left = makeStaticInkString("hello ");
        const InkString Right = makeStaticInkString("世界🚀");
        InkString Combined{};
        __ink_string_concat(&Combined, &Left, &Right);
        EXPECT_EQ(inkStringView(Combined), "hello 世界🚀");
        EXPECT_EQ(Combined.tagged_len & StringStaticTag, 0U);
        EXPECT_FALSE(inkStringIsInline(&Combined)); // 16 bytes > 14-byte SSO inline max -> heap allocated

        InkString Cloned{};
        __ink_string_copy(&Cloned, &Combined);
        EXPECT_EQ(inkStringView(Cloned), "hello 世界🚀");
        EXPECT_NE(Cloned.ptr, Combined.ptr);

        // Short strings (<= INK_STRING_INLINE_MAX) use inline SSO with zero heap allocation.
        const InkString ShortLeft = makeStaticInkString("hi ");
        const InkString ShortRight = makeStaticInkString("ink!");
        InkString ShortCombined{};
        __ink_string_concat(&ShortCombined, &ShortLeft, &ShortRight);
        EXPECT_EQ(inkStringView(ShortCombined), "hi ink!");
        EXPECT_TRUE(inkStringIsInline(&ShortCombined));

        InkString ShortCloned{};
        __ink_string_copy(&ShortCloned, &ShortCombined);
        EXPECT_EQ(inkStringView(ShortCloned), "hi ink!");
        EXPECT_TRUE(inkStringIsInline(&ShortCloned));

        const InkString Empty = makeStaticInkString("");
        InkString EmptyCopy{};
        __ink_string_copy(&EmptyCopy, &Empty);
        EXPECT_TRUE(inkStringView(EmptyCopy).empty());

        __ink_string_free(&Combined);
        __ink_string_free(&Cloned);
        __ink_string_free(&ShortCombined);
        __ink_string_free(&ShortCloned);
        __ink_string_free(&EmptyCopy);
    }

    // Verify C11 runtime non-recursive Mutex mutual exclusion, tryLock rejection when held, and multi-thread contention safety.
    TEST(RuntimeC11Test, MutexTryLockAndMultiThreadContention)
    {
        alignas(INK_MUTEX_STORAGE_ALIGN) std::uint8_t Storage[INK_MUTEX_STORAGE_BYTES]{};
        __ink_mutex_init(Storage);

        EXPECT_TRUE(__ink_mutex_try_lock(Storage));
        // Non-recursive mutex must reject tryLock from the same owning thread.
        EXPECT_FALSE(__ink_mutex_try_lock(Storage));
        __ink_mutex_unlock(Storage);

        int SharedCounter = 0;
        std::vector<std::thread> Threads;
        for (int T = 0; T < 4; ++T)
        {
            Threads.emplace_back([&]()
                                 {
                                     for (int I = 0; I < 2000; ++I)
                                     {
                                         __ink_mutex_lock(Storage);
                                         ++SharedCounter;
                                         __ink_mutex_unlock(Storage);
                                     }
                                 });
        }
        for (auto& Th : Threads)
        {
            Th.join();
        }
        EXPECT_EQ(SharedCounter, 8000);
        __ink_mutex_destroy(Storage);
    }

    // A wake from the second racer must not repoll its idle sibling. A losing result produced during cancellation is dropped once.
    TEST(RuntimeC11Test, RacePollsOnlyReadyBranchesAndDropsLateResult)
    {
        struct Branch
        {
                bool Winner;
                int Polls = 0;
                int Cancellations = 0;
                int Drops = 0;
        };
        const auto Poll = [](void* Raw, const InkPollContext* Context, void* Out) -> std::uint8_t
        {
            auto& B = *static_cast<Branch*>(Raw);
            if (Context->cancel)
            {
                ++B.Cancellations;
            }
            else if (++B.Polls == 1 || !B.Winner)
            {
                if (B.Winner)
                {
                    __ink_wait_token_notify(Context->wake_token);
                }
                return INK_POLL_PENDING;
            }
            *static_cast<Branch**>(Out) = &B;
            return INK_POLL_READY;
        };
        const auto Drop = [](void* Slot)
        {
            ++(*static_cast<Branch**>(Slot))->Drops;
        };
        const InkTaskDispatch Dispatch = {Poll, nullptr};
        Branch Idle{false};
        Branch Winner{true};
        void* Frame = nullptr;
        const InkTaskDispatch* Table = nullptr;
        __ink_combine_create(1U, 2U, &Frame, &Table);
        __ink_combine_add(Frame, &Idle, &Dispatch, sizeof(Branch*), alignof(Branch*), Drop);
        __ink_combine_add(Frame, &Winner, &Dispatch, sizeof(Branch*), alignof(Branch*), Drop);
        struct Result
        {
                std::size_t Index;
                Branch** Slot;
        };
        Result Out{};
        auto* Executor = __ink_executor_create();
        __ink_executor_run(Executor, Frame, Table, &Out);
        __ink_executor_destroy(Executor);
        EXPECT_EQ(Idle.Polls, 1);
        EXPECT_EQ(Idle.Cancellations, 1);
        EXPECT_EQ(Idle.Drops, 1);
        EXPECT_EQ(Winner.Polls, 2);
        EXPECT_EQ(Winner.Drops, 0);
        EXPECT_EQ(Out.Index, 1U);
        ASSERT_NE(Out.Slot, nullptr);
        EXPECT_EQ(*Out.Slot, &Winner);
        __ink_heap_free(Out.Slot, sizeof(Branch*), alignof(Branch*));
    }

    // Verify C11 runtime LocalExecutor runs yieldNow, sleep, TaskGroup, Timeout, CompletionSource, ThreadPool, and synchronous Generator cleanly.
    TEST(RuntimeC11Test, ExecutorTasksTimeoutCallbackThreadPoolAndGenerator)
    {
        void* Exec = __ink_executor_create();
        ASSERT_NE(Exec, nullptr);

        // 1. yieldNow task with explicit frame destruction tracking.
        std::atomic<int> DestroyCount{0};
        auto* YieldFrame = static_cast<YieldThenReturnFrame*>(__ink_heap_alloc(sizeof(YieldThenReturnFrame), alignof(YieldThenReturnFrame)));
        *YieldFrame = YieldThenReturnFrame{0, 42, nullptr, nullptr, &DestroyCount};
        int YieldOut = 0;
        __ink_executor_run(Exec, YieldFrame, &YieldThenReturnDispatch, &YieldOut);
        EXPECT_EQ(YieldOut, 42);
        EXPECT_EQ(DestroyCount.load(), 1);

        // 2. Timeout expiring on a slow sleep task.
        auto* SlowFrame = static_cast<SleepFrame*>(__ink_heap_alloc(sizeof(SleepFrame), alignof(SleepFrame)));
        *SlowFrame = SleepFrame{};
        SlowFrame->Result = 99;
        __ink_sleep_ns_create(200ULL * 1000000ULL, &SlowFrame->ChildFrame, &SlowFrame->ChildDispatch);
        void* TimeoutFrame = nullptr;
        const InkTaskDispatch* TimeoutDispatch = nullptr;
        __ink_timeout_ns_create(SlowFrame, &SleepTaskDispatch, 5ULL * 1000000ULL, sizeof(int), alignof(int), nullptr, &TimeoutFrame, &TimeoutDispatch);
        void* TimeoutResultPtr = nullptr;
        __ink_executor_run(Exec, TimeoutFrame, TimeoutDispatch, &TimeoutResultPtr);
        EXPECT_EQ(TimeoutResultPtr, nullptr);

        // 3. CompletionSource / fromCallback completing from a background thread.
        auto* CbCtx = static_cast<CallbackStartCtx*>(__ink_heap_alloc(sizeof(CallbackStartCtx), alignof(CallbackStartCtx)));
        CbCtx->Payload = 77;
        void* CbFrame = nullptr;
        const InkTaskDispatch* CbDispatch = nullptr;
        __ink_callback_task_create(CbCtx, &callbackStartTrampoline, nullptr, sizeof(int), alignof(int), nullptr, &CbFrame, &CbDispatch);
        int CbResult = 0;
        __ink_executor_run(Exec, CbFrame, CbDispatch, &CbResult);
        EXPECT_EQ(CbResult, 77);
        __ink_heap_free(CbCtx, sizeof(CallbackStartCtx), alignof(CallbackStartCtx));

        // 4. ThreadPool submitting a compute closure and awaiting its result on LocalExecutor.
        void* Pool = __ink_threadpool_create(2U);
        ASSERT_NE(Pool, nullptr);
        auto* PoolIn = static_cast<ThreadPoolSquareInput*>(__ink_heap_alloc(sizeof(ThreadPoolSquareInput), alignof(ThreadPoolSquareInput)));
        PoolIn->Value = 13;
        void* PoolFrame = nullptr;
        const InkTaskDispatch* PoolDispatch = nullptr;
        __ink_threadpool_submit_create(Pool, PoolIn, sizeof(ThreadPoolSquareInput), alignof(ThreadPoolSquareInput), nullptr, sizeof(int), alignof(int), nullptr, &threadPoolSquareTrampoline, &PoolFrame, &PoolDispatch);
        int PoolOut = 0;
        __ink_executor_run(Exec, PoolFrame, PoolDispatch, &PoolOut);
        EXPECT_EQ(PoolOut, 169);
        __ink_heap_free(PoolIn, sizeof(ThreadPoolSquareInput), alignof(ThreadPoolSquareInput));
        __ink_threadpool_destroy(Pool);

        // 5. TaskGroup spawning child tasks and finishing inside an owning async task.
        auto* OwnerFrame = static_cast<GroupOwnerFrame*>(__ink_heap_alloc(sizeof(GroupOwnerFrame), alignof(GroupOwnerFrame)));
        *OwnerFrame = GroupOwnerFrame{0, nullptr, nullptr, nullptr, nullptr, 0, &DestroyCount};
        int JoinedVal = 0;
        __ink_executor_run(Exec, OwnerFrame, &GroupOwnerDispatch, &JoinedVal);
        EXPECT_EQ(JoinedVal, 123);
        EXPECT_EQ(DestroyCount.load(), 2);

        // 6. Synchronous Generator stepping and destruction.
        bool GenDestroyed = false;
        auto* GenFrame = static_cast<SimpleGenFrame*>(__ink_heap_alloc(sizeof(SimpleGenFrame), alignof(SimpleGenFrame)));
        *GenFrame = SimpleGenFrame{1, 4, 0U, &GenDestroyed};
        std::vector<int> Yielded;
        for (;;)
        {
            int Item = 0;
            const auto Status = __ink_generator_sync_next(GenFrame, &SimpleGenDispatch, &Item);
            if (Status == INK_GEN_YIELDED)
            {
                Yielded.push_back(Item);
                continue;
            }
            EXPECT_EQ(Status, INK_GEN_EXHAUSTED);
            break;
        }
        __ink_generator_destroy(GenFrame, &SimpleGenDispatch);
        EXPECT_TRUE(GenDestroyed);
        EXPECT_EQ(Yielded, (std::vector<int>{1, 2, 3}));

        __ink_executor_destroy(Exec);
    }

    // Verify C11 coordinated exit service invokes pre-drain hook, LIFO global destructors, and post-drain hook once.
    TEST(RuntimeC11Test, ExitServiceLifoAndHostHooks)
    {
        std::vector<int> Log;
        ExitEventLog = &Log;
        int First = 1;
        int Second = 2;
        __ink_exit_service_set_host_hooks(&recordPreDrain, &recordPostDrain, nullptr);
        __ink_register_global_dtor(&First, &recordGlobalDtor);
        __ink_register_global_dtor(&Second, &recordGlobalDtor);
        __ink_exit_service_drain();
        // Second drain is a no-op once drained.
        __ink_exit_service_drain();
        __ink_exit_service_set_host_hooks(nullptr, nullptr, nullptr);
        __ink_exit_service_reset();
        ExitEventLog = nullptr;
        EXPECT_EQ(Log, (std::vector<int>{100, 2, 1, 200}));
    }

    // Verify opaque Mutex storage budget satisfies cross-platform pthread/SRWLOCK capacity requirements.
    TEST(RuntimeC11Test, MutexStorageBudgetMeetsMinimumContract)
    {
        static_assert(INK_MUTEX_STORAGE_BYTES >= 160U, "Mutex storage must accommodate macOS/Linux/Windows sync primitives");
        static_assert(INK_MUTEX_STORAGE_ALIGN >= 8U, "Mutex storage must be at least 8-byte aligned");
        static_assert(INK_RWLOCK_STORAGE_BYTES >= 208U, "RwLock storage must accommodate macOS 200-byte pthread_rwlock_t plus magic field");
        static_assert(INK_RWLOCK_STORAGE_ALIGN >= 8U, "RwLock storage must be at least 8-byte aligned");
        static_assert(INK_CONDVAR_STORAGE_BYTES >= 128U, "Condvar storage must accommodate macOS/Linux/Windows sync primitives");
        static_assert(INK_CONDVAR_STORAGE_ALIGN >= 8U, "Condvar storage must be at least 8-byte aligned");
        EXPECT_GE(INK_MUTEX_STORAGE_BYTES, 160U);
        EXPECT_GE(INK_MUTEX_STORAGE_ALIGN, 8U);
        EXPECT_GE(INK_RWLOCK_STORAGE_BYTES, 208U);
        EXPECT_GE(INK_RWLOCK_STORAGE_ALIGN, 8U);
        EXPECT_GE(INK_CONDVAR_STORAGE_BYTES, 128U);
        EXPECT_GE(INK_CONDVAR_STORAGE_ALIGN, 8U);
    }

    // Verify exact Dragon4 fixed-point formatting across large magnitudes, high precision, and special values, plus strict locale-independent float parsing.
    TEST(RuntimeC11Test, FloatFixedFormattingAndStrictParsing)
    {
        auto FormatFixed = [](double Value, std::size_t Precision) -> std::string
        {
            const std::size_t Needed = __ink_f64_to_fixed_buf(Value, Precision, nullptr, 0U);
            std::string Res(Needed, '\0');
            if (Needed > 0U)
            {
                const std::size_t Written = __ink_f64_to_fixed_buf(Value, Precision, reinterpret_cast<std::uint8_t*>(Res.data()), Needed);
                EXPECT_EQ(Written, Needed);
            }
            return Res;
        };

        EXPECT_EQ(FormatFixed(0.0, 2U), "0.00");
        EXPECT_EQ(FormatFixed(-0.0, 2U), "-0.00");
        EXPECT_EQ(FormatFixed(3.141592653589793, 4U), "3.1416");
        EXPECT_EQ(FormatFixed(1e20, 2U), "100000000000000000000.00");
        EXPECT_EQ(FormatFixed(0.5, 25U), "0.5000000000000000000000000");
        // In IEEE-754 binary64, 9.995 is 9.994999999999999218..., while 9.996 rounds up with carry to 10.00.
        EXPECT_EQ(FormatFixed(9.995, 2U), "9.99");
        EXPECT_EQ(FormatFixed(9.996, 2U), "10.00");
        // Exact binary64 halves verify round-half-to-even.
        EXPECT_EQ(FormatFixed(0.125, 2U), "0.12");
        EXPECT_EQ(FormatFixed(0.375, 2U), "0.38");
        EXPECT_EQ(FormatFixed(std::numeric_limits<double>::infinity(), 3U), "inf");
        EXPECT_EQ(FormatFixed(-std::numeric_limits<double>::infinity(), 3U), "-inf");
        EXPECT_EQ(FormatFixed(std::numeric_limits<double>::quiet_NaN(), 3U), "NaN");

        double ParsedF64 = 0.0;
        const std::string LongZero = "0." + std::string(600U, '0') + "125";
        EXPECT_TRUE(__ink_parse_f64(reinterpret_cast<const std::uint8_t*>(LongZero.data()), LongZero.size(), &ParsedF64));
        EXPECT_EQ(ParsedF64, 0.0);

        const std::string Exact314 = "3.141592653589793";
        EXPECT_TRUE(__ink_parse_f64(reinterpret_cast<const std::uint8_t*>(Exact314.data()), Exact314.size(), &ParsedF64));
        EXPECT_DOUBLE_EQ(ParsedF64, 3.141592653589793);

        // Overflowing decimal literal must fail rather than silently returning +Inf.
        const std::string Overflow = "1e500";
        EXPECT_FALSE(__ink_parse_f64(reinterpret_cast<const std::uint8_t*>(Overflow.data()), Overflow.size(), &ParsedF64));

        // Non-decimal C hex-float and trailing garbage must be rejected.
        const std::string HexFloat = "0x1p2";
        EXPECT_FALSE(__ink_parse_f64(reinterpret_cast<const std::uint8_t*>(HexFloat.data()), HexFloat.size(), &ParsedF64));
        const std::string Trailing = "1.5abc";
        EXPECT_FALSE(__ink_parse_f64(reinterpret_cast<const std::uint8_t*>(Trailing.data()), Trailing.size(), &ParsedF64));

        float ParsedF32 = 0.0F;
        const std::string F32Overflow = "1e100";
        EXPECT_FALSE(__ink_parse_f32(reinterpret_cast<const std::uint8_t*>(F32Overflow.data()), F32Overflow.size(), &ParsedF32));
        const std::string F32Good = "-2.5";
        EXPECT_TRUE(__ink_parse_f32(reinterpret_cast<const std::uint8_t*>(F32Good.data()), F32Good.size(), &ParsedF32));
        EXPECT_FLOAT_EQ(ParsedF32, -2.5F);
    }

    // Verify UTF-8 argv decoder rejects truncated 4-byte sequences right before NUL without reading out of bounds.
    TEST(RuntimeC11Test, ArgvUtf8DecoderBoundsAndValidation)
    {
        const std::uint8_t Truncated4[] = {0xF0U, 0x9FU, 0x00U};
        InkString Out{};
        EXPECT_FALSE(__ink_decode_argv_utf8(Truncated4, &Out));

        const std::uint8_t ValidEmoji[] = {0xF0U, 0x9FU, 0x9AU, 0x80U, 0x00U};
        EXPECT_TRUE(__ink_decode_argv_utf8(ValidEmoji, &Out));
        EXPECT_EQ(inkStringView(Out), "\xF0\x9F\x9A\x80");
        __ink_string_free(&Out);
    }

    // Verify cooperative M:N MultiThreadExecutor multiplexes more interdependent tasks than worker threads without starvation and supports TaskGroup.
    TEST(RuntimeC11Test, MultiThreadExecutorCooperativeMultiplexingAndTaskGroup)
    {
        void* Exec = __ink_mt_executor_create(2U);
        ASSERT_NE(Exec, nullptr);

        // Spawn a chain of 10 tasks on only 2 workers where each task awaits the previous MtJoinHandle (plus yields/sleeps).
        struct WaitPrevFrame
        {
                void* PrevWaitFrame = nullptr;
                const InkTaskDispatch* PrevWaitDispatch = nullptr;
                int AddValue = 0;
        };
        const auto WaitPrevPoll = [](void* Raw, const InkPollContext* Ctx, void* Out) -> std::uint8_t
        {
            auto* F = static_cast<WaitPrevFrame*>(Raw);
            int PrevVal = 0;
            const auto St = __ink_task_poll_child(Ctx->owner, F->PrevWaitFrame, F->PrevWaitDispatch, Ctx->cancel, &PrevVal);
            if (St == INK_POLL_PENDING)
            {
                return INK_POLL_PENDING;
            }
            if (St == INK_POLL_READY && Out != nullptr)
            {
                *static_cast<int*>(Out) = PrevVal + F->AddValue;
            }
            return St;
        };
        const auto WaitPrevDestroy = [](void* Raw)
        {
            auto* F = static_cast<WaitPrevFrame*>(Raw);
            if (F->PrevWaitFrame != nullptr && F->PrevWaitDispatch != nullptr)
            {
                __ink_task_destroy(F->PrevWaitFrame, F->PrevWaitDispatch);
            }
            __ink_heap_free(F, sizeof(WaitPrevFrame), alignof(WaitPrevFrame));
        };
        const InkTaskDispatch WaitPrevDispatch = {WaitPrevPoll, WaitPrevDestroy};

        std::atomic<int> DestroyCount{0};
        auto* BaseFrame = static_cast<YieldThenReturnFrame*>(__ink_heap_alloc(sizeof(YieldThenReturnFrame), alignof(YieldThenReturnFrame)));
        *BaseFrame = YieldThenReturnFrame{0, 1, nullptr, nullptr, &DestroyCount};
        void* PrevHandle = __ink_mt_executor_spawn(Exec, BaseFrame, &YieldThenReturnDispatch, sizeof(int), alignof(int), nullptr);

        for (int I = 2; I <= 10; ++I)
        {
            auto* Link = static_cast<WaitPrevFrame*>(__ink_heap_alloc(sizeof(WaitPrevFrame), alignof(WaitPrevFrame)));
            *Link = WaitPrevFrame{nullptr, nullptr, I};
            __ink_mt_handle_wait_create(PrevHandle, &Link->PrevWaitFrame, &Link->PrevWaitDispatch);
            PrevHandle = __ink_mt_executor_spawn(Exec, Link, &WaitPrevDispatch, sizeof(int), alignof(int), nullptr);
        }

        int ChainSum = 0;
        EXPECT_EQ(__ink_mt_handle_join(PrevHandle, &ChainSum), 1U);
        __ink_mt_handle_destroy(PrevHandle);
        EXPECT_EQ(ChainSum, 55);

        // Also run a TaskGroup inside block_on on the MT executor.
        auto* OwnerFrame = static_cast<GroupOwnerFrame*>(__ink_heap_alloc(sizeof(GroupOwnerFrame), alignof(GroupOwnerFrame)));
        *OwnerFrame = GroupOwnerFrame{0, nullptr, nullptr, nullptr, nullptr, 0, &DestroyCount};
        int GroupResult = 0;
        __ink_mt_executor_block_on(Exec, OwnerFrame, &GroupOwnerDispatch, &GroupResult);
        EXPECT_EQ(GroupResult, 123);
        EXPECT_EQ(DestroyCount.load(), 2);

        __ink_mt_executor_shutdown(Exec);
        __ink_mt_executor_destroy(Exec);
    }

    // Verify OS I/O Reactor delivers non-blocking loopback TCP connect, write, and read readiness events without polling loops.
    TEST(RuntimeC11Test, IoReactorNonBlockingLoopbackTcpReadiness)
    {
        const std::uint8_t Loopback[16] = {127U, 0U, 0U, 1U};
        std::uint16_t BoundPort = 0U;
        int32_t Err = 0;
        const int64_t Listener = __ink_net_tcp_listen(Loopback, 0U, 0U, 8, &BoundPort, &Err);
        ASSERT_GE(Listener, 0) << "listen err=" << Err;
        ASSERT_NE(BoundPort, 0U);
        ASSERT_EQ(__ink_net_sock_set_nonblocking(Listener, 1U, &Err), 0);

        std::uint8_t Immediate = 0U;
        const int64_t Client = __ink_net_tcp_connect_start(Loopback, 0U, BoundPort, &Immediate, &Err);
        ASSERT_GE(Client, 0) << "connect_start err=" << Err;

        void* Exec = __ink_executor_create();
        // Wait for Listener READ readiness via the OS reactor.
        void* WaitAcceptFrame = nullptr;
        const InkTaskDispatch* WaitAcceptDispatch = nullptr;
        __ink_net_wait_ready_create(Listener, 1U, &WaitAcceptFrame, &WaitAcceptDispatch);
        InkNetWaitResult AcceptReady{};
        __ink_executor_run(Exec, WaitAcceptFrame, WaitAcceptDispatch, &AcceptReady);
        EXPECT_EQ(AcceptReady.os_err, 0);
        EXPECT_NE(AcceptReady.revents & 1U, 0U);

        const int64_t Server = __ink_net_tcp_accept(Listener, nullptr, nullptr, nullptr, &Err);
        ASSERT_GE(Server, 0) << "accept err=" << Err;
        ASSERT_EQ(__ink_net_sock_set_nonblocking(Server, 1U, &Err), 0);

        if (Immediate == 0U)
        {
            void* WaitConnFrame = nullptr;
            const InkTaskDispatch* WaitConnDispatch = nullptr;
            __ink_net_wait_ready_create(Client, 2U, &WaitConnFrame, &WaitConnDispatch);
            InkNetWaitResult ConnReady{};
            __ink_executor_run(Exec, WaitConnFrame, WaitConnDispatch, &ConnReady);
            EXPECT_EQ(ConnReady.os_err, 0);
            EXPECT_EQ(__ink_net_tcp_connect_finish(Client, &Err), 0);
        }

        // Send from a background thread after a short delay while LocalExecutor sleeps inside the OS reactor.
        std::thread Sender([Server]()
                           {
                               __ink_time_sleep_ns(15ULL * 1000000ULL);
                               const char Msg[] = "ping";
                               int32_t WriteErr = 0;
                               (void)__ink_net_sock_write(Server, reinterpret_cast<const std::uint8_t*>(Msg), 4U, &WriteErr);
                           });

        void* WaitReadFrame = nullptr;
        const InkTaskDispatch* WaitReadDispatch = nullptr;
        __ink_net_wait_ready_create(Client, 1U, &WaitReadFrame, &WaitReadDispatch);
        InkNetWaitResult ReadReady{};
        __ink_executor_run(Exec, WaitReadFrame, WaitReadDispatch, &ReadReady);
        Sender.join();
        EXPECT_EQ(ReadReady.os_err, 0);
        EXPECT_NE(ReadReady.revents & 1U, 0U);

        std::uint8_t RecvBuf[8]{};
        const ptrdiff_t ReadN = __ink_net_sock_read(Client, RecvBuf, 4U, &Err);
        EXPECT_EQ(ReadN, 4);
        EXPECT_EQ(std::string_view(reinterpret_cast<const char*>(RecvBuf), 4U), "ping");

        __ink_net_sock_close(Client);
        __ink_net_sock_close(Server);
        __ink_net_sock_close(Listener);
        __ink_executor_destroy(Exec);
    }

    // Verify PAL TLS keys are encoded as non-zero handles (slot 0 never collides with invalid sentinel 0) and Condvar wait timeouts report false accurately.
    TEST(RuntimeC11Test, PalTlsNonZeroKeyAndCondvarTimeout)
    {
        const std::uint64_t Key = __ink_tls_create();
        ASSERT_NE(Key, 0ULL);
        int Marker = 99;
        __ink_tls_set(Key, &Marker);
        EXPECT_EQ(__ink_tls_get(Key), &Marker);
        __ink_tls_destroy(Key);

        alignas(INK_MUTEX_STORAGE_ALIGN) std::uint8_t MutexBuf[INK_MUTEX_STORAGE_BYTES]{};
        __ink_mutex_init(MutexBuf);
        void* Cv = __ink_condvar_create();
        ASSERT_NE(Cv, nullptr);

        __ink_mutex_lock(MutexBuf);
        const bool Signaled = __ink_condvar_wait_ms(Cv, MutexBuf, 10ULL);
        __ink_mutex_unlock(MutexBuf);
        EXPECT_FALSE(Signaled);

        __ink_condvar_destroy(Cv);
        __ink_mutex_destroy(MutexBuf);
    }

    namespace
    {
        struct SlowCancelFrame
        {
                std::atomic<int>* PollCount = nullptr;
                void* TimerHandle = nullptr;
                void* ChildFrame = nullptr;
                const InkTaskDispatch* ChildDispatch = nullptr;
        };

        uint8_t slowCancelPoll(void* FrameRaw, const InkPollContext* Ctx, void* Out)
        {
            (void)Out;
            auto* F = static_cast<SlowCancelFrame*>(FrameRaw);
            F->PollCount->fetch_add(1, std::memory_order_relaxed);
            if (F->ChildFrame == nullptr)
            {
                __ink_sleep_ns_create(20ULL * 1000000ULL, &F->ChildFrame, &F->ChildDispatch);
            }
            if (Ctx->cancel)
            {
                // Intentionally ignore cancel on the child once and await a short timer to prove MT executor does NOT busy-spin.
                const uint8_t S = __ink_task_poll_child(Ctx->owner, F->ChildFrame, F->ChildDispatch, 0U, nullptr);
                if (S == INK_POLL_PENDING)
                {
                    return INK_POLL_PENDING;
                }
                return INK_POLL_CANCELLED;
            }
            return __ink_task_poll_child(Ctx->owner, F->ChildFrame, F->ChildDispatch, 0U, nullptr);
        }

        void slowCancelDestroy(void* FrameRaw)
        {
            auto* F = static_cast<SlowCancelFrame*>(FrameRaw);
            if (F->ChildFrame != nullptr)
            {
                __ink_task_destroy(F->ChildFrame, F->ChildDispatch);
            }
            __ink_heap_free(F, sizeof(SlowCancelFrame), alignof(SlowCancelFrame));
        }

        const InkTaskDispatch SlowCancelDispatch = {slowCancelPoll, slowCancelDestroy};

        std::atomic<int> TlsDtorCalls{0};

        void recordTlsDtor(void* Val)
        {
            if (Val != nullptr)
            {
                TlsDtorCalls.fetch_add(1, std::memory_order_relaxed);
            }
        }
    } // namespace

    // Verify MultiThreadExecutor does not busy-spin during multi-turn cancellation and supports concurrent shutdown safely.
    TEST(RuntimeC11Test, MultiThreadExecutorMultiTurnCancelAndConcurrentShutdown)
    {
        void* Exec = __ink_mt_executor_create(2U);
        ASSERT_NE(Exec, nullptr);

        std::atomic<int> Polls{0};
        auto* Frame = static_cast<SlowCancelFrame*>(__ink_heap_alloc(sizeof(SlowCancelFrame), alignof(SlowCancelFrame)));
        *Frame = SlowCancelFrame{&Polls, nullptr, nullptr, nullptr};
        void* Handle = __ink_mt_executor_spawn(Exec, Frame, &SlowCancelDispatch, sizeof(int), alignof(int), nullptr);
        ASSERT_NE(Handle, nullptr);

        __ink_time_sleep_ns(5ULL * 1000000ULL);
        __ink_mt_handle_request_cancel(Handle);

        int OutVal = 0;
        EXPECT_EQ(__ink_mt_handle_join(Handle, &OutVal), 0U);
        // Without the busy-spin fix, Polls climbs into tens of thousands during the 20ms cancel confirmation window.
        EXPECT_LT(Polls.load(), 100);
        __ink_mt_handle_destroy(Handle);

        // Concurrent shutdown calls must not double-join worker threads.
        std::thread T1([Exec]()
                       {
                           __ink_mt_executor_shutdown(Exec);
                       });
        std::thread T2([Exec]()
                       {
                           __ink_mt_executor_shutdown(Exec);
                       });
        T1.join();
        T2.join();
        __ink_mt_executor_destroy(Exec);
    }

    // Verify cancelling an active OS I/O Reactor wait synchronously unregisters and allows immediate socket close.
    TEST(RuntimeC11Test, IoReactorSynchronousCancelAllowsImmediateClose)
    {
        const std::uint8_t Loopback[16] = {127U, 0U, 0U, 1U};
        std::uint16_t BoundPort = 0U;
        int32_t Err = 0;
        const int64_t Listener = __ink_net_tcp_listen(Loopback, 0U, 0U, 4, &BoundPort, &Err);
        ASSERT_GE(Listener, 0);
        ASSERT_EQ(__ink_net_sock_set_nonblocking(Listener, 1U, &Err), 0);

        void* Exec = __ink_executor_create();
        void* WaitFrame = nullptr;
        const InkTaskDispatch* WaitDispatch = nullptr;
        __ink_net_wait_ready_create(Listener, 1U, &WaitFrame, &WaitDispatch);

        void* TimeoutFrame = nullptr;
        const InkTaskDispatch* TimeoutDispatch = nullptr;
        __ink_timeout_ns_create(WaitFrame, WaitDispatch, 15ULL * 1000000ULL, sizeof(InkNetWaitResult), alignof(InkNetWaitResult), nullptr, &TimeoutFrame, &TimeoutDispatch);
        void* ResultPtr = nullptr;
        __ink_executor_run(Exec, TimeoutFrame, TimeoutDispatch, &ResultPtr);
        EXPECT_EQ(ResultPtr, nullptr);

        // Immediately closing the socket after reactor cancel must succeed cleanly without racing WSAPoll/epoll/kqueue.
        __ink_net_sock_close(Listener);
        __ink_executor_destroy(Exec);
    }

    // Verify PAL TLS thread-exit destructors, RwLock contention/try-lock, env validation, CPU count, UDP loopback, and DNS localhost resolution.
    TEST(RuntimeC11Test, PalTlsDestructorRwLockEnvUdpAndDns)
    {
        // 1. TLS with thread-exit destructor fires when a worker thread exits.
        TlsDtorCalls.store(0, std::memory_order_relaxed);
        const std::uint64_t TlsKey = __ink_tls_create_with_dtor(&recordTlsDtor);
        ASSERT_NE(TlsKey, 0ULL);
        int Marker = 123;
        std::thread Worker([TlsKey, &Marker]()
                           {
                               __ink_tls_set(TlsKey, &Marker);
                               EXPECT_EQ(__ink_tls_get(TlsKey), &Marker);
                           });
        Worker.join();
        EXPECT_EQ(TlsDtorCalls.load(), 1);
        __ink_tls_destroy(TlsKey);

        // 2. RwLock shared/exclusive try-lock semantics.
        void* Rw = __ink_rwlock_create();
        ASSERT_NE(Rw, nullptr);
        __ink_rwlock_read_lock(Rw);
        EXPECT_TRUE(__ink_rwlock_try_read_lock(Rw));
        EXPECT_FALSE(__ink_rwlock_try_write_lock(Rw));
        __ink_rwlock_read_unlock(Rw);
        __ink_rwlock_read_unlock(Rw);
        EXPECT_TRUE(__ink_rwlock_try_write_lock(Rw));
        EXPECT_FALSE(__ink_rwlock_try_read_lock(Rw));
        __ink_rwlock_write_unlock(Rw);
        __ink_rwlock_destroy(Rw);

        // 3. Env validation rejects '=' in names and distinguishes empty from missing.
        int32_t Err = 0;
        const char BadKey[] = "INK_BAD=KEY";
        const char Val[] = "v";
        EXPECT_NE(__ink_env_set(reinterpret_cast<const std::uint8_t*>(BadKey), sizeof(BadKey) - 1U, reinterpret_cast<const std::uint8_t*>(Val), 1U, &Err), 0);
        EXPECT_NE(Err, 0);
        EXPECT_GE(__ink_os_cpu_count(), 1U);

        // 4. UDP loopback datagram send/recv and DNS lookup of localhost.
        const std::uint8_t Loopback[16] = {127U, 0U, 0U, 1U};
        std::uint16_t PortA = 0U;
        std::uint16_t PortB = 0U;
        const int64_t SockA = __ink_net_udp_bind(Loopback, 0U, 0U, &PortA, &Err);
        const int64_t SockB = __ink_net_udp_bind(Loopback, 0U, 0U, &PortB, &Err);
        ASSERT_GE(SockA, 0);
        ASSERT_GE(SockB, 0);
        const char Payload[] = "udp!";
        EXPECT_EQ(__ink_net_udp_send_to(SockA, reinterpret_cast<const std::uint8_t*>(Payload), 4U, Loopback, 0U, PortB, &Err), 4);
        std::uint8_t Recv[8]{};
        std::uint8_t PeerIp[16]{};
        std::uint8_t PeerV6 = 0U;
        std::uint16_t PeerPort = 0U;
        EXPECT_EQ(__ink_net_udp_recv_from(SockB, Recv, sizeof(Recv), PeerIp, &PeerV6, &PeerPort, &Err), 4);
        EXPECT_EQ(std::string_view(reinterpret_cast<const char*>(Recv), 4U), "udp!");
        EXPECT_EQ(PeerPort, PortA);
        __ink_net_sock_close(SockA);
        __ink_net_sock_close(SockB);

        std::uint8_t Ips[8 * 16]{};
        std::uint8_t IsV6s[8]{};
        std::uint16_t Ports[8]{};
        std::size_t AddrCount = 0U;
        const char Host[] = "localhost";
        ASSERT_EQ(__ink_net_resolve_host(reinterpret_cast<const std::uint8_t*>(Host), sizeof(Host) - 1U, 8080U, Ips, IsV6s, Ports, 8U, &AddrCount, &Err), 0);
        EXPECT_GE(AddrCount, 1U);
        EXPECT_EQ(Ports[0], 8080U);
    }

    // Verify exit service reset re-opens registration for multi-session host/JIT reload scenarios.
    TEST(RuntimeC11Test, ExitServiceResetAllowsSecondSession)
    {
        std::vector<int> Log;
        ExitEventLog = &Log;
        int Val = 7;
        __ink_register_global_dtor(&Val, &recordGlobalDtor);
        __ink_exit_service_drain();
        EXPECT_EQ(Log, (std::vector<int>{7}));

        __ink_exit_service_reset();
        int Val2 = 9;
        __ink_register_global_dtor(&Val2, &recordGlobalDtor);
        __ink_exit_service_drain();
        __ink_exit_service_reset();
        ExitEventLog = nullptr;
        EXPECT_EQ(Log, (std::vector<int>{7, 9}));
    }

    // Verify Ryu and Eisel-Lemire float formatting/parsing round-trip exact edge cases, subnormals, and negative NaN/inf inputs.
    TEST(RuntimeC11Test, RyuAndEiselLemireRoundTripAndSpecialInputs)
    {
        const double EdgeF64[] = {
            0.0,
            -0.0,
            1e-323,
            5e-324,
            2.2250738585072009e-308,
            2.2250738585072014e-308,
            1e-100,
            1e-17,
            0.1,
            0.2,
            0.3,
            0.5,
            1.0,
            1.0000000000000002,
            1.7976931348623157e+308,
            -1.7976931348623157e+308,
            9007199254740992.0,
            9007199254740991.0,
            -9223372036854775808.0,
            1e22,
            1e23,
            3.141592653589793,
            2.718281828459045,
        };
        for (const double Val : EdgeF64)
        {
            InkString Out{};
            __ink_f64_to_string(&Out, Val);
            const std::string_view Sv = inkStringView(Out);
            double Parsed = 0.0;
            ASSERT_TRUE(__ink_parse_f64(reinterpret_cast<const std::uint8_t*>(Sv.data()), Sv.size(), &Parsed)) << Sv;
            std::uint64_t ExpectedBits = 0U;
            std::uint64_t ActualBits = 0U;
            std::memcpy(&ExpectedBits, &Val, sizeof(Val));
            std::memcpy(&ActualBits, &Parsed, sizeof(Parsed));
            EXPECT_EQ(ActualBits, ExpectedBits) << Sv;
            __ink_string_free(&Out);
        }

        const float EdgeF32[] = {
            0.0F,
            -0.0F,
            1.40129846e-45F,
            1.17549421e-38F,
            1.17549435e-38F,
            0.1F,
            0.3F,
            1.0F,
            16777216.0F,
            3.40282347e+38F,
            -3.40282347e+38F,
        };
        for (const float Val : EdgeF32)
        {
            InkString Out{};
            __ink_f32_to_string(&Out, Val);
            const std::string_view Sv = inkStringView(Out);
            float Parsed = 0.0F;
            ASSERT_TRUE(__ink_parse_f32(reinterpret_cast<const std::uint8_t*>(Sv.data()), Sv.size(), &Parsed)) << Sv;
            std::uint32_t ExpectedBits = 0U;
            std::uint32_t ActualBits = 0U;
            std::memcpy(&ExpectedBits, &Val, sizeof(Val));
            std::memcpy(&ActualBits, &Parsed, sizeof(Parsed));
            EXPECT_EQ(ActualBits, ExpectedBits) << Sv;
            __ink_string_free(&Out);
        }

        double Special = 0.0;
        const std::string NegNan = "-nan";
        EXPECT_TRUE(__ink_parse_f64(reinterpret_cast<const std::uint8_t*>(NegNan.data()), NegNan.size(), &Special));
        EXPECT_TRUE(std::isnan(Special));

        const std::string PosInf = "+inf";
        EXPECT_TRUE(__ink_parse_f64(reinterpret_cast<const std::uint8_t*>(PosInf.data()), PosInf.size(), &Special));
        EXPECT_TRUE(std::isinf(Special) && Special > 0.0);

        const std::string NegInf = "-infinity";
        EXPECT_TRUE(__ink_parse_f64(reinterpret_cast<const std::uint8_t*>(NegInf.data()), NegInf.size(), &Special));
        EXPECT_TRUE(std::isinf(Special) && Special < 0.0);
    }

    // Verify inline InkRwLock and InkCondvar storage APIs support shared/exclusive locking and nanosecond timed wait without heap allocation.
    TEST(RuntimeC11Test, InlineRwLockAndCondvarNanosecondWait)
    {
        alignas(INK_RWLOCK_STORAGE_ALIGN) std::uint8_t RwStorage[INK_RWLOCK_STORAGE_BYTES]{};
        __ink_rwlock_init(RwStorage);
        __ink_rwlock_read_lock(RwStorage);
        EXPECT_TRUE(__ink_rwlock_try_read_lock(RwStorage));
        EXPECT_FALSE(__ink_rwlock_try_write_lock(RwStorage));
        __ink_rwlock_read_unlock(RwStorage);
        __ink_rwlock_read_unlock(RwStorage);
        EXPECT_TRUE(__ink_rwlock_try_write_lock(RwStorage));
        EXPECT_FALSE(__ink_rwlock_try_read_lock(RwStorage));
        __ink_rwlock_write_unlock(RwStorage);
        __ink_rwlock_destroy_inline(RwStorage);

        alignas(INK_MUTEX_STORAGE_ALIGN) std::uint8_t MtxStorage[INK_MUTEX_STORAGE_BYTES]{};
        alignas(INK_CONDVAR_STORAGE_ALIGN) std::uint8_t CvStorage[INK_CONDVAR_STORAGE_BYTES]{};
        __ink_mutex_init(MtxStorage);
        __ink_condvar_init(CvStorage);

        __ink_mutex_lock(MtxStorage);
        EXPECT_FALSE(__ink_condvar_wait_ns(CvStorage, MtxStorage, 5ULL * 1000000ULL));
        __ink_mutex_unlock(MtxStorage);

        bool Ready = false;
        std::thread Notifier([&]()
                             {
                                 __ink_time_sleep_ns(5ULL * 1000000ULL);
                                 __ink_mutex_lock(MtxStorage);
                                 Ready = true;
                                 __ink_mutex_unlock(MtxStorage);
                                 __ink_condvar_notify_one(CvStorage);
                             });
        __ink_mutex_lock(MtxStorage);
        while (!Ready)
        {
            (void)__ink_condvar_wait_ns(CvStorage, MtxStorage, 500ULL * 1000000ULL);
        }
        EXPECT_TRUE(Ready);
        __ink_mutex_unlock(MtxStorage);
        Notifier.join();

        __ink_condvar_destroy_inline(CvStorage);
        __ink_mutex_destroy(MtxStorage);
    }

    namespace
    {
        struct BlockingCallbackCancelState
        {
                std::atomic<int>* CancelCalls = nullptr;
                void* SourceState = nullptr;
        };

        void blockingCallbackCancel(void* Raw)
        {
            auto* St = static_cast<BlockingCallbackCancelState*>(Raw);
            St->CancelCalls->fetch_add(1, std::memory_order_relaxed);
            __ink_completion_source_confirm_stopped(St->SourceState);
        }

        void blockingCallbackCancelDrop(void* Raw)
        {
            auto* St = static_cast<BlockingCallbackCancelState*>(Raw);
            __ink_completion_source_release(St->SourceState);
            __ink_heap_free(St, sizeof(BlockingCallbackCancelState), alignof(BlockingCallbackCancelState));
        }

        void blockingCallbackStart(void* Ctx, void* SourceState, void** OutCancelCtx, void (**OutCancelFn)(void*), void (**OutCancelDrop)(void*))
        {
            auto* CancelCalls = static_cast<std::atomic<int>*>(Ctx);
            auto* St = static_cast<BlockingCallbackCancelState*>(__ink_heap_alloc(sizeof(BlockingCallbackCancelState), alignof(BlockingCallbackCancelState)));
            St->CancelCalls = CancelCalls;
            St->SourceState = SourceState;
            *OutCancelCtx = St;
            *OutCancelFn = &blockingCallbackCancel;
            *OutCancelDrop = &blockingCallbackCancelDrop;
        }
    } // namespace

    // Verify work-stealing MultiThreadExecutor shutdown cancels active callback tasks cleanly without deadlocking or use-after-free.
    TEST(RuntimeC11Test, MultiThreadExecutorShutdownCancelsPendingCallbackTask)
    {
        void* Exec = __ink_mt_executor_create(2U);
        ASSERT_NE(Exec, nullptr);

        std::atomic<int> CancelCalls{0};
        void* CbFrame = nullptr;
        const InkTaskDispatch* CbDispatch = nullptr;
        __ink_callback_task_create(&CancelCalls, &blockingCallbackStart, nullptr, sizeof(int), alignof(int), nullptr, &CbFrame, &CbDispatch);
        void* Handle = __ink_mt_executor_spawn(Exec, CbFrame, CbDispatch, sizeof(int), alignof(int), nullptr);
        ASSERT_NE(Handle, nullptr);

        __ink_time_sleep_ns(10ULL * 1000000ULL);
        __ink_mt_executor_shutdown(Exec);

        int OutVal = 0;
        EXPECT_EQ(__ink_mt_handle_join(Handle, &OutVal), 0U);
        EXPECT_EQ(CancelCalls.load(), 1);
        __ink_mt_handle_destroy(Handle);
        __ink_mt_executor_destroy(Exec);
    }

    namespace
    {
        std::atomic<int> DestroyedKeyDtorCalls{0};

        void recordDestroyedKeyDtor(void* Val)
        {
            if (Val != nullptr)
            {
                DestroyedKeyDtorCalls.fetch_add(1, std::memory_order_relaxed);
            }
        }
    } // namespace

    // Verify destroying a TLS key while a worker thread holds a value suppresses stale destructor invocation at thread exit.
    TEST(RuntimeC11Test, PalTlsDestroyWhileThreadHoldsValueSkipsDestroyedDtor)
    {
        DestroyedKeyDtorCalls.store(0, std::memory_order_relaxed);
        const std::uint64_t Key = __ink_tls_create_with_dtor(&recordDestroyedKeyDtor);
        ASSERT_NE(Key, 0ULL);

        std::atomic<bool> SetDone{false};
        std::atomic<bool> KeyDestroyed{false};
        int Marker = 55;
        std::thread Worker([&]()
                           {
                               __ink_tls_set(Key, &Marker);
                               SetDone.store(true, std::memory_order_release);
                               while (!KeyDestroyed.load(std::memory_order_acquire))
                               {
                                   __ink_time_sleep_ns(1000000ULL);
                               }
                           });
        while (!SetDone.load(std::memory_order_acquire))
        {
            __ink_time_sleep_ns(1000000ULL);
        }
        __ink_tls_destroy(Key);
        KeyDestroyed.store(true, std::memory_order_release);
        Worker.join();
        EXPECT_EQ(DestroyedKeyDtorCalls.load(), 0);
    }

    namespace
    {
        struct BusyYieldFrame
        {
                std::atomic<bool>* Stop = nullptr;
                void* ChildFrame = nullptr;
                const InkTaskDispatch* ChildDispatch = nullptr;
        };

        std::uint8_t busyYieldPoll(void* FrameRaw, const InkPollContext* Ctx, void* Out)
        {
            (void)Out;
            auto* F = static_cast<BusyYieldFrame*>(FrameRaw);
            if (Ctx->cancel != 0U || F->Stop->load(std::memory_order_acquire))
            {
                if (F->ChildFrame != nullptr && F->ChildDispatch != nullptr)
                {
                    __ink_task_destroy(F->ChildFrame, F->ChildDispatch);
                    F->ChildFrame = nullptr;
                    F->ChildDispatch = nullptr;
                }
                return Ctx->cancel != 0U ? INK_POLL_CANCELLED : INK_POLL_READY;
            }
            if (F->ChildFrame == nullptr)
            {
                __ink_yield_now_create(&F->ChildFrame, &F->ChildDispatch);
            }
            const auto St = __ink_task_poll_child(Ctx->owner, F->ChildFrame, F->ChildDispatch, Ctx->cancel, nullptr);
            if (St == INK_POLL_PENDING)
            {
                return INK_POLL_PENDING;
            }
            __ink_task_destroy(F->ChildFrame, F->ChildDispatch);
            F->ChildFrame = nullptr;
            F->ChildDispatch = nullptr;
            if (St == INK_POLL_CANCELLED)
            {
                return INK_POLL_CANCELLED;
            }
            if (F->Stop->load(std::memory_order_acquire))
            {
                return INK_POLL_READY;
            }
            __ink_yield_now_create(&F->ChildFrame, &F->ChildDispatch);
            return __ink_task_poll_child(Ctx->owner, F->ChildFrame, F->ChildDispatch, Ctx->cancel, nullptr);
        }

        void busyYieldDestroy(void* FrameRaw)
        {
            auto* F = static_cast<BusyYieldFrame*>(FrameRaw);
            if (F->ChildFrame != nullptr && F->ChildDispatch != nullptr)
            {
                __ink_task_destroy(F->ChildFrame, F->ChildDispatch);
            }
            __ink_heap_free(F, sizeof(BusyYieldFrame), alignof(BusyYieldFrame));
        }

        const InkTaskDispatch BusyYieldDispatch = {&busyYieldPoll, &busyYieldDestroy};

        struct GroupCancelStressFrame
        {
                int Phase = 0;
                void* Group = nullptr;
                void* FinishFrame = nullptr;
                const InkTaskDispatch* FinishDispatch = nullptr;
                std::atomic<int>* Destroyed = nullptr;
        };

        std::uint8_t groupCancelStressPoll(void* FrameRaw, const InkPollContext* Ctx, void* Out)
        {
            (void)Out;
            auto* F = static_cast<GroupCancelStressFrame*>(FrameRaw);
            if (F->Phase == 0)
            {
                F->Group = __ink_group_create();
                for (int I = 0; I < 6; ++I)
                {
                    auto* Child = static_cast<SleepFrame*>(__ink_heap_alloc(sizeof(SleepFrame), alignof(SleepFrame)));
                    *Child = SleepFrame{nullptr, nullptr, I};
                    __ink_sleep_ns_create(200ULL * 1000000ULL, &Child->ChildFrame, &Child->ChildDispatch);
                    void* Handle = __ink_group_spawn(F->Group, Child, &SleepTaskDispatch, sizeof(int), alignof(int), nullptr);
                    __ink_join_handle_destroy(Handle);
                }
                __ink_group_request_cancel(F->Group);
                __ink_group_finish_create(F->Group, &F->FinishFrame, &F->FinishDispatch);
                F->Phase = 1;
            }
            const auto St = __ink_task_poll_child(Ctx->owner, F->FinishFrame, F->FinishDispatch, Ctx->cancel, nullptr);
            if (St == INK_POLL_PENDING)
            {
                return INK_POLL_PENDING;
            }
            __ink_task_destroy(F->FinishFrame, F->FinishDispatch);
            F->FinishFrame = nullptr;
            F->FinishDispatch = nullptr;
            __ink_group_destroy(F->Group);
            F->Group = nullptr;
            return St == INK_POLL_CANCELLED ? INK_POLL_CANCELLED : INK_POLL_READY;
        }

        void groupCancelStressDestroy(void* FrameRaw)
        {
            auto* F = static_cast<GroupCancelStressFrame*>(FrameRaw);
            if (F->FinishFrame != nullptr && F->FinishDispatch != nullptr)
            {
                __ink_task_destroy(F->FinishFrame, F->FinishDispatch);
            }
            if (F->Group != nullptr)
            {
                __ink_group_destroy(F->Group);
            }
            if (F->Destroyed != nullptr)
            {
                F->Destroyed->fetch_add(1, std::memory_order_relaxed);
            }
            __ink_heap_free(F, sizeof(GroupCancelStressFrame), alignof(GroupCancelStressFrame));
        }

        const InkTaskDispatch GroupCancelStressDispatch = {&groupCancelStressPoll, &groupCancelStressDestroy};
    } // namespace

    // Verify MultiThreadExecutor fires timers promptly even when all workers are saturated with continuously yielding tasks.
    TEST(RuntimeC11Test, MultiThreadExecutorTimerProgressUnderBusyYieldingTasks)
    {
        void* Exec = __ink_mt_executor_create(2U);
        ASSERT_NE(Exec, nullptr);

        std::atomic<bool> Stop{false};
        std::vector<void*> BusyHandles;
        for (int I = 0; I < 4; ++I)
        {
            auto* Frame = static_cast<BusyYieldFrame*>(__ink_heap_alloc(sizeof(BusyYieldFrame), alignof(BusyYieldFrame)));
            *Frame = BusyYieldFrame{&Stop, nullptr, nullptr};
            BusyHandles.push_back(__ink_mt_executor_spawn(Exec, Frame, &BusyYieldDispatch, 0U, 1U, nullptr));
        }

        const auto Start = std::chrono::steady_clock::now();
        void* SleepTaskFrame = nullptr;
        const InkTaskDispatch* SleepTaskDisp = nullptr;
        __ink_sleep_ns_create(25ULL * 1000000ULL, &SleepTaskFrame, &SleepTaskDisp);
        __ink_mt_executor_block_on(Exec, SleepTaskFrame, SleepTaskDisp, nullptr);
        const auto ElapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - Start).count();
        EXPECT_LT(ElapsedMs, 2000);

        Stop.store(true, std::memory_order_release);
        for (void* H : BusyHandles)
        {
            EXPECT_EQ(__ink_mt_handle_join(H, nullptr), 1U);
            __ink_mt_handle_destroy(H);
        }
        __ink_mt_executor_shutdown(Exec);
        __ink_mt_executor_destroy(Exec);
    }

    // Verify TaskGroup concurrent cancellation stress across MultiThreadExecutor finishes cleanly without UAF or leaks.
    TEST(RuntimeC11Test, TaskGroupConcurrentCancelStress)
    {
        void* Exec = __ink_mt_executor_create(2U);
        ASSERT_NE(Exec, nullptr);

        std::atomic<int> Destroyed{0};
        constexpr int Iterations = 32;
        std::vector<void*> Handles;
        Handles.reserve(Iterations);
        for (int I = 0; I < Iterations; ++I)
        {
            auto* Frame = static_cast<GroupCancelStressFrame*>(__ink_heap_alloc(sizeof(GroupCancelStressFrame), alignof(GroupCancelStressFrame)));
            *Frame = GroupCancelStressFrame{0, nullptr, nullptr, nullptr, &Destroyed};
            Handles.push_back(__ink_mt_executor_spawn(Exec, Frame, &GroupCancelStressDispatch, 0U, 1U, nullptr));
        }
        for (void* H : Handles)
        {
            EXPECT_EQ(__ink_mt_handle_join(H, nullptr), 1U);
            __ink_mt_handle_destroy(H);
        }
        EXPECT_EQ(Destroyed.load(), Iterations);
        __ink_mt_executor_shutdown(Exec);
        __ink_mt_executor_destroy(Exec);
    }

    // Verify InkMutex and InkCondvar handoff-destruction safety when the waiting thread destroys primitives immediately after wakeup.
    TEST(RuntimeC11Test, MutexAndCondvarHandoffDestructionStress)
    {
        struct HandoffBox
        {
                alignas(INK_MUTEX_STORAGE_ALIGN) std::uint8_t Mtx[INK_MUTEX_STORAGE_BYTES]{};
                alignas(INK_CONDVAR_STORAGE_ALIGN) std::uint8_t Cv[INK_CONDVAR_STORAGE_BYTES]{};
                bool Ready = false;
        };

        for (int Iter = 0; Iter < 64; ++Iter)
        {
            auto* Box = new HandoffBox();
            __ink_mutex_init(Box->Mtx);
            __ink_condvar_init(Box->Cv);

            std::thread Signaler([Box]()
                                 {
                                     __ink_mutex_lock(Box->Mtx);
                                     Box->Ready = true;
                                     __ink_condvar_notify_all(Box->Cv);
                                     __ink_mutex_unlock(Box->Mtx);
                                 });

            __ink_mutex_lock(Box->Mtx);
            while (!Box->Ready)
            {
                __ink_condvar_wait(Box->Cv, Box->Mtx);
            }
            __ink_mutex_unlock(Box->Mtx);
            __ink_condvar_destroy_inline(Box->Cv);
            __ink_mutex_destroy(Box->Mtx);
            delete Box;

            Signaler.join();
        }
    }

    // Verify large precision inputs to __ink_f64_to_fixed_buf exceeding the old 1088-byte stack buffer format accurately without stack overflow.
    TEST(RuntimeC11Test, FloatFormatHugePrecisionOverflowGuard)
    {
        const std::size_t Needed = __ink_f64_to_fixed_buf(1.5, 2048U, nullptr, 0U);
        EXPECT_EQ(Needed, 2050U);
        std::vector<std::uint8_t> Buf(Needed, 0U);
        const std::size_t Written = __ink_f64_to_fixed_buf(1.5, 2048U, Buf.data(), Buf.size());
        EXPECT_EQ(Written, Needed);
        EXPECT_EQ(std::string_view(reinterpret_cast<const char*>(Buf.data()), 4U), "1.50");
        EXPECT_EQ(Buf.back(), static_cast<std::uint8_t>('0'));
    }

    // Verify PAL Unicode 15.1 (utf8proc 2.9.0) normalization, casefolding, categories, width, and grapheme breaks.
    TEST(RuntimeC11Test, PalUnicodeFullUcdAndNormalization)
    {
        // Devanagari digit '०' (U+0966) is Nd (category 9), CJK '中' (U+4E2D) has display width 2.
        EXPECT_EQ(__ink_unicode_category(0x0966U), 9U);
        EXPECT_EQ(__ink_unicode_char_width(0x4E2DU), 2);
        EXPECT_EQ(__ink_unicode_to_upper(0x03C3U), 0x03A3U);
        EXPECT_TRUE(__ink_unicode_is_upper(0x03A3U));
        EXPECT_TRUE(__ink_unicode_is_lower(0x03C3U));

        // NFC("e" + U+0301) == U+00E9 ("é"), and CaseFold("Straße") == "strasse".
        const std::uint8_t Decomposed[] = {'e', 0xCCU, 0x81U};
        std::uint8_t OutBuf[64]{};
        std::size_t OutLen = 0U;
        ASSERT_EQ(__ink_unicode_normalize(Decomposed, sizeof(Decomposed), 0U, OutBuf, sizeof(OutBuf), &OutLen), 1);
        ASSERT_EQ(OutLen, 2U);
        EXPECT_EQ(OutBuf[0], 0xC3U);
        EXPECT_EQ(OutBuf[1], 0xA9U);

        const std::uint8_t Strasse[] = {'S', 't', 'r', 'a', 0xC3U, 0x9FU, 'e'};
        ASSERT_EQ(__ink_unicode_normalize(Strasse, sizeof(Strasse), 4U, OutBuf, sizeof(OutBuf), &OutLen), 1);
        EXPECT_EQ(std::string_view(reinterpret_cast<const char*>(OutBuf), OutLen), "strasse");

        // Combining mark after base character does not break grapheme cluster.
        int32_t State = 0;
        EXPECT_FALSE(__ink_unicode_grapheme_break('e', 0x0301U, &State));
        EXPECT_TRUE(__ink_unicode_grapheme_break(0x0301U, 'a', &State));
    }

    // Verify PAL backtrace capture with non-zero frame budget returns real stack frames and resolves cleanly without crashing.
    TEST(RuntimeC11Test, PalDebugBacktraceCaptureAndResolve)
    {
        std::uintptr_t Frames[16]{};
        const std::size_t Count = __ink_backtrace_capture(Frames, 16U, 0U);
        EXPECT_GT(Count, 0U);
        std::uint8_t SymBuf[512]{};
        std::uint8_t FileBuf[512]{};
        std::size_t SymLen = 0U;
        std::size_t FileLen = 0U;
        std::uint32_t Line = 0U;
        (void)__ink_backtrace_resolve(Frames[0], SymBuf, sizeof(SymBuf), &SymLen, FileBuf, sizeof(FileBuf), &FileLen, &Line);
        EXPECT_LE(SymLen, sizeof(SymBuf));
        EXPECT_LE(FileLen, sizeof(FileBuf));
    }

    // Verify PAL filesystem read_at, write_at, try_clone, set_readonly, and recursive remove_dir_all.
    TEST(RuntimeC11Test, PalFsReadAtWriteAtTryCloneAndRemoveDirAll)
    {
        namespace fs = std::filesystem;
        std::error_code Ec;
        const fs::path Root = fs::temp_directory_path(Ec) / ("ink_rt_fs_test_" + std::to_string(__ink_proc_pid()));
        fs::remove_all(Root, Ec);
        const std::string RootStr = Root.string();
        const std::string SubStr = (Root / "nested").string();
        const std::string FileStr = (Root / "nested" / "data.bin").string();

        int32_t Err = 0;
        ASSERT_EQ(__ink_fs_mkdir(reinterpret_cast<const std::uint8_t*>(RootStr.data()), RootStr.size(), &Err), 0);
        ASSERT_EQ(__ink_fs_mkdir(reinterpret_cast<const std::uint8_t*>(SubStr.data()), SubStr.size(), &Err), 0);

        // Open flags: Read(1) | Write(2) | Create(8) | Truncate(32) = 43.
        const int64_t Handle = __ink_fs_open(reinterpret_cast<const std::uint8_t*>(FileStr.data()), FileStr.size(), 43U, 0644U, &Err);
        ASSERT_GE(Handle, 0) << "err=" << Err;

        const char Header[] = "0123456789";
        EXPECT_EQ(__ink_fs_write_at(Handle, 0U, reinterpret_cast<const std::uint8_t*>(Header), 10U, &Err), 10);
        const char Patch[] = "ABCD";
        EXPECT_EQ(__ink_fs_write_at(Handle, 3U, reinterpret_cast<const std::uint8_t*>(Patch), 4U, &Err), 4);

        const int64_t Cloned = __ink_fs_try_clone(Handle, &Err);
        ASSERT_GE(Cloned, 0) << "clone err=" << Err;
        std::uint8_t ReadBuf[10]{};
        EXPECT_EQ(__ink_fs_read_at(Cloned, 0U, ReadBuf, 10U, &Err), 10);
        EXPECT_EQ(std::string_view(reinterpret_cast<const char*>(ReadBuf), 10U), "012ABCD789");

        EXPECT_EQ(__ink_fs_close(Cloned, &Err), 0);
        EXPECT_EQ(__ink_fs_close(Handle, &Err), 0);

        EXPECT_EQ(__ink_fs_set_readonly(reinterpret_cast<const std::uint8_t*>(FileStr.data()), FileStr.size(), 1U, &Err), 0);
        EXPECT_EQ(__ink_fs_set_readonly(reinterpret_cast<const std::uint8_t*>(FileStr.data()), FileStr.size(), 0U, &Err), 0);
        EXPECT_EQ(__ink_fs_remove_dir_all(reinterpret_cast<const std::uint8_t*>(RootStr.data()), RootStr.size(), &Err), 0);
        EXPECT_FALSE(fs::exists(Root, Ec));
    }
} // namespace ink::runtime::test
