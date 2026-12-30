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

#define INK_STATIC_TAG (SIZE_MAX ^ (SIZE_MAX >> 1U))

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
