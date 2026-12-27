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
