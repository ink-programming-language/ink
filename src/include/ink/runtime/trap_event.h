#ifndef INK_RUNTIME_TRAP_EVENT_H
#define INK_RUNTIME_TRAP_EVENT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

    enum
    {
        INK_TRAP_EVENT_PACKET_BYTES = 8,
        INK_TRAP_EXIT_CODE_BASE = 200,
        INK_TRAP_EXIT_CODE_CAP = 255,
        INK_TRAP_EXIT_CODE_SPAN = INK_TRAP_EXIT_CODE_CAP - INK_TRAP_EXIT_CODE_BASE,
    };

#define INK_TRAP_EVENT_MAGIC_0 ((uint8_t)'T')
#define INK_TRAP_EVENT_MAGIC_1 ((uint8_t)'R')
#define INK_TRAP_EVENT_MAGIC_2 ((uint8_t)'A')
#define INK_TRAP_EVENT_MAGIC_3 ((uint8_t)'P')

#define INK_TEST_EVENT_ENV_WIN "INK_TEST_EVENT_HANDLE"
#define INK_TEST_EVENT_ENV_POSIX "INK_TEST_EVENT_FD"

#ifdef __cplusplus
}
#endif

#endif
