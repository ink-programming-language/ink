#include "ink/inkmeta/build_types.h"

namespace ink::test::standalone
{
    constexpr bool compareStartupManifests()
    {
        inkmeta::PackageStartupManifest Manifest;
        if (Manifest != inkmeta::PackageStartupManifest{})
        {
            return false;
        }
        Manifest.InitHooks.push_back({"m", "hook", -1, 2U});
        Manifest.ModuleDynamicInits.push_back({"m", "init"});
        Manifest.ModuleDependencies.push_back({"m", "n"});
        Manifest.InstanceStartups.push_back({"m", {1U}, {{0U, "action", 1}}});
        Manifest.StaticExits.emplace_back();
        auto Copy = Manifest;
        if (Manifest != Copy)
        {
            return false;
        }
        Copy.InstanceStartups[0].Actions[0].Priority = 2;
        return Manifest != Copy;
    }

    static_assert(compareStartupManifests());

    std::size_t verifyBuildTypesHeaderStandalone()
    {
        inkmeta::BackendBuildKey Key;
        return Key.canonicalDigest().size();
    }
} // namespace ink::test::standalone
