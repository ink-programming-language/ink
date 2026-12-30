#include "wire_codec.h"

#include "ink/core/support/enum_codec.h"

#include <iterator>

namespace ink::inkmeta::wire
{
    namespace
    {
        constexpr core::EnumEntry<sema::BootstrapMode> BootstrapModeTable[] = {
            {sema::BootstrapMode::Normal, "Normal"},
            {sema::BootstrapMode::NoCore, "NoCore"},
            {sema::BootstrapMode::BuildingBuiltin, "BuildingBuiltin"},
            {sema::BootstrapMode::BuildingCore, "BuildingCore"},
            {sema::BootstrapMode::BuildingStdConcurrency, "BuildingStdConcurrency"},
        };

        constexpr core::EnumEntry<sema::ModuleDepKind> ModuleDepKindTable[] = {
            {sema::ModuleDepKind::ConservativeCandidate, "ConservativeCandidate"},
            {sema::ModuleDepKind::ExplicitImport, "ExplicitImport"},
            {sema::ModuleDepKind::ImplicitBuiltin, "ImplicitBuiltin"},
            {sema::ModuleDepKind::ImplicitCore, "ImplicitCore"},
            {sema::ModuleDepKind::DisambiguationProbe, "DisambiguationProbe"},
        };

        constexpr core::EnumEntry<sema::ScopeKind> ScopeKindTable[] = {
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

        constexpr core::EnumEntry<sema::SemDeclKind> SemDeclKindTable[] = {
#define INK_SEMA_DECL_KIND(Name, Spelling, ...) {sema::SemDeclKind::Name, Spelling},
#include "ink/sema/session/sem_decl_kind.def"
#undef INK_SEMA_DECL_KIND
        };

        constexpr core::EnumEntry<frontend::ast::VisibilityKind> VisibilityTable[] = {
            {frontend::ast::VisibilityKind::Default, "Default"},
            {frontend::ast::VisibilityKind::Public, "Public"},
            {frontend::ast::VisibilityKind::Private, "Private"},
        };

        constexpr core::EnumEntry<hir::SemTypeKind> SemTypeKindTable[] = {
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

        constexpr core::EnumEntry<hir::TypeFlags> TypeFlagsTable[] = {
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

        constexpr core::EnumEntry<hir::AbiKind> AbiKindTable[] = {
#define INK_ABI(Name, Display, Key, Target) {hir::AbiKind::Name, #Name},
#include "ink/hir/abi.def"
#undef INK_ABI
        };

        constexpr core::EnumEntry<frontend::ast::FuncTypeSpelling> FuncTypeSpellingTable[] = {
            {frontend::ast::FuncTypeSpelling::Func, "Func"},
            {frontend::ast::FuncTypeSpelling::FuncPtr, "FuncPtr"},
        };

        constexpr core::EnumEntry<hir::SynthLifecycleTag> SynthLifecycleTagTable[] = {
            {hir::SynthLifecycleTag::None, "None"},
            {hir::SynthLifecycleTag::DefaultCtor, "DefaultCtor"},
            {hir::SynthLifecycleTag::MemberwiseCopyCtor, "MemberwiseCopyCtor"},
            {hir::SynthLifecycleTag::MemberwiseCopyAssign, "MemberwiseCopyAssign"},
            {hir::SynthLifecycleTag::MemberwiseMoveAssign, "MemberwiseMoveAssign"},
            {hir::SynthLifecycleTag::DropInPlace, "DropInPlace"},
            {hir::SynthLifecycleTag::DynamicGlobalInit, "DynamicGlobalInit"},
        };

        constexpr core::EnumEntry<hir::InlineHintKind> InlineHintTable[] = {
            {hir::InlineHintKind::None, "None"},
            {hir::InlineHintKind::Hint, "Hint"},
            {hir::InlineHintKind::Always, "Always"},
            {hir::InlineHintKind::Never, "Never"},
        };

        constexpr core::EnumEntry<hir::GlobalInitKind> GlobalInitKindTable[] = {
            {hir::GlobalInitKind::StaticMaterialized, "StaticMaterialized"},
            {hir::GlobalInitKind::DynamicRuntime, "DynamicRuntime"},
            {hir::GlobalInitKind::ExternImport, "ExternImport"},
        };

        constexpr core::EnumEntry<sema::MachineLinkageKind> MachineLinkageKindTable[] = {
            {sema::MachineLinkageKind::LocalInternal, "LocalInternal"},
            {sema::MachineLinkageKind::ExternalStrong, "ExternalStrong"},
            {sema::MachineLinkageKind::ExternalDecl, "ExternalDecl"},
            {sema::MachineLinkageKind::LinkOnceOdr, "LinkOnceOdr"},
            {sema::MachineLinkageKind::AvailableExternally, "AvailableExternally"},
        };

        constexpr core::EnumEntry<sema::BuiltinAttrKind> BuiltinAttrKindTable[] = {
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

        constexpr core::EnumEntry<sema::AttrRetentionKind> AttrRetentionKindTable[] = {
            {sema::AttrRetentionKind::Comptime, "Comptime"},
            {sema::AttrRetentionKind::Runtime, "Runtime"},
        };

        constexpr core::EnumEntry<sema::DecoratorRoleKind> DecoratorRoleKindTable[] = {
            {sema::DecoratorRoleKind::StaticValidate, "StaticValidate"},
            {sema::DecoratorRoleKind::Member, "Member"},
            {sema::DecoratorRoleKind::Augment, "Augment"},
            {sema::DecoratorRoleKind::TopLevel, "TopLevel"},
            {sema::DecoratorRoleKind::Wrap, "Wrap"},
        };

        constexpr core::EnumEntry<sema::WellKnownItemKind> WellKnownItemKindTable[] = {
#define INK_WELL_KNOWN_ITEM(Name) {sema::WellKnownItemKind::Name, #Name},
#include "ink/sema/session/well_known_item_kinds.def"
#undef INK_WELL_KNOWN_ITEM
        };

        constexpr core::EnumEntry<sema::ExpansionPointKind> ExpansionPointKindTable[] = {
            {sema::ExpansionPointKind::Splice, "Splice"},
            {sema::ExpansionPointKind::DecoratorGen, "DecoratorGen"},
            {sema::ExpansionPointKind::PackExpansion, "PackExpansion"},
            {sema::ExpansionPointKind::ComptimeForIter, "ComptimeForIter"},
        };

        constexpr core::EnumEntry<sema::SpecialFragmentKind> SpecialFragmentKindTable[] = {
            {sema::SpecialFragmentKind::Normal, "Normal"},
            {sema::SpecialFragmentKind::WrapOriginal, "WrapOriginal"},
            {sema::SpecialFragmentKind::WrapOriginalCall, "WrapOriginalCall"},
            {sema::SpecialFragmentKind::WrapArgExpr, "WrapArgExpr"},
        };

        constexpr core::EnumEntry<sema::QueryKind> QueryKindTable[] = {
#define INK_SEMA_QUERY(Name, Shape, Label) {sema::QueryKind::Name, #Name},
#include "ink/sema/session/query_kind.def"
#undef INK_SEMA_QUERY
        };

        constexpr core::EnumEntry<sema::LookupProbeKind> LookupProbeKindTable[] = {
            {sema::LookupProbeKind::Name, "Name"},
            {sema::LookupProbeKind::Wildcard, "Wildcard"},
            {sema::LookupProbeKind::Directory, "Directory"},
            {sema::LookupProbeKind::ExportName, "ExportName"},
        };

        constexpr core::EnumEntry<sema::ProtocolOpKind> ProtocolOpKindTable[] = {
            {sema::ProtocolOpKind::CopyConstructible, "CopyConstructible"},
            {sema::ProtocolOpKind::CopyAssignable, "CopyAssignable"},
            {sema::ProtocolOpKind::HasEq, "HasEq"},
            {sema::ProtocolOpKind::HasLt, "HasLt"},
            {sema::ProtocolOpKind::HasLe, "HasLe"},
            {sema::ProtocolOpKind::HasGt, "HasGt"},
            {sema::ProtocolOpKind::HasGe, "HasGe"},
            {sema::ProtocolOpKind::MoveAssignable, "MoveAssignable"},
        };

        constexpr core::EnumEntry<core::LintOverrideLevel> LintOverrideLevelTable[] = {
            {core::LintOverrideLevel::Allow, "Allow"},
            {core::LintOverrideLevel::Warn, "Warn"},
            {core::LintOverrideLevel::Deny, "Deny"},
        };

        constexpr core::EnumEntry<codegen::DebugInfoLevel> DebugInfoLevelTable[] = {
            {codegen::DebugInfoLevel::None, "None"},
            {codegen::DebugInfoLevel::LineTablesOnly, "LineTablesOnly"},
            {codegen::DebugInfoLevel::Full, "Full"},
        };

        constexpr core::EnumEntry<core::ProgramStaticExitDesc::Group> StaticExitGroupTable[] = {
            {core::ProgramStaticExitDesc::Group::Allocator, "Allocator"},
            {core::ProgramStaticExitDesc::Group::Global, "Global"},
            {core::ProgramStaticExitDesc::Group::InstanceGlobal, "InstanceGlobal"},
            {core::ProgramStaticExitDesc::Group::StaticField, "StaticField"},
        };

        constexpr core::EnumEntry<sema::FileReadKind> FileReadKindTable[] = {
            {sema::FileReadKind::Utf8Text, "Utf8Text"},
            {sema::FileReadKind::RawBytes, "RawBytes"},
        };

        constexpr core::EnumEntry<hir::LoweredParamRole> LoweredParamRoleTable[] = {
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

        constexpr core::EnumEntry<hir::LoweredReturnRole> LoweredReturnRoleTable[] = {
            {hir::LoweredReturnRole::Void, "Void"},
            {hir::LoweredReturnRole::DirectScalarOrPtr, "DirectScalarOrPtr"},
            {hir::LoweredReturnRole::DirectAggregate, "DirectAggregate"},
            {hir::LoweredReturnRole::IndirectSret, "IndirectSret"},
        };

        constexpr core::EnumEntry<hir::PhysicalType::Kind> PhysicalTypeKindTable[] = {
            {hir::PhysicalType::Kind::Void, "Void"},
            {hir::PhysicalType::Kind::Integer, "Integer"},
            {hir::PhysicalType::Kind::Float, "Float"},
            {hir::PhysicalType::Kind::Pointer, "Pointer"},
            {hir::PhysicalType::Kind::Vector, "Vector"},
            {hir::PhysicalType::Kind::Array, "Array"},
            {hir::PhysicalType::Kind::Aggregate, "Aggregate"},
            {hir::PhysicalType::Kind::Storage, "Storage"},
        };

        constexpr core::EnumEntry<core::DiagnosticArgumentName> DiagnosticArgumentNameTable[] = {
#define INK_DIAGNOSTIC_ARGUMENT_NAME(Item) {core::DiagnosticArgumentName::Item, #Item},
#include "ink/core/diagnostic/diagnostic_argument_name.def"
#undef INK_DIAGNOSTIC_ARGUMENT_NAME
        };

        constexpr auto SortedSemTypeKindTable = core::makeSortedEnumNameTable(SemTypeKindTable);
        constexpr auto SortedBuiltinAttrKindTable = core::makeSortedEnumNameTable(BuiltinAttrKindTable);
        constexpr auto SortedWellKnownItemKindTable = core::makeSortedEnumNameTable(WellKnownItemKindTable);
        constexpr auto SortedQueryKindTable = core::makeSortedEnumNameTable(QueryKindTable);
        constexpr auto SortedDiagnosticArgumentNameTable = core::makeSortedEnumNameTable(DiagnosticArgumentNameTable);

        static_assert(std::size(BuiltinAttrKindTable) == static_cast<std::size_t>(sema::BuiltinAttrKind::Count));
        static_assert(std::size(WellKnownItemKindTable) == static_cast<std::size_t>(sema::WellKnownItemKind::Count));
        static_assert(std::size(ProtocolOpKindTable) == static_cast<std::size_t>(sema::ProtocolOpKind::Count));
        static_assert(core::hasUniqueEnumNames(BootstrapModeTable));
        static_assert(core::hasUniqueEnumNames(ModuleDepKindTable));
        static_assert(core::hasUniqueEnumNames(ScopeKindTable));
        static_assert(core::hasUniqueEnumNames(SemDeclKindTable));
        static_assert(core::hasUniqueEnumNames(VisibilityTable));
        static_assert(SortedSemTypeKindTable.hasUniqueNames());
        static_assert(core::hasUniqueEnumNames(TypeFlagsTable));
        static_assert(core::hasUniqueEnumNames(AbiKindTable));
        static_assert(core::hasUniqueEnumNames(FuncTypeSpellingTable));
        static_assert(core::hasUniqueEnumNames(SynthLifecycleTagTable));
        static_assert(core::hasUniqueEnumNames(InlineHintTable));
        static_assert(core::hasUniqueEnumNames(GlobalInitKindTable));
        static_assert(core::hasUniqueEnumNames(MachineLinkageKindTable));
        static_assert(SortedBuiltinAttrKindTable.hasUniqueNames());
        static_assert(core::hasUniqueEnumNames(AttrRetentionKindTable));
        static_assert(core::hasUniqueEnumNames(DecoratorRoleKindTable));
        static_assert(SortedWellKnownItemKindTable.hasUniqueNames());
        static_assert(core::hasUniqueEnumNames(ExpansionPointKindTable));
        static_assert(core::hasUniqueEnumNames(SpecialFragmentKindTable));
        static_assert(SortedQueryKindTable.hasUniqueNames());
        static_assert(core::hasUniqueEnumNames(LookupProbeKindTable));
        static_assert(core::hasUniqueEnumNames(ProtocolOpKindTable));
        static_assert(core::hasUniqueEnumNames(LintOverrideLevelTable));
        static_assert(core::hasUniqueEnumNames(DebugInfoLevelTable));
        static_assert(core::hasUniqueEnumNames(StaticExitGroupTable));
        static_assert(core::hasUniqueEnumNames(FileReadKindTable));
        static_assert(core::hasUniqueEnumNames(LoweredParamRoleTable));
        static_assert(core::hasUniqueEnumNames(LoweredReturnRoleTable));
        static_assert(core::hasUniqueEnumNames(PhysicalTypeKindTable));
        static_assert(SortedDiagnosticArgumentNameTable.hasUniqueNames());
    } // namespace

    std::string_view bootstrapModeName(sema::BootstrapMode Mode) noexcept
    {
        return core::lookupEnumName(BootstrapModeTable, Mode, "Normal");
    }

    std::optional<sema::BootstrapMode> parseBootstrapMode(std::string_view Name) noexcept
    {
        return core::parseEnumFromTable(BootstrapModeTable, Name);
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
        return core::lookupEnumName(ModuleDepKindTable, Kind, "ExplicitImport");
    }

    std::optional<sema::ModuleDepKind> parseModuleDepKind(std::string_view Name) noexcept
    {
        return core::parseEnumFromTable(ModuleDepKindTable, Name);
    }

    std::string_view scopeKindName(sema::ScopeKind Kind) noexcept
    {
        return core::lookupEnumName(ScopeKindTable, Kind, "LexicalBlock");
    }

    std::optional<sema::ScopeKind> parseScopeKind(std::string_view Name) noexcept
    {
        return core::parseEnumFromTable(ScopeKindTable, Name);
    }

    std::string_view semDeclKindName(sema::SemDeclKind Kind) noexcept
    {
        return core::lookupEnumName(SemDeclKindTable, Kind, "Function");
    }

    std::optional<sema::SemDeclKind> parseSemDeclKind(std::string_view Name) noexcept
    {
        return core::parseEnumFromTable(SemDeclKindTable, Name);
    }

    std::string_view visibilityWireName(frontend::ast::VisibilityKind Kind) noexcept
    {
        return core::lookupEnumName(VisibilityTable, Kind, "Default");
    }

    std::optional<frontend::ast::VisibilityKind> parseVisibilityWire(std::string_view Name) noexcept
    {
        return core::parseEnumFromTable(VisibilityTable, Name);
    }

    std::string_view semTypeKindName(hir::SemTypeKind Kind) noexcept
    {
        return core::lookupEnumName(SemTypeKindTable, Kind, "Error");
    }

    std::optional<hir::SemTypeKind> parseSemTypeKind(std::string_view Name) noexcept
    {
        return SortedSemTypeKindTable.parse(Name);
    }

    std::vector<std::string_view> typeFlagsNames(hir::TypeFlags Flags)
    {
        return core::collectEnumFlagNames(TypeFlagsTable, Flags);
    }

    std::optional<hir::TypeFlags> parseTypeFlagName(std::string_view Name) noexcept
    {
        return core::parseEnumFromTable(TypeFlagsTable, Name);
    }

    std::string_view abiKindWireName(hir::AbiKind Kind) noexcept
    {
        return core::lookupEnumName(AbiKindTable, Kind, "Ink");
    }

    std::optional<hir::AbiKind> parseAbiKindWire(std::string_view Name) noexcept
    {
        return core::parseEnumFromTable(AbiKindTable, Name);
    }

    std::string_view funcTypeSpellingName(frontend::ast::FuncTypeSpelling Spelling) noexcept
    {
        return core::lookupEnumName(FuncTypeSpellingTable, Spelling, "Func");
    }

    std::optional<frontend::ast::FuncTypeSpelling> parseFuncTypeSpelling(std::string_view Name) noexcept
    {
        return core::parseEnumFromTable(FuncTypeSpellingTable, Name);
    }

    std::string_view codeSlotKindWireName(frontend::ast::CodeSlotKind Kind) noexcept
    {
        return core::enumName(Kind, "Expr");
    }

    std::optional<frontend::ast::CodeSlotKind> parseCodeSlotKindWire(std::string_view Name) noexcept
    {
        return core::parseEnum<frontend::ast::CodeSlotKind>(Name);
    }

    std::string_view synthLifecycleTagWireName(hir::SynthLifecycleTag Tag) noexcept
    {
        return core::lookupEnumName(SynthLifecycleTagTable, Tag, "None");
    }

    std::optional<hir::SynthLifecycleTag> parseSynthLifecycleTagWire(std::string_view Name) noexcept
    {
        return core::parseEnumFromTable(SynthLifecycleTagTable, Name);
    }

    std::string_view inlineHintWireName(hir::InlineHintKind Hint) noexcept
    {
        return core::lookupEnumName(InlineHintTable, Hint, "None");
    }

    std::optional<hir::InlineHintKind> parseInlineHintWire(std::string_view Name) noexcept
    {
        return core::parseEnumFromTable(InlineHintTable, Name);
    }

    std::string_view globalInitKindName(hir::GlobalInitKind Kind) noexcept
    {
        return core::lookupEnumName(GlobalInitKindTable, Kind, "StaticMaterialized");
    }

    std::optional<hir::GlobalInitKind> parseGlobalInitKind(std::string_view Name) noexcept
    {
        return core::parseEnumFromTable(GlobalInitKindTable, Name);
    }

    std::string_view machineLinkageKindName(sema::MachineLinkageKind Kind) noexcept
    {
        return core::lookupEnumName(MachineLinkageKindTable, Kind, "LocalInternal");
    }

    std::optional<sema::MachineLinkageKind> parseMachineLinkageKind(std::string_view Name) noexcept
    {
        return core::parseEnumFromTable(MachineLinkageKindTable, Name);
    }

    std::string_view builtinAttrKindName(sema::BuiltinAttrKind Kind) noexcept
    {
        return core::lookupEnumName(BuiltinAttrKindTable, Kind, "None");
    }

    std::optional<sema::BuiltinAttrKind> parseBuiltinAttrKind(std::string_view Name) noexcept
    {
        return SortedBuiltinAttrKindTable.parse(Name);
    }

    std::string_view attrRetentionKindName(sema::AttrRetentionKind Kind) noexcept
    {
        return core::lookupEnumName(AttrRetentionKindTable, Kind, "Comptime");
    }

    std::optional<sema::AttrRetentionKind> parseAttrRetentionKind(std::string_view Name) noexcept
    {
        return core::parseEnumFromTable(AttrRetentionKindTable, Name);
    }

    std::string_view decoratorRoleKindName(sema::DecoratorRoleKind Kind) noexcept
    {
        return core::lookupEnumName(DecoratorRoleKindTable, Kind, "StaticValidate");
    }

    std::optional<sema::DecoratorRoleKind> parseDecoratorRoleKind(std::string_view Name) noexcept
    {
        return core::parseEnumFromTable(DecoratorRoleKindTable, Name);
    }

    std::string_view wellKnownItemKindName(sema::WellKnownItemKind Kind) noexcept
    {
        return core::lookupEnumName(WellKnownItemKindTable, Kind);
    }

    std::optional<sema::WellKnownItemKind> parseWellKnownItemKind(std::string_view Name) noexcept
    {
        return SortedWellKnownItemKindTable.parse(Name);
    }

    std::string_view expansionPointKindName(sema::ExpansionPointKind Kind) noexcept
    {
        return core::lookupEnumName(ExpansionPointKindTable, Kind, "Splice");
    }

    std::optional<sema::ExpansionPointKind> parseExpansionPointKind(std::string_view Name) noexcept
    {
        return core::parseEnumFromTable(ExpansionPointKindTable, Name);
    }

    std::string_view specialFragmentKindName(sema::SpecialFragmentKind Kind) noexcept
    {
        return core::lookupEnumName(SpecialFragmentKindTable, Kind, "Normal");
    }

    std::optional<sema::SpecialFragmentKind> parseSpecialFragmentKind(std::string_view Name) noexcept
    {
        return core::parseEnumFromTable(SpecialFragmentKindTable, Name);
    }

    std::string_view queryKindName(sema::QueryKind Kind) noexcept
    {
        return core::lookupEnumName(QueryKindTable, Kind, "DeclSignature");
    }

    std::optional<sema::QueryKind> parseQueryKind(std::string_view Name) noexcept
    {
        return SortedQueryKindTable.parse(Name);
    }

    std::string_view lookupProbeKindName(sema::LookupProbeKind Kind) noexcept
    {
        return core::lookupEnumName(LookupProbeKindTable, Kind, "Name");
    }

    std::optional<sema::LookupProbeKind> parseLookupProbeKind(std::string_view Name) noexcept
    {
        return core::parseEnumFromTable(LookupProbeKindTable, Name);
    }

    std::string_view protocolOpKindName(sema::ProtocolOpKind Kind) noexcept
    {
        return core::lookupEnumName(ProtocolOpKindTable, Kind, "CopyConstructible");
    }

    std::optional<sema::ProtocolOpKind> parseProtocolOpKind(std::string_view Name) noexcept
    {
        return core::parseEnumFromTable(ProtocolOpKindTable, Name);
    }

    std::string_view lintOverrideLevelName(core::LintOverrideLevel Level) noexcept
    {
        return core::lookupEnumName(LintOverrideLevelTable, Level, "Warn");
    }

    std::optional<core::LintOverrideLevel> parseLintOverrideLevel(std::string_view Name) noexcept
    {
        return core::parseEnumFromTable(LintOverrideLevelTable, Name);
    }

    std::string_view debugInfoLevelName(codegen::DebugInfoLevel Level) noexcept
    {
        return core::lookupEnumName(DebugInfoLevelTable, Level, "None");
    }

    std::optional<codegen::DebugInfoLevel> parseDebugInfoLevel(std::string_view Name) noexcept
    {
        return core::parseEnumFromTable(DebugInfoLevelTable, Name);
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
        return core::lookupEnumName(StaticExitGroupTable, Group, "Global");
    }

    std::optional<core::ProgramStaticExitDesc::Group> parseStaticExitGroup(std::string_view Name) noexcept
    {
        return core::parseEnumFromTable(StaticExitGroupTable, Name);
    }

    std::string_view fileReadKindName(sema::FileReadKind Kind) noexcept
    {
        return core::lookupEnumName(FileReadKindTable, Kind, "Utf8Text");
    }

    std::optional<sema::FileReadKind> parseFileReadKind(std::string_view Name) noexcept
    {
        return core::parseEnumFromTable(FileReadKindTable, Name);
    }

    std::string_view loweredParamRoleName(hir::LoweredParamRole Role) noexcept
    {
        return core::lookupEnumName(LoweredParamRoleTable, Role, "DirectScalarOrPtr");
    }

    std::optional<hir::LoweredParamRole> parseLoweredParamRole(std::string_view Name) noexcept
    {
        return core::parseEnumFromTable(LoweredParamRoleTable, Name);
    }

    std::string_view loweredReturnRoleName(hir::LoweredReturnRole Role) noexcept
    {
        return core::lookupEnumName(LoweredReturnRoleTable, Role, "Void");
    }

    std::optional<hir::LoweredReturnRole> parseLoweredReturnRole(std::string_view Name) noexcept
    {
        return core::parseEnumFromTable(LoweredReturnRoleTable, Name);
    }

    std::string_view physicalTypeKindName(hir::PhysicalType::Kind Form) noexcept
    {
        return core::lookupEnumName(PhysicalTypeKindTable, Form, "Void");
    }

    std::optional<hir::PhysicalType::Kind> parsePhysicalTypeKind(std::string_view Name) noexcept
    {
        return core::parseEnumFromTable(PhysicalTypeKindTable, Name);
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
        return SortedDiagnosticArgumentNameTable.parse(Name);
    }
} // namespace ink::inkmeta::wire
