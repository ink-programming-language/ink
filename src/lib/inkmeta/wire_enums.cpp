#include "wire_codec.h"

#include <iterator>
#include <utility>

namespace ink::inkmeta::wire
{
    namespace
    {
        template <typename Enum, std::size_t N>
        constexpr std::string_view enumToName(const std::pair<Enum, std::string_view> (&Table)[N], Enum Value, std::string_view Fallback) noexcept
        {
            for (const auto& Entry : Table)
            {
                if (Entry.first == Value)
                {
                    return Entry.second;
                }
            }
            return Fallback;
        }

        template <typename Enum, std::size_t N>
        constexpr std::optional<Enum> nameToEnum(const std::pair<Enum, std::string_view> (&Table)[N], std::string_view Name) noexcept
        {
            for (const auto& Entry : Table)
            {
                if (Entry.second == Name)
                {
                    return Entry.first;
                }
            }
            return std::nullopt;
        }

        constexpr std::pair<sema::BootstrapMode, std::string_view> BootstrapModeTable[] = {
            {sema::BootstrapMode::Normal, "Normal"},
            {sema::BootstrapMode::NoCore, "NoCore"},
            {sema::BootstrapMode::BuildingBuiltin, "BuildingBuiltin"},
            {sema::BootstrapMode::BuildingCore, "BuildingCore"},
            {sema::BootstrapMode::BuildingStdConcurrency, "BuildingStdConcurrency"},
        };

        constexpr std::pair<sema::ModuleDepKind, std::string_view> ModuleDepKindTable[] = {
            {sema::ModuleDepKind::ConservativeCandidate, "ConservativeCandidate"},
            {sema::ModuleDepKind::ExplicitImport, "ExplicitImport"},
            {sema::ModuleDepKind::ImplicitBuiltin, "ImplicitBuiltin"},
            {sema::ModuleDepKind::ImplicitCore, "ImplicitCore"},
            {sema::ModuleDepKind::DisambiguationProbe, "DisambiguationProbe"},
        };

        constexpr std::pair<sema::ScopeKind, std::string_view> ScopeKindTable[] = {
            {sema::ScopeKind::Prelude, "Prelude"},
            {sema::ScopeKind::ModuleRoot, "ModuleRoot"},
            {sema::ScopeKind::TemplateParams, "TemplateParams"},
            {sema::ScopeKind::BaseClause, "BaseClause"},
            {sema::ScopeKind::NominalBody, "NominalBody"},
            {sema::ScopeKind::InterfaceBody, "InterfaceBody"},
            {sema::ScopeKind::ExtendBody, "ExtendBody"},
            {sema::ScopeKind::ComptimeDeclForIter, "ComptimeDeclForIter"},
            {sema::ScopeKind::FuncParams, "FuncParams"},
            {sema::ScopeKind::LambdaParams, "LambdaParams"},
            {sema::ScopeKind::HeaderInit, "HeaderInit"},
            {sema::ScopeKind::LexicalBlock, "LexicalBlock"},
            {sema::ScopeKind::InstanceAuxiliary, "InstanceAuxiliary"},
        };

        constexpr std::pair<sema::SemDeclKind, std::string_view> SemDeclKindTable[] = {
#define INK_SEMA_DECL_KIND(Name, Spelling, ...) {sema::SemDeclKind::Name, Spelling},
#include "ink/sema/session/sem_decl_kind.def"
#undef INK_SEMA_DECL_KIND
        };

        constexpr std::pair<frontend::ast::VisibilityKind, std::string_view> VisibilityTable[] = {
            {frontend::ast::VisibilityKind::Default, "Default"},
            {frontend::ast::VisibilityKind::Public, "Public"},
            {frontend::ast::VisibilityKind::Private, "Private"},
        };

        constexpr std::pair<hir::SemTypeKind, std::string_view> SemTypeKindTable[] = {
            {hir::SemTypeKind::Void, "Void"},
            {hir::SemTypeKind::Bool, "Bool"},
            {hir::SemTypeKind::Char, "Char"},
            {hir::SemTypeKind::Int, "Int"},
            {hir::SemTypeKind::UInt, "UInt"},
            {hir::SemTypeKind::ISize, "ISize"},
            {hir::SemTypeKind::USize, "USize"},
            {hir::SemTypeKind::Float32, "Float32"},
            {hir::SemTypeKind::Float64, "Float64"},
            {hir::SemTypeKind::ComptimeInt, "ComptimeInt"},
            {hir::SemTypeKind::ComptimeFloat, "ComptimeFloat"},
            {hir::SemTypeKind::UntypedNullptr, "UntypedNullptr"},
            {hir::SemTypeKind::String, "String"},
            {hir::SemTypeKind::MetaType, "MetaType"},
            {hir::SemTypeKind::CodeFragment, "CodeFragment"},
            {hir::SemTypeKind::Pointer, "Pointer"},
            {hir::SemTypeKind::Reference, "Reference"},
            {hir::SemTypeKind::Slice, "Slice"},
            {hir::SemTypeKind::Array, "Array"},
            {hir::SemTypeKind::Tuple, "Tuple"},
            {hir::SemTypeKind::Function, "Function"},
            {hir::SemTypeKind::Nominal, "Nominal"},
            {hir::SemTypeKind::NominalInstance, "NominalInstance"},
            {hir::SemTypeKind::Closure, "Closure"},
            {hir::SemTypeKind::Error, "Error"},
        };

        constexpr std::pair<hir::TypeFlags, std::string_view> TypeFlagsTable[] = {
            {hir::TypeFlags::HasInteriorMutability, "HasInteriorMutability"},
            {hir::TypeFlags::HasTrivialDrop, "HasTrivialDrop"},
            {hir::TypeFlags::IsClass, "IsClass"},
            {hir::TypeFlags::IsComptimeOnly, "IsComptimeOnly"},
            {hir::TypeFlags::IsFfiSafe, "IsFfiSafe"},
            {hir::TypeFlags::IsInterface, "IsInterface"},
            {hir::TypeFlags::IsNonMovable, "IsNonMovable"},
            {hir::TypeFlags::IsOpaqueFfi, "IsOpaqueFfi"},
            {hir::TypeFlags::IsPlainUnion, "IsPlainUnion"},
            {hir::TypeFlags::IsUnmanaged, "IsUnmanaged"},
        };

        constexpr std::pair<hir::AbiKind, std::string_view> AbiKindTable[] = {
#define INK_ABI(Name, Display, Key, Target) {hir::AbiKind::Name, #Name},
#include "ink/hir/abi.def"
#undef INK_ABI
        };

        constexpr std::pair<frontend::ast::FuncTypeSpelling, std::string_view> FuncTypeSpellingTable[] = {
            {frontend::ast::FuncTypeSpelling::Func, "Func"},
            {frontend::ast::FuncTypeSpelling::FuncPtr, "FuncPtr"},
        };

        constexpr std::pair<hir::SynthLifecycleTag, std::string_view> SynthLifecycleTagTable[] = {
            {hir::SynthLifecycleTag::None, "None"},
            {hir::SynthLifecycleTag::DefaultCtor, "DefaultCtor"},
            {hir::SynthLifecycleTag::MemberwiseCopyCtor, "MemberwiseCopyCtor"},
            {hir::SynthLifecycleTag::MemberwiseCopyAssign, "MemberwiseCopyAssign"},
            {hir::SynthLifecycleTag::MemberwiseMoveAssign, "MemberwiseMoveAssign"},
            {hir::SynthLifecycleTag::DropInPlace, "DropInPlace"},
            {hir::SynthLifecycleTag::DynamicGlobalInit, "DynamicGlobalInit"},
        };

        constexpr std::pair<hir::InlineHintKind, std::string_view> InlineHintTable[] = {
            {hir::InlineHintKind::None, "None"},
            {hir::InlineHintKind::Hint, "Hint"},
            {hir::InlineHintKind::Always, "Always"},
            {hir::InlineHintKind::Never, "Never"},
        };

        constexpr std::pair<hir::GlobalInitKind, std::string_view> GlobalInitKindTable[] = {
            {hir::GlobalInitKind::StaticMaterialized, "StaticMaterialized"},
            {hir::GlobalInitKind::DynamicRuntime, "DynamicRuntime"},
            {hir::GlobalInitKind::ExternImport, "ExternImport"},
        };

        constexpr std::pair<sema::MachineLinkageKind, std::string_view> MachineLinkageKindTable[] = {
            {sema::MachineLinkageKind::LocalInternal, "LocalInternal"},
            {sema::MachineLinkageKind::ExternalStrong, "ExternalStrong"},
            {sema::MachineLinkageKind::ExternalDecl, "ExternalDecl"},
            {sema::MachineLinkageKind::LinkOnceOdr, "LinkOnceOdr"},
            {sema::MachineLinkageKind::AvailableExternally, "AvailableExternally"},
        };

        constexpr std::pair<sema::BuiltinAttrKind, std::string_view> BuiltinAttrKindTable[] = {
            {sema::BuiltinAttrKind::None, "None"},
            {sema::BuiltinAttrKind::Abi, "Abi"},
            {sema::BuiltinAttrKind::Repr, "Repr"},
            {sema::BuiltinAttrKind::Packed, "Packed"},
            {sema::BuiltinAttrKind::Align, "Align"},
            {sema::BuiltinAttrKind::Tag, "Tag"},
            {sema::BuiltinAttrKind::LinkImport, "LinkImport"},
            {sema::BuiltinAttrKind::LinkExport, "LinkExport"},
            {sema::BuiltinAttrKind::Virtual, "Virtual"},
            {sema::BuiltinAttrKind::Override, "Override"},
            {sema::BuiltinAttrKind::Final, "Final"},
            {sema::BuiltinAttrKind::Reflect, "Reflect"},
            {sema::BuiltinAttrKind::Inline, "Inline"},
            {sema::BuiltinAttrKind::Cold, "Cold"},
            {sema::BuiltinAttrKind::NoReturn, "NoReturn"},
            {sema::BuiltinAttrKind::Deprecated, "Deprecated"},
            {sema::BuiltinAttrKind::Allow, "Allow"},
            {sema::BuiltinAttrKind::Init, "Init"},
            {sema::BuiltinAttrKind::GlobalAllocator, "GlobalAllocator"},
            {sema::BuiltinAttrKind::NonCopyable, "NonCopyable"},
            {sema::BuiltinAttrKind::NonMovable, "NonMovable"},
            {sema::BuiltinAttrKind::Mutable, "Mutable"},
            {sema::BuiltinAttrKind::Test, "Test"},
        };

        constexpr std::pair<sema::AttrRetentionKind, std::string_view> AttrRetentionKindTable[] = {
            {sema::AttrRetentionKind::Comptime, "Comptime"},
            {sema::AttrRetentionKind::Runtime, "Runtime"},
        };

        constexpr std::pair<sema::DecoratorRoleKind, std::string_view> DecoratorRoleKindTable[] = {
            {sema::DecoratorRoleKind::StaticValidate, "StaticValidate"},
            {sema::DecoratorRoleKind::Member, "Member"},
            {sema::DecoratorRoleKind::Augment, "Augment"},
            {sema::DecoratorRoleKind::TopLevel, "TopLevel"},
            {sema::DecoratorRoleKind::Wrap, "Wrap"},
        };

        constexpr std::pair<sema::ExpansionPointKind, std::string_view> ExpansionPointKindTable[] = {
            {sema::ExpansionPointKind::Splice, "Splice"},
            {sema::ExpansionPointKind::DecoratorGen, "DecoratorGen"},
            {sema::ExpansionPointKind::PackExpansion, "PackExpansion"},
            {sema::ExpansionPointKind::ComptimeForIter, "ComptimeForIter"},
        };

        constexpr std::pair<sema::SpecialFragmentKind, std::string_view> SpecialFragmentKindTable[] = {
            {sema::SpecialFragmentKind::Normal, "Normal"},
            {sema::SpecialFragmentKind::WrapOriginal, "WrapOriginal"},
            {sema::SpecialFragmentKind::WrapOriginalCall, "WrapOriginalCall"},
            {sema::SpecialFragmentKind::WrapArgExpr, "WrapArgExpr"},
        };

        constexpr std::pair<sema::QueryKind, std::string_view> QueryKindTable[] = {
#define INK_SEMA_QUERY(Name, Shape, Label) {sema::QueryKind::Name, #Name},
#include "ink/sema/session/query_kind.def"
#undef INK_SEMA_QUERY
        };

        constexpr std::pair<sema::LookupProbeKind, std::string_view> LookupProbeKindTable[] = {
            {sema::LookupProbeKind::Name, "Name"},
            {sema::LookupProbeKind::Wildcard, "Wildcard"},
            {sema::LookupProbeKind::Directory, "Directory"},
            {sema::LookupProbeKind::ExportName, "ExportName"},
        };

        constexpr std::pair<sema::ProtocolOpKind, std::string_view> ProtocolOpKindTable[] = {
            {sema::ProtocolOpKind::CopyConstructible, "CopyConstructible"},
            {sema::ProtocolOpKind::CopyAssignable, "CopyAssignable"},
            {sema::ProtocolOpKind::HasEq, "HasEq"},
            {sema::ProtocolOpKind::HasLt, "HasLt"},
            {sema::ProtocolOpKind::HasLe, "HasLe"},
            {sema::ProtocolOpKind::HasGt, "HasGt"},
            {sema::ProtocolOpKind::HasGe, "HasGe"},
            {sema::ProtocolOpKind::MoveAssignable, "MoveAssignable"},
        };

        constexpr std::pair<core::LintOverrideLevel, std::string_view> LintOverrideLevelTable[] = {
            {core::LintOverrideLevel::Allow, "Allow"},
            {core::LintOverrideLevel::Warn, "Warn"},
            {core::LintOverrideLevel::Deny, "Deny"},
        };

        constexpr std::pair<codegen::DebugInfoLevel, std::string_view> DebugInfoLevelTable[] = {
            {codegen::DebugInfoLevel::None, "None"},
            {codegen::DebugInfoLevel::LineTablesOnly, "LineTablesOnly"},
            {codegen::DebugInfoLevel::Full, "Full"},
        };

        constexpr std::pair<core::ProgramStaticExitDesc::Group, std::string_view> StaticExitGroupTable[] = {
            {core::ProgramStaticExitDesc::Group::Allocator, "Allocator"},
            {core::ProgramStaticExitDesc::Group::Global, "Global"},
            {core::ProgramStaticExitDesc::Group::InstanceGlobal, "InstanceGlobal"},
            {core::ProgramStaticExitDesc::Group::StaticField, "StaticField"},
        };

        constexpr std::pair<sema::FileReadKind, std::string_view> FileReadKindTable[] = {
            {sema::FileReadKind::Utf8Text, "Utf8Text"},
            {sema::FileReadKind::RawBytes, "RawBytes"},
        };

        constexpr std::pair<hir::LoweredParamRole, std::string_view> LoweredParamRoleTable[] = {
            {hir::LoweredParamRole::SretPointer, "SretPointer"},
            {hir::LoweredParamRole::ClosureEnvPtr, "ClosureEnvPtr"},
            {hir::LoweredParamRole::DirectScalarOrPtr, "DirectScalarOrPtr"},
            {hir::LoweredParamRole::InRegPadding, "InRegPadding"},
            {hir::LoweredParamRole::IndirectByValPtr, "IndirectByValPtr"},
            {hir::LoweredParamRole::IndirectCallerCopyPtr, "IndirectCallerCopyPtr"},
            {hir::LoweredParamRole::IndirectOwnedParamPtr, "IndirectOwnedParamPtr"},
            {hir::LoweredParamRole::IndirectTransferParamPtr, "IndirectTransferParamPtr"},
            {hir::LoweredParamRole::DirectAggregate, "DirectAggregate"},
            {hir::LoweredParamRole::DirectInRegHvaAggregate, "DirectInRegHvaAggregate"},
            {hir::LoweredParamRole::ExpandedStackAggregate, "ExpandedStackAggregate"},
        };

        constexpr std::pair<hir::LoweredReturnRole, std::string_view> LoweredReturnRoleTable[] = {
            {hir::LoweredReturnRole::Void, "Void"},
            {hir::LoweredReturnRole::DirectScalarOrPtr, "DirectScalarOrPtr"},
            {hir::LoweredReturnRole::DirectAggregate, "DirectAggregate"},
            {hir::LoweredReturnRole::IndirectSret, "IndirectSret"},
        };

        constexpr std::pair<hir::PhysicalType::Kind, std::string_view> PhysicalTypeKindTable[] = {
            {hir::PhysicalType::Kind::Void, "Void"},
            {hir::PhysicalType::Kind::Integer, "Integer"},
            {hir::PhysicalType::Kind::Float, "Float"},
            {hir::PhysicalType::Kind::Pointer, "Pointer"},
            {hir::PhysicalType::Kind::Vector, "Vector"},
            {hir::PhysicalType::Kind::Array, "Array"},
            {hir::PhysicalType::Kind::Aggregate, "Aggregate"},
            {hir::PhysicalType::Kind::Storage, "Storage"},
        };

        constexpr std::pair<core::DiagnosticArgumentName, std::string_view> DiagnosticArgumentNameTable[] = {
#define INK_DIAGNOSTIC_ARGUMENT_NAME(Item) {core::DiagnosticArgumentName::Item, #Item},
#include "ink/core/diagnostic/diagnostic_argument_name.def"
#undef INK_DIAGNOSTIC_ARGUMENT_NAME
        };

        static_assert(std::size(BuiltinAttrKindTable) == static_cast<std::size_t>(sema::BuiltinAttrKind::Count));
        static_assert(std::size(ProtocolOpKindTable) == static_cast<std::size_t>(sema::ProtocolOpKind::Count));
    } // namespace

    std::string_view bootstrapModeName(sema::BootstrapMode Mode) noexcept
    {
        return enumToName(BootstrapModeTable, Mode, "Normal");
    }

    std::optional<sema::BootstrapMode> parseBootstrapMode(std::string_view Name) noexcept
    {
        return nameToEnum(BootstrapModeTable, Name);
    }

    std::string_view artifactKindName(CompanionArtifactKind Kind) noexcept
    {
        return companionArtifactKindName(Kind);
    }

    std::string_view nativeProviderKindWireName(target::NativeProviderKind Kind) noexcept
    {
        return inkmeta::nativeProviderKindWireName(Kind);
    }

    std::optional<target::NativeProviderKind> parseNativeProviderKindWire(std::string_view Name) noexcept
    {
        return inkmeta::parseNativeProviderKindWire(Name);
    }

    std::string_view moduleDepKindName(sema::ModuleDepKind Kind) noexcept
    {
        return enumToName(ModuleDepKindTable, Kind, "ExplicitImport");
    }

    std::optional<sema::ModuleDepKind> parseModuleDepKind(std::string_view Name) noexcept
    {
        return nameToEnum(ModuleDepKindTable, Name);
    }

    std::string_view scopeKindName(sema::ScopeKind Kind) noexcept
    {
        return enumToName(ScopeKindTable, Kind, "LexicalBlock");
    }

    std::optional<sema::ScopeKind> parseScopeKind(std::string_view Name) noexcept
    {
        return nameToEnum(ScopeKindTable, Name);
    }

    std::string_view semDeclKindName(sema::SemDeclKind Kind) noexcept
    {
        return enumToName(SemDeclKindTable, Kind, "Function");
    }

    std::optional<sema::SemDeclKind> parseSemDeclKind(std::string_view Name) noexcept
    {
        return nameToEnum(SemDeclKindTable, Name);
    }

    std::string_view visibilityWireName(frontend::ast::VisibilityKind Kind) noexcept
    {
        return enumToName(VisibilityTable, Kind, "Default");
    }

    std::optional<frontend::ast::VisibilityKind> parseVisibilityWire(std::string_view Name) noexcept
    {
        return nameToEnum(VisibilityTable, Name);
    }

    std::string_view semTypeKindName(hir::SemTypeKind Kind) noexcept
    {
        return enumToName(SemTypeKindTable, Kind, "Error");
    }

    std::optional<hir::SemTypeKind> parseSemTypeKind(std::string_view Name) noexcept
    {
        return nameToEnum(SemTypeKindTable, Name);
    }

    std::vector<std::string_view> typeFlagsNames(hir::TypeFlags Flags)
    {
        std::vector<std::string_view> Out;
        for (const auto& Entry : TypeFlagsTable)
        {
            if (hir::hasTypeFlag(Flags, Entry.first))
            {
                Out.push_back(Entry.second);
            }
        }
        return Out;
    }

    std::optional<hir::TypeFlags> parseTypeFlagName(std::string_view Name) noexcept
    {
        return nameToEnum(TypeFlagsTable, Name);
    }

    std::string_view abiKindWireName(hir::AbiKind Kind) noexcept
    {
        return enumToName(AbiKindTable, Kind, "Ink");
    }

    std::optional<hir::AbiKind> parseAbiKindWire(std::string_view Name) noexcept
    {
        return nameToEnum(AbiKindTable, Name);
    }

    std::string_view funcTypeSpellingName(frontend::ast::FuncTypeSpelling Spelling) noexcept
    {
        return enumToName(FuncTypeSpellingTable, Spelling, "Func");
    }

    std::optional<frontend::ast::FuncTypeSpelling> parseFuncTypeSpelling(std::string_view Name) noexcept
    {
        return nameToEnum(FuncTypeSpellingTable, Name);
    }

    std::string_view codeSlotKindWireName(frontend::ast::CodeSlotKind Kind) noexcept
    {
        const auto Index = static_cast<std::size_t>(Kind);
        return Index < frontend::ast::CodeSlotKindCount ? frontend::ast::CodeSlotKindNames[Index] : "Expr";
    }

    std::optional<frontend::ast::CodeSlotKind> parseCodeSlotKindWire(std::string_view Name) noexcept
    {
        for (std::size_t I = 0U; I < frontend::ast::CodeSlotKindCount; ++I)
        {
            if (frontend::ast::CodeSlotKindNames[I] == Name)
            {
                return static_cast<frontend::ast::CodeSlotKind>(I);
            }
        }
        return std::nullopt;
    }

    std::string_view synthLifecycleTagWireName(hir::SynthLifecycleTag Tag) noexcept
    {
        return enumToName(SynthLifecycleTagTable, Tag, "None");
    }

    std::optional<hir::SynthLifecycleTag> parseSynthLifecycleTagWire(std::string_view Name) noexcept
    {
        return nameToEnum(SynthLifecycleTagTable, Name);
    }

    std::string_view inlineHintWireName(hir::InlineHintKind Hint) noexcept
    {
        return enumToName(InlineHintTable, Hint, "None");
    }

    std::optional<hir::InlineHintKind> parseInlineHintWire(std::string_view Name) noexcept
    {
        return nameToEnum(InlineHintTable, Name);
    }

    std::string_view globalInitKindName(hir::GlobalInitKind Kind) noexcept
    {
        return enumToName(GlobalInitKindTable, Kind, "StaticMaterialized");
    }

    std::optional<hir::GlobalInitKind> parseGlobalInitKind(std::string_view Name) noexcept
    {
        return nameToEnum(GlobalInitKindTable, Name);
    }

    std::string_view machineLinkageKindName(sema::MachineLinkageKind Kind) noexcept
    {
        return enumToName(MachineLinkageKindTable, Kind, "LocalInternal");
    }

    std::optional<sema::MachineLinkageKind> parseMachineLinkageKind(std::string_view Name) noexcept
    {
        return nameToEnum(MachineLinkageKindTable, Name);
    }

    std::string_view builtinAttrKindName(sema::BuiltinAttrKind Kind) noexcept
    {
        return enumToName(BuiltinAttrKindTable, Kind, "None");
    }

    std::optional<sema::BuiltinAttrKind> parseBuiltinAttrKind(std::string_view Name) noexcept
    {
        return nameToEnum(BuiltinAttrKindTable, Name);
    }

    std::string_view attrRetentionKindName(sema::AttrRetentionKind Kind) noexcept
    {
        return enumToName(AttrRetentionKindTable, Kind, "Comptime");
    }

    std::optional<sema::AttrRetentionKind> parseAttrRetentionKind(std::string_view Name) noexcept
    {
        return nameToEnum(AttrRetentionKindTable, Name);
    }

    std::string_view decoratorRoleKindName(sema::DecoratorRoleKind Kind) noexcept
    {
        return enumToName(DecoratorRoleKindTable, Kind, "StaticValidate");
    }

    std::optional<sema::DecoratorRoleKind> parseDecoratorRoleKind(std::string_view Name) noexcept
    {
        return nameToEnum(DecoratorRoleKindTable, Name);
    }

    std::string_view wellKnownItemKindName(sema::WellKnownItemKind Kind) noexcept
    {
        static constexpr std::string_view Names[] = {
#define INK_WELL_KNOWN_ITEM(Name) #Name,
#include "ink/sema/session/well_known_item_kinds.def"
#undef INK_WELL_KNOWN_ITEM
        };
        static_assert(std::size(Names) == static_cast<std::size_t>(sema::WellKnownItemKind::Count));
        const auto Index = static_cast<std::size_t>(Kind);
        return Index < std::size(Names) ? Names[Index] : "";
    }

    std::optional<sema::WellKnownItemKind> parseWellKnownItemKind(std::string_view Name) noexcept
    {
        for (std::size_t I = 0U; I < static_cast<std::size_t>(sema::WellKnownItemKind::Count); ++I)
        {
            const auto Kind = static_cast<sema::WellKnownItemKind>(I);
            if (wellKnownItemKindName(Kind) == Name)
            {
                return Kind;
            }
        }
        return std::nullopt;
    }

    std::string_view expansionPointKindName(sema::ExpansionPointKind Kind) noexcept
    {
        return enumToName(ExpansionPointKindTable, Kind, "Splice");
    }

    std::optional<sema::ExpansionPointKind> parseExpansionPointKind(std::string_view Name) noexcept
    {
        return nameToEnum(ExpansionPointKindTable, Name);
    }

    std::string_view specialFragmentKindName(sema::SpecialFragmentKind Kind) noexcept
    {
        return enumToName(SpecialFragmentKindTable, Kind, "Normal");
    }

    std::optional<sema::SpecialFragmentKind> parseSpecialFragmentKind(std::string_view Name) noexcept
    {
        return nameToEnum(SpecialFragmentKindTable, Name);
    }

    std::string_view queryKindName(sema::QueryKind Kind) noexcept
    {
        return enumToName(QueryKindTable, Kind, "DeclSignature");
    }

    std::optional<sema::QueryKind> parseQueryKind(std::string_view Name) noexcept
    {
        return nameToEnum(QueryKindTable, Name);
    }

    std::string_view lookupProbeKindName(sema::LookupProbeKind Kind) noexcept
    {
        return enumToName(LookupProbeKindTable, Kind, "Name");
    }

    std::optional<sema::LookupProbeKind> parseLookupProbeKind(std::string_view Name) noexcept
    {
        return nameToEnum(LookupProbeKindTable, Name);
    }

    std::string_view protocolOpKindName(sema::ProtocolOpKind Kind) noexcept
    {
        return enumToName(ProtocolOpKindTable, Kind, "CopyConstructible");
    }

    std::optional<sema::ProtocolOpKind> parseProtocolOpKind(std::string_view Name) noexcept
    {
        return nameToEnum(ProtocolOpKindTable, Name);
    }

    std::string_view lintOverrideLevelName(core::LintOverrideLevel Level) noexcept
    {
        return enumToName(LintOverrideLevelTable, Level, "Warn");
    }

    std::optional<core::LintOverrideLevel> parseLintOverrideLevel(std::string_view Name) noexcept
    {
        return nameToEnum(LintOverrideLevelTable, Name);
    }

    std::string_view debugInfoLevelName(codegen::DebugInfoLevel Level) noexcept
    {
        return enumToName(DebugInfoLevelTable, Level, "None");
    }

    std::optional<codegen::DebugInfoLevel> parseDebugInfoLevel(std::string_view Name) noexcept
    {
        return nameToEnum(DebugInfoLevelTable, Name);
    }

    std::string_view optLevelName(codegen::CodeGenOptLevel Level) noexcept
    {
        const std::string_view Name = codegen::codeGenOptLevelName(Level);
        return Name.empty() ? std::string_view("O0") : Name;
    }

    std::string_view relocModelName(codegen::RelocModelKind Kind, const target::TargetContext& Target) noexcept
    {
        const std::string_view Name = codegen::relocModelKindName(codegen::resolveDefaultRelocModel(Kind, Target));
        return Name.empty() ? std::string_view("pic") : Name;
    }

    std::string_view codeModelName(codegen::CodeModelKind Kind) noexcept
    {
        const std::string_view Name = codegen::codeModelKindName(Kind);
        return Name.empty() ? std::string_view("default") : Name;
    }

    std::string_view staticExitGroupName(core::ProgramStaticExitDesc::Group Group) noexcept
    {
        return enumToName(StaticExitGroupTable, Group, "Global");
    }

    std::optional<core::ProgramStaticExitDesc::Group> parseStaticExitGroup(std::string_view Name) noexcept
    {
        return nameToEnum(StaticExitGroupTable, Name);
    }

    std::string_view fileReadKindName(sema::FileReadKind Kind) noexcept
    {
        return enumToName(FileReadKindTable, Kind, "Utf8Text");
    }

    std::optional<sema::FileReadKind> parseFileReadKind(std::string_view Name) noexcept
    {
        return nameToEnum(FileReadKindTable, Name);
    }

    std::string_view loweredParamRoleName(hir::LoweredParamRole Role) noexcept
    {
        return enumToName(LoweredParamRoleTable, Role, "DirectScalarOrPtr");
    }

    std::optional<hir::LoweredParamRole> parseLoweredParamRole(std::string_view Name) noexcept
    {
        return nameToEnum(LoweredParamRoleTable, Name);
    }

    std::string_view loweredReturnRoleName(hir::LoweredReturnRole Role) noexcept
    {
        return enumToName(LoweredReturnRoleTable, Role, "Void");
    }

    std::optional<hir::LoweredReturnRole> parseLoweredReturnRole(std::string_view Name) noexcept
    {
        return nameToEnum(LoweredReturnRoleTable, Name);
    }

    std::string_view physicalTypeKindName(hir::PhysicalType::Kind Form) noexcept
    {
        return enumToName(PhysicalTypeKindTable, Form, "Void");
    }

    std::optional<hir::PhysicalType::Kind> parsePhysicalTypeKind(std::string_view Name) noexcept
    {
        return nameToEnum(PhysicalTypeKindTable, Name);
    }

    std::string_view diagnosticRelatedKindName(core::DiagnosticRelatedKind Kind) noexcept
    {
        return core::diagnosticRelatedKindName(Kind);
    }

    std::optional<core::DiagnosticRelatedKind> parseDiagnosticRelatedKind(std::string_view Name) noexcept
    {
        return core::parseDiagnosticRelatedKind(Name);
    }

    std::optional<core::DiagnosticArgumentName> parseDiagnosticArgumentName(std::string_view Name) noexcept
    {
        return nameToEnum(DiagnosticArgumentNameTable, Name);
    }
} // namespace ink::inkmeta::wire
