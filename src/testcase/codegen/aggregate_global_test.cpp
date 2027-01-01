#include "codegen_test_helpers.h"
#include "ink/hir/target_helpers.h"

#include <llvm/ADT/SmallString.h>
#include <llvm/IR/Mangler.h>
#include <llvm/Object/ObjectFile.h>
#include <llvm/Support/Error.h>

#include <algorithm>
#include <array>
#include <set>

namespace ink::codegen::test
{
    namespace
    {
        ::testing::AssertionResult readRelocationNames(const std::filesystem::path& Path, auto& Names)
        {
            auto Object = llvm::object::ObjectFile::createObjectFile(pathString(Path));
            if (!Object)
            {
                return ::testing::AssertionFailure() << llvm::toString(Object.takeError());
            }
            for (const auto& Section : Object->getBinary()->sections())
            {
                for (const auto& Relocation : Section.relocations())
                {
                    auto Symbol = Relocation.getSymbol();
                    if (Symbol == Object->getBinary()->symbol_end())
                    {
                        continue;
                    }
                    auto Name = Symbol->getName();
                    if (!Name)
                    {
                        return ::testing::AssertionFailure() << llvm::toString(Name.takeError());
                    }
                    Names.insert(Name->str());
                }
            }
            return ::testing::AssertionSuccess();
        }
    } // namespace

    // A union array with different active members uses packed fixed-stride entries
    // and preserves symbolic addresses in the initializer and in the object file.
    TEST(AggregateGlobalTest, PlansHeterogeneousUnionInitializersBeforeRelocations)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({}));
        SourceCodegenFixture Fix(Spec);
        INK_ASSERT_OK_AND_ASSIGN(const auto Output, Fix.checkSource("public var targetValue: i32 = 7;"));
        INK_ASSERT_OK_AND_ASSIGN(auto Backend, BackendEmitter::create(Fix.backendOptions(CodeGenOptLevel::O0)));
        llvm::LLVMContext Context;
        llvm::Module Module("app", Context);
        Backend->configureModule(Module);
        auto& Session = *Fix.Session;
        auto& Types = Session.typeTable();
        auto& Pool = Session.constValPool();
        const auto I32 = Types.builtinInt(32U, hir::Signedness::Signed);
        const auto Pointer = Types.internPointer(I32, hir::Qualifier::Const);
        const auto Overlay = Types.internNominal({1U, 51U}, hir::TypeFlags::IsPlainUnion);
        const auto Width = Spec.Target.pointerByteWidth();
        const hir::FieldLayout Fields[] = {
            {.FieldType = Pointer, .ByteSize = Width, .EffectiveAlign = Width},
            {.FieldType = I32, .ByteSize = 4U, .EffectiveAlign = 4U},
        };
        Session.storeComputedLayout({.Type = Overlay, .ByteSize = 16U, .ByteAlign = 8U, .Fields = Fields, .IsUnion = true});
        const auto Array = Types.internArray(Overlay, 2U);
        Session.storeComputedLayout({.Type = Array, .ByteSize = 32U, .ByteAlign = 8U});
        ASSERT_EQ(Output.HirModules.size(), 1U);
        const auto& Target = Output.HirModules.front()->globals().front();
        using Value = sema::ComptimeValue;
        const auto Address = Value::makeGlobalAddr(Pointer, Target.GlobalDef, nullptr);
        const auto Integer = Value::makeSignedInt(I32, *core::IntegerBits::fromSigned(32U, 513));
        const auto Id = Pool.intern(Value::makeAggregate(Array, {Value::makeUnion(Overlay, 0U, Address), Value::makeUnion(Overlay, 1U, Integer)}));
        AbiLowering Abi(Context, Types, Session.layoutTable());
        GlobalDataEmitter Globals(Module, Session, Fix.Driver->mangler(), Abi, *Output.ReflectPlan);
        auto* Planned = Globals.planInitializerType(Id, Array);
        ASSERT_NE(Planned, nullptr);
        ASSERT_TRUE(Planned->isStructTy());
        EXPECT_EQ(Module.getDataLayout().getTypeAllocSize(Planned).getFixedValue(), 32U);
        EXPECT_EQ(Module.global_size(), 0U);
        auto* TargetVar = Globals.emitGlobalVar(Target, sema::MachineLinkageKind::ExternalStrong);
        ASSERT_NE(TargetVar, nullptr);
        llvm::SmallString<128> TargetName;
        llvm::Mangler TargetMangler;
        TargetMangler.getNameWithPrefix(TargetName, TargetVar, false);
        auto* Init = Globals.lowerConstantValue(Id, Array);
        ASSERT_NE(Init, nullptr);
        EXPECT_EQ(Init->getType(), Planned);
        auto* Reloc = Init->getAggregateElement(0U);
        ASSERT_NE(Reloc, nullptr);
        EXPECT_EQ(Reloc->getAggregateElement(0U), TargetVar);
        EXPECT_TRUE(Reloc->getAggregateElement(1U)->isNullValue());
        auto* Bytes = Init->getAggregateElement(1U);
        ASSERT_NE(Bytes, nullptr);
        EXPECT_EQ(llvm::cast<llvm::ConstantInt>(Bytes->getAggregateElement(0U))->getZExtValue(), 1U);
        EXPECT_EQ(llvm::cast<llvm::ConstantInt>(Bytes->getAggregateElement(1U))->getZExtValue(), 2U);
        EXPECT_TRUE(Bytes->getAggregateElement(15U)->isNullValue());
        auto* Table = new llvm::GlobalVariable(Module, Planned, true, llvm::GlobalValue::ExternalLinkage, Init, "union_table");
        Table->setAlignment(llvm::Align(8U));
        const auto Padded = Types.internNominal({1U, 52U}, hir::TypeFlags::None);
        const hir::FieldLayout PaddedFields[] = {
            {.FieldType = I32, .ByteSize = 4U, .EffectiveAlign = 4U},
            {.FieldType = Overlay, .ByteOffset = 8U, .ByteSize = 16U, .EffectiveAlign = 8U},
            {.FieldType = I32, .ByteOffset = 24U, .ByteSize = 4U, .EffectiveAlign = 4U},
        };
        Session.storeComputedLayout({.Type = Padded, .ByteSize = 32U, .ByteAlign = 8U, .Fields = PaddedFields});
        const auto PaddedId = Pool.intern(Value::makeAggregate(Padded, {Integer, Value::makeUnion(Overlay, 0U, Address), Integer}));
        auto* Record = Globals.lowerConstantValue(PaddedId, Padded);
        ASSERT_NE(Record, nullptr);
        auto* RecordType = llvm::cast<llvm::StructType>(Record->getType());
        ASSERT_EQ(RecordType->getNumElements(), 5U);
        const auto* Layout = Module.getDataLayout().getStructLayout(RecordType);
        EXPECT_EQ(Layout->getElementOffset(2U), 8U);
        EXPECT_EQ(Layout->getElementOffset(3U), 24U);
        EXPECT_EQ(Layout->getSizeInBytes(), 32U);
        EXPECT_TRUE(Record->getAggregateElement(1U)->isNullValue());
        EXPECT_EQ(Record->getAggregateElement(2U)->getAggregateElement(0U), TargetVar);
        EXPECT_TRUE(Record->getAggregateElement(4U)->isNullValue());
        auto* Container = new llvm::GlobalVariable(Module, RecordType, true, llvm::GlobalValue::ExternalLinkage, Record, "padded");
        Container->setAlignment(llvm::Align(8U));
        const auto Pointers = Types.internArray(Pointer, 3U);
        Session.storeComputedLayout({.Type = Pointers, .ByteSize = 3U * Width, .ByteAlign = Width});
        auto* Addresses = Globals.lowerConstantValue(Pool.intern(Value::makeRepeatedArray(Pointers, Address)), Pointers);
        ASSERT_NE(Addresses, nullptr);
        EXPECT_EQ(Addresses->getAggregateElement(2U), TargetVar);
        auto* References = new llvm::GlobalVariable(Module, Addresses->getType(), true, llvm::GlobalValue::ExternalLinkage, Addresses, "addresses");
        References->setAlignment(llvm::Align(Width));
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        INK_ASSERT_OK_AND_ASSIGN(const auto Result, Backend->emitAotObjectFile(Module, {.ObjectFilePath = Temp.path() / "union.obj", .CaptureLlvmIr = true}));
        EXPECT_THAT(Result.EmittedLlvmIr, ::testing::HasSubstr("union_table"));
        EXPECT_THAT(Result.EmittedLlvmIr, ::testing::HasSubstr("ptr @"));
        std::multiset<std::string> Names;
        ASSERT_TRUE(readRelocationNames(Temp.path() / "union.obj", Names));
        EXPECT_EQ(Names.count(TargetName.str().str()), 5U);
        const auto Invalid = Pool.intern(Value::makeUnion(Overlay, 2U, Integer));
        EXPECT_EQ(Globals.planInitializerType(Invalid, Overlay), nullptr);
    }

    // A zero repeat stays compact even when a nonzero operand list would exceed LLVM's count field.
    TEST(AggregateGlobalTest, ChecksRepeatCapacityBeforeAllocatingOperands)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({}));
        SourceCodegenFixture Fix(Spec);
        INK_ASSERT_OK_AND_ASSIGN(const auto Output, Fix.checkSource("public var targetValue: i32 = 7;"));
        INK_ASSERT_OK_AND_ASSIGN(auto Backend, BackendEmitter::create(Fix.backendOptions(CodeGenOptLevel::O0)));
        llvm::LLVMContext Context;
        llvm::Module Module("repeat", Context);
        Backend->configureModule(Module);
        auto& Session = *Fix.Session;
        auto& Types = Session.typeTable();
        auto& Pool = Session.constValPool();
        AbiLowering Abi(Context, Types, Session.layoutTable());
        GlobalDataEmitter Globals(Module, Session, Fix.Driver->mangler(), Abi, *Output.ReflectPlan);
        constexpr auto Count = 1ULL << 27U;
        const auto I32 = Types.builtinInt(32U, hir::Signedness::Signed);
        const auto Pointer = Types.internPointer(I32, hir::Qualifier::Const);
        const auto Array = Types.internArray(Pointer, Count);
        const auto Width = Spec.Target.pointerByteWidth();
        Session.storeComputedLayout({.Type = Array, .ByteSize = Count * Width, .ByteAlign = Width});
        using Value = sema::ComptimeValue;
        const auto& Target = Output.HirModules.front()->globals().front();
        ASSERT_NE(Globals.emitGlobalVar(Target, sema::MachineLinkageKind::ExternalStrong), nullptr);
        const auto Address = Value::makeGlobalAddr(Pointer, Target.GlobalDef, nullptr);
        EXPECT_EQ(Globals.lowerConstantValue(Pool.intern(Value::makeRepeatedArray(Array, Address)), Array), nullptr);
        auto* Zeros = Globals.lowerConstantValue(Pool.intern(Value::makeRepeatedArray(Array, Value::makeNullPtr(Pointer))), Array);
        ASSERT_NE(Zeros, nullptr);
        EXPECT_TRUE(Zeros->isNullValue());
        const auto U8 = Types.builtinInt(8U, hir::Signedness::Unsigned);
        const auto Bytes = Types.internArray(U8, 4U);
        Session.storeComputedLayout({.Type = Bytes, .ByteSize = 4U, .ByteAlign = 1U});
        const auto Id = Pool.intern(Value::makeRepeatedArray(Bytes, Value::makeUnsignedInt(U8, *core::IntegerBits::fromUnsigned(8U, 255U))));
        auto* Data = llvm::dyn_cast_or_null<llvm::ConstantDataArray>(Globals.lowerConstantValue(Id, Bytes));
        ASSERT_NE(Data, nullptr);
        EXPECT_EQ(Data->getAsString(), llvm::StringRef("\xff\xff\xff\xff", 4U));
    }

    // Dynamic globals retain writable zero storage, and the hidden module entry
    // calls the declarations selected by the semantic initialization schedule.
    TEST(AggregateGlobalTest, EmitsScheduledDynamicInitializersInSourceOrder)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({}));
        SourceCodegenFixture Fix(Spec);
        const auto* Source = R"ink(
var targetValue: i32 = 1;
public var first: *i32 = &targetValue;
public const second: *i32 = &targetValue;
)ink";
        INK_ASSERT_OK_AND_ASSIGN(const auto Output, Fix.checkSource(Source));
        INK_ASSERT_OK_AND_ASSIGN(auto Backend, BackendEmitter::create(Fix.backendOptions(CodeGenOptLevel::O0)));
        llvm::LLVMContext Context;
        llvm::Module Module("app", Context);
        Backend->configureModule(Module);
        const auto& Mangler = Fix.Driver->mangler();
        ASSERT_TRUE(emitCheckedModules(Module, *Fix.Session, Mangler, Output));
        const auto& SourceModule = *Output.HirModules.front();
        const auto Entries = SourceModule.dynamicInitEntries();
        ASSERT_EQ(Entries.size(), 2U);
        auto* Init = Module.getFunction(Mangler.mangleModuleDynamicGlobalInit(sema::ModuleId{SourceModule.moduleId()}));
        ASSERT_NE(Init, nullptr);
        EXPECT_TRUE(Init->hasHiddenVisibility());
        std::size_t Calls = 0U;
        for (const auto& Instruction : llvm::instructions(Init))
        {
            if (const auto* Call = llvm::dyn_cast<llvm::CallBase>(&Instruction))
            {
                ASSERT_LT(Calls, Entries.size());
                const auto& Entry = Entries[Calls++];
                auto* Func = Module.getFunction(Mangler.mangleFunction(Entry.TargetDecl, nullptr, 0U, hir::SynthLifecycleTag::DynamicGlobalInit));
                ASSERT_NE(Func, nullptr);
                EXPECT_EQ(Call->getCalledFunction(), Func);
                auto* Storage = Module.getNamedGlobal(Mangler.mangleGlobalVar(Entry.TargetDecl, nullptr));
                ASSERT_NE(Storage, nullptr);
                EXPECT_FALSE(Storage->isConstant());
                EXPECT_TRUE(Storage->getInitializer()->isNullValue());
            }
        }
        EXPECT_EQ(Calls, 2U);
    }

    // Each successful dynamic initialization immediately registers its own
    // storage. Both objects reuse the adapter for their reachable destructor.
    TEST(AggregateGlobalTest, RegistersOneCompleteDropAfterEachDynamicConstruction)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({}));
        SourceCodegenFixture Fix(Spec);
        const auto* Source = R"ink(
#[abi("C")] #[linkImport("next_id")] func nextId() -> i32;
#[abi("C")] #[linkImport("record_id")] func recordId(id: i32) -> void;
struct Item {
    var id: i32;
    func __deinit__(&self) -> void { recordId(self.id); }
}
var first: Item = Item(nextId());
var second: Item = Item(nextId());
)ink";
        INK_ASSERT_OK_AND_ASSIGN(const auto Output, Fix.checkSource(Source));
        INK_ASSERT_OK_AND_ASSIGN(auto Backend, BackendEmitter::create(Fix.backendOptions(CodeGenOptLevel::O2)));
        llvm::LLVMContext Context;
        llvm::Module Module("app", Context);
        Backend->configureModule(Module);
        const auto& Mangler = Fix.Driver->mangler();
        ASSERT_TRUE(emitCheckedModules(Module, *Fix.Session, Mangler, Output));
        const auto& SourceModule = *Output.HirModules.front();
        const auto Entries = SourceModule.dynamicInitEntries();
        ASSERT_EQ(Entries.size(), 2U);
        auto* Init = Module.getFunction(Mangler.mangleModuleDynamicGlobalInit(sema::ModuleId{SourceModule.moduleId()}));
        ASSERT_NE(Init, nullptr);
        std::vector<const llvm::CallBase*> Calls;
        for (const auto& Inst : llvm::instructions(Init))
        {
            if (const auto* Call = llvm::dyn_cast<llvm::CallBase>(&Inst))
            {
                Calls.push_back(Call);
            }
        }
        ASSERT_EQ(Calls.size(), 4U);
        for (std::size_t I = 0U; I < Entries.size(); ++I)
        {
            const auto& Entry = Entries[I];
            const auto* Global = Output.Reachability->findGlobal({Entry.TargetDecl, Entry.InstanceKey});
            ASSERT_TRUE(Global && Global->NeedsExitDestructor);
            auto* Storage = Module.getNamedGlobal(Mangler.mangleGlobalVar(Entry.TargetDecl, Entry.InstanceKey));
            auto* Drop = Module.getFunction(Mangler.mangleDropInPlace(Global->Type));
            ASSERT_TRUE(Storage && Drop && !Drop->isDeclaration());
            const auto* Register = Calls[2U * I + 1U];
            ASSERT_TRUE(Register->getCalledFunction());
            EXPECT_TRUE(Register->getCalledFunction()->getName().ends_with("__ink_register_global_dtor"));
            ASSERT_EQ(Register->arg_size(), 2U);
            EXPECT_EQ(Register->getArgOperand(0), Storage);
            EXPECT_EQ(Register->getArgOperand(1), Drop);
            EXPECT_EQ(Calls[2U * I]->getCalledFunction(), Module.getFunction(Mangler.mangleFunction(Entry.TargetDecl, Entry.InstanceKey, 0U, hir::SynthLifecycleTag::DynamicGlobalInit)));
        }
        EXPECT_NE(Calls[1]->getArgOperand(0), Calls[3]->getArgOperand(0));
        EXPECT_EQ(Calls[1]->getArgOperand(1), Calls[3]->getArgOperand(1));
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Object = Temp.path() / ("global" + Spec.ObjectFileExtension);
        INK_ASSERT_OK_AND_ASSIGN(const auto Result, Backend->emitAotObjectFile(Module, {.ObjectFilePath = Object}, &Fix.Diagnostics));
        ASSERT_TRUE(Result.Succeeded);
        std::set<std::string> Names;
        ASSERT_TRUE(readRelocationNames(Object, Names));
        for (const auto* External : {"next_id", "record_id", "__ink_register_global_dtor"})
        {
            const auto Matches = [External](const std::string& Name)
            {
                return Name.ends_with(External);
            };
            EXPECT_TRUE(std::ranges::any_of(Names, Matches)) << External;
        }
    }

#if INK_TEST_CAN_RUN_HOST
    // A host-supplied allocator overrides the archive member. Verify embedded
    // zeros, overflow before access, deep copies, sentinels and LIFO exit service.
    TEST(AggregateGlobalTest, RuntimeArchiveHonorsStrongHostAllocatorAndExitOrder)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({}));
        const auto* Source = R"ink(
#[tag(u8)] enum StatusByte { case High = 255; }
const codes: array[StatusByte, 4] = [StatusByte.High; 4];
struct Padded { var start: u8; var middle: i32; var end: u8; }
const fields: Padded = Padded(start = 1, middle = 513, end = 2);
func less(a: &const string, b: &const string) -> bool { return a < b; }
func join(left: string, right: string) -> i32 {
    if (codes[3] != StatusByte.High || fields.start != 1 || fields.middle != 513 || fields.end != 2) { return 5; }
    if (!less("a\x00b", "a\x00c") || !less("a", "ab") || less("ab", "a")) { return 4; }
    var text: string = left + right;
    text = text;
    var duplicate: string;
    duplicate = text;
    text = left;
    text += right;
    if (duplicate != text) { return 3; }
    if (text <= left || text >= "x") { return 0; }
    switch (text) {
        case "abc": { return 1; }
        case "abcd": { return 42; }
    }
    return 2;
}
#[abi("C")] #[linkExport("ink_join")] public func runJoin() -> i32 { return join("abc", "d"); }
#[abi("C")] #[linkImport("ink_live_bytes")] func liveBytes() -> i32;
func dispatch(mode: i32, left: string, right: string) -> i32 {
    // Short concat fits in inline SSO (0 heap bytes).
    switch ("ab" + "cd") {
        case "abcd": {
            if (liveBytes() != 0) { return 3; }
        }
        default: { return 4; }
    }
    // 16-byte concat allocates on the heap (16 + NUL = 17 live bytes) and is freed at switch exit.
    switch (left + right) {
        case "0123456789abcdef": {
            if (liveBytes() != 17) { return 1; }
            if (mode == 0) { return 7; }
            if (mode == 1) { break; }
        }
        default: { return 2; }
    }
    return liveBytes() + 8;
}
#[abi("C")] #[linkExport("ink_dispatch")] public func runDispatch(mode: i32) -> i32 { return dispatch(mode, "01234567", "89abcdef"); }
)ink";
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        for (const auto Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            const auto Stem = std::string(codeGenOptLevelName(Level));
            SourceCodegenFixture Fix(Spec);
            const auto Object = Temp.path() / (Stem + Spec.ObjectFileExtension);
            const auto Exe = Temp.path() / (Stem + Spec.ExecutableExtension);
            INK_ASSERT_OK_AND_ASSIGN(const auto Out, Fix.compileSourceAndEmitObj(Source, Level, Object));
            EXPECT_THAT(Out.PostOptIr, ::testing::HasSubstr("__ink_string_concat"));
            EXPECT_THAT(Out.PreOptIr, ::testing::HasSubstr("__ink_string_copy"));
            EXPECT_THAT(Out.PreOptIr, ::testing::HasSubstr("memcmp"));
            EXPECT_THAT(Out.PreOptIr, ::testing::HasSubstr("__ink_string_free"));
            ASSERT_TRUE(linkHostExecutable(Object, INK_TEST_HOST_RUNTIME_DRIVER_OBJ, Exe));
            expectHostStatus(Exe, {}, 0);
            expectHostStatus(Exe, {"overflow"}, InkHostTrapBase + static_cast<int>(hir::HirTrapKind::OutOfMemory));
        }
    }
#endif

#if INK_LLVM_HAS_X86
    // String ordering uses the target's size_t and only retained relocations require CRT support.
    TEST(AggregateGlobalTest, StringComparisonUsesTargetSizeAndActualImports)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        for (const auto* Triple : {"i686-unknown-linux-gnu", "x86_64-unknown-linux-gnu"})
        {
            INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({.Triple = Triple}));
            const auto Helpers = hir::TargetHelperTable::entriesForTarget(Spec.Target);
            EXPECT_EQ(std::ranges::count(Helpers, std::string_view("memcmp"), &hir::TargetHelperEntry::SymbolName), 1);
            for (const auto Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
            {
                const auto Stem = std::string(Triple) + std::string(codeGenOptLevelName(Level));
                SCOPED_TRACE(Stem);
                SourceCodegenFixture Fix(Spec);
                const auto Object = Temp.path() / (Stem + ".o");
                INK_ASSERT_OK_AND_ASSIGN(const auto Out, Fix.compileSourceAndEmitObj("public func less(a: &const string, b: &const string) -> bool { return a < b; }", Level, Object));
                EXPECT_TRUE(Out.PreOptIr.contains(Spec.Target.pointerByteWidth() == 4U ? "declare i32 @memcmp(ptr, ptr, i32)" : "declare i32 @memcmp(ptr, ptr, i64)"));
                std::set<std::string> Names;
                ASSERT_TRUE(readRelocationNames(Object, Names));
                EXPECT_EQ(std::ranges::count(Out.Support, std::string("memcmp"), &inkmeta::CompilerSupportRef::HelperName), Names.contains("memcmp") ? 1 : 0);
                if (Level == CodeGenOptLevel::O0)
                {
                    EXPECT_TRUE(Names.contains("memcmp"));
                }
            }
        }
    }

    // FastISel emits an already-decorated memset MC symbol. SelectionDAG
    // instead selects Darwin's private bzero for the same dynamic zero fill.
    TEST(AggregateGlobalTest, DarwinUsesOnlyTheSelectedZeroFillHelper)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({.Triple = "x86_64-apple-macosx11.0"}));
        SourceCodegenFixture Fix(Spec);
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        for (const auto Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            const auto Stem = std::string(codeGenOptLevelName(Level));
            SCOPED_TRACE(Stem);
            INK_ASSERT_OK_AND_ASSIGN(auto Backend, BackendEmitter::create(Fix.backendOptions(Level)));
            llvm::LLVMContext Context;
            llvm::Module Module("zero", Context);
            Backend->configureModule(Module);
            llvm::IRBuilder<> Builder(Context);
            auto* Sig = llvm::FunctionType::get(Builder.getVoidTy(), {Builder.getPtrTy(), Builder.getInt64Ty()}, false);
            auto* Fill = llvm::Function::Create(Sig, llvm::GlobalValue::ExternalLinkage, "fill", &Module);
            Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Fill));
            Builder.CreateMemSet(Fill->getArg(0U), Builder.getInt8(0U), Fill->getArg(1U), llvm::Align(1U));
            Builder.CreateRetVoid();
            const BackendOutputPaths Paths{.ObjectFilePath = Temp.path() / (Stem + ".o"), .AsmPath = Temp.path() / (Stem + ".s")};
            INK_ASSERT_OK_AND_ASSIGN(const auto Emitted, Backend->emitAotObjectFile(Module, Paths));
            EXPECT_EQ(Emitted.RequiredCompilerSupport, Emitted.AssemblyCompilerSupport);
            ASSERT_EQ(Emitted.RequiredCompilerSupport.size(), 1U);
            EXPECT_EQ(Emitted.RequiredCompilerSupport.front().HelperName, Level == CodeGenOptLevel::O0 ? "_memset" : "___bzero");
            EXPECT_EQ(Emitted.RequiredCompilerSupport.front().LibraryName, "crt");
            std::set<std::string> Names;
            ASSERT_TRUE(readRelocationNames(Paths.ObjectFilePath, Names));
            EXPECT_EQ(Names.contains("___bzero"), Level == CodeGenOptLevel::O2);
            EXPECT_EQ(Names.contains("_memset"), Level == CodeGenOptLevel::O0);
            EXPECT_FALSE(Names.contains("_bzero"));
        }
    }

    // Only actual machine references count. On i386 without cx8, atomic expansion
    // chooses the specialized helper only for a naturally aligned i64 load.
    TEST(AggregateGlobalTest, I386AtomicLoadAlignmentChoosesActualLibraryEntry)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({.Triple = "i386-unknown-linux-gnu", .Cpu = "i386", .MachineFeatures = {"+sse", "+sse2", "-cx8"}}));
        SourceCodegenFixture Fix(Spec);
        INK_ASSERT_OK_AND_ASSIGN(auto Backend, BackendEmitter::create(Fix.backendOptions(CodeGenOptLevel::O0)));
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        for (const auto Alignment : {4U, 8U})
        {
            SCOPED_TRACE(Alignment);
            llvm::LLVMContext Context;
            llvm::Module Module("atomic", Context);
            Backend->configureModule(Module);
            llvm::IRBuilder<> Builder(Context);
            auto* Sig = llvm::FunctionType::get(Builder.getInt64Ty(), {Builder.getPtrTy()}, false);
            auto* Load = llvm::Function::Create(Sig, llvm::GlobalValue::ExternalLinkage, "read_atomic", &Module);
            Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Load));
            auto* Value = Builder.CreateAlignedLoad(Builder.getInt64Ty(), Load->getArg(0U), llvm::Align(Alignment));
            Value->setAtomic(llvm::AtomicOrdering::Acquire);
            Builder.CreateRet(Value);
            const auto Stem = std::to_string(Alignment);
            const BackendOutputPaths Paths{.ObjectFilePath = Temp.path() / (Stem + ".o"), .AsmPath = Temp.path() / (Stem + ".s")};
            INK_ASSERT_OK_AND_ASSIGN(const auto Emitted, Backend->emitAotObjectFile(Module, Paths));
            EXPECT_EQ(Emitted.RequiredCompilerSupport, Emitted.AssemblyCompilerSupport);
            ASSERT_EQ(Emitted.RequiredCompilerSupport.size(), 1U);
            EXPECT_EQ(Emitted.RequiredCompilerSupport[0].HelperName, Alignment == 8U ? "__atomic_load_8" : "__atomic_load");
            EXPECT_EQ(Emitted.RequiredCompilerSupport[0].LibraryName, "libatomic");
            std::set<std::string> Names;
            ASSERT_TRUE(readRelocationNames(Paths.ObjectFilePath, Names));
            EXPECT_EQ(Names.contains("__atomic_load_8"), Alignment == 8U);
            EXPECT_EQ(Names.contains("__atomic_load"), Alignment == 4U);
        }
    }

    // DLL import bindings affect function and data relocations while static
    // providers keep the original machine symbols and never export implicitly.
    TEST(AggregateGlobalTest, CoffProvidersSelectDirectOrImportSlotRelocations)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({.Triple = "x86_64-pc-windows-msvc"}));
        const auto* Source = R"ink(
#[abi("C")] #[linkImport("count")] var count: i32;
#[abi("C")] #[linkImport("next_count")] func nextCount(value: i32) -> i32;
#[abi("C")] #[linkExport("update")] public func update() -> i32 { return nextCount(count); }
)ink";
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        for (const auto Kind : {target::NativeProviderKind::Static, target::NativeProviderKind::Dylib})
        {
            const bool Dll = Kind == target::NativeProviderKind::Dylib;
            SourceCodegenFixture Fix(Spec);
            auto Options = Fix.backendOptions(CodeGenOptLevel::O0);
            Options.NativeProviders = {{"count", Kind, "counts"}, {"next_count", Kind, "counts"}, {"count", Kind, "counts"}};
            const BackendOutputPaths Paths{.ObjectFilePath = Temp.path() / (Dll ? "dll.obj" : "static.obj"), .CaptureLlvmIr = true};
            INK_ASSERT_OK_AND_ASSIGN(const auto Result, Fix.compileSourceAndEmitPackage(Source, Options, Paths));
            EXPECT_EQ(Result.BuildKey.NativeProviders.size(), 2U);
            EXPECT_EQ(Result.EmittedLlvmIr.contains("dllimport"), Dll);
            EXPECT_FALSE(Result.EmittedLlvmIr.contains("dllexport"));
            std::set<std::string> Names;
            ASSERT_TRUE(readRelocationNames(Paths.ObjectFilePath, Names));
            for (const std::string Name : {"count", "next_count"})
            {
                EXPECT_EQ(Names.contains(Name), !Dll);
                EXPECT_EQ(Names.contains("__imp_" + Name), Dll);
            }
        }
    }
#endif
} // namespace ink::codegen::test
