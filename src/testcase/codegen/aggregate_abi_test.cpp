#include "codegen_test_helpers.h"

#include "ink/hir/aggregate_mapping.h"

#include <llvm/ADT/SmallString.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/IR/Mangler.h>
#include <llvm/IRReader/IRReader.h>
#include <llvm/Object/ObjectFile.h>
#include <llvm/Support/MemoryBufferRef.h>
#include <llvm/Support/Process.h>
#include <llvm/Support/SourceMgr.h>
#include <llvm/Support/raw_ostream.h>

#include <array>
#include <initializer_list>
#include <memory>
#include <set>

namespace ink::codegen::test
{
    namespace
    {
        hir::TypeId record(sema::SemaSession& Session, std::uint32_t Index, std::uint64_t Size, std::uint64_t Alignment, std::span<const hir::FieldLayout> Fields, bool IsUnion = false, std::uint64_t RequiredAlign = 1U)
        {
            const auto Type = Session.typeTable().internNominal({1U, Index}, hir::TypeFlags::IsUnmanaged | hir::TypeFlags::HasTrivialDrop);
            Session.storeComputedLayout({.Type = Type, .ByteSize = Size, .ByteAlign = Alignment, .RequiredAlign = RequiredAlign, .IsReprC = true, .Fields = Fields, .IsUnion = IsUnion});
            return Type;
        }

        hir::FieldLayout field(hir::TypeId Type, std::uint64_t Offset, std::uint64_t Size)
        {
            return {.FieldType = Type, .ByteOffset = Offset, .ByteSize = Size, .EffectiveAlign = Size};
        }

        std::optional<LoweredFuncAbi> roundTrip(AbiLowering& Abi, hir::TypeId Type, hir::AbiKind Kind)
        {
            const std::array Params = {hir::SemFuncParam{Type}};
            return Abi.lowerFunctionSignature({.Abi = Kind, .Params = Params, .ReturnType = Type});
        }

        bool byteArray(llvm::Type* Type)
        {
            return Type->isArrayTy() && Type->getArrayElementType()->isIntegerTy(8U);
        }

        // Compare both modules in one LLVMContext. Scalar and vector types are
        // uniqued, but Clang's named records and Ink's literal records are not.
        bool sameAbiType(const llvm::DataLayout& Layout, llvm::Type* Expected, llvm::Type* Actual, bool Storage)
        {
            if (Expected == Actual)
            {
                return true;
            }
            if (!Expected || !Actual || !Expected->isSized() || !Actual->isSized() || Layout.getTypeAllocSize(Expected) != Layout.getTypeAllocSize(Actual))
            {
                return false;
            }
            if (!Storage && Layout.getABITypeAlign(Expected) != Layout.getABITypeAlign(Actual))
            {
                return false;
            }
            if (Expected->isArrayTy() && Actual->isArrayTy())
            {
                return Expected->getArrayNumElements() == Actual->getArrayNumElements() && sameAbiType(Layout, Expected->getArrayElementType(), Actual->getArrayElementType(), Storage);
            }
            auto* Ref = llvm::dyn_cast<llvm::StructType>(Expected);
            auto* Ink = llvm::dyn_cast<llvm::StructType>(Actual);
            if (Storage && Ref && Ref->hasName() && Ref->getName().starts_with("union.") && byteArray(Actual))
            {
                // Clang names one arm, Ink stores the union as its raw bytes.
                return true;
            }
            if (!Ref || !Ink)
            {
                return false;
            }
            const auto* RefLayout = Layout.getStructLayout(Ref);
            const auto* InkLayout = Layout.getStructLayout(Ink);
            unsigned Index = 0U;
            for (unsigned Field = 0U; Field < Ink->getNumElements(); ++Field)
            {
                const auto Offset = InkLayout->getElementOffset(Field);
                const auto Next = Index < Ref->getNumElements() ? RefLayout->getElementOffset(Index) : RefLayout->getSizeInBytes();
                auto* Type = Ink->getElementType(Field);
                // Explicit byte padding may occupy only a real gap in the
                // reference storage. Never erase a physical argument lane.
                if (Storage && byteArray(Type) && Offset < Next && Offset + Layout.getTypeAllocSize(Type) <= Next)
                {
                    continue;
                }
                if (Index == Ref->getNumElements() || Offset != Next || !sameAbiType(Layout, Ref->getElementType(Index), Type, Storage))
                {
                    return false;
                }
                ++Index;
            }
            return Index == Ref->getNumElements();
        }

        bool sameAbiAttributes(const llvm::DataLayout& Layout, llvm::AttributeSet Ref, llvm::AttributeSet Ink, llvm::MaybeAlign CopyAlign = {})
        {
            for (const auto Kind : {llvm::Attribute::SExt, llvm::Attribute::ZExt, llvm::Attribute::InReg})
            {
                if (Ref.hasAttribute(Kind) != Ink.hasAttribute(Kind))
                {
                    return false;
                }
            }
            const auto Alignment = Ref.getAlignment() ? Ref.getAlignment() : CopyAlign;
            return Alignment == Ink.getAlignment() && Ref.getStackAlignment() == Ink.getStackAlignment() && sameAbiType(Layout, Ref.getStructRetType(), Ink.getStructRetType(), true) && sameAbiType(Layout, Ref.getByValType(), Ink.getByValType(), true);
        }

        template <typename Callable>
        bool sameAbiSignature(const llvm::Function& Ref, const Callable& Ink)
        {
            const auto& Layout = Ref.getParent()->getDataLayout();
            const auto* Type = Ink.getFunctionType();
            if (Ref.getCallingConv() != Ink.getCallingConv() || Ref.isVarArg() != Type->isVarArg() || Ref.arg_size() != Type->getNumParams() || !sameAbiType(Layout, Ref.getReturnType(), Type->getReturnType(), false))
            {
                return false;
            }
            const auto Expected = Ref.getAttributes();
            const auto Actual = Ink.getAttributes();
            if (!sameAbiAttributes(Layout, Expected.getRetAttrs(), Actual.getRetAttrs()))
            {
                return false;
            }
            for (unsigned I = 0U; I < Type->getNumParams(); ++I)
            {
                // Probes with raw caller copies take and return the same C type.
                // Clang records the alignment on the paired sret object.
                const auto Attrs = Expected.getParamAttrs(I);
                const bool RawCopy = I == 1U && Type->getParamType(I)->isPointerTy() && Expected.getParamStructRetType(0U) && !Attrs.getByValType();
                const auto CopyAlign = RawCopy ? Expected.getParamAlignment(0U) : llvm::MaybeAlign{};
                if (!sameAbiType(Layout, Ref.getFunctionType()->getParamType(I), Type->getParamType(I), false) || !sameAbiAttributes(Layout, Attrs, Actual.getParamAttrs(I), CopyAlign))
                {
                    return false;
                }
            }
            return true;
        }

        template <typename Callable>
        std::string describeSignature(const Callable& Value)
        {
            std::string Text;
            llvm::raw_string_ostream Out(Text);
            Out << "cc " << Value.getCallingConv() << " ";
            Value.getFunctionType()->print(Out);
            Value.getAttributes().print(Out);
            return Text;
        }

        void compareReference(const llvm::Module& Clang, const llvm::Module& Ink, bool Declarations, std::size_t Count)
        {
            SCOPED_TRACE(Declarations ? "classifier" : "emitted IR");
            const auto& Layout = Clang.getDataLayout();
            std::size_t Compared = 0U;
            for (const auto& Ref : Clang)
            {
                if (Ref.isIntrinsic())
                {
                    continue;
                }
                llvm::SmallString<64> Name;
                llvm::Mangler::getNameWithPrefix(Name, Ref.getName(), Layout);
                SCOPED_TRACE(Name.str().str());
                const auto* Function = Ink.getFunction(formatAotLlvmGlobalName(Name.str().str(), true));
                ASSERT_NE(Function, nullptr);
                EXPECT_EQ(Function->isDeclaration(), Declarations || Ref.isDeclaration());
                EXPECT_TRUE(sameAbiSignature(Ref, *Function)) << "Clang " << describeSignature(Ref) << "\nInk " << describeSignature(*Function);
                if (!Ref.isDeclaration())
                {
                    ++Compared;
                }
                else if (!Declarations)
                {
                    // The imported probe is invoked by the relay. A promised
                    // pointer alignment must hold on the actual caller copy.
                    ASSERT_FALSE(Function->use_empty());
                    for (const auto* User : Function->users())
                    {
                        const auto* Call = llvm::dyn_cast<llvm::CallBase>(User);
                        ASSERT_NE(Call, nullptr);
                        EXPECT_TRUE(sameAbiSignature(Ref, *Call)) << "Clang " << describeSignature(Ref) << "\nInk call " << describeSignature(*Call);
                        for (unsigned I = 0U; I < Call->arg_size(); ++I)
                        {
                            if (const auto Align = Call->getParamAlign(I))
                            {
                                EXPECT_GE(Call->getArgOperand(I)->stripPointerCasts()->getPointerAlignment(Layout), *Align);
                            }
                        }
                    }
                }
            }
            EXPECT_EQ(Compared, Count);
        }

        // Read the actual object. An IR declaration, an import and a function
        // definition can have identical names but only the last has code.
        ::testing::AssertionResult inspectAbiObject(const std::filesystem::path& Path, const llvm::Triple& Target, std::set<std::string>& Definitions)
        {
            auto Object = llvm::object::ObjectFile::createObjectFile(pathString(Path));
            if (!Object)
            {
                return ::testing::AssertionFailure() << llvm::toString(Object.takeError());
            }
            const auto& File = *Object->getBinary();
            if (!File.isRelocatableObject() || File.getArch() != Target.getArch() || File.getTripleObjectFormat() != Target.getObjectFormat())
            {
                return ::testing::AssertionFailure() << File.getFileFormatName().str() << " does not match " << Target.str();
            }
            for (const auto& Symbol : File.symbols())
            {
                auto Name = Symbol.getName();
                if (!Name)
                {
                    return ::testing::AssertionFailure() << llvm::toString(Name.takeError());
                }
                if (!Name->starts_with("_abi_") && !Name->starts_with("abi_") && !Name->starts_with("@abi_fast_"))
                {
                    continue;
                }
                auto Flags = Symbol.getFlags();
                if (!Flags)
                {
                    return ::testing::AssertionFailure() << llvm::toString(Flags.takeError());
                }
                auto Section = Symbol.getSection();
                if (!Section)
                {
                    return ::testing::AssertionFailure() << llvm::toString(Section.takeError());
                }
                if ((*Flags & llvm::object::SymbolRef::SF_Global) && *Section != File.section_end() && (*Section)->isText() && (*Section)->getSize() != 0U)
                {
                    Definitions.insert(Name->str());
                }
            }
            const auto* External = Target.isOSBinFormatMachO() || (Target.isOSWindows() && Target.getArch() == llvm::Triple::x86) ? "_host_probe" : "host_probe";
            for (const auto& Section : File.sections())
            {
                for (const auto& Relocation : Section.relocations())
                {
                    const auto Symbol = Relocation.getSymbol();
                    if (Symbol != File.symbol_end())
                    {
                        auto Name = Symbol->getName();
                        if (!Name)
                        {
                            return ::testing::AssertionFailure() << llvm::toString(Name.takeError());
                        }
                        if (*Name == External)
                        {
                            return ::testing::AssertionSuccess();
                        }
                    }
                }
            }
            return ::testing::AssertionFailure() << "missing external call relocation for " << External;
        }

        // Render both the Ink declaration and its input inventory from one
        // description. Clang still receives independently constructed C types.
        struct ProbeRecord
        {
                std::string_view Name;
                std::initializer_list<std::string_view> Fields;
                bool IsUnion = false;
                unsigned Align = 0U;
                unsigned FirstAlign = 0U;
                bool Packed = false;
        };

        void appendRecord(std::string& Source, std::string& Inputs, const ProbeRecord& Record)
        {
            const std::string Kind = Record.IsUnion ? "union " : "struct ";
            const std::string Name(Record.Name);
            Inputs += Kind + Name + " " + std::to_string(Record.Align) + " " + std::to_string(Record.FirstAlign) + " " + std::to_string(Record.Packed);
            Source += "#[repr(\"C\")] ";
            if (Record.Align)
            {
                Source += "#[align(" + std::to_string(Record.Align) + ")] ";
            }
            if (Record.Packed)
            {
                Source += "#[packed] ";
            }
            Source += "public " + Kind + Name + " { ";
            if (Record.FirstAlign)
            {
                Source += "#[align(" + std::to_string(Record.FirstAlign) + ")] ";
            }
            unsigned Index = 0U;
            for (const auto Field : Record.Fields)
            {
                Inputs += " " + std::string(Field);
                Source += "var x" + std::to_string(Index++) + ": " + std::string(Field) + "; ";
            }
            Source += "}\n";
            Inputs += '\n';
        }
    } // namespace

    // Ink ABI expands two natural scalar slots separately and keeps ordinary padding out of the mapping.
    TEST(AggregateAbiTest, ExpandsNaturalSlotsAndPreservesExplicitStoragePadding)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({.Triple = "x86_64-unknown-linux-gnu"}));
        SourceCodegenFixture Fix(Spec);
        auto& Types = Fix.Session->typeTable();
        llvm::LLVMContext Context;
        AbiLowering Abi(Context, Types, Fix.Session->layoutTable());
        const auto Record = record(*Fix.Session, 1U, 16U, 8U, std::array{field(Types.builtinBool(), 0U, 1U), field(Types.builtinFloat(64U), 8U, 8U)});
        const auto Lowered = roundTrip(Abi, Record, hir::AbiKind::Ink);
        ASSERT_TRUE(Lowered);
        ASSERT_EQ(Lowered->Physical.Params.size(), 2U);
        EXPECT_TRUE(Lowered->LlvmFuncType->getParamType(0)->isIntegerTy(8U));
        EXPECT_TRUE(Lowered->LlvmFuncType->getParamType(1)->isDoubleTy());
        EXPECT_EQ(Lowered->Physical.Params[1].Type.ObjectBytes, (std::vector<hir::PhysicalByteRange>{{8U, 0U, 8U}}));
        const auto* Stored = llvm::dyn_cast<llvm::StructType>(Abi.lowerStorageType(Record));
        ASSERT_NE(Stored, nullptr);
        EXPECT_TRUE(Stored->isPacked());
        ASSERT_EQ(Stored->getNumElements(), 3U);
        EXPECT_EQ(Stored->getElementType(1)->getArrayNumElements(), 7U);
        EXPECT_EQ(hir::usesIndirectSretReturn(Types, Abi.layoutTable(), {.ReturnType = Types.builtinComptimeInt()}), false);
    }

    // Only a bound handle result changes address-sensitive parameters to
    // transfer pointers. Receiver and argument mappings must agree for each
    // handle family and for an ordinary function returning that same handle.
    TEST(AggregateAbiTest, TransfersInPlaceParametersForBoundHandleReturns)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({.Triple = "x86_64-unknown-linux-gnu"}));
        SourceCodegenFixture Fix(Spec);
        auto& Types = Fix.Session->typeTable();
        llvm::LLVMContext Context;
        AbiLowering Abi(Context, Types, Fix.Session->layoutTable());
        const auto Pinned = Types.internNominal({1U, 1U}, hir::TypeFlags::IsNonMovable);
        Fix.Session->storeComputedLayout({.Type = Pinned, .ByteSize = 32U, .ByteAlign = 16U, .RequiredAlign = 16U});
        const auto I32 = Types.builtinInt(32U, hir::Signedness::Signed);
        const std::array Params = {hir::SemFuncParam{Pinned}, hir::SemFuncParam{I32}};
        const std::array Args = {hir::GenericArg::makeType(I32)};
        Types.bindTaskTemplate({1U, 2U});
        Types.bindGeneratorTemplate({1U, 3U}, hir::GeneratorKind::Sync);
        Types.bindGeneratorTemplate({1U, 4U}, hir::GeneratorKind::Async);
        for (std::uint32_t I = 2U; I <= 5U; ++I)
        {
            SCOPED_TRACE(I);
            const hir::DefId Decl{1U, I};
            const auto Result = Types.internNominalInstance(Decl, {.TemplateDef = Decl, .CanonicalArgs = Args}, hir::TypeFlags::None);
            Fix.Session->storeComputedLayout({.Type = Result, .ByteSize = 16U, .ByteAlign = 8U, .RequiredAlign = 8U});
            const hir::SemFuncSig Sig{.ReceiverType = Pinned, .Params = Params, .ReturnType = Result};
            const auto Lowered = Abi.lowerCallSignature(Sig, false);
            ASSERT_TRUE(Lowered);
            ASSERT_TRUE(Lowered->Fixed.ReceiverMapping);
            ASSERT_EQ(Lowered->Fixed.ParamMappings.size(), 2U);
            const auto Expected = I != 5U ? hir::LoweredParamRole::IndirectTransferParamPtr : hir::LoweredParamRole::IndirectOwnedParamPtr;
            EXPECT_EQ(Lowered->Fixed.ReceiverMapping->Role, Expected);
            EXPECT_EQ(Lowered->Fixed.ParamMappings[0].Role, Expected);
            EXPECT_EQ(Lowered->Fixed.ParamMappings[1].Role, hir::LoweredParamRole::DirectScalarOrPtr);
            const auto& Physical = Lowered->Fixed.Physical.Params[Lowered->Fixed.ParamMappings[0].FirstLlvmArgIndex];
            EXPECT_EQ(Physical.StorageType, Pinned);
            EXPECT_EQ(Physical.ExplicitAlign, 16U);
            EXPECT_EQ(Physical.Type.Form, hir::PhysicalType::Kind::Pointer);
            EXPECT_EQ(Lowered->Fixed.ParamMappings[0].LlvmArgCount, 1U);
        }
    }

    // A packed double can straddle words, while holes, empty objects and a union each require distinct mappings.
    TEST(AggregateAbiTest, SplitsPackedWordsAndDistinguishesEmptyStorageFromUnions)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({.Triple = "x86_64-unknown-linux-gnu"}));
        SourceCodegenFixture Fix(Spec);
        auto& Types = Fix.Session->typeTable();
        llvm::LLVMContext Context;
        AbiLowering Abi(Context, Types, Fix.Session->layoutTable());
        const auto Byte = Types.builtinInt(8U, hir::Signedness::Unsigned);
        const auto Packed = record(*Fix.Session, 1U, 10U, 1U, std::array{field(Byte, 0U, 1U), field(Types.builtinFloat(64U), 2U, 8U)});
        const auto Ink = roundTrip(Abi, Packed, hir::AbiKind::Ink);
        ASSERT_TRUE(Ink);
        ASSERT_EQ(Ink->Physical.Params.size(), 2U);
        EXPECT_EQ(Ink->Physical.Params[0].Type.ObjectBytes, (std::vector<hir::PhysicalByteRange>{{0U, 0U, 1U}, {2U, 2U, 6U}}));
        EXPECT_EQ(Ink->Physical.Params[1].Type.ObjectBytes, (std::vector<hir::PhysicalByteRange>{{8U, 0U, 2U}}));
        const auto C = roundTrip(Abi, Packed, hir::AbiKind::C);
        ASSERT_TRUE(C);
        EXPECT_TRUE(C->HasSretParam);
        EXPECT_EQ(C->ParamMappings[0].Role, hir::LoweredParamRole::IndirectByValPtr);
        const auto Empty = roundTrip(Abi, record(*Fix.Session, 2U, 8U, 8U, {}), hir::AbiKind::Ink);
        ASSERT_TRUE(Empty);
        EXPECT_TRUE(Empty->Physical.ReturnType.ObjectBytes.empty());
        EXPECT_TRUE(Empty->ReturnCoercedType->isIntegerTy(64U));
        const auto Overlay = roundTrip(Abi, record(*Fix.Session, 3U, 8U, 8U, std::array{field(Byte, 0U, 1U)}, true), hir::AbiKind::Ink);
        ASSERT_TRUE(Overlay);
        EXPECT_EQ(Overlay->Physical.ReturnType.ObjectBytes, (std::vector<hir::PhysicalByteRange>{{0U, 0U, 8U}}));
    }

    // ffi-abi. Packing may violate an inner record's alignment without misaligning any primitive field.
    TEST(AggregateAbiTest, SysVChecksEachNestedRecordAlignment)
    {
        for (const auto* Triple : {"x86_64-unknown-linux-gnu", "x86_64-unknown-linux-musl", "x86_64-apple-macosx11.0"})
        {
            SCOPED_TRACE(Triple);
            INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({.Triple = Triple}));
            SourceCodegenFixture Fix(Spec);
            auto& Types = Fix.Session->typeTable();
            llvm::LLVMContext Context;
            AbiLowering Abi(Context, Types, Fix.Session->layoutTable());
            const auto Byte = Types.builtinInt(8U, hir::Signedness::Unsigned);
            const auto I32 = Types.builtinInt(32U, hir::Signedness::Signed);
            const auto I64 = Types.builtinInt(64U, hir::Signedness::Signed);
            const auto Inner = record(*Fix.Session, 1U, 8U, 8U, std::array{field(Byte, 0U, 1U)});
            const auto Aligned = record(*Fix.Session, 2U, 9U, 1U, std::array{field(Inner, 0U, 8U), field(Byte, 8U, 1U)});
            const auto Packed = record(*Fix.Session, 3U, 9U, 1U, std::array{field(Byte, 0U, 1U), field(Inner, 1U, 8U)});
            const auto Array = Types.internArray(Inner, 1U);
            Fix.Session->storeComputedLayout({.Type = Array, .ByteSize = 8U, .ByteAlign = 8U});
            const auto ArrayHolder = record(*Fix.Session, 4U, 16U, 8U, std::array{field(Byte, 0U, 1U), field(Array, 1U, 8U)});
            const auto Two = record(*Fix.Session, 5U, 8U, 8U, std::array{field(I32, 0U, 4U), field(I32, 4U, 4U)});
            const auto Shifted = record(*Fix.Session, 6U, 12U, 1U, std::array{field(I32, 0U, 4U), field(Two, 4U, 8U)});
            for (const auto Type : {Packed, ArrayHolder, Shifted})
            {
                const auto Value = roundTrip(Abi, Type, hir::AbiKind::C);
                ASSERT_TRUE(Value);
                ASSERT_TRUE(Value->HasSretParam);
                ASSERT_EQ(Value->Physical.Params.size(), 2U);
                EXPECT_EQ(Value->Physical.Params[0].ExplicitAlign, Type == ArrayHolder ? 8U : 1U);
                EXPECT_EQ(Value->Physical.Params[1].Role, hir::LoweredParamRole::IndirectByValPtr);
                EXPECT_EQ(Value->Physical.Params[1].ExplicitAlign, 8U);
            }
            const auto Direct = roundTrip(Abi, Aligned, hir::AbiKind::C);
            ASSERT_TRUE(Direct);
            EXPECT_FALSE(Direct->HasSretParam);
            EXPECT_EQ(Direct->ParamMappings[0].LlvmArgCount, 2U);
            const auto Ink = roundTrip(Abi, Packed, hir::AbiKind::Ink);
            ASSERT_TRUE(Ink);
            EXPECT_FALSE(Ink->HasSretParam);
            const std::vector<hir::SemFuncParam> Params(5U, hir::SemFuncParam{I64});
            const auto Tail = Abi.lowerCallSignature({.Abi = hir::AbiKind::C, .IsCVariadic = true, .Params = Params, .ReturnType = Packed}, false, std::array{Packed, Inner});
            ASSERT_TRUE(Tail);
            ASSERT_EQ(Tail->VariadicMappings.size(), 2U);
            EXPECT_EQ(Tail->VariadicMappings[0].Role, hir::LoweredParamRole::IndirectByValPtr);
            EXPECT_EQ(Tail->VariadicMappings[1].Role, hir::LoweredParamRole::IndirectByValPtr);
#if INK_LLVM_HAS_X86
            const auto* Source = R"ink(
#[repr("C")] #[align(8)] public struct Inner { var x: u8; }
#[repr("C")] #[packed] public struct Outer { var tag: u8; var data: Inner; }
#[abi("C")] #[linkImport("consume")] func consume(x: Outer) -> Outer;
#[abi("C")] #[linkExport("forward")] public func relay(x: Outer, cb: #[abi("C")] func(Outer) -> Outer) -> Outer {
    return cb(consume(x));
}
)ink";
            SourceCodegenFixture Actual(Spec);
            INK_ASSERT_OK_AND_ASSIGN(const auto Out, Actual.compileSourceAndEmitObj(Source));
            llvm::SmallVector<llvm::StringRef> Lines;
            llvm::StringRef(Out.PreOptIr).split(Lines, '\n');
            unsigned Calls = 0U;
            for (const auto Line : Lines)
            {
                const auto Call = Line.split("call void ").second;
                if (!Call.contains("ptr sret("))
                {
                    continue;
                }
                EXPECT_EQ(Call.starts_with("@"), Calls == 0U);
                EXPECT_EQ(Call.contains("consume"), Calls == 0U);
                EXPECT_TRUE(Call.contains("align 1 %")) << Call.str();
                EXPECT_TRUE(Call.contains("ptr byval(")) << Call.str();
                EXPECT_TRUE(Call.contains("align 8 %")) << Call.str();
                ++Calls;
            }
            EXPECT_EQ(Calls, 2U);
#endif
        }
    }

    // SysV AMD64 charges a hidden sret and rolls back both register classes if a mixed pair needs stack passing.
    TEST(AggregateAbiTest, SysVRegisterExhaustionContinuesIntoVariadicArguments)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({.Triple = "x86_64-unknown-linux-gnu"}));
        SourceCodegenFixture Fix(Spec);
        auto& Types = Fix.Session->typeTable();
        llvm::LLVMContext Context;
        AbiLowering Abi(Context, Types, Fix.Session->layoutTable());
        const auto I64 = Types.builtinInt(64U, hir::Signedness::Signed);
        const auto F64 = Types.builtinFloat(64U);
        const auto Mixed = record(*Fix.Session, 1U, 16U, 8U, std::array{field(F64, 0U, 8U), field(I64, 8U, 8U)});
        const auto Double = record(*Fix.Session, 2U, 8U, 8U, std::array{field(F64, 0U, 8U)});
        const auto Big = record(*Fix.Session, 3U, 24U, 8U, std::array{field(I64, 0U, 8U), field(I64, 8U, 8U), field(I64, 16U, 8U)});
        const auto Direct = roundTrip(Abi, Mixed, hir::AbiKind::C);
        ASSERT_TRUE(Direct);
        ASSERT_EQ(Direct->Physical.Params.size(), 2U);
        EXPECT_TRUE(Direct->LlvmFuncType->getParamType(0U)->isDoubleTy());
        EXPECT_TRUE(Direct->LlvmFuncType->getParamType(1U)->isIntegerTy(64U));
        std::vector<hir::SemFuncParam> Params(5U, hir::SemFuncParam{I64});
        Params.insert(Params.end(), 7U, hir::SemFuncParam{F64});
        const auto Call = Abi.lowerCallSignature({.Abi = hir::AbiKind::C, .IsCVariadic = true, .Params = Params, .ReturnType = Big}, false, std::array{Mixed, Double, Double});
        ASSERT_TRUE(Call);
        ASSERT_EQ(Call->VariadicMappings.size(), 3U);
        EXPECT_EQ(Call->VariadicMappings[0].FirstLlvmArgIndex, 13U);
        EXPECT_EQ(Call->VariadicMappings[0].Role, hir::LoweredParamRole::IndirectByValPtr);
        EXPECT_EQ(Call->VariadicParams[0].ExplicitAlign, 8U);
        EXPECT_EQ(Call->VariadicMappings[1].Role, hir::LoweredParamRole::DirectAggregate);
        EXPECT_EQ(Call->VariadicMappings[2].Role, hir::LoweredParamRole::IndirectByValPtr);
    }

    // ffi-abi. SysV NO_CLASS drops the second eightbyte of an over-aligned union only in registers.
    TEST(AggregateAbiTest, DiagnosesUnmappedUnionTailAtTheByValueBoundary)
    {
        const std::string Union = R"ink(
#[repr("C")] #[align(16)] public union U { public var small: u32; public var whole: u64; }
)ink";
        const auto* Parameter = R"ink(#[abi("C")] #[linkImport("readU")] func readU(n: i32, x: U) -> u64;)ink";
        const auto* Result = R"ink(#[abi("C")] #[linkImport("makeU")] func makeU() -> U;)ink";
        for (const auto* Triple : {"x86_64-unknown-linux-gnu", "x86_64-unknown-linux-musl", "x86_64-apple-macosx11.0"})
        {
            SCOPED_TRACE(Triple);
            INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({.Triple = Triple}));
            for (const auto* Declaration : {Parameter, Result})
            {
                SourceCodegenFixture Fix(Spec);
                EXPECT_FALSE(Fix.checkSource(Union + Declaration));
                const auto& Diagnostics = Fix.Collector.diagnostics();
                ASSERT_EQ(Diagnostics.size(), 1U);
                ink::test::expectDiagnostic(Diagnostics.front(), core::DiagnosticKind::SemaFfiUnsafeType);
                const auto Message = core::formatDiagnosticMessage(Diagnostics.front()).Message;
                EXPECT_THAT(Message, ::testing::HasSubstr("U"));
                EXPECT_THAT(Message, ::testing::HasSubstr(Declaration == Parameter ? "parameter 2" : "return value"));
                EXPECT_THAT(Message, ::testing::HasSubstr("SysV"));
                EXPECT_THAT(Message, ::testing::HasSubstr("by pointer"));
            }
            SourceCodegenFixture Controls(Spec);
            const auto* Valid = R"ink(
#[repr("C")] public union Small { var a: u32; var b: u64; }
#[repr("C")] public struct Pair { var a: u64; var b: u64; }
#[repr("C")] #[align(16)] public union Full { var a: u64; var b: Pair; }
#[abi("C")] #[linkExport("stack")] public func stack(a: i64, b: i64, c: i64, d: i64, e: i64, f: i64, x: U) -> u64 { return x.whole; }
#[abi("C")] #[linkExport("byPtr")] public func byPtr(x: *U) -> *U { return x; }
#[abi("C")] #[linkExport("small")] public func small(x: Small) -> Small { return x; }
#[abi("C")] #[linkExport("full")] public func full(x: Full) -> Full { return x; }
public func internal(x: U) -> U { return x; }
)ink";
#if INK_LLVM_HAS_X86
            INK_ASSERT_OK_AND_ASSIGN(const auto Output, Controls.compileSourceAndEmitObj(Union + Valid));
            EXPECT_THAT(Output.PreOptIr, ::testing::HasSubstr("byval([16 x i8]) align 16"));
#else
            ASSERT_TRUE(Controls.checkSource(Union + Valid));
#endif
        }
        INK_ASSERT_OK_AND_ASSIGN(const auto Windows, toolchain::driver::TargetSpecResolver::resolve({.Triple = "x86_64-pc-windows-msvc"}));
        SourceCodegenFixture Win64(Windows);
        ASSERT_TRUE(Win64.checkSource(Union + Parameter + Result));
    }

    // Clang's i386 fastcall placeholder precedes the argument mapping only on SysV.
    TEST(AggregateAbiTest, FastcallSkipsTheHiddenPaddingInSourceMappings)
    {
        for (const auto* Triple : {"i686-pc-windows-msvc", "i686-unknown-linux-gnu"})
        {
            SCOPED_TRACE(Triple);
            INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({.Triple = Triple}));
            SourceCodegenFixture Fix(Spec);
            auto& Types = Fix.Session->typeTable();
            llvm::LLVMContext Context;
            AbiLowering Abi(Context, Types, Fix.Session->layoutTable());
            const auto I32 = Types.builtinInt(32U, hir::Signedness::Signed);
            const auto Record = record(*Fix.Session, 1U, 4U, 4U, std::array{field(I32, 0U, 4U)});
            const std::array Params = {hir::SemFuncParam{Record}, hir::SemFuncParam{I32}};
            const auto Lowered = Abi.lowerFunctionSignature({.Abi = hir::AbiKind::FastCall, .Params = Params, .ReturnType = Types.builtinVoid()});
            ASSERT_TRUE(Lowered);
            const auto Padding = Spec.Target.os() == target::TargetOS::Windows ? 0U : 1U;
            ASSERT_EQ(Lowered->Physical.Params.size(), Padding + 2U);
            EXPECT_EQ(Lowered->ParamMappings[0].FirstLlvmArgIndex, Padding);
            EXPECT_EQ(Lowered->ParamMappings[0].Role, hir::LoweredParamRole::ExpandedStackAggregate);
            EXPECT_EQ(Lowered->ParamMappings[1].FirstLlvmArgIndex, Padding + 1U);
            EXPECT_TRUE(Lowered->Physical.Params.back().InReg);
            if (Padding)
            {
                EXPECT_EQ(Lowered->Physical.Params[0].Role, hir::LoweredParamRole::InRegPadding);
                EXPECT_TRUE(Lowered->Physical.Params[0].InReg);
            }
#if INK_LLVM_HAS_X86
            const auto* Source = R"ink(
#[repr("C")] public struct Box { var x: i32; }
#[abi("fastcall")] #[linkImport("consume")] func consume(a: Box, b: i32) -> i32;
#[abi("C")] #[linkExport("forward")] public func relay(a: Box, b: i32, cb: #[abi("fastcall")] func(Box, i32) -> i32) -> i32 {
    return consume(a, b) + cb(a, b);
}
)ink";
            ink::test::TemporaryDirectory Temp;
            ASSERT_FALSE(Temp.path().empty());
            SourceCodegenFixture Actual(Spec);
            INK_ASSERT_OK_AND_ASSIGN(const auto Out, Actual.compileSourceAndEmitObj(Source, CodeGenOptLevel::O0, Temp.path() / "forward.o"));
            llvm::StringRef Ir(Out.PreOptIr);
            const llvm::StringRef Prefix = "call x86_fastcallcc i32 ";
            ASSERT_EQ(Ir.count(Prefix), 2U);
            for (const bool Direct : {true, false})
            {
                Ir = Ir.split(Prefix).second;
                const auto Call = Ir.split('\n').first;
                EXPECT_EQ(Call.starts_with("@"), Direct);
                EXPECT_EQ(Call.contains("consume"), Direct);
                EXPECT_TRUE(Call.contains(Padding ? "(i32 inreg undef, i32 %" : "(i32 %")) << Call.str();
                EXPECT_TRUE(Call.contains(", i32 inreg %")) << Call.str();
                EXPECT_EQ(Call.count("inreg"), Padding + 1U);
            }
#endif
        }
    }

    // ffi-abi. Direct stack expansion and fastcall register accounting use different notions of a single field.
    TEST(AggregateAbiTest, FastcallSeparatesDirectStackFieldsFromFloatWrappers)
    {
        using enum hir::LoweredParamRole;
        for (const auto* Triple : {"i686-unknown-linux-gnu", "i686-unknown-linux-musl", "i686-pc-windows-msvc"})
        {
            SCOPED_TRACE(Triple);
            INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({.Triple = Triple}));
            SourceCodegenFixture Fix(Spec);
            auto& Types = Fix.Session->typeTable();
            llvm::LLVMContext Context;
            AbiLowering Abi(Context, Types, Fix.Session->layoutTable());
            const bool Windows = Spec.Target.os() == target::TargetOS::Windows;
            const auto I32 = Types.builtinInt(32U, hir::Signedness::Signed);
            const auto F32 = Types.builtinFloat(32U);
            const auto Scalar = record(*Fix.Session, 1U, 4U, 4U, std::array{field(I32, 0U, 4U)});
            const auto Nested = record(*Fix.Session, 2U, 4U, 4U, std::array{field(Scalar, 0U, 4U)});
            const auto IntUnion = record(*Fix.Session, 3U, 4U, 4U, std::array{field(I32, 0U, 4U)}, true);
            const auto FloatUnion = record(*Fix.Session, 4U, 4U, 4U, std::array{field(F32, 0U, 4U)}, true);
            const auto TwoFloats = record(*Fix.Session, 5U, 4U, 4U, std::array{field(F32, 0U, 4U), field(F32, 0U, 4U)}, true);
            const auto WrappedFloat = record(*Fix.Session, 6U, 4U, 4U, std::array{field(FloatUnion, 0U, 4U)});
            const auto Enum = Types.internNominal({1U, 7U}, hir::TypeFlags::IsUnmanaged | hir::TypeFlags::HasTrivialDrop);
            Fix.Session->storeComputedLayout({.Type = Enum, .ByteSize = 4U, .ByteAlign = 4U, .IsReprC = true, .EnumStorageType = I32});
            const auto EnumRecord = record(*Fix.Session, 8U, 4U, 4U, std::array{field(Enum, 0U, 4U)});
            for (const auto Type : {Scalar, Nested, IntUnion, FloatUnion, TwoFloats, WrappedFloat, EnumRecord})
            {
                SCOPED_TRACE(Type.Index);
                const bool Expands = Type == Scalar || Type == IntUnion || Type == FloatUnion || Type == EnumRecord;
                const bool Charged = !Windows && Type != FloatUnion && Type != WrappedFloat;
                const auto Padding = Expands && Charged ? 1U : 0U;
                const std::array Params = {hir::SemFuncParam{Type}, hir::SemFuncParam{I32}, hir::SemFuncParam{I32}};
                const auto Fast = Abi.lowerFunctionSignature({.Abi = hir::AbiKind::FastCall, .Params = Params, .ReturnType = I32});
                ASSERT_TRUE(Fast);
                ASSERT_EQ(Fast->Physical.Params.size(), 3U + Padding);
                EXPECT_EQ(Fast->ParamMappings[0].Role, Expands ? ExpandedStackAggregate : IndirectByValPtr);
                EXPECT_EQ(Fast->ParamMappings[0].FirstLlvmArgIndex, Padding);
                EXPECT_TRUE(Fast->Physical.Params[1U + Padding].InReg);
                EXPECT_EQ(Fast->Physical.Params[2U + Padding].InReg, !Charged);
                const auto C = Abi.lowerFunctionSignature({.Abi = hir::AbiKind::C, .Params = Params, .ReturnType = I32});
                ASSERT_TRUE(C);
                EXPECT_EQ(C->ParamMappings[0].Role, Fast->ParamMappings[0].Role);
                EXPECT_EQ(C->ParamMappings[0].FirstLlvmArgIndex, 0U);
                EXPECT_FALSE(C->Physical.Params[1].InReg);
            }
#if INK_LLVM_HAS_X86
            const auto* Source = R"ink(
#[repr("C")] public struct Inner { var x: i32; }
#[repr("C")] public struct Outer { var data: Inner; }
#[abi("fastcall")] #[linkImport("consume")] func consume(x: Outer, b: i32, c: i32) -> i32;
#[abi("C")] #[linkExport("forward")] public func relay(x: Outer, b: i32, c: i32, cb: #[abi("fastcall")] func(Outer, i32, i32) -> i32) -> i32 {
    return consume(x, b, c) + cb(x, b, c);
}
)ink";
            SourceCodegenFixture Actual(Spec);
            INK_ASSERT_OK_AND_ASSIGN(const auto Out, Actual.compileSourceAndEmitObj(Source));
            llvm::StringRef Ir(Out.PreOptIr);
            for (const bool DirectCall : {true, false})
            {
                Ir = Ir.split("call x86_fastcallcc i32 ").second;
                const auto Call = Ir.split('\n').first;
                EXPECT_EQ(Call.starts_with("@"), DirectCall);
                EXPECT_EQ(Call.contains("consume"), DirectCall);
                EXPECT_TRUE(Call.contains("(ptr byval(")) << Call.str();
                EXPECT_TRUE(Call.contains("align 4 %")) << Call.str();
                EXPECT_EQ(Call.count("i32 inreg"), Windows ? 2U : 1U);
            }
#endif
        }
    }

    // A vectorcall HFA remains one inreg struct even on x86; scalar floats get the first six register assignments.
    TEST(AggregateAbiTest, VectorCallAllocatesFloatingScalarsBeforeAggregates)
    {
        for (const auto* Triple : {"i686-pc-windows-msvc", "x86_64-pc-windows-msvc"})
        {
            INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({.Triple = Triple}));
            SourceCodegenFixture Fix(Spec);
            auto& Types = Fix.Session->typeTable();
            llvm::LLVMContext Context;
            AbiLowering Abi(Context, Types, Fix.Session->layoutTable());
            const auto F32 = Types.builtinFloat(32U);
            const auto Hfa = record(*Fix.Session, 1U, 8U, 4U, std::array{field(F32, 0U, 4U), field(F32, 4U, 4U)});
            const auto Direct = roundTrip(Abi, Hfa, hir::AbiKind::VectorCall);
            ASSERT_TRUE(Direct);
            EXPECT_TRUE(Direct->ReturnCoercedType->isStructTy());
            ASSERT_EQ(Direct->Physical.Params.size(), 1U);
            EXPECT_EQ(Direct->Physical.Params[0].Role, hir::LoweredParamRole::DirectInRegHvaAggregate);
            EXPECT_TRUE(Direct->Physical.Params[0].InReg);
            const auto Normal = roundTrip(Abi, Hfa, hir::AbiKind::C);
            ASSERT_TRUE(Normal);
            EXPECT_TRUE(Normal->ReturnCoercedType->isIntegerTy(64U));
            std::vector<hir::SemFuncParam> Params = {{Hfa}};
            Params.insert(Params.end(), 5U, hir::SemFuncParam{F32});
            const auto Spill = Abi.lowerFunctionSignature({.Abi = hir::AbiKind::VectorCall, .Params = Params, .ReturnType = Hfa});
            ASSERT_TRUE(Spill);
            EXPECT_EQ(Spill->Physical.Params[0].Role, hir::LoweredParamRole::IndirectCallerCopyPtr);
        }
    }

    // ffi-abi. HFA arrays add lanes, overlapping arms take the maximum, and padding or mixed arms disqualify the union.
    TEST(AggregateAbiTest, CountsHomogeneousUnionLanesAcrossNestedArrays)
    {
        for (const auto* Triple : {"i686-pc-windows-msvc", "x86_64-pc-windows-msvc", "aarch64-pc-windows-msvc", "aarch64-unknown-linux-gnu", "arm64-apple-macosx11.0"})
        {
            SCOPED_TRACE(Triple);
            INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({.Triple = Triple}));
            SourceCodegenFixture Fix(Spec);
            auto& Types = Fix.Session->typeTable();
            llvm::LLVMContext Context;
            AbiLowering Abi(Context, Types, Fix.Session->layoutTable());
            const bool Arm = Spec.Target.arch() == target::TargetArch::AArch64;
            const auto Kind = Arm ? hir::AbiKind::C : hir::AbiKind::VectorCall;
            const auto F32 = Types.builtinFloat(32U);
            const auto F64 = Types.builtinFloat(64U);
            const auto Pair = Types.internArray(F32, 2U);
            Fix.Session->storeComputedLayout({.Type = Pair, .ByteSize = 8U, .ByteAlign = 4U});
            const auto Overlay = record(*Fix.Session, 1U, 8U, 4U, std::array{field(F32, 0U, 4U), field(Pair, 0U, 8U)}, true);
            const auto Four = record(*Fix.Session, 2U, 16U, 4U, std::array{field(Overlay, 0U, 8U), field(Overlay, 8U, 8U)});
            const auto Value = roundTrip(Abi, Four, Kind);
            ASSERT_TRUE(Value);
            ASSERT_EQ(Value->Physical.Params.size(), 1U);
            EXPECT_EQ(Value->Physical.ReturnType.Elements.size(), 4U);
            const auto& Param = Value->Physical.Params[0];
            EXPECT_EQ(Param.Type.ObjectBytes, (std::vector<hir::PhysicalByteRange>{{0U, 0U, 16U}}));
            EXPECT_EQ(Param.Type.Form, Arm ? hir::PhysicalType::Kind::Array : hir::PhysicalType::Kind::Aggregate);
            EXPECT_EQ(Arm ? Param.Type.ElementCount : Param.Type.Elements.size(), 4U);
            EXPECT_EQ(Param.InReg, !Arm);
            if (!Arm)
            {
                const std::array Params = {hir::SemFuncParam{Four}, hir::SemFuncParam{Overlay}, hir::SemFuncParam{Overlay}};
                const auto Spill = Abi.lowerFunctionSignature({.Abi = Kind, .Params = Params, .ReturnType = Four});
                ASSERT_TRUE(Spill);
                ASSERT_EQ(Spill->ParamMappings.size(), 3U);
                EXPECT_EQ(Spill->ParamMappings[1].Role, hir::LoweredParamRole::DirectInRegHvaAggregate);
                EXPECT_EQ(Spill->ParamMappings[2].Role, hir::LoweredParamRole::IndirectCallerCopyPtr);
            }
            const auto Mixed = record(*Fix.Session, 3U, 8U, 8U, std::array{field(F32, 0U, 4U), field(F64, 0U, 8U)}, true);
            const auto Padded = record(*Fix.Session, 4U, 8U, 8U, std::array{field(F32, 0U, 4U)}, true);
            const auto Five = record(*Fix.Session, 5U, 20U, 4U, std::array{field(Four, 0U, 16U), field(F32, 16U, 4U)});
            for (const auto Invalid : {Mixed, Padded, Five})
            {
                const auto Normal = roundTrip(Abi, Invalid, Kind);
                ASSERT_TRUE(Normal);
                EXPECT_NE(Normal->Physical.ReturnType.Form, hir::PhysicalType::Kind::Aggregate);
                EXPECT_NE(Normal->ParamMappings[0].Role, hir::LoweredParamRole::DirectInRegHvaAggregate);
            }
        }
    }

    // ffi-abi. Shared union arms are one subobject at each offset, while the two positions in Pair remain independent.
    TEST(AggregateAbiTest, OverlappingUnionDiamondsPreserveLanesAndOffsets)
    {
        for (const auto* Triple : {"aarch64-unknown-linux-gnu", "x86_64-unknown-linux-gnu"})
        {
            SCOPED_TRACE(Triple);
            INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({.Triple = Triple}));
            SourceCodegenFixture Fix(Spec);
            auto& Types = Fix.Session->typeTable();
            llvm::LLVMContext Context;
            AbiLowering Abi(Context, Types, Fix.Session->layoutTable());
            auto Element = Types.builtinFloat(32U);
            std::uint32_t Id = 1U;
            for (unsigned Depth = 0U; Depth <= 18U; ++Depth)
            {
                const auto Left = record(*Fix.Session, Id++, 4U, 4U, std::array{field(Element, 0U, 4U)});
                const auto Right = record(*Fix.Session, Id++, 4U, 4U, std::array{field(Element, 0U, 4U)});
                Element = record(*Fix.Session, Id++, 4U, 4U, std::array{field(Left, 0U, 4U), field(Right, 0U, 4U)}, true);
                if (Depth != 0U && Depth != 6U && Depth != 14U && Depth != 18U)
                {
                    continue;
                }
                SCOPED_TRACE(Depth);
                const auto Pair = record(*Fix.Session, Id++, 8U, 4U, std::array{field(Element, 0U, 4U), field(Element, 4U, 4U)});
                const auto Value = roundTrip(Abi, Pair, hir::AbiKind::C);
                ASSERT_TRUE(Value);
                ASSERT_EQ(Value->Physical.Params.size(), 1U);
                const auto& Param = Value->Physical.Params.front().Type;
                EXPECT_EQ(Param.Form, Spec.Target.arch() == target::TargetArch::AArch64 ? hir::PhysicalType::Kind::Array : hir::PhysicalType::Kind::Vector);
                EXPECT_EQ(Param.ElementCount, 2U);
                ASSERT_EQ(Param.ObjectBytes, (std::vector<hir::PhysicalByteRange>{{0U, 0U, 8U}}));
                auto Partial = Param;
                Partial.ObjectBytes.clear();
                EXPECT_FALSE(hir::verifyAggregateMapping(Types, Abi.layoutTable(), Pair, hir::AbiKind::C, std::array{Partial}));
            }
        }
    }

    // ARM64 Windows variadic functions suppress HFA argument handling for fixed and tail arguments only.
    TEST(AggregateAbiTest, Arm64UsesTheSignatureVariadicBitEvenWithNoTail)
    {
        for (const auto* Triple : {"aarch64-pc-windows-msvc", "aarch64-unknown-linux-gnu"})
        {
            INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({.Triple = Triple}));
            SourceCodegenFixture Fix(Spec);
            auto& Types = Fix.Session->typeTable();
            llvm::LLVMContext Context;
            AbiLowering Abi(Context, Types, Fix.Session->layoutTable());
            const auto F64 = Types.builtinFloat(64U);
            const auto Hfa = record(*Fix.Session, 1U, 24U, 8U, std::array{field(F64, 0U, 8U), field(F64, 8U, 8U), field(F64, 16U, 8U)});
            const auto Direct = roundTrip(Abi, Hfa, hir::AbiKind::C);
            ASSERT_TRUE(Direct);
            EXPECT_TRUE(Direct->ReturnCoercedType->isStructTy());
            EXPECT_EQ(Direct->LlvmFuncType->getParamType(0)->getArrayNumElements(), 3U);
            const auto Linux = Spec.Target.os() == target::TargetOS::Linux;
            EXPECT_EQ(Direct->Physical.Params[0].ExplicitAlign, Linux ? 8U : 0U);
            const std::array Params = {hir::SemFuncParam{Hfa}};
            const hir::SemFuncSig Sig{.Abi = hir::AbiKind::C, .IsCVariadic = true, .Params = Params, .ReturnType = Hfa};
            const auto Empty = Abi.lowerCallSignature(Sig, false);
            const auto Call = Abi.lowerCallSignature(Sig, false, std::array{Hfa});
            ASSERT_TRUE(Empty);
            ASSERT_TRUE(Call);
            const auto Expected = Spec.Target.os() == target::TargetOS::Windows ? hir::LoweredParamRole::IndirectCallerCopyPtr : hir::LoweredParamRole::DirectAggregate;
            EXPECT_EQ(Empty->Fixed.ParamMappings[0].Role, Expected);
            EXPECT_EQ(Call->Fixed.ParamMappings[0].Role, Expected);
            EXPECT_EQ(Call->VariadicMappings[0].Role, Expected);
            EXPECT_EQ(Call->VariadicParams[0].ExplicitAlign, 8U);
            llvm::Module Module("hfa", Context);
            auto* Callee = llvm::Function::Create(Call->Fixed.LlvmFuncType, llvm::GlobalValue::ExternalLinkage, "consume", &Module);
            Abi.applyFunctionAttributes(*Callee, Call->Fixed);
            auto* Caller = llvm::Function::Create(llvm::FunctionType::get(llvm::Type::getVoidTy(Context), false), llvm::GlobalValue::InternalLinkage, "caller", &Module);
            llvm::IRBuilder<> Builder(llvm::BasicBlock::Create(Context, "entry", Caller));
            auto* Arg = llvm::UndefValue::get(Call->Fixed.LlvmFuncType->getParamType(0U));
            auto* Invoke = Builder.CreateCall(Callee, {Arg, Arg});
            Abi.applyCallAttributes(*Invoke, *Call);
            Builder.CreateRetVoid();
            EXPECT_EQ(Callee->getAttributes().hasParamAttr(0U, llvm::Attribute::StackAlignment), Linux);
            EXPECT_EQ(Invoke->getAttributes().hasParamAttr(0U, llvm::Attribute::StackAlignment), Linux);
            EXPECT_EQ(Invoke->getAttributes().hasParamAttr(1U, llvm::Attribute::StackAlignment), Linux);
            EXPECT_TRUE(Call->Fixed.ReturnCoercedType->isStructTy());
        }
    }

    // ffi-abi. ABI comparisons preserve calling conventions, attributes and field offsets even at equal total sizes.
    TEST(AggregateAbiTest, ComparesAbiAttributesAndPhysicalStorageOffsets)
    {
        const auto* Source = R"ir(
target datalayout = "e-p:64:64-i64:64"
declare i32 @plain(i32)
declare x86_fastcallcc i32 @fastcall(i32)
declare i32 @inreg(i32 inreg)
declare signext i8 @signed(i8 zeroext)
declare zeroext i8 @unsigned(i8 zeroext)
declare signext i8 @argument(i8 signext)
declare void @natural(ptr byval({i8, i32}) align 4)
declare void @padded(ptr byval(<{i8, [3 x i8], i32}>) align 4)
declare void @packed(ptr byval(<{i8, i32}>) align 4)
declare void @shifted(ptr byval(<{i8, i32, [3 x i8]}>) align 4)
declare void @sret(ptr sret({i8, i32}) align 4)
declare void @weak(ptr align 4)
declare void @strong(ptr align 32)
declare void @array([2 x float] alignstack(8))
declare void @stack([2 x float] alignstack(16))
declare void @vector(<2 x float> alignstack(8))
declare void @copy(ptr sret({i64, i64}) align 8, ptr)
declare void @aligned(ptr sret({i64, i64}) align 8, ptr align 8)
declare void @excessive(ptr sret({i64, i64}) align 8, ptr align 16)
)ir";
        llvm::LLVMContext Context;
        llvm::SMDiagnostic Error;
        const auto Module = llvm::parseIR({Source, "abi"}, Error, Context);
        ASSERT_TRUE(Module) << Error.getMessage().str();
        const auto Compare = [&](const char* Expected, const char* Actual)
        {
            return sameAbiSignature(*Module->getFunction(Expected), *Module->getFunction(Actual));
        };
        EXPECT_TRUE(Compare("natural", "padded"));
        EXPECT_TRUE(Compare("copy", "aligned"));
        EXPECT_FALSE(Compare("plain", "fastcall"));
        EXPECT_FALSE(Compare("plain", "inreg"));
        EXPECT_FALSE(Compare("signed", "unsigned"));
        EXPECT_FALSE(Compare("signed", "argument"));
        EXPECT_FALSE(Compare("natural", "packed"));
        EXPECT_FALSE(Compare("natural", "shifted"));
        EXPECT_FALSE(Compare("natural", "sret"));
        EXPECT_FALSE(Compare("weak", "strong"));
        EXPECT_FALSE(Compare("array", "stack"));
        EXPECT_FALSE(Compare("array", "vector"));
        EXPECT_FALSE(Compare("copy", "excessive"));
    }

    // ffi-abi: classify the complete supported C matrix. For every enabled
    // LLVM backend, retain its real package definitions for Clang comparison.
    TEST(AggregateAbiTest, CrossTargetReferenceSignatures)
    {
        std::vector<std::string_view> Names = {
            "bool",
            "u8",
            "i8",
            "u16",
        };
        static const ProbeRecord Records[] = {
            {"Pair", {"i32", "i32"}},
            {"Mixed", {"f64", "i64"}},
            {"Large", {"i64", "i64", "i64"}},
            {"Words", {"i32", "i32", "i32", "i32", "i32"}},
            {"H2", {"f32", "f32"}},
            {"H3", {"f32", "f32", "f32"}},
            {"H4", {"f32", "f32", "f32", "f32"}},
            {"Triple", {"f64", "f64", "f64"}},
            {.Name = "TypeAligned", .Fields = {"i32"}, .Align = 16U},
            {.Name = "FieldAligned", .Fields = {"i32"}, .FirstAlign = 16U},
            {.Name = "FieldHfa", .Fields = {"f32", "f32", "f32", "f32"}, .FirstAlign = 16U},
            {.Name = "FloatUnion", .Fields = {"f64", "f64"}, .IsUnion = true},
        };
        std::string Inputs;
        std::string Source;
        for (const auto& Record : Records)
        {
            appendRecord(Source, Inputs, Record);
            Names.push_back(Record.Name);
        }
        Source += R"ink(
#[abi("C")] #[linkImport("host_probe")] func probe(x: Mixed) -> Mixed;
#[abi("C")] #[linkExport("abi_relay")] public func relay(x: Mixed) -> Mixed { return probe(x); }
)ink";
        for (const auto Name : Names)
        {
            const std::string Type(Name);
            Inputs += "c " + Type + "\n";
            Source += "#[abi(\"C\")] #[linkExport(\"abi_" + Type + "\")] public func abi_" + Type + "(x: " + Type + ") -> " + Type + " { return x; }\n";
        }
        static constexpr const char* VectorRecords[] = {
            "Pair",
            "H2",
            "H3",
            "H4",
            "FloatUnion",
        };
        std::string VectorSource;
        for (const auto* Name : VectorRecords)
        {
            const std::string Type(Name);
            Inputs += "vector " + Type + "\n";
            VectorSource += "#[abi(\"vectorcall\")] #[linkExport(\"abi_vector_" + Type + "\")] public func abiVector_" + Type + "(x: " + Type + ") -> " + Type + " { return x; }\n";
        }
        static const ProbeRecord SysVRecords[] = {
            {.Name = "PackedNested", .Fields = {"u8", "AlignedByte"}, .Packed = true},
            {.Name = "PackedAligned", .Fields = {"AlignedByte", "u8"}, .Packed = true},
        };
        std::string SysVSource;
        appendRecord(SysVSource, Inputs, {.Name = "AlignedByte", .Fields = {"u8"}, .Align = 8U});
        for (const auto& Record : SysVRecords)
        {
            appendRecord(SysVSource, Inputs, Record);
            const std::string Type(Record.Name);
            Inputs += "sysv " + Type + "\n";
            SysVSource += "#[abi(\"C\")] #[linkExport(\"abi_sysv_" + Type + "\")] public func abiSysV_" + Type + "(x: " + Type + ") -> " + Type + " { return x; }\n";
        }
        static const ProbeRecord FastRecords[] = {
            {"Word", {"i32"}},
            {"Wrapped", {"Word"}},
            {"IntArray", {"array[i32,1]"}},
            {"FloatArray", {"array[f32,1]"}},
            {.Name = "IntUnion", .Fields = {"i32"}, .IsUnion = true},
            {.Name = "SingleFloat", .Fields = {"f32"}, .IsUnion = true},
            {.Name = "TwoFloats", .Fields = {"f32", "f32"}, .IsUnion = true},
        };
        std::string FastSource;
        for (const auto& Record : FastRecords)
        {
            appendRecord(FastSource, Inputs, Record);
            const std::string Type(Record.Name);
            Inputs += "fast " + Type + "\n";
            FastSource += "#[abi(\"fastcall\")] #[linkExport(\"abi_fast_" + Type + "\")] public func abiFast_" + Type + "(x: " + Type + ", b: i32, c: i32) -> i32 { return b; }\n";
        }
        static constexpr const char* Targets[] = {
            "i686-pc-windows-msvc",
            "i686-unknown-linux-gnu",
            "i686-unknown-linux-musl",
            "x86_64-pc-windows-msvc",
            "x86_64-unknown-linux-gnu",
            "x86_64-unknown-linux-musl",
            "x86_64-apple-macosx11.0",
            "aarch64-pc-windows-msvc",
            "aarch64-unknown-linux-gnu",
            "aarch64-unknown-linux-musl",
            "arm64-apple-macosx11.0",
        };
        for (const auto* Triple : Targets)
        {
            Inputs += "target " + std::string(Triple) + "\n";
        }
        RecordProperty("abi_inputs", Inputs);
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Directory = llvm::sys::Process::GetEnv("INK_TEST_ABI_OBJECTS");
        std::size_t ComparedTargets = 0U;
        for (const auto* Triple : Targets)
        {
            SCOPED_TRACE(Triple);
            INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({.Triple = Triple}));
            const llvm::Triple Target(Spec.NormalizedTriple);
            llvm::LLVMContext Context;
            llvm::SMDiagnostic Error;
            std::unique_ptr<llvm::Module> Clang;
            std::filesystem::path Reference;
            if (Directory)
            {
                const auto Ir = std::filesystem::path(*Directory) / (std::string(Triple) + ".ll");
                Reference = std::filesystem::path(*Directory) / (std::string(Triple) + ".o");
                std::error_code Ec;
                const bool HasIr = std::filesystem::is_regular_file(Ir, Ec);
                const bool HasObject = std::filesystem::is_regular_file(Reference, Ec);
                if (!HasIr && !HasObject)
                {
                    continue;
                }
                ASSERT_TRUE(HasIr) << pathString(Ir);
                ASSERT_TRUE(HasObject) << pathString(Reference);
                Clang = llvm::parseIRFile(pathString(Ir), Error, Context);
                ASSERT_TRUE(Clang) << Error.getMessage().str();
                ASSERT_FALSE(Clang->getDataLayoutStr().empty());
                ASSERT_EQ(Clang->getTargetTriple().getArch(), Target.getArch());
                ASSERT_EQ(Clang->getTargetTriple().getObjectFormat(), Target.getObjectFormat());
            }
            SourceCodegenFixture Fix(Spec);
            const bool Arm64 = Spec.Target.arch() == target::TargetArch::AArch64;
            const bool WindowsX86 = !Arm64 && Spec.Target.os() == target::TargetOS::Windows;
            std::string TargetSource = Source;
            std::size_t ProbeCount = Names.size() + 1U;
            if (WindowsX86)
            {
                TargetSource += VectorSource;
                ProbeCount += std::size(VectorRecords);
            }
            if (!WindowsX86 && Spec.Target.arch() == target::TargetArch::X86_64)
            {
                TargetSource += SysVSource;
                ProbeCount += std::size(SysVRecords);
            }
            if (Spec.Target.arch() == target::TargetArch::X86)
            {
                TargetSource += FastSource;
                ProbeCount += std::size(FastRecords);
            }
            const bool BackendEnabled = Arm64 ? INK_LLVM_HAS_AARCH64 : INK_LLVM_HAS_X86;
            if (BackendEnabled)
            {
                const auto Prefix = Target.isOSBinFormatMachO() || (WindowsX86 && Target.getArch() == llvm::Triple::x86) ? "_abi_" : "abi_";
                std::set<std::string> Expected;
                if (Clang)
                {
                    ASSERT_TRUE(inspectAbiObject(Reference, Target, Expected));
                }
                const auto CheckObject = [&](const std::filesystem::path& Obj)
                {
                    std::set<std::string> Definitions;
                    ASSERT_TRUE(inspectAbiObject(Obj, Target, Definitions));
                    EXPECT_EQ(Definitions.size(), ProbeCount);
                    EXPECT_TRUE(Definitions.contains(std::string(Prefix) + "relay"));
                    for (const auto Name : Names)
                    {
                        EXPECT_TRUE(Definitions.contains(Prefix + std::string(Name))) << Name;
                    }
                    if (Clang)
                    {
                        EXPECT_EQ(Definitions, Expected);
                    }
                };
                const auto Obj = Temp.path() / (std::string(Triple) + Spec.ObjectFileExtension);
                INK_ASSERT_OK_AND_ASSIGN(const auto Output, Fix.compileSourceAndEmitObj(TargetSource, CodeGenOptLevel::O0, Obj));
                CheckObject(Obj);
                EXPECT_THAT(Output.PreOptIr, ::testing::HasSubstr("sret("));
                EXPECT_THAT(Output.PreOptIr, ::testing::HasSubstr("abi_Mixed"));
                EXPECT_THAT(Output.PostOptIr, ::testing::HasSubstr("abi_Large"));
                if (WindowsX86)
                {
                    const auto* Symbol = Spec.Target.arch() == target::TargetArch::X86 ? "abi_vector_H3@@12" : "abi_vector_H3@@16";
                    EXPECT_THAT(Output.PreOptIr, ::testing::HasSubstr(Symbol));
                    EXPECT_THAT(Output.PreOptIr, ::testing::HasSubstr("x86_vectorcallcc { float, float }"));
                }
                if (Clang)
                {
                    const auto Ink = llvm::parseIR({Output.PreOptIr, "Ink"}, Error, Context);
                    ASSERT_TRUE(Ink) << Error.getMessage().str();
                    ASSERT_TRUE(Ink->getDataLayout() == Clang->getDataLayout());
                    compareReference(*Clang, *Ink, false, ProbeCount);
                    RecordProperty(std::string("ink_") + Triple, std::to_string(ProbeCount));
                }
                SourceCodegenFixture Optimized(Spec);
                const auto OptObj = Temp.path() / (std::string(Triple) + "-O2" + Spec.ObjectFileExtension);
                INK_ASSERT_OK_AND_ASSIGN(const auto Opt, Optimized.compileSourceAndEmitObj(TargetSource, CodeGenOptLevel::O2, OptObj));
                EXPECT_THAT(Opt.PostOptIr, ::testing::HasSubstr("host_probe"));
                CheckObject(OptObj);
                RecordProperty(std::string("objects_") + Triple, Clang ? "clang,O0,O2" : "O0,O2");
            }
            else
            {
                INK_ASSERT_OK_AND_ASSIGN(const auto Output, Fix.checkSource(TargetSource));
                ASSERT_FALSE(Output.HirModules.empty());
            }
            AbiLowering Abi(Context, Fix.Session->typeTable(), Fix.Session->layoutTable());
            llvm::Module Declarations("classification", Context);
            std::size_t Checked = 0U;
            for (const auto& Header : Fix.Session->declHeadersInModule(Fix.Modules.front()))
            {
                if (Header.Kind != sema::SemDeclKind::Function)
                {
                    continue;
                }
                const auto* Details = Fix.Session->findFunctionDetail(Header.Def);
                ASSERT_TRUE(Details);
                const auto& Sig = Details->Signature.CanonicalSig;
                const auto Lowered = Abi.lowerFunctionSignature(Sig);
                ASSERT_TRUE(Lowered);
                ASSERT_EQ(Lowered->ParamMappings.size(), Sig.Abi == hir::AbiKind::FastCall ? 3U : 1U);
                if (Clang || !BackendEnabled)
                {
                    // Classification and LLVM type lowering do not require a
                    // TargetMachine. Check these declarations independently of emission.
                    const auto Name = Fix.Driver->mangler().mangleFunction(Header.Def, nullptr);
                    ASSERT_FALSE(Name.empty());
                    auto* Fn = llvm::Function::Create(Lowered->LlvmFuncType, llvm::GlobalValue::ExternalLinkage, formatAotLlvmGlobalName(Name, true), &Declarations);
                    Abi.applyFunctionAttributes(*Fn, *Lowered);
                }
                const auto* Layout = Fix.Session->layoutTable().findLayout(Sig.ReturnType);
                if (Layout && Layout->ByteSize > 16U)
                {
                    const bool Hfa = Layout->Fields.size() == 3U && Layout->Fields.front().FieldType == Fix.Session->typeTable().builtinFloat(64U);
                    EXPECT_EQ(Lowered->HasSretParam, !(Arm64 && Hfa));
                }
                ++Checked;
            }
            EXPECT_EQ(Checked, ProbeCount + 1U);
            if (Clang)
            {
                compareReference(*Clang, Declarations, true, ProbeCount);
                if (!BackendEnabled)
                {
                    RecordProperty(std::string("classifier_") + Triple, std::to_string(ProbeCount));
                }
                ++ComparedTargets;
            }
        }
        if (Directory)
        {
            EXPECT_GT(ComparedTargets, 0U) << "No ABI reference pairs in " << *Directory;
        }
    }

#if INK_LLVM_HAS_X86
    // SysV raises an i32 record's byval alignment to 8. Both the call and
    // its local argument copy must agree, even though the source only needs 4.
    TEST(AggregateAbiTest, CallerMeetsSysVStackAlignmentForByVal)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({.Triple = "x86_64-unknown-linux-gnu"}));
        const auto* Source = R"ink(
#[repr("C")] public struct Words { var a: i32; var b: i32; var c: i32; var d: i32; var e: i32; }
#[abi("C")] #[linkImport("consume")] func consume(value: Words) -> i32;
#[abi("C")] #[linkExport("forward")] public func forwardWords(value: Words) -> i32 { return consume(value); }
)ink";
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        SourceCodegenFixture Fix(Spec);
        INK_ASSERT_OK_AND_ASSIGN(const auto Out, Fix.compileSourceAndEmitObj(Source, CodeGenOptLevel::O0, Temp.path() / "align.o"));
        EXPECT_THAT(Out.PreOptIr, ::testing::HasSubstr("%call.arg = alloca <{ i32, i32, i32, i32, i32 }>, align 8"));
        EXPECT_THAT(Out.PreOptIr, ::testing::HasSubstr("@\"\\01consume\"(ptr byval(<{ i32, i32, i32, i32, i32 }>) align 8 %call.arg)"));
    }
#endif

    // Exercise C -> Ink -> C round trips for direct, indirect and sret calls at two optimization levels.
    TEST(AggregateAbiTest, HostCallsPreserveMixedAndLargeValuesInBothDirections)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({}));
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        std::string Source = R"ink(
#[repr("C")] public struct Pair { var x: i32; var y: i32; }
#[repr("C")] public struct Mixed { var x: f64; var y: i64; }
#[repr("C")] public struct Large { var x: i64; var y: i64; var z: i64; }
#[repr("C")] public union FloatUnion { public var a: f64; public var b: f64; }
#[abi("C")] #[linkImport("host_union")] func hostUnion(x: FloatUnion) -> FloatUnion;
#[abi("C")] #[linkExport("ink_union")] public func runUnion(x: FloatUnion) -> FloatUnion { return hostUnion(FloatUnion(a = x.a + 1.0)); }
#[abi("C")] #[linkImport("host_pair")] func hostPair(x: Pair) -> Pair;
#[abi("C")] #[linkImport("host_large")] func hostLarge(x: Large) -> Large;
func internalPair(x: Pair) -> Pair { return hostPair(x); }
#[abi("C")] #[linkExport("ink_pair")] public func pair(x: Pair) -> Pair { return internalPair(x); }
#[abi("C")] #[linkExport("ink_mixed")] public func mixed(x: Mixed, callback: #[abi("C")] func(Mixed) -> Mixed) -> Mixed { return callback(x); }
#[abi("C")] #[linkExport("ink_large")] public func large(x: Large) -> Large { return hostLarge(x); }
)ink";
#if defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
        // Match the native C support for __vectorcall. Each wrapper makes a
        // direct call and then forwards the result through a function pointer.
        Source += R"ink(
#[repr("C")] public struct H2 { var x: f32; var y: f32; }
#[repr("C")] public struct H3 { var x: f32; var y: f32; var z: f32; }
#[repr("C")] public struct H4 { var x: f32; var y: f32; var z: f32; var w: f32; }
#[abi("vectorcall")] #[linkImport("host_h2")] func hostH2(x: H2) -> H2;
#[abi("vectorcall")] #[linkImport("host_h3")] func hostH3(x: H3) -> H3;
#[abi("vectorcall")] #[linkImport("host_h4")] func hostH4(x: H4) -> H4;
#[abi("vectorcall")] #[linkImport("host_plain")] func hostPlain(x: Pair) -> Pair;
#[abi("vectorcall")] #[linkImport("host_vector_union")] func hostVectorUnion(x: FloatUnion) -> FloatUnion;
#[abi("vectorcall")] #[linkExport("ink_vector_union")] public func runVectorUnion(x: FloatUnion, cb: #[abi("vectorcall")] func(FloatUnion) -> FloatUnion) -> FloatUnion { return cb(hostVectorUnion(FloatUnion(a = x.a + 1.0))); }
#[abi("vectorcall")] #[linkExport("ink_h2")] public func runH2(x: H2, cb: #[abi("vectorcall")] func(H2) -> H2) -> H2 { return cb(hostH2(x)); }
#[abi("vectorcall")] #[linkExport("ink_h3")] public func runH3(x: H3, cb: #[abi("vectorcall")] func(H3) -> H3) -> H3 { return cb(hostH3(x)); }
#[abi("vectorcall")] #[linkExport("ink_h4")] public func runH4(x: H4, cb: #[abi("vectorcall")] func(H4) -> H4) -> H4 { return cb(hostH4(x)); }
#[abi("vectorcall")] #[linkExport("ink_plain")] public func runPlain(x: Pair, cb: #[abi("vectorcall")] func(Pair) -> Pair) -> Pair { return cb(hostPlain(x)); }
)ink";
#endif
        for (const auto Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            const auto Stem = std::string(codeGenOptLevelName(Level));
            SCOPED_TRACE(Stem);
            SourceCodegenFixture Fix(Spec);
            const auto Obj = Temp.path() / (Stem + Spec.ObjectFileExtension);
            INK_ASSERT_OK_AND_ASSIGN(const auto Out, Fix.compileSourceAndEmitObj(Source, Level, Obj));
            EXPECT_THAT(Out.PreOptIr, ::testing::HasSubstr("sret("));
            EXPECT_THAT(Out.PreOptIr, ::testing::HasSubstr("host_pair"));
            EXPECT_THAT(Out.PostOptIr, ::testing::HasSubstr("host_large"));
#if defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
            EXPECT_THAT(Out.PreOptIr, ::testing::HasSubstr("x86_vectorcallcc { float, float }"));
            EXPECT_THAT(Out.PreOptIr, ::testing::HasSubstr("{ float, float, float } inreg"));
            EXPECT_THAT(Out.PreOptIr, ::testing::HasSubstr("{ float, float, float, float } inreg"));
#endif
#if INK_TEST_CAN_RUN_HOST
            const auto Exe = Temp.path() / (Stem + Spec.ExecutableExtension);
            ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_AGGREGATE_DRIVER_OBJ, Exe));
            expectHostStatus(Exe, {}, 0);
#endif
        }
    }
} // namespace ink::codegen::test
