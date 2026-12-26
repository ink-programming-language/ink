#ifndef INK_LIB_TOOLCHAIN_DRIVER_BYTE_RANGE_H
#define INK_LIB_TOOLCHAIN_DRIVER_BYTE_RANGE_H

#include "ink/core/source/source_manager.h"

#include <sstream>

namespace ink::toolchain::driver
{
    inline void appendByteRange(std::ostringstream& Out, const core::SourceBuffer& Buffer, core::SourceRange Span)
    {
        const auto Begin = Span.getBegin().getByteOffset();
        const auto End = Span.getEnd().getByteOffset();
        const auto FirstLine = Buffer.lineNumber(Begin);
        const auto LastLine = Buffer.lineNumber(End);
        Out << "@" << FirstLine << ":" << Buffer.byteColumn(FirstLine, Begin) << ".." << LastLine << ":" << Buffer.byteColumn(LastLine, End);
    }
} // namespace ink::toolchain::driver

#endif
