#include "ink/codegen/debug_info_emitter.h"
#include "runtime_layouts.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/hir/types.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"

#include <llvm/BinaryFormat/Dwarf.h>
#include <llvm/IR/DebugInfo.h>
#include <llvm/TargetParser/Triple.h>

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

namespace ink::codegen
{
    namespace
    {
        std::pair<std::string, std::string> splitFileAndDirectory(std::string_view DisplayPath)
        {
            if (DisplayPath.empty())
            {
                return {"<unknown>", "."};
            }
            if (auto Parsed = core::pathFromUtf8(DisplayPath); Parsed.has_value())
            {
                const std::filesystem::path FileName = Parsed->filename();
                const std::filesystem::path ParentDir = Parsed->parent_path();
                const std::string FileStr = core::pathToUtf8(FileName).value_or(std::string(DisplayPath));
                const std::string DirStr = ParentDir.empty() ? std::string(".") : core::pathToUtf8(ParentDir).value_or(std::string("."));
                return {FileStr.empty() ? std::string("<unknown>") : FileStr, DirStr.empty() ? std::string(".") : DirStr};
            }
            const std::size_t Slash = DisplayPath.find_last_of("/\\");
            if (Slash == std::string_view::npos)
            {
                return {std::string(DisplayPath), "."};
            }
            std::string Dir(DisplayPath.substr(0U, Slash));
            std::string File(DisplayPath.substr(Slash + 1U));
            return {File.empty() ? std::string("<unknown>") : std::move(File), Dir.empty() ? std::string(".") : std::move(Dir)};
        }

        unsigned dwarfEncodingForBuiltin(hir::SemTypeKind Kind) noexcept
        {
            switch (Kind)
            {
            case hir::SemTypeKind::Bool:
                return llvm::dwarf::DW_ATE_boolean;
            case hir::SemTypeKind::Char:
                return llvm::dwarf::DW_ATE_UTF;
            case hir::SemTypeKind::Int:
            case hir::SemTypeKind::ISize:
                return llvm::dwarf::DW_ATE_signed;
            case hir::SemTypeKind::UInt:
            case hir::SemTypeKind::USize:
                return llvm::dwarf::DW_ATE_unsigned;
            case hir::SemTypeKind::Float32:
            case hir::SemTypeKind::Float64:
                return llvm::dwarf::DW_ATE_float;
            default:
                return llvm::dwarf::DW_ATE_unsigned;
            }
        }
    } // namespace

    DebugInfoEmitter::DebugInfoEmitter(llvm::Module& Mod, const sema::SemaSession& Session, DebugInfoLevel Level, bool IsOptimized, std::string_view ProducerName)
        : Mod(Mod),
          Session(Session),
          Level(Level)
    {
        if (Level == DebugInfoLevel::None)
        {
            return;
        }
        const llvm::Triple& Triple = Mod.getTargetTriple();
        if (Triple.isOSBinFormatCOFF())
        {
            if (Mod.getModuleFlag("CodeView") == nullptr)
            {
                Mod.addModuleFlag(llvm::Module::Warning, "CodeView", 1U);
            }
        }
        else
        {
            if (Mod.getModuleFlag("Dwarf Version") == nullptr)
            {
                Mod.addModuleFlag(llvm::Module::Warning, "Dwarf Version", 5U);
            }
        }
        if (Mod.getModuleFlag("Debug Info Version") == nullptr)
        {
            Mod.addModuleFlag(llvm::Module::Warning, "Debug Info Version", llvm::DEBUG_METADATA_VERSION);
        }

        Builder = std::make_unique<llvm::DIBuilder>(Mod);
        std::string RootFile = Mod.getName().empty() ? std::string("<ink>") : Mod.getName().str();
        std::string RootDir = Session.options().PackageRootDir.empty() ? std::string(".") : Session.options().PackageRootDir;
        if (Session.options().SingleFileRootSource.has_value() && !Session.options().SingleFileRootSource->empty())
        {
            auto [FilePart, DirPart] = splitFileAndDirectory(*Session.options().SingleFileRootSource);
            RootFile = std::move(FilePart);
            RootDir = std::move(DirPart);
        }
        FallbackFile = Builder->createFile(RootFile, RootDir);
        const auto EmissionKind = Level == DebugInfoLevel::LineTablesOnly ? llvm::DICompileUnit::LineTablesOnly : llvm::DICompileUnit::FullDebug;
        CompileUnit = Builder->createCompileUnit(llvm::dwarf::DW_LANG_C_plus_plus_14, FallbackFile, ProducerName, IsOptimized, "", 0U, "", EmissionKind);
    }

    DebugInfoEmitter::~DebugInfoEmitter()
    {
        finalize();
    }

    DebugInfoEmitter::LineCol DebugInfoEmitter::resolveLineColumn(core::SourceId Source, core::SourceRange Span) const noexcept
    {
        LineCol Result;
        if (!Source.valid())
        {
            return Result;
        }
        const auto Buffer = Session.context().sourceManager().findSource(Source);
        if (!Buffer)
        {
            return Result;
        }
        const std::size_t Offset = Span.isValid() ? static_cast<std::size_t>(Span.getBegin().getByteOffset()) : 0U;
        const std::size_t Line = Buffer->lineNumber(Offset);
        const std::size_t Column = Buffer->byteColumn(Line, Offset);
        Result.Line = static_cast<unsigned>(std::max<std::size_t>(1U, Line));
        Result.Column = static_cast<unsigned>(std::max<std::size_t>(1U, Column));
        return Result;
    }

    llvm::DIFile* DebugInfoEmitter::getOrCreateFile(core::SourceId Source)
    {
        if (!enabled())
        {
            return nullptr;
        }
        if (!Source.valid())
        {
            return FallbackFile;
        }
        const std::uint32_t Key = static_cast<std::uint32_t>(Source.value());
        if (const auto It = FilesBySourceId.find(Key); It != FilesBySourceId.end())
        {
            return It->second;
        }
        llvm::DIFile* File = FallbackFile;
        if (const auto Buffer = Session.context().sourceManager().findSource(Source))
        {
            auto [FilePart, DirPart] = splitFileAndDirectory(Buffer->name());
            File = Builder->createFile(FilePart, DirPart);
        }
        FilesBySourceId.emplace(Key, File);
        return File;
    }

    llvm::DIScope* DebugInfoEmitter::getOrCreateModuleScope(sema::ModuleId Module)
    {
        if (!enabled() || !Module.valid())
        {
            return CompileUnit;
        }
        if (const auto It = ScopesByModuleId.find(Module.Index); It != ScopesByModuleId.end())
        {
            return It->second;
        }
        const sema::ModuleInterface* ModInfo = Session.getModule(Module);
        if (ModInfo == nullptr || ModInfo->canonicalPath().empty())
        {
            ScopesByModuleId.emplace(Module.Index, CompileUnit);
            return CompileUnit;
        }
        llvm::DIScope* Current = CompileUnit;
        std::string Prefix;
        std::string_view Remaining = ModInfo->canonicalPath();
        while (!Remaining.empty())
        {
            const std::size_t Dot = Remaining.find('.');
            const std::string_view Segment = Dot == std::string_view::npos ? Remaining : Remaining.substr(0U, Dot);
            if (!Prefix.empty())
            {
                Prefix.push_back('.');
            }
            Prefix.append(Segment);
            if (const auto NsIt = ScopesByNamespacePath.find(Prefix); NsIt != ScopesByNamespacePath.end())
            {
                Current = NsIt->second;
            }
            else
            {
                Current = Builder->createNameSpace(Current, Segment, false);
                ScopesByNamespacePath.emplace(Prefix, Current);
            }
            if (Dot == std::string_view::npos)
            {
                break;
            }
            Remaining.remove_prefix(Dot + 1U);
        }
        ScopesByModuleId.emplace(Module.Index, Current);
        return Current;
    }

    llvm::DISubroutineType* DebugInfoEmitter::createSubroutineType(const hir::SemFuncSig& Sig)
    {
        if (!isFull())
        {
            return Builder->createSubroutineType(Builder->getOrCreateTypeArray({}));
        }
        std::vector<llvm::Metadata*> Types;
        Types.reserve(Sig.Params.size() + 2U);
        Types.push_back(getOrCreateType(Sig.ReturnType));
        if (Sig.ReceiverType.valid())
        {
            Types.push_back(getOrCreateType(Sig.ReceiverType));
        }
        for (const auto& Param : Sig.Params)
        {
            Types.push_back(getOrCreateType(Param.Type));
        }
        return Builder->createSubroutineType(Builder->getOrCreateTypeArray(Types));
    }

    llvm::DISubprogram* DebugInfoEmitter::attachFunction(llvm::Function& Fn, const hir::HirFuncBody& Body)
    {
        if (!enabled() || Fn.isDeclaration())
        {
            return nullptr;
        }
        if (auto* Existing = Fn.getSubprogram())
        {
            return Existing;
        }
        const auto* Header = Body.OwnerDef.valid() ? Session.findLoadedDeclHeader(Body.OwnerDef) : nullptr;
        const core::SourceId Source = Body.Source.valid() ? Body.Source : (Header != nullptr ? Header->Origin.Source : core::SourceId{});
        const core::SourceRange Span = Body.Span.isValid() ? Body.Span : (Header != nullptr ? Header->Origin.Span : core::SourceRange{});
        llvm::DIFile* File = getOrCreateFile(Source);
        const LineCol Pos = resolveLineColumn(Source, Span);
        std::string DisplayName = Fn.getName().str();
        if (Header != nullptr && Header->Name != core::NAME_None)
        {
            DisplayName = std::string(core::NamePool::instance().text(Header->Name));
        }
        llvm::DIScope* Scope = isFull() && Header != nullptr ? getOrCreateModuleScope(sema::ModuleId{Header->Def.ModuleIndex}) : static_cast<llvm::DIScope*>(File);
        llvm::DISubroutineType* FnType = createSubroutineType(Body.Signature);
        llvm::DISubprogram::DISPFlags SpFlags = llvm::DISubprogram::SPFlagDefinition;
        if (Fn.hasLocalLinkage())
        {
            SpFlags |= llvm::DISubprogram::SPFlagLocalToUnit;
        }
        if (CompileUnit->isOptimized())
        {
            SpFlags |= llvm::DISubprogram::SPFlagOptimized;
        }
        llvm::DISubprogram* Sp = Builder->createFunction(Scope, DisplayName, Fn.getName(), File, Pos.Line, FnType, Pos.Line, llvm::DINode::FlagPrototyped, SpFlags);
        Fn.setSubprogram(Sp);
        return Sp;
    }

    llvm::DISubprogram* DebugInfoEmitter::attachSyntheticFunction(llvm::Function& Fn, std::string_view Name, core::SourceId Source, core::SourceRange Span)
    {
        if (!enabled() || Fn.isDeclaration())
        {
            return nullptr;
        }
        if (auto* Existing = Fn.getSubprogram())
        {
            return Existing;
        }
        llvm::DIFile* File = getOrCreateFile(Source);
        const LineCol Pos = resolveLineColumn(Source, Span);
        llvm::DISubroutineType* FnType = Builder->createSubroutineType(Builder->getOrCreateTypeArray({}));
        llvm::DISubprogram::DISPFlags SpFlags = llvm::DISubprogram::SPFlagDefinition;
        if (Fn.hasLocalLinkage())
        {
            SpFlags |= llvm::DISubprogram::SPFlagLocalToUnit;
        }
        if (CompileUnit->isOptimized())
        {
            SpFlags |= llvm::DISubprogram::SPFlagOptimized;
        }
        llvm::DISubprogram* Sp = Builder->createFunction(File, Name, Fn.getName(), File, Pos.Line, FnType, Pos.Line, llvm::DINode::FlagArtificial, SpFlags);
        Fn.setSubprogram(Sp);
        return Sp;
    }

    llvm::DILocation* DebugInfoEmitter::locationFor(llvm::DIScope* Scope, core::SourceId Source, core::SourceRange Span, hir::HirOriginId Origin)
    {
        if (!enabled() || Scope == nullptr)
        {
            return nullptr;
        }
        const LineCol Pos = resolveLineColumn(Source, Span);
        llvm::DILocation* InlinedAt = nullptr;
        if (isFull())
        {
            const auto* Orig = Session.findHirOrigin(Origin);
            if (Orig != nullptr && Orig->Parent.has_value())
            {
                const auto* Parent = Session.findHirOrigin(*Orig->Parent);
                if (Parent != nullptr && Parent->Source.valid())
                {
                    InlinedAt = locationFor(Scope, Parent->Source, Parent->Span, Parent->Parent.value_or(hir::HirOriginId{}));
                }
            }
        }
        return llvm::DILocation::get(Mod.getContext(), Pos.Line, Pos.Column, Scope, InlinedAt);
    }

    llvm::DIType* DebugInfoEmitter::getOrCreateType(hir::TypeId Type)
    {
        if (!isFull() || !Type.valid())
        {
            return nullptr;
        }
        if (const auto It = TypesById.find(Type.Index); It != TypesById.end())
        {
            return It->second;
        }
        llvm::DIType* Created = createTypeImpl(Type);
        TypesById[Type.Index] = Created;
        return Created;
    }

    llvm::DIType* DebugInfoEmitter::u8DebugType()
    {
        if (CachedU8Type == nullptr)
        {
            CachedU8Type = Builder->createBasicType("u8", 8U, llvm::dwarf::DW_ATE_unsigned);
        }
        return CachedU8Type;
    }

    llvm::DIType* DebugInfoEmitter::usizeDebugType()
    {
        if (CachedUSizeType == nullptr)
        {
            CachedUSizeType = Builder->createBasicType("usize", static_cast<std::uint64_t>(Session.target().pointerWidth()), llvm::dwarf::DW_ATE_unsigned);
        }
        return CachedUSizeType;
    }

    llvm::DIType* DebugInfoEmitter::voidPtrDebugType()
    {
        if (CachedVoidPtrType == nullptr)
        {
            const std::uint64_t PtrBits = static_cast<std::uint64_t>(Session.target().pointerWidth());
            const std::uint32_t PtrAlignBits = static_cast<std::uint32_t>(Session.target().pointerAlignment() * 8U);
            CachedVoidPtrType = Builder->createPointerType(nullptr, PtrBits, PtrAlignBits);
        }
        return CachedVoidPtrType;
    }

    llvm::DIType* DebugInfoEmitter::createTypeImpl(hir::TypeId Type)
    {
        const hir::SemType& Info = Session.typeTable().get(Type);
        const std::uint64_t PtrBits = static_cast<std::uint64_t>(Session.target().pointerWidth());
        const std::uint32_t PtrAlignBits = static_cast<std::uint32_t>(Session.target().pointerAlignment() * 8U);
        const auto* Layout = Session.layoutTable().findLayout(Type);
        const std::uint64_t SizeBits = Layout != nullptr ? Layout->ByteSize * 8U : 0U;
        const std::uint32_t AlignBits = Layout != nullptr ? static_cast<std::uint32_t>(Layout->ByteAlign * 8U) : 8U;

        switch (Info.Kind)
        {
        case hir::SemTypeKind::Void:
        case hir::SemTypeKind::Error:
            return nullptr;
        case hir::SemTypeKind::Bool:
            return Builder->createBasicType("bool", 8U, llvm::dwarf::DW_ATE_boolean);
        case hir::SemTypeKind::Char:
            return Builder->createBasicType("char", 32U, llvm::dwarf::DW_ATE_UTF);
        case hir::SemTypeKind::Int:
        case hir::SemTypeKind::UInt:
        case hir::SemTypeKind::ISize:
        case hir::SemTypeKind::USize:
        case hir::SemTypeKind::Float32:
        case hir::SemTypeKind::Float64:
            {
                if (Info.Kind == hir::SemTypeKind::UInt && Info.BitWidth == 8U)
                {
                    return u8DebugType();
                }
                if (Info.Kind == hir::SemTypeKind::USize)
                {
                    return usizeDebugType();
                }
                const std::uint64_t Bits = Info.Kind == hir::SemTypeKind::ISize ? PtrBits : (Info.Kind == hir::SemTypeKind::Float32 ? 32U : (Info.Kind == hir::SemTypeKind::Float64 ? 64U : static_cast<std::uint64_t>(Info.BitWidth)));
                const std::string_view Name = hir::TypeTable::builtinName(Info);
                return Builder->createBasicType(Name.empty() ? "scalar" : Name, Bits, dwarfEncodingForBuiltin(Info.Kind));
            }
        case hir::SemTypeKind::String:
            {
                llvm::DIType* U8PtrTy = Builder->createPointerType(u8DebugType(), PtrBits, PtrAlignBits);
                auto* DataMember = Builder->createMemberType(CompileUnit, "data", FallbackFile, 0U, PtrBits, PtrAlignBits, 0U, llvm::DINode::FlagZero, U8PtrTy);
                auto* LenMember = Builder->createMemberType(CompileUnit, "tagged_len", FallbackFile, 0U, PtrBits, PtrAlignBits, PtrBits, llvm::DINode::FlagZero, usizeDebugType());
                return Builder->createStructType(CompileUnit, "string", FallbackFile, 0U, PtrBits * 2U, PtrAlignBits, llvm::DINode::FlagZero, nullptr, Builder->getOrCreateArray({DataMember, LenMember}));
            }
        case hir::SemTypeKind::Pointer:
        case hir::SemTypeKind::Reference:
            {
                if (hir::isInterfaceHandle(Session.typeTable(), Info))
                {
                    llvm::DIType* VoidPtrTy = voidPtrDebugType();
                    auto* DataMember = Builder->createMemberType(CompileUnit, "data", FallbackFile, 0U, PtrBits, PtrAlignBits, 0U, llvm::DINode::FlagZero, VoidPtrTy);
                    auto* TableMember = Builder->createMemberType(CompileUnit, "itable", FallbackFile, 0U, PtrBits, PtrAlignBits, PtrBits, llvm::DINode::FlagZero, VoidPtrTy);
                    return Builder->createStructType(CompileUnit, "ink_interface_ref", FallbackFile, 0U, PtrBits * 2U, PtrAlignBits, llvm::DINode::FlagZero, nullptr, Builder->getOrCreateArray({DataMember, TableMember}));
                }
                llvm::DIType* Pointee = getOrCreateType(Info.ElementType);
                if (Info.IsConstQual && Pointee != nullptr)
                {
                    Pointee = Builder->createQualifiedType(llvm::dwarf::DW_TAG_const_type, Pointee);
                }
                if (Info.Kind == hir::SemTypeKind::Reference)
                {
                    return Builder->createReferenceType(llvm::dwarf::DW_TAG_reference_type, Pointee, PtrBits, PtrAlignBits);
                }
                return Builder->createPointerType(Pointee, PtrBits, PtrAlignBits);
            }
        case hir::SemTypeKind::Array:
            {
                llvm::DIType* Elem = getOrCreateType(Info.ElementType);
                auto* Subrange = Builder->getOrCreateSubrange(0, static_cast<std::int64_t>(Info.ArrayCount));
                auto Subscripts = Builder->getOrCreateArray({Subrange});
                return Builder->createArrayType(SizeBits, AlignBits, Elem, Subscripts);
            }
        case hir::SemTypeKind::Slice:
            {
                llvm::DIType* PtrTy = Builder->createPointerType(getOrCreateType(Info.ElementType), PtrBits, PtrAlignBits);
                auto* DataMember = Builder->createMemberType(CompileUnit, "data", FallbackFile, 0U, PtrBits, PtrAlignBits, 0U, llvm::DINode::FlagZero, PtrTy);
                auto* CountMember = Builder->createMemberType(CompileUnit, "count", FallbackFile, 0U, PtrBits, PtrAlignBits, PtrBits, llvm::DINode::FlagZero, usizeDebugType());
                return Builder->createStructType(CompileUnit, Info.IsConstQual ? "slice" : "mut_slice", FallbackFile, 0U, PtrBits * 2U, PtrAlignBits, llvm::DINode::FlagZero, nullptr, Builder->getOrCreateArray({DataMember, CountMember}));
            }
        case hir::SemTypeKind::Function:
            {
                if (Info.FuncSig != nullptr)
                {
                    if (hir::isSingleSlotFunction(*Info.FuncSig))
                    {
                        llvm::DISubroutineType* Sub = createSubroutineType(*Info.FuncSig);
                        return Builder->createPointerType(Sub, PtrBits, PtrAlignBits);
                    }
                    const std::uint64_t StorageBytes = funcValueStorageBytes(Session.target());
                    const std::uint64_t StorageBits = StorageBytes * 8U;
                    const std::uint32_t FuncAlignBits = static_cast<std::uint32_t>(hir::funcValueStorageAlign(Session.target()) * 8U);
                    auto* Subrange = Builder->getOrCreateSubrange(0, static_cast<std::int64_t>(StorageBytes));
                    llvm::DIType* StorageArrTy = Builder->createArrayType(StorageBits, 8U, u8DebugType(), Builder->getOrCreateArray({Subrange}));
                    auto* StorageMember = Builder->createMemberType(CompileUnit, "storage", FallbackFile, 0U, StorageBits, 8U, 0U, llvm::DINode::FlagZero, StorageArrTy);
                    auto* VtableMember = Builder->createMemberType(CompileUnit, "vtable_ptr", FallbackFile, 0U, PtrBits, PtrAlignBits, StorageBits, llvm::DINode::FlagZero, voidPtrDebugType());
                    return Builder->createStructType(CompileUnit, "ink_func_value", FallbackFile, 0U, StorageBits + PtrBits, FuncAlignBits, llvm::DINode::FlagZero, nullptr, Builder->getOrCreateArray({StorageMember, VtableMember}));
                }
                return voidPtrDebugType();
            }
        case hir::SemTypeKind::Tuple:
        case hir::SemTypeKind::Closure:
            {
                const std::string Name = Info.Kind == hir::SemTypeKind::Tuple ? std::string("tuple") : ("closure#" + std::to_string(Type.Index));
                llvm::DICompositeType* Placeholder = Builder->createStructType(CompileUnit, Name, FallbackFile, 0U, SizeBits, AlignBits, llvm::DINode::FlagZero, nullptr, llvm::DINodeArray{});
                TypesById[Type.Index] = Placeholder;
                std::vector<llvm::Metadata*> Members;
                if (Layout != nullptr)
                {
                    Members.reserve(Layout->Fields.size());
                    for (std::size_t I = 0U; I < Layout->Fields.size(); ++I)
                    {
                        const auto& Field = Layout->Fields[I];
                        const std::string FieldName = (Info.Kind == hir::SemTypeKind::Closure && Field.Name != core::NAME_None) ? std::string(core::NamePool::instance().text(Field.Name)) : ("_" + std::to_string(I));
                        llvm::DIType* FieldTy = getOrCreateType(Field.FieldType);
                        Members.push_back(Builder->createMemberType(Placeholder, FieldName, FallbackFile, 0U, Field.ByteSize * 8U, static_cast<std::uint32_t>(Field.EffectiveAlign * 8U), Field.ByteOffset * 8U, llvm::DINode::FlagZero, FieldTy));
                    }
                }
                Builder->replaceArrays(Placeholder, Builder->getOrCreateArray(Members));
                return Placeholder;
            }
        case hir::SemTypeKind::Nominal:
        case hir::SemTypeKind::NominalInstance:
            {
                const auto* Header = Info.NominalDef.valid() ? Session.findLoadedDeclHeader(Info.NominalDef) : nullptr;
                std::string Name = (Header != nullptr && Header->Name != core::NAME_None) ? std::string(core::NamePool::instance().text(Header->Name)) : ("nominal." + std::to_string(Type.Index));
                if (Info.Kind == hir::SemTypeKind::NominalInstance && Header != nullptr && Header->Name != core::NAME_None)
                {
                    Name.push_back('#');
                    Name.append(std::to_string(Type.Index));
                }
                llvm::DIFile* File = Header != nullptr ? getOrCreateFile(Header->Origin.Source) : FallbackFile;
                const LineCol Pos = Header != nullptr ? resolveLineColumn(Header->Origin.Source, Header->Origin.Span) : LineCol{};
                llvm::DIScope* Scope = Header != nullptr ? getOrCreateModuleScope(sema::ModuleId{Header->Def.ModuleIndex}) : static_cast<llvm::DIScope*>(CompileUnit);
                if ((Header != nullptr && Header->Kind == sema::SemDeclKind::Enum) || (Layout != nullptr && Layout->EnumStorageType.valid()))
                {
                    llvm::DIType* Underlying = (Layout != nullptr && Layout->EnumStorageType.valid()) ? getOrCreateType(Layout->EnumStorageType) : nullptr;
                    const std::uint64_t EnumBits = SizeBits > 0U ? SizeBits : (Underlying != nullptr ? Underlying->getSizeInBits() : 32U);
                    if (Underlying == nullptr)
                    {
                        Underlying = Builder->createBasicType("i" + std::to_string(EnumBits), EnumBits, llvm::dwarf::DW_ATE_signed);
                    }
                    std::vector<llvm::Metadata*> Enumerators;
                    if (const auto* NominalInfo = Session.layoutTable().findNominalInfo(Type))
                    {
                        Enumerators.reserve(NominalInfo->EnumVariants.size());
                        for (const auto& Variant : NominalInfo->EnumVariants)
                        {
                            const std::string_view VariantName = Variant.Name != core::NAME_None ? core::NamePool::instance().text(Variant.Name) : std::string_view("variant");
                            Enumerators.push_back(Builder->createEnumerator(VariantName, Variant.DiscriminantBits, !Variant.IsSigned));
                        }
                    }
                    return Builder->createEnumerationType(Scope, Name, File, Pos.Line, EnumBits, AlignBits, Builder->getOrCreateArray(Enumerators), Underlying);
                }
                const bool IsUnion = (Header != nullptr && Header->Kind == sema::SemDeclKind::Union) || (Layout != nullptr && Layout->IsUnion);
                llvm::DICompositeType* Composite = IsUnion ? Builder->createUnionType(Scope, Name, File, Pos.Line, SizeBits, AlignBits, llvm::DINode::FlagZero, llvm::DINodeArray{}) : Builder->createStructType(Scope, Name, File, Pos.Line, SizeBits, AlignBits, llvm::DINode::FlagZero, nullptr, llvm::DINodeArray{});
                TypesById[Type.Index] = Composite;
                if (Layout != nullptr)
                {
                    std::vector<llvm::Metadata*> Members;
                    Members.reserve(Layout->Fields.size());
                    for (std::size_t I = 0U; I < Layout->Fields.size(); ++I)
                    {
                        const auto& Field = Layout->Fields[I];
                        const std::string FieldName = Field.Name != core::NAME_None ? std::string(core::NamePool::instance().text(Field.Name)) : ("field_" + std::to_string(I));
                        llvm::DIType* FieldTy = getOrCreateType(Field.FieldType);
                        Members.push_back(Builder->createMemberType(Composite, FieldName, File, Pos.Line, Field.ByteSize * 8U, static_cast<std::uint32_t>(Field.EffectiveAlign * 8U), Field.ByteOffset * 8U, llvm::DINode::FlagZero, FieldTy));
                    }
                    Builder->replaceArrays(Composite, Builder->getOrCreateArray(Members));
                }
                return Composite;
            }
        default:
            return Builder->createBasicType("opaque", SizeBits > 0U ? SizeBits : PtrBits, llvm::dwarf::DW_ATE_unsigned);
        }
    }

    void DebugInfoEmitter::declareLocal(llvm::DIScope* Scope, llvm::Value* Storage, std::string_view Name, hir::TypeId Type, core::SourceId Source, core::SourceRange Span, std::uint32_t ArgNo, llvm::IRBuilder<>& IrBuilder)
    {
        if (!isFull() || Scope == nullptr || Storage == nullptr || Name.empty() || IrBuilder.GetInsertBlock() == nullptr)
        {
            return;
        }
        llvm::DIType* DiType = getOrCreateType(Type);
        if (DiType == nullptr)
        {
            return;
        }
        llvm::DIFile* File = getOrCreateFile(Source);
        const LineCol Pos = resolveLineColumn(Source, Span);
        llvm::DILocalVariable* Var = ArgNo > 0U ? Builder->createParameterVariable(Scope, Name, ArgNo, File, Pos.Line, DiType, true) : Builder->createAutoVariable(Scope, Name, File, Pos.Line, DiType, true);
        llvm::DILocation* Loc = locationFor(Scope, Source, Span);
        if (Loc == nullptr)
        {
            return;
        }
        Builder->insertDeclare(Storage, Var, Builder->createExpression(), Loc, IrBuilder.GetInsertBlock());
    }

    void DebugInfoEmitter::finalize()
    {
        if (Builder && !Finalized)
        {
            Finalized = true;
            Builder->finalize();
        }
    }
} // namespace ink::codegen
