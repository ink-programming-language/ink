#include <stddef.h>
#include <stdint.h>
#include <string.h>

extern void ink_repeat_empty(void);
extern void ink_repeat_l0(void);
extern void ink_repeat_l1(void);
extern void ink_repeat_l2(void);
extern void ink_repeat_r0(void);
extern void ink_repeat_r1(void);
extern void ink_repeat_r2(void);
extern void ink_push_l0(void);
extern void ink_push_l1(void);
extern void ink_push_l2(void);
extern void ink_push_r0(void);
extern void ink_push_r1(void);
extern void ink_push_r2(void);
extern void ink_borrow_l0(void);
extern void ink_borrow_l1(void);
extern void ink_borrow_l2(void);
extern void ink_borrow_r0(void);
extern void ink_borrow_r1(void);
extern void ink_borrow_r2(void);

// The emitted code owns and releases all objects. This driver records integer
// addresses while objects are live and never dereferences a released object.
static uintptr_t Original;
static uintptr_t Elements[4];
static unsigned NextId;
static int Failed;
static char Events[32];
static size_t Position;

static void record(char Event)
{
    if (Position + 1U >= sizeof(Events))
    {
        Failed = 1;
        return;
    }
    Events[Position++] = Event;
    Events[Position] = '\0';
}

void mark_acquire(int32_t* Address)
{
    Failed |= NextId != 0U;
    Original = (uintptr_t)Address;
    *Address = 1;
    NextId = 1U;
    record('A');
}

int32_t mark_copy(const int32_t* Address)
{
    Failed |= (uintptr_t)Address != Original || *Address != 1;
    record('C');
    return (int32_t)++NextId;
}

void mark_view(const int32_t* Address)
{
    const int32_t Id = *Address;
    if (Id < 1 || Id > 3)
    {
        Failed = 1;
        return;
    }
    const uintptr_t Location = (uintptr_t)Address;
    Failed |= (Location == Original) != (Id == 1);
    Failed |= Id == 3 && Location != Elements[2] + sizeof(*Address);
    Elements[Id] = Location;
    record((char)('0' + Id));
}

void mark_checkpoint(void)
{
    record('|');
}

void mark_accept(const int32_t* Address)
{
    const int32_t Id = *Address;
    if (Id < 1 || Id > 3)
    {
        Failed = 1;
        return;
    }
    // A movable by-value parameter may be repacked into a different slot.
    // Its destructor must still receive the address observed by the callee.
    Failed |= Id > 1 && (uintptr_t)Address == Original;
    Elements[Id] = (uintptr_t)Address;
    record((char)('0' + Id));
}

void mark_borrow(const int32_t* Address)
{
    Failed |= *Address != 1 || (uintptr_t)Address != Original;
    record('B');
}

void mark_drop(const int32_t* Address)
{
    const int32_t Id = *Address;
    if (Id < 1 || Id > 3)
    {
        Failed = 1;
        return;
    }
    Failed |= (uintptr_t)Address != (Id == 1 && !Elements[1] ? Original : Elements[Id]);
    record((char)('a' + Id - 1));
}

int main(void)
{
    // A = original construction, C = copy, 1..3 = projected values,
    // | = end of initialization, a..c = destruction by object id.
    static const struct
    {
            void (*Run)(void);
            const char* Trace;
    } Cases[] = {
        {ink_repeat_empty, "|"},
        {ink_repeat_l0, "A|a"},
        {ink_repeat_l1, "AC2|ba"},
        {ink_repeat_l2, "ACC23|cba"},
        {ink_repeat_r0, "Aa|"},
        {ink_repeat_r1, "A1|a"},
        {ink_repeat_r2, "ACCa23|cb"},
        {ink_push_l0, "A|a"},
        {ink_push_l1, "AC2b|a"},
        {ink_push_l2, "AC2bC3c|a"},
        {ink_push_r0, "Aa|"},
        {ink_push_r1, "A1a|"},
        {ink_push_r2, "AC2bC3ca|"},
        {ink_borrow_l0, "A|a"},
        {ink_borrow_l1, "AB|a"},
        {ink_borrow_l2, "ABB|a"},
        {ink_borrow_r0, "Aa|"},
        {ink_borrow_r1, "ABa|"},
        {ink_borrow_r2, "ABBa|"},
    };
    for (size_t Index = 0; Index < sizeof(Cases) / sizeof(Cases[0]); ++Index)
    {
        NextId = 0U;
        Original = 0U;
        Position = 0U;
        Events[0] = '\0';
        memset(Elements, 0, sizeof(Elements));
        Cases[Index].Run();
        if (Failed || strcmp(Events, Cases[Index].Trace) != 0)
        {
            return (int)Index + 1;
        }
    }
    return 0;
}
