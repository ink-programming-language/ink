#ifndef INK_CORE_SUPPORT_PROGRAM_STARTUP_H
#define INK_CORE_SUPPORT_PROGRAM_STARTUP_H

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ink::core
{
    struct ProgramInitHookDesc
    {
            std::string CanonicalModulePath;
            std::string MangledHookSymbol;
            std::int64_t Priority = 0;
            std::uint32_t ExpandedOrder = 0;

            bool operator==(const ProgramInitHookDesc& Other) const = default;
    };

    struct ProgramModuleDynamicInitDesc
    {
            std::string CanonicalModulePath;
            std::string MangledModuleDynamicInitSymbol;

            bool operator==(const ProgramModuleDynamicInitDesc& Other) const = default;
    };

    struct ProgramModuleDepDesc
    {
            std::string FromModulePath;
            std::string ToModulePath;

            bool operator==(const ProgramModuleDepDesc& Other) const = default;
    };

    struct ProgramInstanceActionDesc
    {
            std::uint32_t ExpandedOrder = 0;
            std::string MangledActionSymbol;
            std::optional<std::int64_t> Priority;
            std::vector<std::uint8_t> TargetDeclKey;

            bool operator==(const ProgramInstanceActionDesc& Other) const = default;
    };

    struct ProgramInstanceStartupDesc
    {
            std::string CanonicalModulePath;
            std::vector<std::uint8_t> HostPathBytes;
            std::vector<ProgramInstanceActionDesc> Actions;

            bool operator==(const ProgramInstanceStartupDesc& Other) const = default;
    };

    struct ProgramStaticExitDesc
    {
            enum class Group : std::uint8_t
            {
                Allocator,
                Global,
                InstanceGlobal,
                StaticField,
            };

            std::vector<std::uint8_t> StorageKey;
            std::string CanonicalModulePath;
            Group OrderGroup = Group::Global;
            std::vector<std::uint8_t> OwnerPath;
            std::uint32_t Ordinal = 0;
            std::string StorageSymbol;
            std::string DropSymbol;

            bool operator==(const ProgramStaticExitDesc& Other) const = default;
    };
} // namespace ink::core

#endif
