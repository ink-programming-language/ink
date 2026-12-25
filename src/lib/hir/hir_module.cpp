#include "ink/hir/hir_module.h"

#include "ink/core/support/core_define.h"

#include <utility>

namespace ink::hir
{
    HirModule::HirModule(std::uint32_t ModuleId, std::string CanonicalPath)
        : ModuleIndex(ModuleId),
          CanonicalModulePath(std::move(CanonicalPath))
    {
    }

    std::uint32_t HirModule::moduleId() const noexcept
    {
        return ModuleIndex;
    }

    std::string_view HirModule::canonicalPath() const noexcept
    {
        return CanonicalModulePath;
    }

    void HirModule::addConcreteFunction(const HirFuncBody* Body)
    {
        INK_CHECK(Body != nullptr && Body->IsFinalized);
        Functions.push_back(Body);
    }

    void HirModule::addGlobalVar(const HirGlobalVar& Global)
    {
        Globals.push_back(Global);
    }

    void HirModule::addDynamicInitEntry(const HirDynamicInitEntry& Entry)
    {
        DynamicInitEntries.push_back(Entry);
    }

    void HirModule::addInitHook(const HirInitHookEntry& Hook)
    {
        InitHooks.push_back(Hook);
    }

    void HirModule::addEmittedNominalType(TypeId ConcreteType)
    {
        NominalTypes.push_back(ConcreteType);
    }

    std::span<const HirFuncBody* const> HirModule::functions() const noexcept
    {
        return Functions;
    }

    std::span<const HirGlobalVar> HirModule::globals() const noexcept
    {
        return Globals;
    }

    std::span<const HirDynamicInitEntry> HirModule::dynamicInitEntries() const noexcept
    {
        return DynamicInitEntries;
    }

    std::span<const HirInitHookEntry> HirModule::initHooks() const noexcept
    {
        return InitHooks;
    }

    std::span<const TypeId> HirModule::nominalTypes() const noexcept
    {
        return NominalTypes;
    }
} // namespace ink::hir
