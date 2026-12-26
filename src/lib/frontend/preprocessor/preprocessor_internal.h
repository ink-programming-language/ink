#ifndef INK_LIB_FRONTEND_PREPROCESSOR_PREPROCESSOR_INTERNAL_H
#define INK_LIB_FRONTEND_PREPROCESSOR_PREPROCESSOR_INTERNAL_H

namespace ink::frontend::preprocessor::detail
{
    template <typename... Functions>
    struct Overloaded : Functions...
    {
            using Functions::operator()...;
    };
} // namespace ink::frontend::preprocessor::detail

#endif
