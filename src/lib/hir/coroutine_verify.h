#ifndef INK_LIB_HIR_COROUTINE_VERIFY_H
#define INK_LIB_HIR_COROUTINE_VERIFY_H

namespace ink::hir
{
    struct HirFuncBody;
    class TypeTable;

    // Check the frozen evaluation graph before publishing it. Metadata
    // references are not roots and cannot make a detached expression valid.
    bool verifyCoroutinePlan(const HirFuncBody& Body, const TypeTable& Types);
} // namespace ink::hir

#endif
