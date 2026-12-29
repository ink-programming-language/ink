#include "wire_codec.h"

#include <iterator>

namespace ink::inkmeta::wire
{
    std::string_view bootstrapModeName(sema::BootstrapMode Mode) noexcept
    {
        switch (Mode)
        {
        case sema::BootstrapMode::Normal:
            return "Normal";
        case sema::BootstrapMode::NoCore:
            return "NoCore";
        case sema::BootstrapMode::BuildingBuiltin:
            return "BuildingBuiltin";
        case sema::BootstrapMode::BuildingCore:
            return "BuildingCore";
        case sema::BootstrapMode::BuildingStdConcurrency:
            return "BuildingStdConcurrency";
        }
        return "Normal";
    }

    std::optional<sema::BootstrapMode> parseBootstrapMode(std::string_view Name) noexcept
    {
        if (Name == "Normal")
        {
            return sema::BootstrapMode::Normal;
        }
        if (Name == "NoCore")
        {
            return sema::BootstrapMode::NoCore;
        }
        if (Name == "BuildingBuiltin")
        {
            return sema::BootstrapMode::BuildingBuiltin;
        }
        if (Name == "BuildingCore")
        {
            return sema::BootstrapMode::BuildingCore;
        }
        if (Name == "BuildingStdConcurrency")
        {
            return sema::BootstrapMode::BuildingStdConcurrency;
        }
        return std::nullopt;
    }

    std::string_view artifactKindName(CompanionArtifactKind Kind) noexcept
    {
        switch (Kind)
        {
        case CompanionArtifactKind::ObjectFile:
            return "ObjectFile";
        case CompanionArtifactKind::StaticArchive:
            return "StaticArchive";
        case CompanionArtifactKind::DynamicLibrary:
            return "DynamicLibrary";
        case CompanionArtifactKind::DebugInfo:
            return "DebugInfo";
        case CompanionArtifactKind::LlvmIr:
            return "LlvmIr";
        case CompanionArtifactKind::HirText:
            return "HirText";
        }
        return "ObjectFile";
    }

    std::string_view nativeProviderKindWireName(target::NativeProviderKind Kind) noexcept
    {
        return Kind == target::NativeProviderKind::Dylib ? "Dylib" : "Static";
    }

    std::optional<target::NativeProviderKind> parseNativeProviderKindWire(std::string_view Name) noexcept
    {
        return target::parseNativeProviderKind(Name);
    }

    std::string_view moduleDepKindName(sema::ModuleDepKind Kind) noexcept
    {
        switch (Kind)
        {
        case sema::ModuleDepKind::ConservativeCandidate:
            return "ConservativeCandidate";
        case sema::ModuleDepKind::ExplicitImport:
            return "ExplicitImport";
        case sema::ModuleDepKind::ImplicitBuiltin:
            return "ImplicitBuiltin";
        case sema::ModuleDepKind::ImplicitCore:
            return "ImplicitCore";
        case sema::ModuleDepKind::DisambiguationProbe:
            return "DisambiguationProbe";
        }
        return "ExplicitImport";
    }

    std::optional<sema::ModuleDepKind> parseModuleDepKind(std::string_view Name) noexcept
    {
        if (Name == "ConservativeCandidate")
        {
            return sema::ModuleDepKind::ConservativeCandidate;
        }
        if (Name == "ExplicitImport")
        {
            return sema::ModuleDepKind::ExplicitImport;
        }
        if (Name == "ImplicitBuiltin")
        {
            return sema::ModuleDepKind::ImplicitBuiltin;
        }
        if (Name == "ImplicitCore")
        {
            return sema::ModuleDepKind::ImplicitCore;
        }
        if (Name == "DisambiguationProbe")
        {
            return sema::ModuleDepKind::DisambiguationProbe;
        }
        return std::nullopt;
    }

    std::string_view scopeKindName(sema::ScopeKind Kind) noexcept
    {
        switch (Kind)
        {
        case sema::ScopeKind::Prelude:
            return "Prelude";
        case sema::ScopeKind::ModuleRoot:
            return "ModuleRoot";
        case sema::ScopeKind::TemplateParams:
            return "TemplateParams";
        case sema::ScopeKind::BaseClause:
            return "BaseClause";
        case sema::ScopeKind::NominalBody:
            return "NominalBody";
        case sema::ScopeKind::InterfaceBody:
            return "InterfaceBody";
        case sema::ScopeKind::ExtendBody:
            return "ExtendBody";
        case sema::ScopeKind::ComptimeDeclForIter:
            return "ComptimeDeclForIter";
        case sema::ScopeKind::FuncParams:
            return "FuncParams";
        case sema::ScopeKind::LambdaParams:
            return "LambdaParams";
        case sema::ScopeKind::HeaderInit:
            return "HeaderInit";
        case sema::ScopeKind::LexicalBlock:
            return "LexicalBlock";
        case sema::ScopeKind::InstanceAuxiliary:
            return "InstanceAuxiliary";
        }
        return "LexicalBlock";
    }

    std::optional<sema::ScopeKind> parseScopeKind(std::string_view Name) noexcept
    {
        if (Name == "Prelude")
        {
            return sema::ScopeKind::Prelude;
        }
        if (Name == "ModuleRoot")
        {
            return sema::ScopeKind::ModuleRoot;
        }
        if (Name == "TemplateParams")
        {
            return sema::ScopeKind::TemplateParams;
        }
        if (Name == "BaseClause")
        {
            return sema::ScopeKind::BaseClause;
        }
        if (Name == "NominalBody")
        {
            return sema::ScopeKind::NominalBody;
        }
        if (Name == "InterfaceBody")
        {
            return sema::ScopeKind::InterfaceBody;
        }
        if (Name == "ExtendBody")
        {
            return sema::ScopeKind::ExtendBody;
        }
        if (Name == "ComptimeDeclForIter")
        {
            return sema::ScopeKind::ComptimeDeclForIter;
        }
        if (Name == "FuncParams")
        {
            return sema::ScopeKind::FuncParams;
        }
        if (Name == "LambdaParams")
        {
            return sema::ScopeKind::LambdaParams;
        }
        if (Name == "HeaderInit")
        {
            return sema::ScopeKind::HeaderInit;
        }
        if (Name == "LexicalBlock")
        {
            return sema::ScopeKind::LexicalBlock;
        }
        if (Name == "InstanceAuxiliary")
        {
            return sema::ScopeKind::InstanceAuxiliary;
        }
        return std::nullopt;
    }

    std::string_view semDeclKindName(sema::SemDeclKind Kind) noexcept
    {
        switch (Kind)
        {
#define INK_SEMA_DECL_KIND(Name, Spelling, ...) \
    case sema::SemDeclKind::Name:               \
        return Spelling;
#include "ink/sema/session/sem_decl_kind.def"
#undef INK_SEMA_DECL_KIND
        }
        return "Function";
    }

    std::optional<sema::SemDeclKind> parseSemDeclKind(std::string_view Name) noexcept
    {
#define INK_SEMA_DECL_KIND(Kind, Spelling, ...) \
    if (Name == Spelling)                       \
    {                                           \
        return sema::SemDeclKind::Kind;         \
    }
#include "ink/sema/session/sem_decl_kind.def"
#undef INK_SEMA_DECL_KIND
        return std::nullopt;
    }

    std::string_view visibilityWireName(frontend::ast::VisibilityKind Kind) noexcept
    {
        switch (Kind)
        {
        case frontend::ast::VisibilityKind::Default:
            return "Default";
        case frontend::ast::VisibilityKind::Public:
            return "Public";
        case frontend::ast::VisibilityKind::Private:
            return "Private";
        }
        return "Default";
    }

    std::optional<frontend::ast::VisibilityKind> parseVisibilityWire(std::string_view Name) noexcept
    {
        if (Name == "Default")
        {
            return frontend::ast::VisibilityKind::Default;
        }
        if (Name == "Public")
        {
            return frontend::ast::VisibilityKind::Public;
        }
        if (Name == "Private")
        {
            return frontend::ast::VisibilityKind::Private;
        }
        return std::nullopt;
    }

    std::string_view semTypeKindName(hir::SemTypeKind Kind) noexcept
    {
        switch (Kind)
        {
        case hir::SemTypeKind::Void:
            return "Void";
        case hir::SemTypeKind::Bool:
            return "Bool";
        case hir::SemTypeKind::Char:
            return "Char";
        case hir::SemTypeKind::Int:
            return "Int";
        case hir::SemTypeKind::UInt:
            return "UInt";
        case hir::SemTypeKind::ISize:
            return "ISize";
        case hir::SemTypeKind::USize:
            return "USize";
        case hir::SemTypeKind::Float32:
            return "Float32";
        case hir::SemTypeKind::Float64:
            return "Float64";
        case hir::SemTypeKind::ComptimeInt:
            return "ComptimeInt";
        case hir::SemTypeKind::ComptimeFloat:
            return "ComptimeFloat";
        case hir::SemTypeKind::UntypedNullptr:
            return "UntypedNullptr";
        case hir::SemTypeKind::String:
            return "String";
        case hir::SemTypeKind::MetaType:
            return "MetaType";
        case hir::SemTypeKind::CodeFragment:
            return "CodeFragment";
        case hir::SemTypeKind::Pointer:
            return "Pointer";
        case hir::SemTypeKind::Reference:
            return "Reference";
        case hir::SemTypeKind::Slice:
            return "Slice";
        case hir::SemTypeKind::Array:
            return "Array";
        case hir::SemTypeKind::Tuple:
            return "Tuple";
        case hir::SemTypeKind::Function:
            return "Function";
        case hir::SemTypeKind::Nominal:
            return "Nominal";
        case hir::SemTypeKind::NominalInstance:
            return "NominalInstance";
        case hir::SemTypeKind::Closure:
            return "Closure";
        case hir::SemTypeKind::Error:
            return "Error";
        }
        return "Error";
    }

    std::optional<hir::SemTypeKind> parseSemTypeKind(std::string_view Name) noexcept
    {
        static constexpr std::pair<std::string_view, hir::SemTypeKind> Table[] = {
            {"Void", hir::SemTypeKind::Void},
            {"Bool", hir::SemTypeKind::Bool},
            {"Char", hir::SemTypeKind::Char},
            {"Int", hir::SemTypeKind::Int},
            {"UInt", hir::SemTypeKind::UInt},
            {"ISize", hir::SemTypeKind::ISize},
            {"USize", hir::SemTypeKind::USize},
            {"Float32", hir::SemTypeKind::Float32},
            {"Float64", hir::SemTypeKind::Float64},
            {"ComptimeInt", hir::SemTypeKind::ComptimeInt},
            {"ComptimeFloat", hir::SemTypeKind::ComptimeFloat},
            {"UntypedNullptr", hir::SemTypeKind::UntypedNullptr},
            {"String", hir::SemTypeKind::String},
            {"MetaType", hir::SemTypeKind::MetaType},
            {"CodeFragment", hir::SemTypeKind::CodeFragment},
            {"Pointer", hir::SemTypeKind::Pointer},
            {"Reference", hir::SemTypeKind::Reference},
            {"Slice", hir::SemTypeKind::Slice},
            {"Array", hir::SemTypeKind::Array},
            {"Tuple", hir::SemTypeKind::Tuple},
            {"Function", hir::SemTypeKind::Function},
            {"Nominal", hir::SemTypeKind::Nominal},
            {"NominalInstance", hir::SemTypeKind::NominalInstance},
            {"Closure", hir::SemTypeKind::Closure},
            {"Error", hir::SemTypeKind::Error},
        };
        for (const auto& Entry : Table)
        {
            if (Entry.first == Name)
            {
                return Entry.second;
            }
        }
        return std::nullopt;
    }

    std::vector<std::string_view> typeFlagsNames(hir::TypeFlags Flags)
    {
        static constexpr std::pair<std::string_view, hir::TypeFlags> Table[] = {
            {"HasInteriorMutability", hir::TypeFlags::HasInteriorMutability},
            {"HasTrivialDrop", hir::TypeFlags::HasTrivialDrop},
            {"IsClass", hir::TypeFlags::IsClass},
            {"IsComptimeOnly", hir::TypeFlags::IsComptimeOnly},
            {"IsFfiSafe", hir::TypeFlags::IsFfiSafe},
            {"IsInterface", hir::TypeFlags::IsInterface},
            {"IsNonMovable", hir::TypeFlags::IsNonMovable},
            {"IsOpaqueFfi", hir::TypeFlags::IsOpaqueFfi},
            {"IsPlainUnion", hir::TypeFlags::IsPlainUnion},
            {"IsUnmanaged", hir::TypeFlags::IsUnmanaged},
        };
        std::vector<std::string_view> Out;
        for (const auto& Entry : Table)
        {
            if (hir::hasTypeFlag(Flags, Entry.second))
            {
                Out.push_back(Entry.first);
            }
        }
        return Out;
    }

    std::optional<hir::TypeFlags> parseTypeFlagName(std::string_view Name) noexcept
    {
        if (Name == "HasInteriorMutability")
        {
            return hir::TypeFlags::HasInteriorMutability;
        }
        if (Name == "HasTrivialDrop")
        {
            return hir::TypeFlags::HasTrivialDrop;
        }
        if (Name == "IsClass")
        {
            return hir::TypeFlags::IsClass;
        }
        if (Name == "IsComptimeOnly")
        {
            return hir::TypeFlags::IsComptimeOnly;
        }
        if (Name == "IsFfiSafe")
        {
            return hir::TypeFlags::IsFfiSafe;
        }
        if (Name == "IsInterface")
        {
            return hir::TypeFlags::IsInterface;
        }
        if (Name == "IsNonMovable")
        {
            return hir::TypeFlags::IsNonMovable;
        }
        if (Name == "IsOpaqueFfi")
        {
            return hir::TypeFlags::IsOpaqueFfi;
        }
        if (Name == "IsPlainUnion")
        {
            return hir::TypeFlags::IsPlainUnion;
        }
        if (Name == "IsUnmanaged")
        {
            return hir::TypeFlags::IsUnmanaged;
        }
        return std::nullopt;
    }

    std::string_view abiKindWireName(hir::AbiKind Kind) noexcept
    {
        switch (Kind)
        {
#define INK_ABI(Name, Display, Key, Target) \
    case hir::AbiKind::Name:                \
        return #Name;
#include "ink/hir/abi.def"
#undef INK_ABI
        }
        return "Ink";
    }

    std::optional<hir::AbiKind> parseAbiKindWire(std::string_view Name) noexcept
    {
#define INK_ABI(Kind, Display, Key, Target) \
    if (Name == #Kind)                      \
    {                                       \
        return hir::AbiKind::Kind;          \
    }
#include "ink/hir/abi.def"
#undef INK_ABI
        return std::nullopt;
    }

    std::string_view funcTypeSpellingName(frontend::ast::FuncTypeSpelling Spelling) noexcept
    {
        return Spelling == frontend::ast::FuncTypeSpelling::FuncPtr ? "FuncPtr" : "Func";
    }

    std::optional<frontend::ast::FuncTypeSpelling> parseFuncTypeSpelling(std::string_view Name) noexcept
    {
        if (Name == "Func")
        {
            return frontend::ast::FuncTypeSpelling::Func;
        }
        if (Name == "FuncPtr")
        {
            return frontend::ast::FuncTypeSpelling::FuncPtr;
        }
        return std::nullopt;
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
        switch (Tag)
        {
        case hir::SynthLifecycleTag::None:
            return "None";
        case hir::SynthLifecycleTag::DefaultCtor:
            return "DefaultCtor";
        case hir::SynthLifecycleTag::MemberwiseCopyCtor:
            return "MemberwiseCopyCtor";
        case hir::SynthLifecycleTag::MemberwiseCopyAssign:
            return "MemberwiseCopyAssign";
        case hir::SynthLifecycleTag::MemberwiseMoveAssign:
            return "MemberwiseMoveAssign";
        case hir::SynthLifecycleTag::DropInPlace:
            return "DropInPlace";
        case hir::SynthLifecycleTag::DynamicGlobalInit:
            return "DynamicGlobalInit";
        }
        return "None";
    }

    std::optional<hir::SynthLifecycleTag> parseSynthLifecycleTagWire(std::string_view Name) noexcept
    {
        if (Name == "None")
        {
            return hir::SynthLifecycleTag::None;
        }
        if (Name == "DefaultCtor")
        {
            return hir::SynthLifecycleTag::DefaultCtor;
        }
        if (Name == "MemberwiseCopyCtor")
        {
            return hir::SynthLifecycleTag::MemberwiseCopyCtor;
        }
        if (Name == "MemberwiseCopyAssign")
        {
            return hir::SynthLifecycleTag::MemberwiseCopyAssign;
        }
        if (Name == "MemberwiseMoveAssign")
        {
            return hir::SynthLifecycleTag::MemberwiseMoveAssign;
        }
        if (Name == "DropInPlace")
        {
            return hir::SynthLifecycleTag::DropInPlace;
        }
        if (Name == "DynamicGlobalInit")
        {
            return hir::SynthLifecycleTag::DynamicGlobalInit;
        }
        return std::nullopt;
    }

    std::string_view inlineHintWireName(hir::InlineHintKind Hint) noexcept
    {
        switch (Hint)
        {
        case hir::InlineHintKind::None:
            return "None";
        case hir::InlineHintKind::Hint:
            return "Hint";
        case hir::InlineHintKind::Always:
            return "Always";
        case hir::InlineHintKind::Never:
            return "Never";
        }
        return "None";
    }

    std::optional<hir::InlineHintKind> parseInlineHintWire(std::string_view Name) noexcept
    {
        if (Name == "None")
        {
            return hir::InlineHintKind::None;
        }
        if (Name == "Hint")
        {
            return hir::InlineHintKind::Hint;
        }
        if (Name == "Always")
        {
            return hir::InlineHintKind::Always;
        }
        if (Name == "Never")
        {
            return hir::InlineHintKind::Never;
        }
        return std::nullopt;
    }

    std::string_view globalInitKindName(hir::GlobalInitKind Kind) noexcept
    {
        switch (Kind)
        {
        case hir::GlobalInitKind::StaticMaterialized:
            return "StaticMaterialized";
        case hir::GlobalInitKind::DynamicRuntime:
            return "DynamicRuntime";
        case hir::GlobalInitKind::ExternImport:
            return "ExternImport";
        }
        return "StaticMaterialized";
    }

    std::optional<hir::GlobalInitKind> parseGlobalInitKind(std::string_view Name) noexcept
    {
        if (Name == "StaticMaterialized")
        {
            return hir::GlobalInitKind::StaticMaterialized;
        }
        if (Name == "DynamicRuntime")
        {
            return hir::GlobalInitKind::DynamicRuntime;
        }
        if (Name == "ExternImport")
        {
            return hir::GlobalInitKind::ExternImport;
        }
        return std::nullopt;
    }

    std::string_view machineLinkageKindName(sema::MachineLinkageKind Kind) noexcept
    {
        switch (Kind)
        {
        case sema::MachineLinkageKind::LocalInternal:
            return "LocalInternal";
        case sema::MachineLinkageKind::ExternalStrong:
            return "ExternalStrong";
        case sema::MachineLinkageKind::ExternalDecl:
            return "ExternalDecl";
        case sema::MachineLinkageKind::LinkOnceOdr:
            return "LinkOnceOdr";
        case sema::MachineLinkageKind::AvailableExternally:
            return "AvailableExternally";
        }
        return "LocalInternal";
    }

    std::optional<sema::MachineLinkageKind> parseMachineLinkageKind(std::string_view Name) noexcept
    {
        if (Name == "LocalInternal")
        {
            return sema::MachineLinkageKind::LocalInternal;
        }
        if (Name == "ExternalStrong")
        {
            return sema::MachineLinkageKind::ExternalStrong;
        }
        if (Name == "ExternalDecl")
        {
            return sema::MachineLinkageKind::ExternalDecl;
        }
        if (Name == "LinkOnceOdr")
        {
            return sema::MachineLinkageKind::LinkOnceOdr;
        }
        if (Name == "AvailableExternally")
        {
            return sema::MachineLinkageKind::AvailableExternally;
        }
        return std::nullopt;
    }

    std::string_view builtinAttrKindName(sema::BuiltinAttrKind Kind) noexcept
    {
        switch (Kind)
        {
        case sema::BuiltinAttrKind::None:
            return "None";
        case sema::BuiltinAttrKind::Abi:
            return "Abi";
        case sema::BuiltinAttrKind::Repr:
            return "Repr";
        case sema::BuiltinAttrKind::Packed:
            return "Packed";
        case sema::BuiltinAttrKind::Align:
            return "Align";
        case sema::BuiltinAttrKind::Tag:
            return "Tag";
        case sema::BuiltinAttrKind::LinkImport:
            return "LinkImport";
        case sema::BuiltinAttrKind::LinkExport:
            return "LinkExport";
        case sema::BuiltinAttrKind::Virtual:
            return "Virtual";
        case sema::BuiltinAttrKind::Override:
            return "Override";
        case sema::BuiltinAttrKind::Final:
            return "Final";
        case sema::BuiltinAttrKind::Reflect:
            return "Reflect";
        case sema::BuiltinAttrKind::Inline:
            return "Inline";
        case sema::BuiltinAttrKind::Cold:
            return "Cold";
        case sema::BuiltinAttrKind::NoReturn:
            return "NoReturn";
        case sema::BuiltinAttrKind::Deprecated:
            return "Deprecated";
        case sema::BuiltinAttrKind::Allow:
            return "Allow";
        case sema::BuiltinAttrKind::Init:
            return "Init";
        case sema::BuiltinAttrKind::GlobalAllocator:
            return "GlobalAllocator";
        case sema::BuiltinAttrKind::NonCopyable:
            return "NonCopyable";
        case sema::BuiltinAttrKind::NonMovable:
            return "NonMovable";
        case sema::BuiltinAttrKind::Mutable:
            return "Mutable";
        case sema::BuiltinAttrKind::Test:
            return "Test";
        case sema::BuiltinAttrKind::Count:
            break;
        }
        return "None";
    }

    std::optional<sema::BuiltinAttrKind> parseBuiltinAttrKind(std::string_view Name) noexcept
    {
        for (std::uint8_t I = 0U; I < static_cast<std::uint8_t>(sema::BuiltinAttrKind::Count); ++I)
        {
            const auto Kind = static_cast<sema::BuiltinAttrKind>(I);
            if (builtinAttrKindName(Kind) == Name)
            {
                return Kind;
            }
        }
        return std::nullopt;
    }

    std::string_view attrRetentionKindName(sema::AttrRetentionKind Kind) noexcept
    {
        return Kind == sema::AttrRetentionKind::Runtime ? "Runtime" : "Comptime";
    }

    std::optional<sema::AttrRetentionKind> parseAttrRetentionKind(std::string_view Name) noexcept
    {
        if (Name == "Comptime")
        {
            return sema::AttrRetentionKind::Comptime;
        }
        if (Name == "Runtime")
        {
            return sema::AttrRetentionKind::Runtime;
        }
        return std::nullopt;
    }

    std::string_view decoratorRoleKindName(sema::DecoratorRoleKind Kind) noexcept
    {
        switch (Kind)
        {
        case sema::DecoratorRoleKind::StaticValidate:
            return "StaticValidate";
        case sema::DecoratorRoleKind::Member:
            return "Member";
        case sema::DecoratorRoleKind::Augment:
            return "Augment";
        case sema::DecoratorRoleKind::TopLevel:
            return "TopLevel";
        case sema::DecoratorRoleKind::Wrap:
            return "Wrap";
        }
        return "StaticValidate";
    }

    std::optional<sema::DecoratorRoleKind> parseDecoratorRoleKind(std::string_view Name) noexcept
    {
        if (Name == "StaticValidate")
        {
            return sema::DecoratorRoleKind::StaticValidate;
        }
        if (Name == "Member")
        {
            return sema::DecoratorRoleKind::Member;
        }
        if (Name == "Augment")
        {
            return sema::DecoratorRoleKind::Augment;
        }
        if (Name == "TopLevel")
        {
            return sema::DecoratorRoleKind::TopLevel;
        }
        if (Name == "Wrap")
        {
            return sema::DecoratorRoleKind::Wrap;
        }
        return std::nullopt;
    }

    std::string_view wellKnownItemKindName(sema::WellKnownItemKind Kind) noexcept
    {
        static constexpr std::string_view Names[] = {
            "SliceType",
            "SliceDataField",
            "SliceCountField",
            "MutSliceType",
            "MutSliceDataField",
            "MutSliceCountField",
            "StringType",
            "StringDataField",
            "StringTaggedLenField",
            "OptionalType",
            "CodeKindEnum",
            "AttrRetentionEnum",
            "MetaTargetEnum",
            "DecoratorRoleEnum",
            "DeclScopeEnum",
            "TypeKindEnum",
            "TypeInfoStruct",
            "TemplateParamInfoStruct",
            "FieldInfoStruct",
            "MethodInfoStruct",
            "ParamInfoStruct",
            "VariantInfoStruct",
            "DiscriminantValueStruct",
            "AttrInfoStruct",
            "DeclInfoStruct",
            "FuncInfoStruct",
            "TypeDeclInfoStruct",
            "FuncDeclInfoStruct",
            "FieldDeclInfoStruct",
            "ParamDeclInfoStruct",
            "VariantDeclInfoStruct",
            "VarDeclInfoStruct",
            "WrapFuncInfoStruct",
            "TypeAugmentStruct",
            "InterfaceAugmentStruct",
            "FuncWrapStruct",
            "RuntimeTypeInfoStruct",
            "RuntimeFieldInfoStruct",
            "RuntimeMethodInfoStruct",
            "RuntimeVariantInfoStruct",
            "RuntimeTagInfoStruct",
            "TypeInfoSpecialForm",
            "DeclShapeSpecialForm",
            "IsUnmanagedSpecialForm",
            "IsMovableSpecialForm",
            "IsCopyConstructibleSpecialForm",
            "IsCopyAssignableSpecialForm",
            "IsMoveAssignableSpecialForm",
            "HasEqSpecialForm",
            "HasLtSpecialForm",
            "HasLeSpecialForm",
            "HasGtSpecialForm",
            "HasGeSpecialForm",
            "PackLenSpecialForm",
            "TypeOfSpecialForm",
            "CompileErrorSpecialForm",
            "CompileWarningSpecialForm",
            "MoveSpecialForm",
            "AddrOfSpecialForm",
            "PtrAddrSpecialForm",
            "PtrDataSpecialForm",
            "CastSpecialForm",
            "DynCastSpecialForm",
            "CheckCastSpecialForm",
            "ConstCastSpecialForm",
            "PtrCastSpecialForm",
            "BitCastSpecialForm",
            "RuntimeTypeInfoSpecialForm",
            "RuntimeTypeOfSpecialForm",
            "RuntimeSizeOfSpecialForm",
            "RuntimeAlignOfSpecialForm",
            "ReadFileFunc",
            "ReadFileBytesFunc",
            "AllocBufferFunc",
            "FreeBufferFunc",
            "RangeType",
            "RangeInclusiveType",
            "RangeFromType",
            "RangeToType",
            "RangeToInclusiveType",
            "RangeFullType",
            "SwapFunc",
            "AllocArrayDefaultFunc",
            "AllocArrayCopyFunc",
            "FreeArrayFunc",
            "SliceFromRawParts",
            "MutSliceFromRawParts",
            "AttrInfoAsRecordIntrinsic",
            "IndexUncheckedIntrinsic",
            "CharFromU32Intrinsic",
            "SwapIntrinsic",
            "DefaultInitElementIntrinsic",
            "CopyInitElementIntrinsic",
            "FloatToStringIntrinsic",
            "RawAllocArrayIntrinsic",
            "RawFreeArrayIntrinsic",
            "PtrByteOffsetIntrinsic",
            "PtrAlignUpIntrinsic",
            "AtomicOpIntrinsic",
            "MutexNativeIntrinsic",
            "TaskType",
            "TaskCtor",
            "MutexGuardType",
            "GeneratorType",
            "GeneratorCtor",
            "AsyncGeneratorType",
            "AsyncGeneratorCtor",
            "AsyncGeneratorNext",
            "MemoryOrderEnum",
            "TakeBufferElementIntrinsic",
            "MutexType",
            "MutexLock",
            "MutexTryLock",
            "AtomicType",
            "AtomicCompareExchangeOrder",
            "AtomicCompareExchangeOrders",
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
        switch (Kind)
        {
        case sema::ExpansionPointKind::Splice:
            return "Splice";
        case sema::ExpansionPointKind::DecoratorGen:
            return "DecoratorGen";
        case sema::ExpansionPointKind::PackExpansion:
            return "PackExpansion";
        case sema::ExpansionPointKind::ComptimeForIter:
            return "ComptimeForIter";
        }
        return "Splice";
    }

    std::optional<sema::ExpansionPointKind> parseExpansionPointKind(std::string_view Name) noexcept
    {
        if (Name == "Splice")
        {
            return sema::ExpansionPointKind::Splice;
        }
        if (Name == "DecoratorGen")
        {
            return sema::ExpansionPointKind::DecoratorGen;
        }
        if (Name == "PackExpansion")
        {
            return sema::ExpansionPointKind::PackExpansion;
        }
        if (Name == "ComptimeForIter")
        {
            return sema::ExpansionPointKind::ComptimeForIter;
        }
        return std::nullopt;
    }

    std::string_view specialFragmentKindName(sema::SpecialFragmentKind Kind) noexcept
    {
        switch (Kind)
        {
        case sema::SpecialFragmentKind::Normal:
            return "Normal";
        case sema::SpecialFragmentKind::WrapOriginal:
            return "WrapOriginal";
        case sema::SpecialFragmentKind::WrapOriginalCall:
            return "WrapOriginalCall";
        case sema::SpecialFragmentKind::WrapArgExpr:
            return "WrapArgExpr";
        }
        return "Normal";
    }

    std::optional<sema::SpecialFragmentKind> parseSpecialFragmentKind(std::string_view Name) noexcept
    {
        if (Name == "Normal")
        {
            return sema::SpecialFragmentKind::Normal;
        }
        if (Name == "WrapOriginal")
        {
            return sema::SpecialFragmentKind::WrapOriginal;
        }
        if (Name == "WrapOriginalCall")
        {
            return sema::SpecialFragmentKind::WrapOriginalCall;
        }
        if (Name == "WrapArgExpr")
        {
            return sema::SpecialFragmentKind::WrapArgExpr;
        }
        return std::nullopt;
    }

    std::string_view queryKindName(sema::QueryKind Kind) noexcept
    {
        switch (Kind)
        {
#define INK_SEMA_QUERY(Name, Shape, Label) \
    case sema::QueryKind::Name:            \
        return #Name;
#include "ink/sema/session/query_kind.def"
#undef INK_SEMA_QUERY
        }
        return "DeclSignature";
    }

    std::optional<sema::QueryKind> parseQueryKind(std::string_view Name) noexcept
    {
#define INK_SEMA_QUERY(Kind, Shape, Label) \
    if (Name == #Kind)                     \
    {                                      \
        return sema::QueryKind::Kind;      \
    }
#include "ink/sema/session/query_kind.def"
#undef INK_SEMA_QUERY
        return std::nullopt;
    }

    std::string_view lookupProbeKindName(sema::LookupProbeKind Kind) noexcept
    {
        switch (Kind)
        {
        case sema::LookupProbeKind::Name:
            return "Name";
        case sema::LookupProbeKind::Wildcard:
            return "Wildcard";
        case sema::LookupProbeKind::Directory:
            return "Directory";
        case sema::LookupProbeKind::ExportName:
            return "ExportName";
        }
        return "Name";
    }

    std::optional<sema::LookupProbeKind> parseLookupProbeKind(std::string_view Name) noexcept
    {
        if (Name == "Name")
        {
            return sema::LookupProbeKind::Name;
        }
        if (Name == "Wildcard")
        {
            return sema::LookupProbeKind::Wildcard;
        }
        if (Name == "Directory")
        {
            return sema::LookupProbeKind::Directory;
        }
        if (Name == "ExportName")
        {
            return sema::LookupProbeKind::ExportName;
        }
        return std::nullopt;
    }

    std::string_view protocolOpKindName(sema::ProtocolOpKind Kind) noexcept
    {
        switch (Kind)
        {
        case sema::ProtocolOpKind::CopyConstructible:
            return "CopyConstructible";
        case sema::ProtocolOpKind::CopyAssignable:
            return "CopyAssignable";
        case sema::ProtocolOpKind::HasEq:
            return "HasEq";
        case sema::ProtocolOpKind::HasLt:
            return "HasLt";
        case sema::ProtocolOpKind::HasLe:
            return "HasLe";
        case sema::ProtocolOpKind::HasGt:
            return "HasGt";
        case sema::ProtocolOpKind::HasGe:
            return "HasGe";
        case sema::ProtocolOpKind::MoveAssignable:
            return "MoveAssignable";
        case sema::ProtocolOpKind::Count:
            break;
        }
        return "CopyConstructible";
    }

    std::optional<sema::ProtocolOpKind> parseProtocolOpKind(std::string_view Name) noexcept
    {
        for (std::uint8_t I = 0U; I < static_cast<std::uint8_t>(sema::ProtocolOpKind::Count); ++I)
        {
            const auto Kind = static_cast<sema::ProtocolOpKind>(I);
            if (protocolOpKindName(Kind) == Name)
            {
                return Kind;
            }
        }
        return std::nullopt;
    }

    std::string_view lintOverrideLevelName(core::LintOverrideLevel Level) noexcept
    {
        switch (Level)
        {
        case core::LintOverrideLevel::Allow:
            return "Allow";
        case core::LintOverrideLevel::Warn:
            return "Warn";
        case core::LintOverrideLevel::Deny:
            return "Deny";
        }
        return "Warn";
    }

    std::optional<core::LintOverrideLevel> parseLintOverrideLevel(std::string_view Name) noexcept
    {
        if (Name == "Allow")
        {
            return core::LintOverrideLevel::Allow;
        }
        if (Name == "Warn")
        {
            return core::LintOverrideLevel::Warn;
        }
        if (Name == "Deny")
        {
            return core::LintOverrideLevel::Deny;
        }
        return std::nullopt;
    }

    std::string_view debugInfoLevelName(codegen::DebugInfoLevel Level) noexcept
    {
        switch (Level)
        {
        case codegen::DebugInfoLevel::None:
            return "None";
        case codegen::DebugInfoLevel::LineTablesOnly:
            return "LineTablesOnly";
        case codegen::DebugInfoLevel::Full:
            return "Full";
        }
        return "None";
    }

    std::optional<codegen::DebugInfoLevel> parseDebugInfoLevel(std::string_view Name) noexcept
    {
        if (Name == "None")
        {
            return codegen::DebugInfoLevel::None;
        }
        if (Name == "LineTablesOnly")
        {
            return codegen::DebugInfoLevel::LineTablesOnly;
        }
        if (Name == "Full")
        {
            return codegen::DebugInfoLevel::Full;
        }
        return std::nullopt;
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
        switch (Group)
        {
        case core::ProgramStaticExitDesc::Group::Allocator:
            return "Allocator";
        case core::ProgramStaticExitDesc::Group::Global:
            return "Global";
        case core::ProgramStaticExitDesc::Group::InstanceGlobal:
            return "InstanceGlobal";
        case core::ProgramStaticExitDesc::Group::StaticField:
            return "StaticField";
        }
        return "Global";
    }

    std::optional<core::ProgramStaticExitDesc::Group> parseStaticExitGroup(std::string_view Name) noexcept
    {
        if (Name == "Allocator")
        {
            return core::ProgramStaticExitDesc::Group::Allocator;
        }
        if (Name == "Global")
        {
            return core::ProgramStaticExitDesc::Group::Global;
        }
        if (Name == "InstanceGlobal")
        {
            return core::ProgramStaticExitDesc::Group::InstanceGlobal;
        }
        if (Name == "StaticField")
        {
            return core::ProgramStaticExitDesc::Group::StaticField;
        }
        return std::nullopt;
    }

    std::string_view fileReadKindName(sema::FileReadKind Kind) noexcept
    {
        return Kind == sema::FileReadKind::RawBytes ? "RawBytes" : "Utf8Text";
    }

    std::optional<sema::FileReadKind> parseFileReadKind(std::string_view Name) noexcept
    {
        if (Name == "Utf8Text")
        {
            return sema::FileReadKind::Utf8Text;
        }
        if (Name == "RawBytes")
        {
            return sema::FileReadKind::RawBytes;
        }
        return std::nullopt;
    }

    std::string_view loweredParamRoleName(hir::LoweredParamRole Role) noexcept
    {
        switch (Role)
        {
        case hir::LoweredParamRole::SretPointer:
            return "SretPointer";
        case hir::LoweredParamRole::ClosureEnvPtr:
            return "ClosureEnvPtr";
        case hir::LoweredParamRole::DirectScalarOrPtr:
            return "DirectScalarOrPtr";
        case hir::LoweredParamRole::InRegPadding:
            return "InRegPadding";
        case hir::LoweredParamRole::IndirectByValPtr:
            return "IndirectByValPtr";
        case hir::LoweredParamRole::IndirectCallerCopyPtr:
            return "IndirectCallerCopyPtr";
        case hir::LoweredParamRole::IndirectOwnedParamPtr:
            return "IndirectOwnedParamPtr";
        case hir::LoweredParamRole::IndirectTransferParamPtr:
            return "IndirectTransferParamPtr";
        case hir::LoweredParamRole::DirectAggregate:
            return "DirectAggregate";
        case hir::LoweredParamRole::DirectInRegHvaAggregate:
            return "DirectInRegHvaAggregate";
        case hir::LoweredParamRole::ExpandedStackAggregate:
            return "ExpandedStackAggregate";
        }
        return "DirectScalarOrPtr";
    }

    std::optional<hir::LoweredParamRole> parseLoweredParamRole(std::string_view Name) noexcept
    {
        static constexpr std::pair<std::string_view, hir::LoweredParamRole> Table[] = {
            {"SretPointer", hir::LoweredParamRole::SretPointer},
            {"ClosureEnvPtr", hir::LoweredParamRole::ClosureEnvPtr},
            {"DirectScalarOrPtr", hir::LoweredParamRole::DirectScalarOrPtr},
            {"InRegPadding", hir::LoweredParamRole::InRegPadding},
            {"IndirectByValPtr", hir::LoweredParamRole::IndirectByValPtr},
            {"IndirectCallerCopyPtr", hir::LoweredParamRole::IndirectCallerCopyPtr},
            {"IndirectOwnedParamPtr", hir::LoweredParamRole::IndirectOwnedParamPtr},
            {"IndirectTransferParamPtr", hir::LoweredParamRole::IndirectTransferParamPtr},
            {"DirectAggregate", hir::LoweredParamRole::DirectAggregate},
            {"DirectInRegHvaAggregate", hir::LoweredParamRole::DirectInRegHvaAggregate},
            {"ExpandedStackAggregate", hir::LoweredParamRole::ExpandedStackAggregate},
        };
        for (const auto& Entry : Table)
        {
            if (Entry.first == Name)
            {
                return Entry.second;
            }
        }
        return std::nullopt;
    }

    std::string_view loweredReturnRoleName(hir::LoweredReturnRole Role) noexcept
    {
        switch (Role)
        {
        case hir::LoweredReturnRole::Void:
            return "Void";
        case hir::LoweredReturnRole::DirectScalarOrPtr:
            return "DirectScalarOrPtr";
        case hir::LoweredReturnRole::DirectAggregate:
            return "DirectAggregate";
        case hir::LoweredReturnRole::IndirectSret:
            return "IndirectSret";
        }
        return "Void";
    }

    std::optional<hir::LoweredReturnRole> parseLoweredReturnRole(std::string_view Name) noexcept
    {
        if (Name == "Void")
        {
            return hir::LoweredReturnRole::Void;
        }
        if (Name == "DirectScalarOrPtr")
        {
            return hir::LoweredReturnRole::DirectScalarOrPtr;
        }
        if (Name == "DirectAggregate")
        {
            return hir::LoweredReturnRole::DirectAggregate;
        }
        if (Name == "IndirectSret")
        {
            return hir::LoweredReturnRole::IndirectSret;
        }
        return std::nullopt;
    }

    std::string_view physicalTypeKindName(hir::PhysicalType::Kind Form) noexcept
    {
        switch (Form)
        {
        case hir::PhysicalType::Kind::Void:
            return "Void";
        case hir::PhysicalType::Kind::Integer:
            return "Integer";
        case hir::PhysicalType::Kind::Float:
            return "Float";
        case hir::PhysicalType::Kind::Pointer:
            return "Pointer";
        case hir::PhysicalType::Kind::Vector:
            return "Vector";
        case hir::PhysicalType::Kind::Array:
            return "Array";
        case hir::PhysicalType::Kind::Aggregate:
            return "Aggregate";
        case hir::PhysicalType::Kind::Storage:
            return "Storage";
        }
        return "Void";
    }

    std::optional<hir::PhysicalType::Kind> parsePhysicalTypeKind(std::string_view Name) noexcept
    {
        if (Name == "Void")
        {
            return hir::PhysicalType::Kind::Void;
        }
        if (Name == "Integer")
        {
            return hir::PhysicalType::Kind::Integer;
        }
        if (Name == "Float")
        {
            return hir::PhysicalType::Kind::Float;
        }
        if (Name == "Pointer")
        {
            return hir::PhysicalType::Kind::Pointer;
        }
        if (Name == "Vector")
        {
            return hir::PhysicalType::Kind::Vector;
        }
        if (Name == "Array")
        {
            return hir::PhysicalType::Kind::Array;
        }
        if (Name == "Aggregate")
        {
            return hir::PhysicalType::Kind::Aggregate;
        }
        if (Name == "Storage")
        {
            return hir::PhysicalType::Kind::Storage;
        }
        return std::nullopt;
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
#define INK_DIAGNOSTIC_ARGUMENT_NAME(Item)         \
    if (Name == #Item)                             \
    {                                              \
        return core::DiagnosticArgumentName::Item; \
    }
#include "ink/core/diagnostic/diagnostic_argument_name.def"
#undef INK_DIAGNOSTIC_ARGUMENT_NAME
        return std::nullopt;
    }
} // namespace ink::inkmeta::wire
