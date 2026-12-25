#include "ink/target/native_provider.h"

namespace ink::test::standalone
{
    bool verifyNativeProviderHeaderStandalone() noexcept
    {
        return target::nativeProviderKindName(target::NativeProviderKind::Static) == "static" && target::nativeProviderKindName(target::NativeProviderKind::Dylib) == "dylib";
    }
} // namespace ink::test::standalone
