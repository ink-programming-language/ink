#include "coroutine_driver.h"

#include <array>
#include <cstdint>

#include <gtest/gtest.h>

namespace ink::codegen::test
{
    namespace
    {
        struct WaitSource
        {
                unsigned Pending;
                unsigned CancelDelay;
                unsigned Destroys = 0;
                const void* Token = nullptr;
        };

        uint8_t pollWait(void* Frame, const InkPollContext* Context, void* Out)
        {
            auto& Wait = *static_cast<WaitSource*>(Frame);
            if (!Wait.Token)
            {
                Wait.Token = Context->wake_token;
            }
            EXPECT_EQ(Wait.Token, Context->wake_token);
            if (Context->cancel)
            {
                if (Wait.CancelDelay == 0U)
                {
                    return InkCancelled;
                }
                --Wait.CancelDelay;
                return InkPending;
            }
            if (Wait.Pending > 0U)
            {
                --Wait.Pending;
                return InkPending;
            }
            *static_cast<int32_t*>(Out) = 17;
            return InkReady;
        }

        void destroyWait(void* Frame)
        {
            ++static_cast<WaitSource*>(Frame)->Destroys;
            inkTestCleanup(Frame, 1U);
        }

        constexpr InkTaskDispatch WaitDispatch{pollWait, destroyWait};

        struct ParentFrame
        {
                WaitSource Child;
                bool ChildDone = false;
                bool Drained = false;
        };

        uint8_t pollParent(void* Frame, const InkPollContext* Context, void* Out)
        {
            auto& Parent = *static_cast<ParentFrame*>(Frame);
            if (Context->cancel)
            {
                __ink_groups_cancel(Context->owner);
            }
            if (!Parent.ChildDone)
            {
                Parent.ChildDone = __ink_task_poll_child(Context->owner, &Parent.Child, &WaitDispatch, Context->cancel, Out) != InkPending;
            }
            if (Context->cancel && !Parent.Drained)
            {
                Parent.Drained = __ink_groups_drained(Context->owner) != 0U;
            }
            if (!Parent.ChildDone || (Context->cancel && !Parent.Drained))
            {
                __ink_groups_pending(Context->owner);
                return InkPending;
            }
            WaitDispatch.destroy(&Parent.Child);
            __ink_groups_check_exit(Context->owner);
            return Context->cancel ? InkCancelled : InkReady;
        }

        void destroyParent(void* Frame)
        {
            inkTestCleanup(Frame, 2U);
        }

        constexpr InkTaskDispatch ParentDispatch{pollParent, destroyParent};
    } // namespace

    // The driver owns one child record across repeated polls. Ready writes only to the latest output address.
    TEST(CoroutineDriverTest, RetainsChildAndRestoresOwnerWithoutRetainingOut)
    {
        for (const unsigned Count : {0U, 2U})
        {
            InkTestDriver Driver{};
            ParentFrame Frame{{Count, 0U}};
            const InkTestTask Task{&Frame, &ParentDispatch};
            std::array<int32_t, 3U> Values{-1, -1, -1};
            for (unsigned I = 0; I <= Count; ++I)
            {
                const auto Status = I < Count ? InkPending : InkReady;
                const auto Before = Driver.EventCount;
                ASSERT_EQ(inkTestPoll(&Driver, Task, 0U, &Values[I]), Status);
                ASSERT_GE(Driver.EventCount, Before + 3U);
                const auto& Root = Driver.Events[Before];
                const auto& Child = Driver.Events[Before + 1U];
                EXPECT_EQ(Root.Kind, InkRootPoll);
                EXPECT_EQ(Root.Owner, &Driver.Owners[0]);
                EXPECT_EQ(Child.Kind, InkChildPoll);
                EXPECT_EQ(Child.Owner, &Driver.Owners[1]);
                EXPECT_EQ(Child.Out, &Values[I]);
                EXPECT_EQ(Child.Frame, &Frame.Child);
                EXPECT_EQ(Child.Dispatch, &WaitDispatch);
                EXPECT_EQ(Child.Status, Status);
                EXPECT_EQ(Driver.Events[Before + 2U].Owner, Root.Owner);
                EXPECT_EQ(Driver.Events[Before + 2U].Kind, Status == InkReady ? InkCleanup : InkGroupsPending);
            }
            for (unsigned I = 0U; I < Values.size(); ++I)
            {
                EXPECT_EQ(Values[I], I == Count ? 17 : -1);
            }
            inkTestDestroy(&Driver, Task);
            EXPECT_EQ(Driver.OwnerCount, 2U);
            EXPECT_EQ(Driver.Errors, 0U);
            EXPECT_EQ(Frame.Child.Destroys, 1U);
            EXPECT_EQ(Driver.Events[Driver.EventCount - 1U].Status, 2U);
            EXPECT_EQ(Driver.Events[Driver.EventCount - 1U].Owner, nullptr);
        }
    }

    // Delay one acknowledgement at a time. The other path must not be polled or destroyed twice.
    TEST(CoroutineDriverTest, WaitsForBothChildAndGroupCancellation)
    {
        for (const unsigned ChildDelay : {0U, 1U})
        {
            InkTestDriver Driver{};
            Driver.DrainDelay = 1U - ChildDelay;
            ParentFrame Frame{{2U, ChildDelay}};
            const InkTestTask Task{&Frame, &ParentDispatch};
            std::array<int32_t, 3U> Out{-1, -1, -1};
            ASSERT_EQ(inkTestPoll(&Driver, Task, 0U, &Out[0]), InkPending);
            ASSERT_EQ(inkTestPoll(&Driver, Task, 1U, &Out[1]), InkPending);
            EXPECT_EQ(Frame.Child.Destroys, 0U);
            ASSERT_EQ(inkTestPoll(&Driver, Task, 1U, &Out[2]), InkCancelled);
            EXPECT_EQ(Frame.Child.Destroys, 1U);
            EXPECT_EQ(Out, (std::array<int32_t, 3U>{-1, -1, -1}));
            unsigned Cancels = 0U;
            unsigned Drains = 0U;
            for (unsigned I = 0; I < Driver.EventCount; ++I)
            {
                const auto& Event = Driver.Events[I];
                Cancels += Event.Kind == InkChildPoll && Event.Cancel == 1U;
                Drains += Event.Kind == InkGroupsDrained;
            }
            EXPECT_EQ(Cancels, 1U + ChildDelay);
            EXPECT_EQ(Drains, 2U - ChildDelay);
            EXPECT_EQ(Driver.Events[Driver.EventCount - 1U].Kind, InkGroupsExit);
            inkTestDestroy(&Driver, Task);
            EXPECT_EQ(Driver.Errors, 0U);
        }
    }
} // namespace ink::codegen::test
