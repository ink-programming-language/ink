#include "ink/runtime/runtime.h"
#include "pal_internal.h"
#include "pal_utf.h"

#include <stdlib.h>
#include <string.h>

// Embed the repository's pinned third_party/utf8proc 2.9.0 (Unicode 15.1) under
// private runtime-prefixed symbols so ink_runtime stays a single self-contained
// archive and never collides with the host compiler's utf8proc linkage.
#define UTF8PROC_STATIC 1
#define utf8proc_utf8class ink_rt_utf8proc_utf8class
#define utf8proc_version ink_rt_utf8proc_version
#define utf8proc_unicode_version ink_rt_utf8proc_unicode_version
#define utf8proc_errmsg ink_rt_utf8proc_errmsg
#define utf8proc_iterate ink_rt_utf8proc_iterate
#define utf8proc_codepoint_valid ink_rt_utf8proc_codepoint_valid
#define utf8proc_encode_char ink_rt_utf8proc_encode_char
#define utf8proc_get_property ink_rt_utf8proc_get_property
#define utf8proc_decompose_char ink_rt_utf8proc_decompose_char
#define utf8proc_decompose ink_rt_utf8proc_decompose
#define utf8proc_decompose_custom ink_rt_utf8proc_decompose_custom
#define utf8proc_normalize_utf32 ink_rt_utf8proc_normalize_utf32
#define utf8proc_reencode ink_rt_utf8proc_reencode
#define utf8proc_grapheme_break_stateful ink_rt_utf8proc_grapheme_break_stateful
#define utf8proc_grapheme_break ink_rt_utf8proc_grapheme_break
#define utf8proc_tolower ink_rt_utf8proc_tolower
#define utf8proc_toupper ink_rt_utf8proc_toupper
#define utf8proc_totitle ink_rt_utf8proc_totitle
#define utf8proc_islower ink_rt_utf8proc_islower
#define utf8proc_isupper ink_rt_utf8proc_isupper
#define utf8proc_charwidth ink_rt_utf8proc_charwidth
#define utf8proc_category ink_rt_utf8proc_category
#define utf8proc_category_string ink_rt_utf8proc_category_string
#define utf8proc_map ink_rt_utf8proc_map
#define utf8proc_map_custom ink_rt_utf8proc_map_custom
#define utf8proc_NFD ink_rt_utf8proc_NFD
#define utf8proc_NFC ink_rt_utf8proc_NFC
#define utf8proc_NFKD ink_rt_utf8proc_NFKD
#define utf8proc_NFKC ink_rt_utf8proc_NFKC
#define utf8proc_NFKC_Casefold ink_rt_utf8proc_NFKC_Casefold

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4100 4127 4244 4245 4267 4389 4456 4459)
#elif defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wconversion"
#endif

#include "../../third_party/utf8proc/utf8proc.c"

#if defined(_MSC_VER)
#pragma warning(pop)
#elif defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

uint32_t __ink_unicode_category(uint32_t Cp)
{
    if (Cp > 0x10FFFFU)
    {
        return (uint32_t)UTF8PROC_CATEGORY_CN;
    }
    return (uint32_t)utf8proc_category((utf8proc_int32_t)Cp);
}

int32_t __ink_unicode_char_width(uint32_t Cp)
{
    if (Cp > 0x10FFFFU)
    {
        return 0;
    }
    return (int32_t)utf8proc_charwidth((utf8proc_int32_t)Cp);
}

uint32_t __ink_unicode_to_lower(uint32_t Cp)
{
    if (Cp > 0x10FFFFU)
    {
        return Cp;
    }
    return (uint32_t)utf8proc_tolower((utf8proc_int32_t)Cp);
}

uint32_t __ink_unicode_to_upper(uint32_t Cp)
{
    if (Cp > 0x10FFFFU)
    {
        return Cp;
    }
    return (uint32_t)utf8proc_toupper((utf8proc_int32_t)Cp);
}

uint32_t __ink_unicode_to_title(uint32_t Cp)
{
    if (Cp > 0x10FFFFU)
    {
        return Cp;
    }
    return (uint32_t)utf8proc_totitle((utf8proc_int32_t)Cp);
}

bool __ink_unicode_is_lower(uint32_t Cp)
{
    if (Cp > 0x10FFFFU)
    {
        return false;
    }
    return utf8proc_islower((utf8proc_int32_t)Cp) != 0;
}

bool __ink_unicode_is_upper(uint32_t Cp)
{
    if (Cp > 0x10FFFFU)
    {
        return false;
    }
    return utf8proc_isupper((utf8proc_int32_t)Cp) != 0;
}

bool __ink_unicode_grapheme_break(uint32_t Prev, uint32_t Next, int32_t* State)
{
    if (State == NULL)
    {
        return utf8proc_grapheme_break((utf8proc_int32_t)Prev, (utf8proc_int32_t)Next);
    }
    utf8proc_int32_t St = (utf8proc_int32_t)(*State);
    const bool Brk = utf8proc_grapheme_break_stateful((utf8proc_int32_t)Prev, (utf8proc_int32_t)Next, &St);
    *State = (int32_t)St;
    return Brk;
}

// Mode: 0 = NFC, 1 = NFD, 2 = NFKC, 3 = NFKD, 4 = CaseFold (canonical decompose + casefold + compose)
int32_t __ink_unicode_normalize(const uint8_t* Ptr, size_t Len, uint32_t Mode, uint8_t* OutBuf, size_t OutCap, size_t* OutLen)
{
    if (OutLen != NULL)
    {
        *OutLen = 0U;
    }
    if (Len == 0U)
    {
        return INK_PAL_BUF_OK;
    }
    if (Ptr == NULL || Len > (size_t)PTRDIFF_MAX)
    {
        return INK_PAL_BUF_ERR;
    }
    utf8proc_option_t Opts = UTF8PROC_STABLE;
    switch (Mode)
    {
    case 0U:
        Opts = (utf8proc_option_t)(UTF8PROC_STABLE | UTF8PROC_COMPOSE);
        break;
    case 1U:
        Opts = (utf8proc_option_t)(UTF8PROC_STABLE | UTF8PROC_DECOMPOSE);
        break;
    case 2U:
        Opts = (utf8proc_option_t)(UTF8PROC_STABLE | UTF8PROC_COMPOSE | UTF8PROC_COMPAT);
        break;
    case 3U:
        Opts = (utf8proc_option_t)(UTF8PROC_STABLE | UTF8PROC_DECOMPOSE | UTF8PROC_COMPAT);
        break;
    case 4U:
        Opts = (utf8proc_option_t)(UTF8PROC_STABLE | UTF8PROC_COMPOSE | UTF8PROC_CASEFOLD);
        break;
    default:
        return INK_PAL_BUF_ERR;
    }
    utf8proc_uint8_t* Mapped = NULL;
    const utf8proc_ssize_t ResLen = utf8proc_map((const utf8proc_uint8_t*)Ptr, (utf8proc_ssize_t)Len, &Mapped, Opts);
    if (ResLen < 0 || Mapped == NULL)
    {
        free(Mapped);
        return INK_PAL_BUF_ERR;
    }
    const int32_t Status = palCopyBytesToOut((const uint8_t*)Mapped, (size_t)ResLen, OutBuf, OutCap, OutLen);
    free(Mapped);
    return Status;
}
