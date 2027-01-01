#ifndef INK_TESTCASE_CODEGEN_RUNTIME_VALUES_H
#define INK_TESTCASE_CODEGEN_RUNTIME_VALUES_H

#include <stddef.h>
#include <stdint.h>

typedef struct InkString
{
        const uint8_t* Ptr;
        size_t TaggedLen;
} InkString;

enum InkRuntimeTrap
{
#define INK_HIR_TRAP(Name, Code, Spelling) InkTrap##Name = Code,
#include "../../include/ink/hir/hir_expr_kinds.def"
#undef INK_HIR_TRAP
};

#define INK_STATIC_TAG ((size_t)1U << (sizeof(size_t) * 8U - 1U))
#define INK_INLINE_TAG ((size_t)1U << (sizeof(size_t) * 8U - 2U))
#define INK_TAG_MASK (INK_STATIC_TAG | INK_INLINE_TAG)
#define INK_LEN_MASK (INK_INLINE_TAG - 1U)
#define INK_INLINE_MAX (sizeof(InkString) - 2U)
#define INK_INLINE_LEN_SHIFT ((sizeof(size_t) - 1U) * 8U)

static inline int inkTestStringIsInline(const InkString* S)
{
    return S != NULL && (S->TaggedLen & INK_INLINE_TAG) != 0U;
}

static inline size_t inkTestStringLen(const InkString* S)
{
    if (S == NULL)
    {
        return 0U;
    }
    if ((S->TaggedLen & INK_INLINE_TAG) != 0U)
    {
        return (S->TaggedLen >> INK_INLINE_LEN_SHIFT) & 0x3FU;
    }
    return S->TaggedLen & INK_LEN_MASK;
}

static inline const uint8_t* inkTestStringData(const InkString* S)
{
    if (S == NULL)
    {
        return NULL;
    }
    if ((S->TaggedLen & INK_INLINE_TAG) != 0U)
    {
        return (const uint8_t*)S;
    }
    return S->Ptr;
}

#ifdef __cplusplus
extern "C"
{
#endif

    void __ink_f32_to_string(InkString* Out, float Value);
    void __ink_f64_to_string(InkString* Out, double Value);
    void* __ink_heap_alloc(size_t Size, size_t Align);
    void __ink_heap_free(void* Ptr, size_t Size, size_t Align);
#if defined(__cplusplus)
    [[noreturn]]
#elif defined(_MSC_VER)
__declspec(noreturn)
#else
_Noreturn
#endif
    void
    __ink_trap(uint32_t Code);

    void __ink_register_global_dtor(void* Object, void (*Drop)(void*));
    void __ink_string_copy(InkString* Out, const InkString* Source);
    void __ink_string_concat(InkString* Out, const InkString* Left, const InkString* Right);
    void __ink_string_from_utf8(InkString* Out, const uint8_t* Ptr, size_t Length);
    void __ink_string_free(const InkString* Value);

#ifdef __cplusplus
}
#endif

#endif
