#include "codegen_test_helpers.h"

#include "ink/core/support/macro_utils.h"

#include <algorithm>
#include <array>

namespace ink::codegen::test
{
    namespace
    {
        // Independent backend input. Mark has one field that identifies its
        // lifetime. Its methods are ordinary Ink bodies, with a C observer at
        // each boundary to check the addresses supplied by the emitter.
        class ManualRepeats
        {
            public:
                ManualRepeats(sema::SemaSession& Session, sema::ModuleId Module, core::SourceId Source)
                    : Session(Session),
                      Module(Module),
                      Source(Source),
                      Types(Session.typeTable()),
                      Builder(Session.hirArena(), Types)
                {
                }

                void build()
                {
                    using enum sema::SemDeclKind;
                    I32 = Types.builtinInt(32U, hir::Signedness::Signed);
                    MutPtr = Types.internPointer(I32, hir::Qualifier::Mut);
                    ConstPtr = Types.internPointer(I32, hir::Qualifier::Const);
                    const auto Owner = declare(Struct, "Mark");
                    Mark = Types.internNominal(Owner, hir::TypeFlags::None);
                    const auto MutSelf = Types.internReference(Mark, hir::Qualifier::Mut);
                    const auto ConstSelf = Types.internReference(Mark, hir::Qualifier::Const);
                    if (!Session.findComputedLayout(I32))
                    {
                        Session.storeComputedLayout({.Type = I32, .ByteSize = 4U, .ByteAlign = 4U, .RequiredAlign = 4U});
                    }
                    const auto Word = Session.target().pointerByteWidth();
                    for (const auto Type : {MutPtr, ConstPtr, MutSelf, ConstSelf})
                    {
                        if (!Session.findComputedLayout(Type))
                        {
                            Session.storeComputedLayout({.Type = Type, .ByteSize = Word, .ByteAlign = Word, .RequiredAlign = Word});
                        }
                    }
                    const auto Id = declare(Field, "id", Owner);
                    const auto Name = Session.findLoadedDeclHeader(Id)->Name;
                    const std::array Fields = {hir::FieldMeta{Id, Mark, Name, I32}};
                    const std::array Layout = {hir::FieldLayout{Id, Mark, Name, I32, 0U, 4U, 4U}};
                    Ctor = declare(Constructor, "__construct__", Owner);
                    const auto Copy = declare(Method, "__copy__", Owner);
                    const auto Drop = declare(DeinitMethod, "__deinit__", Owner);
                    Session.storeNominalInfo(Mark, {.Type = Mark, .Fields = Fields, .CopyCtor = {Copy}, .LayerDeinit = {Drop}, .HasUserConstructor = true, .HasUserCopyCtor = true, .HasUserDeinit = true});
                    Session.storeComputedLayout({.Type = Mark, .ByteSize = 4U, .ByteAlign = 4U, .RequiredAlign = 4U, .Fields = Layout});
                    const auto Void = Types.builtinVoid();
                    const auto Acquire = observer("mark_acquire", Void, MutPtr);
                    const auto OnCopy = observer("mark_copy", I32, ConstPtr);
                    const auto OnDrop = observer("mark_drop", Void, ConstPtr);
                    Checkpoint = observer("mark_checkpoint", Void);
                    View = observer("mark_view", Void, ConstPtr);
                    method(Ctor, MutSelf, Acquire, false);
                    method(Copy, ConstSelf, OnCopy, true);
                    method(Drop, MutSelf, OnDrop, false);
                    const auto Accept = push(declare(Method, "accept", Owner), Mark, observer("mark_accept", Void, ConstPtr));
                    const auto Borrow = push(declare(Method, "borrow", Owner), ConstSelf, observer("mark_borrow", Void, ConstPtr));
                    sequence("ink_repeat_empty", 0U, false, true);
                    for (std::uint32_t Count = 0; Count <= 2U; ++Count)
                    {
                        sequence("ink_repeat_l" + std::to_string(Count), Count, true);
                        sequence("ink_repeat_r" + std::to_string(Count), Count, false);
                        for (const bool Lvalue : {true, false})
                        {
                            const auto Suffix = (Lvalue ? "l" : "r") + std::to_string(Count);
                            pushes("ink_push_" + Suffix, Accept, Count, Lvalue);
                            pushes("ink_borrow_" + Suffix, Borrow, Count, Lvalue);
                        }
                    }
                }

                bool emit(FunctionEmitter& Emitter)
                {
                    for (const auto Def : Imports)
                    {
                        const auto& Sig = Session.findFunctionDetail(Def)->Signature.CanonicalSig;
                        INK_RETURN_IF(!Emitter.getOrDeclareFunction(Def, nullptr, Sig, sema::MachineLinkageKind::ExternalDecl), false);
                    }
                    for (const auto* Body : Bodies)
                    {
                        const auto Linkage = Body->Signature.Abi == hir::AbiKind::C ? sema::MachineLinkageKind::ExternalStrong : sema::MachineLinkageKind::LocalInternal;
                        INK_RETURN_IF(!Emitter.emitFunctionBody(*Body, Linkage), false);
                    }
                    return true;
                }

            private:
                hir::DefId declare(sema::SemDeclKind Kind, std::string_view Name, hir::DefId Owner = {}, bool Import = false)
                {
                    sema::SemDeclHeader Header;
                    Header.Kind = Kind;
                    Header.OwnerDef = Owner;
                    Header.Name = core::NamePool::instance().intern(Name);
                    Header.Origin.Source = Source;
                    Header.Origin.Span = Span;
                    Header.Origin.KeywordOriginModule = Module;
                    Header.Origin.KeywordTokenOrdinal = NextOrdinal;
                    Header.ExpandedOrder = NextOrdinal++;
                    if (Kind == sema::SemDeclKind::Function)
                    {
                        sema::DeclAttrSummary Attrs;
                        Attrs.HasExplicitAbi = true;
                        Attrs.ExplicitAbi = hir::AbiKind::C;
                        Attrs.IsLinkExport = !Import;
                        Attrs.IsLinkImport = Import;
                        Attrs.ExplicitLinkSymbol = core::NamePool::instance().text(Header.Name);
                        Header.Visibility = frontend::ast::VisibilityKind::Public;
                        Header.DecodedAttrs = Session.storeDeclAttrSummary(Attrs);
                    }
                    return Session.allocateDefId(Module, std::move(Header));
                }

                hir::DefId observer(std::string_view Name, hir::TypeId Result, hir::TypeId Pointer = {})
                {
                    const auto Def = declare(sema::SemDeclKind::Function, Name, {}, true);
                    const hir::SemFuncParam Param{Pointer};
                    sema::SemFunctionDetail Detail;
                    Detail.Signature.CanonicalSig = {.Abi = hir::AbiKind::C, .Params = {&Param, Pointer.valid() ? 1U : 0U}, .ReturnType = Result};
                    Session.storeFunctionDetail(Def, std::move(Detail));
                    Imports.push_back(Def);
                    return Def;
                }

                const hir::HirExpr* observe(hir::DefId Def, const hir::HirExpr* Object = nullptr)
                {
                    const auto& Sig = Session.findFunctionDetail(Def)->Signature.CanonicalSig;
                    hir::HirCallDesc Call;
                    Call.Target = hir::HirDirectCallTarget{Def};
                    Call.ResultType = Sig.ReturnType;
                    Call.Span = Span;
                    const hir::HirExpr* Address = nullptr;
                    const std::uint32_t Index = 0U;
                    if (Object)
                    {
                        const auto* Id = Builder.buildFieldAccess(Object, 0U, I32, Object->category(), hir::PackedAccess::Aligned, Span);
                        Address = Builder.buildAddressOf(Id, Sig.Params[0].Type, Span);
                        Call.OrderedEvalArgs = {&Address, 1U};
                        Call.ParamToEvalOrderMap = {&Index, 1U};
                    }
                    return Builder.buildCall(Call);
                }

                hir::CleanupScopeId begin(hir::DefId Def, const hir::SemFuncSig& Sig)
                {
                    sema::SemFunctionDetail Detail;
                    Detail.HasBody = true;
                    Detail.Signature.CanonicalSig = Sig;
                    Detail.Signature.HasReceiver = Sig.ReceiverType.valid();
                    Detail.Signature.ReceiverIsMutRef = Sig.ReceiverType.valid() && Sig.ReturnType == Types.builtinVoid();
                    Session.storeFunctionDetail(Def, std::move(Detail));
                    ParamScope = Builder.beginFunction({.OwnerDef = Def, .Signature = Sig, .Source = Source, .Span = Span});
                    return Builder.pushCleanupScope(ParamScope);
                }

                void finish(hir::CleanupScopeId Scope, std::span<const hir::HirStmt* const> Statements)
                {
                    const auto* Root = Builder.buildBlock(Scope, Statements, Span);
                    Bodies.push_back(Builder.finalizeAfterFlow(Builder.sealBeforeFlow(Root)));
                }

                void method(hir::DefId Def, hir::TypeId Self, hir::DefId Observer, bool Copy)
                {
                    const auto Scope = begin(Def, {.ReceiverType = Self, .ReturnType = Copy ? Mark : Types.builtinVoid()});
                    const auto Receiver = Builder.allocateSlot({.Kind = hir::LocalSlotKind::ReceiverSelf, .Type = Self, .BindingKind = hir::SlotBindingKind::Reference, .Span = Span});
                    const auto* Ref = Builder.buildSlotRef(Receiver, Self, hir::PlaceCategory::ConstPlace, Span);
                    const auto* Object = Builder.buildDeref(Ref, Mark, Copy ? hir::PlaceCategory::ConstPlace : hir::PlaceCategory::MutablePlace, Span);
                    const auto* Call = observe(Observer, Object);
                    if (Copy)
                    {
                        const std::array Args = {Call};
                        const auto* Result = Builder.buildConstruct({.InitKind = hir::ConstructInitKind::AggregateFieldList, .ConstructedType = Mark}, {}, Args, {}, Span);
                        const std::array Body = {Builder.buildReturn(Scope, Result, {}, Span)};
                        finish(Scope, Body);
                        return;
                    }
                    const std::array Body = {Builder.buildExprStmt(Call, {}, Span), Builder.buildReturn(Scope, nullptr, {}, Span)};
                    finish(Scope, Body);
                }

                hir::LocalSlotId local(hir::TypeId Type, hir::CleanupScopeId Scope, hir::LocalSlotKind Kind = hir::LocalSlotKind::LocalVar)
                {
                    const auto Slot = Builder.allocateSlot({.Kind = Kind, .Type = Type, .Span = Span, .DeclarationScope = Scope});
                    const auto Flag = Builder.allocateDropFlagForSlot(Slot);
                    Builder.registerCleanupAction(Scope, {.Kind = hir::CleanupActionKind::DropSlotIfFlagged, .TargetSlot = Slot, .ConditionFlag = Flag, .Source = Source, .Span = Span});
                    return Slot;
                }

                // These two direct Ink consumers isolate the parameter transfer
                // in a lowered list push from the collection's own storage.
                hir::DefId push(hir::DefId Def, hir::TypeId Type, hir::DefId Observer)
                {
                    const std::array Params = {hir::SemFuncParam{Type}};
                    const auto Scope = begin(Def, {.Params = Params, .ReturnType = Types.builtinVoid()});
                    const auto Slot = Type == Mark ? local(Type, ParamScope, hir::LocalSlotKind::Param) : Builder.allocateSlot({.Kind = hir::LocalSlotKind::Param, .Type = Type, .BindingKind = hir::SlotBindingKind::Reference, .Span = Span});
                    const auto* Input = Builder.buildSlotRef(Slot, Type, hir::PlaceCategory::ConstPlace, Span);
                    const auto* Object = Type == Mark ? Input : Builder.buildDeref(Input, Mark, hir::PlaceCategory::ConstPlace, Span);
                    const std::array Body = {Builder.buildExprStmt(observe(Observer, Object), {}, Span), Builder.buildReturn(Scope, nullptr, {}, Span)};
                    finish(Scope, Body);
                    return Def;
                }

                const hir::HirExpr* original()
                {
                    return Builder.buildConstruct({.InitKind = hir::ConstructInitKind::UserConstructorCall, .ConstructedType = Mark, .SelectedCtorOrCopy = {Ctor}}, {}, {}, {}, Span);
                }

                void pushes(std::string_view Name, hir::DefId Consumer, std::uint32_t Count, bool Lvalue)
                {
                    const auto Scope = begin(declare(sema::SemDeclKind::Function, Name), {.Abi = hir::AbiKind::C, .ReturnType = Types.builtinVoid()});
                    const auto Inner = Builder.pushCleanupScope(Scope);
                    const auto Param = Session.findFunctionDetail(Consumer)->Signature.CanonicalSig.Params[0].Type;
                    const bool Borrow = Param != Mark;
                    const bool InPlace = !Lvalue && !Borrow && Count == 1U;
                    std::vector<const hir::HirStmt*> Body;
                    std::vector<const hir::HirStmt*> Items;
                    const auto* Operand = original();
                    if (!InPlace)
                    {
                        const auto Slot = local(Mark, Lvalue ? Scope : Inner);
                        (Lvalue ? Body : Items).push_back(Builder.buildSlotInit(Slot, Operand, {}, Span));
                        Operand = Builder.buildSlotRef(Slot, Mark, hir::PlaceCategory::ConstPlace, Span);
                    }
                    for (std::uint32_t I = 0; I < Count; ++I)
                    {
                        const auto* Value = Operand;
                        if (Borrow)
                        {
                            Value = Builder.buildBindRef(Operand, hir::Qualifier::Const, Param, Span);
                        }
                        else if (!InPlace)
                        {
                            const auto Copy = Session.layoutTable().findNominalInfo(Mark)->CopyCtor;
                            Value = Builder.buildConstruct({.InitKind = hir::ConstructInitKind::UserCopyCtorCall, .ConstructedType = Mark, .SelectedCtorOrCopy = Copy}, {}, {&Operand, 1U}, {}, Span);
                        }
                        const std::uint32_t Index = 0U;
                        hir::HirCallDesc Call;
                        Call.Target = hir::HirDirectCallTarget{Consumer};
                        Call.ResultType = Types.builtinVoid();
                        Call.OrderedEvalArgs = {&Value, 1U};
                        Call.ParamToEvalOrderMap = {&Index, 1U};
                        Call.Span = Span;
                        Items.push_back(Builder.buildExprStmt(Builder.buildCall(Call), {}, Span));
                    }
                    Body.push_back(Builder.buildBlock(Inner, Items, Span));
                    Body.push_back(Builder.buildExprStmt(observe(Checkpoint), {}, Span));
                    Body.push_back(Builder.buildReturn(Scope, nullptr, {}, Span));
                    finish(Scope, Body);
                }

                void sequence(std::string_view Name, std::uint32_t Count, bool Lvalue, bool Empty = false)
                {
                    const auto Def = declare(sema::SemDeclKind::Function, Name);
                    const auto Scope = begin(Def, {.Abi = hir::AbiKind::C, .ReturnType = Types.builtinVoid()});
                    const auto Array = Types.internArray(Mark, Count);
                    if (!Session.findComputedLayout(Array))
                    {
                        Session.storeComputedLayout({.Type = Array, .ByteSize = std::max(1U, Count) * 4U, .ByteAlign = 4U, .RequiredAlign = 4U});
                    }
                    std::vector<const hir::HirStmt*> Body;
                    std::vector<const hir::HirExpr*> Args;
                    if (!Empty)
                    {
                        const auto* Original = original();
                        if (Lvalue)
                        {
                            const auto SourceSlot = local(Mark, Scope);
                            Body.push_back(Builder.buildSlotInit(SourceSlot, Original, {}, Span));
                            Args.push_back(Builder.buildSlotRef(SourceSlot, Mark, hir::PlaceCategory::ConstPlace, Span));
                        }
                        else
                        {
                            Args.push_back(Original);
                        }
                    }
                    const auto Target = local(Array, Scope);
                    const auto Mode = Empty ? hir::ConstructArrayMode::Elements : hir::ConstructArrayMode::Repeat;
                    const auto* Values = Builder.buildConstruct({.InitKind = hir::ConstructInitKind::ArrayElementsOrRepeat, .ConstructedType = Array}, hir::HirDestination::slot(Target), Args, {}, Span, Mode);
                    Body.push_back(Builder.buildSlotInit(Target, Values, {}, Span));
                    const auto USize = Types.builtinSizeInt(hir::Signedness::Unsigned);
                    for (std::uint32_t I = 0; I < Count; ++I)
                    {
                        const auto Value = sema::ComptimeValue::makeUnsignedInt(USize, *core::IntegerBits::fromUnsigned(static_cast<std::uint32_t>(Session.target().pointerWidth()), I));
                        const auto* Index = Builder.buildConstVal(Session.constValPool().intern(Value), USize, hir::PlaceCategory::Rvalue, Span);
                        const auto* Ref = Builder.buildSlotRef(Target, Array, hir::PlaceCategory::ConstPlace, Span);
                        const auto* Item = Builder.buildArrayOrSliceIndex(Ref, Index, Mark, hir::PlaceCategory::ConstPlace, hir::BoundsCheckMode::Checked, hir::PackedAccess::Aligned, Span);
                        Body.push_back(Builder.buildExprStmt(observe(View, Item), {}, Span));
                    }
                    Body.push_back(Builder.buildExprStmt(observe(Checkpoint), {}, Span));
                    Body.push_back(Builder.buildReturn(Scope, nullptr, {}, Span));
                    finish(Scope, Body);
                }

                sema::SemaSession& Session;
                sema::ModuleId Module;
                core::SourceId Source;
                hir::TypeTable& Types;
                hir::HirBuilder Builder;
                const core::SourceRange Span{core::SourceLocation::fromByteOffset(0U), core::SourceLocation::fromByteOffset(1U)};
                std::uint32_t NextOrdinal = 0U;
                hir::TypeId I32;
                hir::TypeId MutPtr;
                hir::TypeId ConstPtr;
                hir::TypeId Mark;
                hir::CleanupScopeId ParamScope;
                hir::DefId Ctor;
                hir::DefId View;
                hir::DefId Checkpoint;
                std::vector<hir::DefId> Imports;
                std::vector<const hir::HirFuncBody*> Bodies;
        };
    } // namespace

    // op-collection-literal. Independently emitted HIR covers [] and both source
    // categories at N = 0, 1 and 2, including address identity and reverse drops.
    TEST(RepeatExecutionTest, CopiesFromOneOriginalAndDestroysInLifetimeOrder)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({}));
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        for (const auto Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            const std::string Stem(codeGenOptLevelName(Level));
            SCOPED_TRACE(Stem);
            SourceCodegenFixture Fix(Spec);
            auto& Session = *Fix.Session;
            INK_ASSERT_OK_AND_ASSIGN(const auto Source, Fix.Sources.tryAddSource("repeat.ink", " "));
            INK_ASSERT_OK_AND_ASSIGN(const auto Module, Session.registerSourceModule("app", "app", "repeat.ink", false, Source, nullptr));
            ManualRepeats Sample(Session, Module, Source);
            Sample.build();
            sema::TypeKeyEncoder Keys(Session);
            ASSERT_TRUE(Keys.prepareStableDeclKeys(std::array{Module}));
            sema::SymbolMangler Mangler(Session, Keys);
            INK_ASSERT_OK_AND_ASSIGN(const auto Backend, BackendEmitter::create(Fix.backendOptions(Level)));
            llvm::LLVMContext Context;
            llvm::Module Llvm("app", Context);
            Backend->configureModule(Llvm);
            AbiLowering Abi(Context, Session.typeTable(), Session.layoutTable());
            sema::RuntimeReflectPlan Reflect;
            GlobalDataEmitter Globals(Llvm, Session, Mangler, Abi, Reflect);
            FunctionEmitter Emitter(Llvm, Session, Mangler, Abi, Globals);
            ASSERT_TRUE(Sample.emit(Emitter)) << (Emitter.error() ? ink::test::detail::describeError(*Emitter.error()) : "missing emission diagnostic");
            const auto Initial = BackendEmitter::printModuleIr(Llvm);
            EXPECT_THAT(Initial, ::testing::HasSubstr("mark_copy"));
            EXPECT_THAT(Initial, ::testing::HasSubstr("mark_drop"));
            const auto Obj = Temp.path() / (Stem + Spec.ObjectFileExtension);
            const BackendOutputPaths Paths{.ObjectFilePath = Obj, .CaptureLlvmIr = true};
            INK_ASSERT_OK_AND_ASSIGN(const auto Result, Backend->emitAotObjectFile(Llvm, Paths, &Fix.Diagnostics));
            ASSERT_TRUE(Result.Succeeded);
            EXPECT_THAT(Result.EmittedLlvmIr, ::testing::HasSubstr("mark_checkpoint"));
#if INK_TEST_CAN_RUN_HOST
            const auto Exe = Temp.path() / (Stem + Spec.ExecutableExtension);
            ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_REPEAT_DRIVER_OBJ, Exe));
            expectHostStatus(Exe, {}, 0);
#endif
        }
    }
} // namespace ink::codegen::test
