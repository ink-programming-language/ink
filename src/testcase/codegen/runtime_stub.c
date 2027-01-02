#include "host_status.h"

#include <stdint.h>
#include <stdlib.h>

#if defined(_MSC_VER)
__declspec(noreturn)
#else
_Noreturn
#endif
void
__ink_trap(uint32_t KindCode)
{
    _Exit(KindCode < InkHostInvalidTrap - InkHostTrapBase ? InkHostTrapBase + (int)KindCode : InkHostInvalidTrap);
}

#if defined(_MSC_VER)
__declspec(noreturn)
#else
_Noreturn
#endif
void
__ink_panic(const uint8_t* MsgPtr, size_t MsgLen, const uint8_t* FilePtr, size_t FileLen, uint32_t Line)
{
    (void)MsgPtr;
    (void)MsgLen;
    (void)FilePtr;
    (void)FileLen;
    (void)Line;
    _Exit(InkHostInvalidTrap);
}
