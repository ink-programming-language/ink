#include "coroutine_driver.h"
#include "host_status.h"

#include <string.h>

// The Ink wrappers place the factory result into this storage. No Ink
// aggregate crosses the C ABI by value, including on sret platforms.
extern void ink_task_create(InkTestTask* Out);
extern void ink_generator_create(InkTestGenerator* Out);
extern void ink_await_create(InkTestTask* Out, void* Frame, const InkTaskDispatch* Dispatch);
extern void ink_indirect_create(InkTestTask* Out, void* Frame, const InkTaskDispatch* Dispatch);

typedef struct WaitSource
{
        unsigned Pending;
        unsigned DelayCancel;
        unsigned Polls;
        unsigned Cancellations;
        unsigned Destroys;
        void* Owner;
        void* Token;
        unsigned Errors;
} WaitSource;

static uint8_t pollChild(void* Frame, const InkPollContext* Context, void* Out)
{
    WaitSource* Wait = Frame;
    if (!Wait->Polls)
    {
        Wait->Owner = Context->owner;
        Wait->Token = Context->wake_token;
    }
    ++Wait->Polls;
    if (!Out || !Wait->Owner || Wait->Owner != Context->owner || !Wait->Token || Wait->Token != Context->wake_token || Wait->Destroys)
    {
        ++Wait->Errors;
        return InkCancelled;
    }
    if (Context->cancel)
    {
        ++Wait->Cancellations;
        if (Wait->DelayCancel)
        {
            --Wait->DelayCancel;
            return InkPending;
        }
        return InkCancelled;
    }
    if (Wait->Pending)
    {
        --Wait->Pending;
        return InkPending;
    }
    *(int32_t*)Out = 73;
    return InkReady;
}

static void destroyChild(void* Frame)
{
    ++((WaitSource*)Frame)->Destroys;
    inkTestCleanup(Frame, 1U);
}

static const InkTaskDispatch WaitDispatch = {pollChild, destroyChild};

void ink_task_dispose(void* Frame, const InkTaskDispatch* Dispatch)
{
    Dispatch->destroy(Frame);
}

static int runWaiter(int Indirect, const char* Mode)
{
    const int Cancel = strcmp(Mode, "cancel") == 0;
    const int Draining = strcmp(Mode, "draining") == 0;
    const int Ready = strcmp(Mode, "ready") == 0;
    InkTestDriver Driver = {0};
    Driver.DrainDelay = Draining ? 1U : 0U;
    WaitSource Wait = {Ready ? 0U : 2U, Cancel ? 1U : 0U};
    InkTestTask Task = {0};
    if (Indirect)
    {
        ink_indirect_create(&Task, &Wait, &WaitDispatch);
    }
    else
    {
        ink_await_create(&Task, &Wait, &WaitDispatch);
    }
    if (!Task.Frame || !Task.Dispatch || Wait.Polls || Wait.Destroys)
    {
        return 1;
    }
    if (strcmp(Mode, "unstarted") == 0)
    {
        inkTestDestroy(&Driver, Task);
        return Wait.Polls == 0U && Wait.Destroys == 1U && !Driver.Errors ? InkHostSuccess : 2;
    }
    int32_t Output[3] = {-1, -1, -1};
    const unsigned Count = Ready ? 1U : 3U;
    for (unsigned I = 0; I < Count; ++I)
    {
        const int Cancelling = I != 0U && (Cancel || Draining);
        const uint8_t Status = inkTestPoll(&Driver, Task, (uint8_t)Cancelling, &Output[I]);
        if (I + 1U < Count)
        {
            if (Status != InkPending || Wait.Destroys || !Driver.Root || Output[I] != -1)
            {
                return 3;
            }
        }
        else if (Status != (Cancelling ? InkCancelled : InkReady) || Output[I] != (Cancelling ? -1 : 73))
        {
            return 4;
        }
    }
    if (Driver.Errors || Wait.Errors || Driver.Root || Driver.OwnerCount != 2U || Wait.Owner != &Driver.Owners[1] || Wait.Destroys != 1U || !Driver.Owners[0].Exited)
    {
        return 5;
    }
    if (Wait.Polls != Count - (unsigned)Draining || Wait.Cancellations != (Cancel ? 2U : Draining ? 1U
                                                                                                  : 0U))
    {
        return 6;
    }
    unsigned Roots = 0U;
    unsigned Children = 0U;
    unsigned Pending = 0U;
    unsigned Cancelled = 0U;
    unsigned Drains = 0U;
    for (unsigned I = 0; I < Driver.EventCount; ++I)
    {
        const InkTestEvent* Event = &Driver.Events[I];
        if (Event->Kind == InkRootPoll)
        {
            if (Roots >= Count || Event->Owner != &Driver.Owners[0] || Event->Out != &Output[Roots] || Event->Frame != Task.Frame || Event->Dispatch != Task.Dispatch)
            {
                return 7;
            }
            ++Roots;
        }
        if (Event->Kind == InkChildPoll)
        {
            if (Event->Owner != Wait.Owner || Event->Frame != &Wait || Event->Dispatch != &WaitDispatch || !Event->Out)
            {
                return 8;
            }
            ++Children;
        }
        Pending += Event->Kind == InkGroupsPending;
        Cancelled += Event->Kind == InkGroupsCancel;
        Drains += Event->Kind == InkGroupsDrained;
    }
    if (Roots != Count || Children != Wait.Polls || Pending + 1U != Count || Cancelled != (unsigned)(Cancel || Draining) || Drains != (Cancel ? 1U : Draining ? 2U
                                                                                                                                                              : 0U))
    {
        return 9;
    }
    if (Driver.Events[Driver.EventCount - 2U].Kind != InkCleanup || Driver.Events[Driver.EventCount - 1U].Kind != InkGroupsExit)
    {
        return 10;
    }
    inkTestDestroy(&Driver, Task);
    return !Driver.Errors && Wait.Destroys == 1U ? InkHostSuccess : 11;
}

static int runGenerator(void)
{
    for (unsigned Count = 0; Count <= 4U; ++Count)
    {
        InkTestDriver Driver = {0};
        InkTestGenerator Generator = {0};
        ink_generator_create(&Generator);
        if (!Generator.Frame || !Generator.Dispatch || !Generator.Dispatch->set_active)
        {
            return 12;
        }
        int32_t Output[4] = {-1, -1, -1, -1};
        const int32_t Expected[4] = {13, 19, -1, -1};
        for (unsigned I = 0U; I < Count; ++I)
        {
            const uint8_t Status = inkTestResume(&Driver, Generator, 0U, 0U, &Output[I]);
            if (Status != (I < 2U ? InkReady : InkExhausted) || Output[I] != Expected[I] || Driver.Root)
            {
                return 13;
            }
        }
        inkTestDestroyGenerator(&Driver, Generator);
        if (Driver.Errors || Driver.EventCount != Count + 1U)
        {
            return 14;
        }
    }
    return InkHostSuccess;
}

int main(int Argc, char** Argv)
{
    if (Argc == 3)
    {
        return runWaiter(strcmp(Argv[1], "indirect") == 0, Argv[2]);
    }
    if (Argc != 2)
    {
        return InkHostBadArguments;
    }
    if (strcmp(Argv[1], "generator") == 0)
    {
        return runGenerator();
    }
    InkTestDriver Driver = {0};
    InkTestTask Task = {0};
    ink_task_create(&Task);
    if (!Task.Frame || !Task.Dispatch || !Task.Dispatch->poll || !Task.Dispatch->destroy)
    {
        return InkHostInvalidAllocation;
    }
    if (strcmp(Argv[1], "unstarted") == 0)
    {
        inkTestDestroy(&Driver, Task);
        return Driver.EventCount == 1U && Driver.Events[0].Kind == InkDestroy && !Driver.Errors ? InkHostSuccess : InkHostValueMismatch;
    }
    const int Cancel = strcmp(Argv[1], "cancel") == 0;
    if (!Cancel && strcmp(Argv[1], "ready") != 0)
    {
        return InkHostBadArguments;
    }
    int32_t Out = -1;
    const uint8_t Status = inkTestPoll(&Driver, Task, (uint8_t)Cancel, &Out);
    if (Status != (Cancel ? InkCancelled : InkReady) || Out != (Cancel ? -1 : 41) || Driver.Root || Driver.OwnerCount != 1U || !Driver.Owners[0].Exited)
    {
        return InkHostValueMismatch;
    }
    if (Driver.Events[0].Out != &Out || Driver.Events[0].Frame != Task.Frame || Driver.Events[0].Dispatch != Task.Dispatch)
    {
        return InkHostValueMismatch;
    }
    inkTestDestroy(&Driver, Task);
    return Driver.Errors == 0U && Driver.Events[Driver.EventCount - 1U].Kind == InkDestroy ? InkHostSuccess : InkHostValueMismatch;
}
