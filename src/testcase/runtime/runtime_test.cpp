#include "ink/core/support/float_text.h"
#include "ink/runtime/runtime.h"

#include <atomic>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstring>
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
            const std::size_t Len = Str.tagged_len & ~StringStaticTag;
            return Len == 0U ? std::string_view{} : std::string_view(reinterpret_cast<const char*>(Str.ptr), Len);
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
                const void* ChildDispatch = nullptr;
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
                const auto Status = __ink_task_poll_child(Ctx->owner, F->ChildFrame, static_cast<const InkTaskDispatch*>(F->ChildDispatch), Ctx->cancel, nullptr);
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
                const void* ChildDispatch = nullptr;
                int Result = 0;
        };

        std::uint8_t sleepTaskPoll(void* RawFrame, const InkPollContext* Ctx, void* Out)
        {
            auto* F = static_cast<SleepFrame*>(RawFrame);
            const auto Status = __ink_task_poll_child(Ctx->owner, F->ChildFrame, static_cast<const InkTaskDispatch*>(F->ChildDispatch), Ctx->cancel, nullptr);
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

        void threadPoolSquareTrampoline(void*, void* InPtr, void* OutPtr)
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
                const void* ChildTaskDispatch = nullptr;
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
                const auto St = __ink_task_poll_child(Ctx->owner, F->ChildTaskFrame, static_cast<const InkTaskDispatch*>(F->ChildTaskDispatch), Ctx->cancel, &F->JoinedVal);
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
                const auto St = __ink_task_poll_child(Ctx->owner, F->ChildTaskFrame, static_cast<const InkTaskDispatch*>(F->ChildTaskDispatch), Ctx->cancel, nullptr);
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

    // Verify C11 runtime string concatenation, copying, and freeing across static, owned, empty, and UTF-8 payloads.
    TEST(RuntimeC11Test, StringConcatCopyAndFree)
    {
        const InkString Left = makeStaticInkString("hello ");
        const InkString Right = makeStaticInkString("世界🚀");
        InkString Combined{};
        __ink_string_concat(&Combined, &Left, &Right);
        EXPECT_EQ(inkStringView(Combined), "hello 世界🚀");
        EXPECT_EQ(Combined.tagged_len & StringStaticTag, 0U);

        InkString Cloned{};
        __ink_string_copy(&Cloned, &Combined);
        EXPECT_EQ(inkStringView(Cloned), "hello 世界🚀");
        EXPECT_NE(Cloned.ptr, Combined.ptr);

        const InkString Empty = makeStaticInkString("");
        InkString EmptyCopy{};
        __ink_string_copy(&EmptyCopy, &Empty);
        EXPECT_TRUE(inkStringView(EmptyCopy).empty());

        __ink_string_free(&Combined);
        __ink_string_free(&Cloned);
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
        const void* Table = nullptr;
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
        __ink_sleep_create(200U, &SlowFrame->ChildFrame, &SlowFrame->ChildDispatch);
        void* TimeoutFrame = nullptr;
        const void* TimeoutDispatch = nullptr;
        __ink_timeout_create(SlowFrame, &SleepTaskDispatch, 5U, sizeof(int), alignof(int), nullptr, &TimeoutFrame, &TimeoutDispatch);
        void* TimeoutResultPtr = nullptr;
        __ink_executor_run(Exec, TimeoutFrame, TimeoutDispatch, &TimeoutResultPtr);
        EXPECT_EQ(TimeoutResultPtr, nullptr);

        // 3. CompletionSource / fromCallback completing from a background thread.
        auto* CbCtx = static_cast<CallbackStartCtx*>(__ink_heap_alloc(sizeof(CallbackStartCtx), alignof(CallbackStartCtx)));
        CbCtx->Payload = 77;
        void* CbFrame = nullptr;
        const void* CbDispatch = nullptr;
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
        const void* PoolDispatch = nullptr;
        __ink_threadpool_submit_create(Pool, reinterpret_cast<void*>(&threadPoolSquareTrampoline), PoolIn, sizeof(ThreadPoolSquareInput), alignof(ThreadPoolSquareInput), nullptr, sizeof(int), alignof(int), nullptr, &threadPoolSquareTrampoline, &PoolFrame, &PoolDispatch);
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
        ExitEventLog = nullptr;
        EXPECT_EQ(Log, (std::vector<int>{100, 2, 1, 200}));
    }

    // Verify opaque Mutex storage budget satisfies cross-platform pthread/SRWLOCK capacity requirements.
    TEST(RuntimeC11Test, MutexStorageBudgetMeetsMinimumContract)
    {
        static_assert(INK_MUTEX_STORAGE_BYTES >= 160U, "Mutex storage must accommodate macOS/Linux/Windows sync primitives");
        static_assert(INK_MUTEX_STORAGE_ALIGN >= 8U, "Mutex storage must be at least 8-byte aligned");
        EXPECT_GE(INK_MUTEX_STORAGE_BYTES, 160U);
        EXPECT_GE(INK_MUTEX_STORAGE_ALIGN, 8U);
    }
} // namespace ink::runtime::test
