#include "coroutine_driver.h"

#include <string.h>

// No background threads in the deterministic driver. The top follows the
// synchronous call stack, including barriers during sync resume and destroy.
static InkTestOwner* Current;
static InkTestDriver* ActiveDriver;

static InkTestEvent* recordEvent(InkTestDriver* Driver, enum InkTestEventKind Kind, const void* Frame, const void* Dispatch, const void* Out, uint8_t Cancel)
{
    if (Driver->EventCount == sizeof(Driver->Events) / sizeof(Driver->Events[0]))
    {
        ++Driver->Errors;
        return NULL;
    }
    InkTestEvent* Event = &Driver->Events[Driver->EventCount++];
    Event->Kind = Kind;
    Event->Owner = Current;
    Event->Frame = Frame;
    Event->Dispatch = Dispatch;
    Event->Out = Out;
    Event->Cancel = Cancel;
    return Event;
}

static int checkOwner(const void* Owner)
{
    if (Owner && Owner == Current && !Current->Exited)
    {
        return 1;
    }
    if (ActiveDriver)
    {
        ++ActiveDriver->Errors;
    }
    return 0;
}

static InkTestOwner* acquire(InkTestDriver* Driver, InkTestOwner** Slot, const void* Frame, const void* Dispatch, uint8_t Cancel)
{
    if (!Frame || !Dispatch || Cancel > 1U)
    {
        ++Driver->Errors;
        return NULL;
    }
    if (!*Slot)
    {
        if (Driver->OwnerCount == sizeof(Driver->Owners) / sizeof(Driver->Owners[0]))
        {
            ++Driver->Errors;
            return NULL;
        }
        *Slot = &Driver->Owners[Driver->OwnerCount++];
        (*Slot)->Driver = Driver;
        (*Slot)->Generation = Driver->OwnerCount;
        (*Slot)->Frame = Frame;
        (*Slot)->Dispatch = Dispatch;
    }
    InkTestOwner* Owner = *Slot;
    if (Owner->Frame != Frame || Owner->Dispatch != Dispatch || Owner->Cancelling > Cancel)
    {
        ++Driver->Errors;
        return NULL;
    }
    Owner->Cancelling = Cancel;
    return Owner;
}

static uint8_t drive(InkTestDriver* Driver, InkTestOwner** Slot, InkTestTask Task, uint8_t Cancel, void* Out)
{
    InkTestOwner* Parent = Current;
    InkTestDriver* Saved = ActiveDriver;
    InkTestOwner* Owner = acquire(Driver, Slot, Task.Frame, Task.Dispatch, Cancel);
    if (!Owner)
    {
        return InkCancelled;
    }
    ActiveDriver = Driver;
    Current = Owner;
    InkTestEvent* Event = recordEvent(Driver, Slot == &Driver->Root ? InkRootPoll : InkChildPoll, Task.Frame, Task.Dispatch, Out, Cancel);
    const InkPollContext Context = {&Owner->Generation, Owner, Cancel};
    const uint8_t Status = Task.Dispatch->poll(Task.Frame, &Context, Out);
    if (Current != Owner || Status > InkCancelled || (Status != InkPending && Owner->Child) || (Status == InkPending && Owner->Exited))
    {
        ++Driver->Errors;
    }
    if (Event)
    {
        Event->Status = Status;
    }
    if (Status != InkPending)
    {
        *Slot = NULL;
    }
    Current = Parent;
    ActiveDriver = Saved;
    return Status;
}

uint8_t inkTestPoll(InkTestDriver* Driver, InkTestTask Task, uint8_t Cancel, void* Out)
{
    return drive(Driver, &Driver->Root, Task, Cancel, Out);
}

uint8_t __ink_task_poll_child(void* Owner, void* Frame, const InkTaskDispatch* Dispatch, uint8_t Cancel, void* Out)
{
    if (!checkOwner(Owner))
    {
        return InkCancelled;
    }
    const InkTestTask Task = {Frame, Dispatch};
    return drive(Current->Driver, &Current->Child, Task, Cancel, Out);
}

void __ink_groups_pending(void* Owner)
{
    if (checkOwner(Owner))
    {
        recordEvent(Current->Driver, InkGroupsPending, Current->Frame, Current->Dispatch, NULL, Current->Cancelling);
    }
}

void __ink_groups_cancel(void* Owner)
{
    if (checkOwner(Owner))
    {
        Current->CancelGroups = 1U;
        recordEvent(Current->Driver, InkGroupsCancel, Current->Frame, Current->Dispatch, NULL, Current->Cancelling);
    }
}

uint8_t __ink_groups_drained(void* Owner)
{
    if (!checkOwner(Owner))
    {
        return 0U;
    }
    InkTestDriver* Driver = Current->Driver;
    if (!Current->CancelGroups || Current->Drained)
    {
        ++Driver->Errors;
    }
    if (Current == Driver->Root && Driver->DrainDelay != 0U)
    {
        --Driver->DrainDelay;
    }
    else
    {
        Current->Drained = 1U;
    }
    InkTestEvent* Event = recordEvent(Driver, InkGroupsDrained, Current->Frame, Current->Dispatch, NULL, Current->Cancelling);
    if (Event)
    {
        Event->Status = Current->Drained;
    }
    return Current->Drained;
}

void __ink_groups_check_exit(void* Owner)
{
    if (checkOwner(Owner))
    {
        if (Current->Child || (Current->CancelGroups && !Current->Drained))
        {
            ++Current->Driver->Errors;
        }
        Current->Exited = 1U;
        recordEvent(Current->Driver, InkGroupsExit, Current->Frame, Current->Dispatch, NULL, Current->Cancelling);
    }
}

uint8_t inkTestResume(InkTestDriver* Driver, InkTestGenerator Generator, uint8_t Async, uint8_t Cancel, void* Out)
{
    InkTestOwner* Parent = Current;
    InkTestDriver* Saved = ActiveDriver;
    const int First = !Driver->Root;
    InkTestOwner* Owner = acquire(Driver, &Driver->Root, Generator.Frame, Generator.Dispatch, Cancel);
    if (!Owner)
    {
        return InkCancelled;
    }
    ActiveDriver = Driver;
    Current = Async ? Owner : NULL;
    if (First)
    {
        Generator.Dispatch->set_active(Generator.Frame, 1U);
    }
    const InkPollContext Context = {&Owner->Generation, Owner, Cancel};
    InkTestEvent* Event = recordEvent(Driver, InkResume, Generator.Frame, Generator.Dispatch, Out, Cancel);
    const uint8_t Status = Generator.Dispatch->resume(Generator.Frame, Async ? &Context : NULL, Out);
    if (Event)
    {
        Event->Status = Status;
    }
    if (Status > InkExhausted || (!Async && Status != InkReady && Status != InkExhausted) || (Status != InkPending && Owner->Child))
    {
        ++Driver->Errors;
    }
    if (Status != InkPending)
    {
        Driver->Root = NULL;
        Generator.Dispatch->set_active(Generator.Frame, 0U);
    }
    Current = Parent;
    ActiveDriver = Saved;
    return Status;
}

static void destroy(InkTestDriver* Driver, void* Frame, const void* Dispatch, void (*Destroy)(void*))
{
    if (Driver->Root)
    {
        ++Driver->Errors;
        return;
    }
    InkTestOwner* Parent = Current;
    InkTestDriver* Saved = ActiveDriver;
    ActiveDriver = Driver;
    Current = NULL;
    recordEvent(Driver, InkDestroy, Frame, Dispatch, NULL, 0U);
    Destroy(Frame);
    Current = Parent;
    ActiveDriver = Saved;
}

void inkTestDestroy(InkTestDriver* Driver, InkTestTask Task)
{
    destroy(Driver, Task.Frame, Task.Dispatch, Task.Dispatch->destroy);
}

void inkTestDestroyGenerator(InkTestDriver* Driver, InkTestGenerator Generator)
{
    destroy(Driver, Generator.Frame, Generator.Dispatch, Generator.Dispatch->destroy);
}

void inkTestCleanup(const void* Address, uint8_t Marker)
{
    if (ActiveDriver)
    {
        InkTestEvent* Event = recordEvent(ActiveDriver, InkCleanup, Address, NULL, NULL, 0U);
        if (Event)
        {
            Event->Status = Marker;
        }
    }
}

// The source fixture borrows an Ink-owned handle for a single synchronous
// drive. Only its generated destructor may release the frame.
int32_t ink_drive(uintptr_t Address, int32_t Mode)
{
    InkTestDriver Driver = {0};
    int32_t Value = -1;
    if (Mode == 0 || Mode == 3)
    {
        InkTestTask Task;
        memcpy(&Task, (const void*)Address, sizeof(Task));
        if (Mode == 3)
        {
            uint64_t Output[2] = {123U, 456U};
            const uint8_t Result = inkTestPoll(&Driver, Task, 1U, Output);
            return Result == InkCancelled && Driver.Errors == 0U && !Driver.Root && Output[0] == 123U && Output[1] == 456U ? 1 : -3;
        }
        const uint8_t Status = inkTestPoll(&Driver, Task, 0U, &Value);
        return Status == InkReady && Driver.Errors == 0U && Driver.Owners[0].Exited ? Value : -2;
    }
    InkTestGenerator Generator;
    memcpy(&Generator, (const void*)Address, sizeof(Generator));
    const uint8_t Status = inkTestResume(&Driver, Generator, Mode == 2, 0U, &Value);
    return (Status == InkReady || Status == InkExhausted) && Driver.Errors == 0U ? Value : -2;
}

// A controllable dependency delays a real compiled child. Only the readiness
// signal is scripted. Poll, cancellation acknowledgement and destruction are
// all forwarded to the original frame, using the current output location.
static InkTestTask Delayed;
static unsigned DelayRounds;
static unsigned ChildDispatches;
static unsigned ChildDrops;
static unsigned DelayErrors;
static int CompletionWins;

static uint8_t delayedPoll(void* Frame, const InkPollContext* Context, void* Out)
{
    if (!Delayed.Dispatch || Frame != Delayed.Frame)
    {
        ++DelayErrors;
        return InkCancelled;
    }
    ++ChildDispatches;
    if (DelayRounds)
    {
        --DelayRounds;
        return InkPending;
    }
    if (CompletionWins)
    {
        // The wait source won publication before the cancellation request.
        // Hand the parent a real, owned result while its groups are pending.
        const InkPollContext Ready = {Context->wake_token, Context->owner, 0U};
        const uint8_t Status = Delayed.Dispatch->poll(Frame, &Ready, Out);
        if (!Context->cancel || !Out || Status != InkReady)
        {
            ++DelayErrors;
        }
        return Status;
    }
    return Delayed.Dispatch->poll(Frame, Context, Out);
}

static void delayedDestroy(void* Frame)
{
    if (!Delayed.Dispatch || Frame != Delayed.Frame)
    {
        ++DelayErrors;
        return;
    }
    ++ChildDrops;
    Delayed.Dispatch->destroy(Frame);
    Delayed = (InkTestTask){0};
}

void ink_test_delay(uintptr_t Address)
{
    static const InkTaskDispatch Dispatch = {delayedPoll, delayedDestroy};
    InkTestTask Handle;
    memcpy(&Handle, (const void*)Address, sizeof(Handle));
    if (Delayed.Dispatch || !Handle.Frame || !Handle.Dispatch)
    {
        ++DelayErrors;
        return;
    }
    Delayed = Handle;
    Handle.Dispatch = &Dispatch;
    memcpy((void*)Address, &Handle, sizeof(Handle));
}

int32_t ink_test_steps(uintptr_t Address, int32_t Mode, const int32_t* Trace)
{
    InkTestDriver Driver = {0};
    InkTestTask Task;
    memcpy(&Task, (const void*)Address, sizeof(Task));
    CompletionWins = Mode == 3;
    Driver.DrainDelay = CompletionWins ? 1U : 0U;
    DelayRounds = Mode ? 2U - Driver.DrainDelay : 0U;
    ChildDispatches = ChildDrops = DelayErrors = 0U;
    int32_t Values[3] = {-11, -12, -13};
    const unsigned Last = DelayRounds + Driver.DrainDelay;
    for (unsigned I = 0; I <= Last; ++I)
    {
        const uint8_t Cancel = (Mode == 2 || CompletionWins) && I != 0;
        const uint8_t Status = inkTestPoll(&Driver, Task, Cancel, &Values[I]);
        const unsigned ExpectedPolls = CompletionWins && I == Last ? I : I + 1U;
        if (Driver.Errors || DelayErrors || ChildDispatches != ExpectedPolls)
        {
            return -80;
        }
        if (I != Last && (Status != InkPending || *Trace != 0 || ChildDrops || Values[I] != -11 - (int32_t)I))
        {
            return -81;
        }
        if (I == Last && (Status != (Cancel ? InkCancelled : InkReady) || ChildDrops != 1U || !Driver.Owners[0].Exited))
        {
            return -82;
        }
    }
    if (Last && (Values[0] != -11 || Values[1] != -12))
    {
        return -83;
    }
    if (CompletionWins && (!Driver.Owners[0].Drained || !Driver.Owners[0].CancelGroups || Driver.DrainDelay || Driver.Root))
    {
        return -85;
    }
    if (Mode == 2 || CompletionWins)
    {
        return Values[Last] == -13 ? 0 : -84;
    }
    return Values[Last];
}
