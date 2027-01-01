#include "ink/runtime/runtime.h"
#include "os_sync.h"
#include "pal_internal.h"

#include <stdlib.h>

#if defined(_WIN32)
enum
{
    INK_BCRYPT_USE_SYSTEM_PREFERRED_RNG = 0x00000002UL,
};

typedef LONG(WINAPI* InkBCryptGenRandomFn)(void*, PUCHAR, ULONG, ULONG);
typedef BOOLEAN(WINAPI* InkRtlGenRandomFn)(PVOID, ULONG);

static InkOsOnce WinRngOnce = INK_OS_ONCE_INIT;
static InkBCryptGenRandomFn BcryptGenRandom = NULL;
static InkRtlGenRandomFn RtlGenRandomFn = NULL;

static void initWinRng(void)
{
    HMODULE Bcrypt = palLoadSystemLibrary(L"bcrypt.dll");
    if (Bcrypt != NULL)
    {
        BcryptGenRandom = (InkBCryptGenRandomFn)(void*)GetProcAddress(Bcrypt, "BCryptGenRandom");
        if (BcryptGenRandom == NULL)
        {
            FreeLibrary(Bcrypt);
        }
    }
    if (BcryptGenRandom == NULL)
    {
        HMODULE Adv = palLoadSystemLibrary(L"advapi32.dll");
        if (Adv != NULL)
        {
            RtlGenRandomFn = (InkRtlGenRandomFn)(void*)GetProcAddress(Adv, "SystemFunction036");
            if (RtlGenRandomFn == NULL)
            {
                FreeLibrary(Adv);
            }
        }
    }
}
#elif !defined(__APPLE__)
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#endif

bool __ink_rand_os_bytes(uint8_t* Buf, size_t Len)
{
    if (Len == 0U)
    {
        return true;
    }
    if (Buf == NULL)
    {
        return false;
    }
#if defined(_WIN32)
    osCallOnce(&WinRngOnce, initWinRng);
    size_t Off = 0U;
    while (Off < Len)
    {
        const ULONG Chunk = (Len - Off) > 0x7FFFFFFFU ? 0x7FFFFFFFU : (ULONG)(Len - Off);
        if (BcryptGenRandom != NULL)
        {
            if (BcryptGenRandom(NULL, Buf + Off, Chunk, INK_BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
            {
                return false;
            }
        }
        else if (RtlGenRandomFn != NULL)
        {
            if (!RtlGenRandomFn(Buf + Off, Chunk))
            {
                return false;
            }
        }
        else
        {
            return false;
        }
        Off += (size_t)Chunk;
    }
    return true;
#elif defined(__APPLE__)
    arc4random_buf(Buf, Len);
    return true;
#else
    size_t Off = 0U;
#if defined(__linux__) && defined(SYS_getrandom)
    while (Off < Len)
    {
        const long Res = syscall(SYS_getrandom, Buf + Off, Len - Off, 0U);
        if (Res > 0)
        {
            Off += (size_t)Res;
            continue;
        }
        if (Res < 0 && errno == EINTR)
        {
            continue;
        }
        break;
    }
    if (Off == Len)
    {
        return true;
    }
#endif
#if defined(O_CLOEXEC)
    const int Fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
#else
    const int Fd = open("/dev/urandom", O_RDONLY);
    if (Fd >= 0)
    {
        palSetCloexec(Fd);
    }
#endif
    if (Fd < 0)
    {
        return false;
    }
    while (Off < Len)
    {
        const ssize_t Res = read(Fd, Buf + Off, Len - Off);
        if (Res < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            close(Fd);
            return false;
        }
        if (Res == 0)
        {
            close(Fd);
            return false;
        }
        Off += (size_t)Res;
    }
    close(Fd);
    return true;
#endif
}

static InkOsOnce SeedOnce = INK_OS_ONCE_INIT;
static uint64_t ProcessSeed = 0ULL;

static void initProcessSeed(void)
{
    uint64_t Value = 0ULL;
    if (!__ink_rand_os_bytes((uint8_t*)&Value, sizeof(Value)))
    {
        Value = osMonotonicNowNs() ^ 0x9E3779B97F4A7C15ULL ^ (uint64_t)(uintptr_t)&SeedOnce;
    }
    ProcessSeed = Value;
}

uint64_t __ink_rand_seed_u64(void)
{
    osCallOnce(&SeedOnce, initProcessSeed);
    return ProcessSeed;
}
