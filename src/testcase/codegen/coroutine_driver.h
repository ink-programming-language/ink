#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

    // ABI of the generated tables. These declarations are deliberately local
    // to the tests, independent of compiler and LLVM data structures.
    typedef struct InkPollContext
    {
            void* wake_token;
            void* owner;
            uint8_t cancel;
    } InkPollContext;

    typedef struct InkTaskDispatch
    {
            uint8_t (*poll)(void* Frame, const InkPollContext* Context, void* Out);
            void (*destroy)(void* Frame);
    } InkTaskDispatch;

    typedef struct InkGeneratorDispatch
    {
            uint8_t (*resume)(void* Frame, const InkPollContext* Context, void* Out);
            void (*destroy)(void* Frame);
            void (*set_active)(void* Frame, uint8_t Active);
    } InkGeneratorDispatch;

    typedef struct InkTestTask
    {
            void* Frame;
            const InkTaskDispatch* Dispatch;
    } InkTestTask;

    typedef struct InkTestGenerator
    {
            void* Frame;
            const InkGeneratorDispatch* Dispatch;
    } InkTestGenerator;

    enum InkTestStatus
    {
        InkPending,
        InkReady,
        InkCancelled,
        InkExhausted,
    };

    enum InkTestEventKind
    {
        InkRootPoll,
        InkChildPoll,
        InkResume,
        InkGroupsPending,
        InkGroupsCancel,
        InkGroupsDrained,
        InkGroupsExit,
        InkDestroy,
        InkCleanup,
    };

    typedef struct InkTestEvent
    {
            enum InkTestEventKind Kind;
            const void* Owner;
            const void* Frame;
            const void* Dispatch;
            const void* Out;
            uint8_t Cancel;
            uint8_t Status;
    } InkTestEvent;

    typedef struct InkTestOwner
    {
            struct InkTestDriver* Driver;
            struct InkTestOwner* Child;
            const void* Frame;
            const void* Dispatch;
            unsigned Generation;
            uint8_t Cancelling;
            uint8_t CancelGroups;
            uint8_t Drained;
            uint8_t Exited;
    } InkTestOwner;

    // Addresses remain stable across nested polls. A new wait obtains a
    // distinct record even if its frame storage reuses the previous address.
    typedef struct InkTestDriver
    {
            InkTestOwner Owners[64];
            InkTestOwner* Root;
            InkTestEvent Events[512];
            unsigned OwnerCount;
            unsigned EventCount;
            unsigned Errors;
            unsigned DrainDelay;
    } InkTestDriver;

    uint8_t __ink_task_poll_child(void* Owner, void* Frame, const InkTaskDispatch* Dispatch, uint8_t Cancel, void* Out);
    void __ink_groups_pending(void* Owner);
    void __ink_groups_cancel(void* Owner);
    uint8_t __ink_groups_drained(void* Owner);
    void __ink_groups_check_exit(void* Owner);

    uint8_t inkTestPoll(InkTestDriver* Driver, InkTestTask Task, uint8_t Cancel, void* Out);
    uint8_t inkTestResume(InkTestDriver* Driver, InkTestGenerator Generator, uint8_t Async, uint8_t Cancel, void* Out);
    void inkTestDestroy(InkTestDriver* Driver, InkTestTask Task);
    void inkTestDestroyGenerator(InkTestDriver* Driver, InkTestGenerator Generator);
    void inkTestCleanup(const void* Address, uint8_t Marker);

#ifdef __cplusplus
}
#endif
