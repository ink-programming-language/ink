#include "codegen_test_helpers.h"
#include "../sema/coroutine_iteration_helpers.h"
#include "../sema/coroutine_test_helpers.h"
#include "../sema/sema_test_helpers.h"

#include <array>

namespace ink::codegen::test
{
    namespace
    {
        // Backend-only fixture. The two physical handle fields, receiver and
        // caller-provided output slot all have ordinary frozen Ink HIR.
        class ManualTask
        {
            public:
                ManualTask(sema::SemaSession& Session, sema::ModuleId Module, core::SourceId Source)
                    : Session(Session),
                      Module(Module),
                      Source(Source),
                      Types(Session.typeTable()),
                      Builder(Session.hirArena(), Types)
                {
                }

                void build(bool Generator)
                {
                    using enum sema::SemDeclKind;
                    I32 = Types.builtinInt(32U, hir::Signedness::Signed);
                    BytePtr = Types.internPointer(Types.builtinInt(8U, hir::Signedness::Unsigned), hir::Qualifier::Mut);
                    const auto Template = declare(Struct, Generator ? "Generator" : "Task");
                    if (Generator)
                    {
                        Types.bindGeneratorTemplate(Template, hir::GeneratorKind::Sync);
                    }
                    else
                    {
                        Types.bindTaskTemplate(Template);
                    }
                    const std::array Args = {hir::GenericArg::makeType(I32)};
                    Task = Types.internNominalInstance(Template, {.TemplateDef = Template, .CanonicalArgs = Args}, hir::TypeFlags::None);
                    Self = Types.internReference(Task, hir::Qualifier::Mut);
                    TaskPtr = Types.internPointer(Task, hir::Qualifier::Mut);
                    const std::uint64_t Width = Session.target().pointerByteWidth();
                    if (!Session.findComputedLayout(I32))
                    {
                        Session.storeComputedLayout({.Type = I32, .ByteSize = 4U, .ByteAlign = 4U, .RequiredAlign = 4U});
                    }
                    for (auto Ptr : {Self, BytePtr, TaskPtr})
                    {
                        if (!Session.findComputedLayout(Ptr))
                        {
                            Session.storeComputedLayout({.Type = Ptr, .ByteSize = Width, .ByteAlign = Width, .RequiredAlign = Width});
                        }
                    }
                    const auto Frame = declare(Field, "frame", Template);
                    const auto Table = declare(Field, "dispatch", Template);
                    const auto F = core::NamePool::instance().intern("frame");
                    const auto D = core::NamePool::instance().intern("dispatch");
                    const std::array Fields = {hir::FieldMeta{Frame, Task, F, BytePtr}, hir::FieldMeta{Table, Task, D, BytePtr}};
                    const std::array Layout = {hir::FieldLayout{Frame, Task, F, BytePtr, 0U, Width, Width}, hir::FieldLayout{Table, Task, D, BytePtr, Width, Width, Width}};
                    const auto Deinit = Generator ? hir::DefId{} : declare(DeinitMethod, "__deinit__", Template);
                    Session.storeNominalInfo(Task, {.Type = Task, .Fields = Fields, .LayerDeinit = {Deinit}, .HasUserConstructor = true, .HasUserDeinit = !Generator});
                    Session.storeComputedLayout({.Type = Task, .ByteSize = 2U * Width, .ByteAlign = Width, .RequiredAlign = Width, .Fields = Layout});
                    const auto Ctor = declare(Constructor, "__construct__", Template);
                    const auto Factory = declare(Function, Generator ? "sequence" : "produce");
                    const auto Create = declare(Function, Generator ? "ink_generator_create" : "ink_task_create", {}, true);
                    buildConstructor(Ctor);
                    if (Generator)
                    {
                        buildSequence(Factory, Ctor);
                        buildWrapper(Create, Factory);
                        return;
                    }
                    buildDeinit(Deinit);
                    buildFactory(Factory, Ctor);
                    buildWrapper(Create, Factory);
                    const auto Await = declare(Function, "waitForTask");
                    buildWaiter(Await, Ctor);
                    buildWrapper(declare(Function, "ink_await_create", {}, true), Await, Ctor);
                    buildWrapper(declare(Function, "ink_indirect_create", {}, true), Await, Ctor, true);
                }

                bool emit(FunctionEmitter& Emitter)
                {
                    const auto& Signature = Session.findFunctionDetail(Dispose)->Signature.CanonicalSig;
                    INK_RETURN_IF(!Emitter.getOrDeclareFunction(Dispose, nullptr, Signature, sema::MachineLinkageKind::ExternalDecl), false);
                    for (const auto* Body : Bodies)
                    {
                        SCOPED_TRACE(core::NamePool::instance().text(Session.findLoadedDeclHeader(Body->OwnerDef)->Name));
                        const auto Linkage = Body->Signature.Abi == hir::AbiKind::C ? sema::MachineLinkageKind::ExternalStrong : sema::MachineLinkageKind::LocalInternal;
                        if (!Emitter.emitFunctionBody(*Body, Linkage))
                        {
                            ADD_FAILURE() << (Emitter.error() ? ink::test::detail::describeError(*Emitter.error()) : "missing emission diagnostic");
                            return false;
                        }
                    }
                    return true;
                }

            private:
                hir::DefId declare(sema::SemDeclKind Kind, std::string_view Name, hir::DefId Owner = {}, bool Export = false, bool Import = false)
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
                    Header.IsTemplate = Kind == sema::SemDeclKind::Struct || Kind == sema::SemDeclKind::Constructor;
                    if (Export || Import)
                    {
                        sema::DeclAttrSummary Attrs;
                        Attrs.HasExplicitAbi = true;
                        Attrs.ExplicitAbi = hir::AbiKind::C;
                        Attrs.IsLinkExport = Export;
                        Attrs.IsLinkImport = Import;
                        Attrs.ExplicitLinkSymbol = Name;
                        Header.Visibility = frontend::ast::VisibilityKind::Public;
                        Header.DecodedAttrs = Session.storeDeclAttrSummary(Attrs);
                    }
                    return Session.allocateDefId(Module, std::move(Header));
                }

                hir::CleanupScopeId begin(hir::DefId Def, hir::SemFuncSig Signature, std::optional<hir::HirCoroutineInfo> Coroutine = std::nullopt)
                {
                    sema::SemFunctionDetail Detail;
                    Detail.HasBody = true;
                    Detail.Signature.CanonicalSig = Signature;
                    Detail.Signature.HasReceiver = Signature.ReceiverType.valid();
                    Detail.Signature.ReceiverIsMutRef = Signature.ReceiverType.valid();
                    const auto* Instance = Session.findLoadedDeclHeader(Def)->Kind == sema::SemDeclKind::Constructor ? Types.get(Task).InstanceKey : nullptr;
                    Session.storeFunctionDetail(Def, std::move(Detail), Instance);
                    ParamScope = Builder.beginFunction({.OwnerDef = Def, .InstanceKey = Instance, .Signature = Session.findFunctionDetail(Def, Instance)->Signature.CanonicalSig, .Source = Source, .Span = Span}, Coroutine);
                    return Builder.pushCleanupScope(ParamScope);
                }

                const hir::HirExpr* parameter(hir::TypeId Type, bool Receiver = false)
                {
                    const auto Slot = Builder.allocateSlot({.Kind = Receiver ? hir::LocalSlotKind::ReceiverSelf : hir::LocalSlotKind::Param, .Type = Type, .BindingKind = Receiver ? hir::SlotBindingKind::Reference : hir::SlotBindingKind::Value, .Span = Span});
                    return Builder.buildSlotRef(Slot, Type, hir::PlaceCategory::ConstPlace, Span);
                }

                void finish(hir::CleanupScopeId Scope, std::span<const hir::HirStmt* const> Statements)
                {
                    const auto* Root = Builder.buildBlock(Scope, Statements, Span);
                    Bodies.push_back(Builder.finalizeAfterFlow(Builder.sealBeforeFlow(Root)));
                }

                void buildConstructor(hir::DefId Ctor)
                {
                    const std::array Params = {hir::SemFuncParam{BytePtr}, hir::SemFuncParam{BytePtr}};
                    const auto Scope = begin(Ctor, {.ReceiverType = Self, .Params = Params, .ReturnType = Types.builtinVoid()});
                    const auto* Receiver = Builder.buildDeref(parameter(Self, true), Task, hir::PlaceCategory::MutablePlace, Span);
                    std::vector<const hir::HirStmt*> Statements;
                    for (unsigned I = 0U; I < 2U; ++I)
                    {
                        const auto* Field = Builder.buildFieldAccess(Receiver, I, BytePtr, hir::PlaceCategory::MutablePlace, hir::PackedAccess::Aligned, Span);
                        Statements.push_back(Builder.buildAssign(hir::AssignmentMode::FirstOrRebuildInit, Field, parameter(BytePtr), BytePtr, {.Init = hir::AssignmentInitKind::Direct}, {}, Span));
                    }
                    Statements.push_back(Builder.buildReturn(Scope, nullptr, {}, Span));
                    finish(Scope, Statements);
                }

                void buildDeinit(hir::DefId Def)
                {
                    Dispose = declare(sema::SemDeclKind::Function, "ink_task_dispose", {}, false, true);
                    const std::array Params = {hir::SemFuncParam{BytePtr}, hir::SemFuncParam{BytePtr}};
                    sema::SemFunctionDetail Detail;
                    Detail.Signature.CanonicalSig = {.Abi = hir::AbiKind::C, .Params = Params, .ReturnType = Types.builtinVoid()};
                    Session.storeFunctionDetail(Dispose, std::move(Detail));
                    const auto Scope = begin(Def, {.ReceiverType = Self, .ReturnType = Types.builtinVoid()});
                    const auto* Receiver = Builder.buildDeref(parameter(Self, true), Task, hir::PlaceCategory::MutablePlace, Span);
                    const std::array Args = {Builder.buildFieldAccess(Receiver, 0U, BytePtr, hir::PlaceCategory::MutablePlace, hir::PackedAccess::Aligned, Span), Builder.buildFieldAccess(Receiver, 1U, BytePtr, hir::PlaceCategory::MutablePlace, hir::PackedAccess::Aligned, Span)};
                    const std::array Map = {0U, 1U};
                    hir::HirCallDesc Call;
                    Call.Target = hir::HirDirectCallTarget{Dispose};
                    Call.ResultType = Types.builtinVoid();
                    Call.OrderedEvalArgs = Args;
                    Call.ParamToEvalOrderMap = Map;
                    Call.Span = Span;
                    const std::array Statements = {Builder.buildExprStmt(Builder.buildCall(Call), {}, Span), Builder.buildReturn(Scope, nullptr, {}, Span)};
                    finish(Scope, Statements);
                }

                const hir::HirExpr* number(std::int32_t Value)
                {
                    const auto Id = Session.constValPool().intern(sema::ComptimeValue::makeSignedInt(I32, *core::IntegerBits::fromSigned(32U, Value)));
                    return Builder.buildConstVal(Id, I32, hir::PlaceCategory::Rvalue, Span);
                }

                void buildFactory(hir::DefId Factory, hir::DefId Ctor)
                {
                    const auto Scope = begin(Factory, {.ReturnType = Task}, hir::HirCoroutineInfo{.Kind = hir::CoroutineKind::Async, .BodyResultType = I32});
                    Builder.setHandleCtor({Ctor, Types.get(Task).InstanceKey});
                    const std::array Statements = {Builder.buildReturn(Scope, number(41), {}, Span)};
                    finish(Scope, Statements);
                }

                void buildSequence(hir::DefId Factory, hir::DefId Ctor)
                {
                    const auto Scope = begin(Factory, {.ReturnType = Task}, hir::HirCoroutineInfo{.Kind = hir::CoroutineKind::Generator, .BodyResultType = Types.builtinVoid(), .ElementType = I32});
                    Builder.setHandleCtor({Ctor, Types.get(Task).InstanceKey});
                    const auto* First = Builder.buildYield(number(13), {}, Span);
                    const auto* Second = Builder.buildYield(number(19), {}, Span);
                    const std::array<const hir::HirStmt*, 3> Statements = {First, Second, Builder.buildReturn(Scope, nullptr, {}, Span)};
                    auto Draft = Builder.sealBeforeFlow(Builder.buildBlock(Scope, Statements, Span));
                    const std::array Cleanup = {hir::HirSuspendCleanup{.Scope = Scope}, hir::HirSuspendCleanup{.Scope = ParamScope}};
                    Draft.setSuspendPoint(First->SuspendId, {.IsReachable = true, .Cleanup = Cleanup});
                    Draft.setSuspendPoint(Second->SuspendId, {.IsReachable = true, .Cleanup = Cleanup});
                    Bodies.push_back(Builder.finalizeAfterFlow(std::move(Draft)));
                }

                void buildWaiter(hir::DefId Factory, hir::DefId Ctor)
                {
                    const std::array Params = {hir::SemFuncParam{Task}};
                    const auto Scope = begin(Factory, {.Params = Params, .ReturnType = Task}, hir::HirCoroutineInfo{.Kind = hir::CoroutineKind::Async, .BodyResultType = I32});
                    Builder.setHandleCtor({Ctor, Types.get(Task).InstanceKey});
                    const auto Input = Builder.allocateSlot({.Kind = hir::LocalSlotKind::Param, .Type = Task, .Span = Span, .DeclarationScope = ParamScope});
                    const auto OwnsInput = Builder.allocateDropFlagForSlot(Input);
                    Builder.registerCleanupAction(ParamScope, {.Kind = hir::CleanupActionKind::DropSlotIfFlagged, .TargetSlot = Input, .ConditionFlag = OwnsInput, .Source = Source, .Span = Span});
                    const auto Child = Builder.allocateSlot({.Kind = hir::LocalSlotKind::AwaitTask, .Type = Task, .Span = Span, .DeclarationScope = Scope});
                    const auto OwnsChild = Builder.allocateDropFlagForSlot(Child);
                    const auto* Await = Builder.buildAwait(Builder.buildMoveSlot(Input, Task, Span), Child, I32, hir::PlaceCategory::Rvalue, Span);
                    const std::array Statements = {Builder.buildReturn(Scope, Await, {}, Span)};
                    auto Draft = Builder.sealBeforeFlow(Builder.buildBlock(Scope, Statements, Span));
                    const std::array Live = {Child};
                    const std::array Flags = {OwnsInput, OwnsChild};
                    const std::array Cleanup = {hir::HirSuspendCleanup{.Scope = Scope}, hir::HirSuspendCleanup{.Scope = ParamScope}};
                    Draft.setSuspendPoint(Await->SuspendId, {.IsReachable = true, .LiveSlots = Live, .LiveFlags = Flags, .Cleanup = Cleanup});
                    Bodies.push_back(Builder.finalizeAfterFlow(std::move(Draft)));
                }

                void buildWrapper(hir::DefId Create, hir::DefId Factory, hir::DefId ChildCtor = {}, bool Indirect = false)
                {
                    std::vector<hir::SemFuncParam> Params{{TaskPtr}};
                    if (ChildCtor.valid())
                    {
                        Params.push_back({BytePtr});
                        Params.push_back({BytePtr});
                    }
                    const auto Scope = begin(Create, {.Abi = hir::AbiKind::C, .Params = Params, .ReturnType = Types.builtinVoid()});
                    const auto* Out = Builder.buildDeref(parameter(TaskPtr), Task, hir::PlaceCategory::MutablePlace, Span);
                    hir::HirCallDesc Call;
                    Call.Target = hir::HirDirectCallTarget{Factory};
                    if (Indirect)
                    {
                        auto Sig = Session.findFunctionDetail(Factory)->Signature.CanonicalSig;
                        Sig.Spelling = frontend::ast::FuncTypeSpelling::FuncPtr;
                        const auto Type = Types.internFunc(Sig);
                        Call.Target = hir::HirIndirectCallTarget{Builder.buildFuncRef(Factory, nullptr, Type, Span), hir::IndirectCallKind::SingleSlotFuncPtr};
                    }
                    const hir::HirExpr* Child = nullptr;
                    constexpr std::uint32_t First = 0U;
                    if (ChildCtor.valid())
                    {
                        const std::array Args = {parameter(BytePtr), parameter(BytePtr)};
                        const std::array Map = {0U, 1U};
                        const hir::ConstructPlan Plan{.InitKind = hir::ConstructInitKind::UserConstructorCall, .ConstructedType = Task, .SelectedCtorOrCopy = {ChildCtor, Types.get(Task).InstanceKey}};
                        Child = Builder.buildConstruct(Plan, {}, Args, Map, Span);
                        Call.OrderedEvalArgs = {&Child, 1U};
                        Call.ParamToEvalOrderMap = {&First, 1U};
                    }
                    Call.ResultType = Task;
                    Call.Span = Span;
                    const auto* Write = Builder.buildAssign(hir::AssignmentMode::FirstOrRebuildInit, Out, Builder.buildCall(Call), Task, {.Init = hir::AssignmentInitKind::Direct}, {}, Span);
                    const std::array Statements = {Write, Builder.buildReturn(Scope, nullptr, {}, Span)};
                    finish(Scope, Statements);
                }

                sema::SemaSession& Session;
                sema::ModuleId Module;
                core::SourceId Source;
                hir::TypeTable& Types;
                hir::HirBuilder Builder;
                const core::SourceRange Span{core::SourceLocation::fromByteOffset(0U), core::SourceLocation::fromByteOffset(1U)};
                std::uint32_t NextOrdinal = 0U;
                hir::DefId Dispose;
                hir::CleanupScopeId ParamScope;
                hir::TypeId Task;
                hir::TypeId Self;
                hir::TypeId I32;
                hir::TypeId BytePtr;
                hir::TypeId TaskPtr;
                std::vector<const hir::HirFuncBody*> Bodies;
        };

        bool bindIntegerIteration(sema::SemaSession& Session, sema::SemaDriver&, sema::ModuleId Module)
        {
            return sema::test::bindCoroutineIteration(Session, Module, Session.typeTable().builtinInt(32U, hir::Signedness::Signed));
        }

        bool bindPayloadIteration(sema::SemaSession& Session, sema::SemaDriver& Driver, sema::ModuleId Module)
        {
            // Resolve the payload's real declaration identity before providing
            // its imported optional specialization. The driver reuses the
            // expansion query and checks the layout, deinitializer and bodies.
            INK_RETURN_IF(!sema::test::bindCoroutineTemplates(Session, Module), false);
            auto Services = Driver.passes();
            INK_RETURN_IF(!Services.Expander.expandModuleScc(std::array{Module}), false);
            const auto Payload = core::NamePool::instance().intern("Payload");
            for (const auto& Decl : Session.declHeadersInModule(Module))
            {
                if (Decl.Kind == sema::SemDeclKind::Struct && Decl.Name == Payload)
                {
                    const auto Type = Session.typeTable().findNominal(Decl.Def);
                    return Type && sema::test::bindCoroutineIteration(Session, Module, *Type);
                }
            }
            return false;
        }

        void checkSourceCoroutine(const char* Source, std::int32_t Expected, std::initializer_list<const char*> Markers, decltype(SourceCodegenFixture::BindSourceModule) Bind = nullptr)
        {
            INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({}));
            ink::test::TemporaryDirectory Temp;
            ASSERT_FALSE(Temp.path().empty());
            for (const auto Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
            {
                const std::string Stem(codeGenOptLevelName(Level));
                SCOPED_TRACE(Stem);
                SourceCodegenFixture Fix(Spec);
                Fix.BindSourceModule = [](sema::SemaSession& Session, sema::SemaDriver&, sema::ModuleId Module)
                {
                    return sema::test::bindCoroutineTemplates(Session, Module);
                };
                if (Bind)
                {
                    Fix.BindSourceModule = Bind;
                }
                const auto Obj = Temp.path() / (Stem + Spec.ObjectFileExtension);
                const auto Result = Fix.compileSourceAndEmitObj(Source, Level, Obj);
                if (!Result)
                {
                    for (const auto& Diagnostic : Fix.Collector.diagnostics())
                    {
                        ADD_FAILURE() << ink::test::detail::describeError(Diagnostic);
                    }
                    FAIL() << ink::test::detail::describeError(Result.error());
                }
                EXPECT_THAT(Result->PreOptIr, ::testing::HasSubstr("__ink_task_poll_child"));
                for (const auto Marker : Markers)
                {
                    EXPECT_THAT(Result->PreOptIr, ::testing::HasSubstr(Marker));
                }
                EXPECT_THAT(Result->PostOptIr, ::testing::HasSubstr("__ink_heap_free"));
#if INK_TEST_CAN_RUN_HOST
                const auto Exe = Temp.path() / (Stem + Spec.ExecutableExtension);
                ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_SUB_DRIVER_OBJ, Exe));
                expectHostStatus(Exe, {"value", std::to_string(Expected)}, InkHostSuccess);
#endif
            }
        }
    } // namespace

    // User coroutine bodies and private handle methods come from Sema. A borrowed C driver polls each output.
    TEST(CoroutineExecutionTest, SourceTaskAndGeneratorUseTheBoundHandleMethods)
    {
        const auto* Source = R"ink(
#[abi("C")] #[linkImport("ink_drive")] func drive(address: usize, mode: i32) -> i32;
struct Guard {
    var counter: *i32;
    func __deinit__(&self) -> void { *self.counter += 1; }
}
async func answer() -> Task[i32] { return 41; }
async func relay() -> Task[i32] {
    const f: func_ptr() -> Task[i32] = answer;
    var t = f();
    const n = await move(t);
    return n + 1;
}
async func unstarted(g: Guard) -> Task[i32] { return 99; }
generator func sequence() -> Generator[i32] { yield 13; yield 19; }
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    var drops: i32 = 0;
    { const unused = unstarted(Guard(&drops)); }
    const t = relay();
    const n = drive(ptrAddr(&t), 0);
    const g = sequence();
    const first = drive(ptrAddr(&g), 1);
    const second = drive(ptrAddr(&g), 1);
    const end = drive(ptrAddr(&g), 1);
    return drops * 1000000 + n * 10000 + first * 100 + second + end;
}
)ink";
        checkSourceCoroutine(Source, 1000000 + 42 * 10000 + 13 * 100 + 19 - 1, {".resume(", ".poll("});
    }

    // The callee receives the file exactly once after readiness. During delayed cancellation the caller retains it instead.
    TEST(CoroutineExecutionTest, SourcePendingArgumentUsesOriginalFrameAndCurrentOutput)
    {
        const auto* Source = R"ink(
#[abi("C")] #[linkImport("ink_test_delay")] func delay(address: usize) -> void;
#[abi("C")] #[linkImport("ink_test_steps")] func steps(address: usize, mode: i32, trace: *const i32) -> i32;
struct File {
    var log: *i32;
    func __deinit__(&self) -> void { *self.log = *self.log * 10 + 1; }
}
func send(file: File, port: i32) -> i32 {
    *file.log = *file.log * 10 + 2;
    return port;
}
async func port() -> Task[i32] { return 7; }
async func run(log: *i32) -> Task[i32] {
    var child = port();
    delay(ptrAddr(&child));
    var file = File(log);
    return send(move(file), await move(child));
}
func once(mode: i32) -> i32 {
    var trace: i32 = 0;
    const task = run(&trace);
    const result = steps(ptrAddr(&task), mode, &trace);
    return result * 100 + trace;
}
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    return once(0) * 1000000 + once(1) * 1000 + once(2);
}
)ink";
        checkSourceCoroutine(Source, 721721001, {".poll(", "cancel.child", "cancel.cleanup"});
    }

    // The constructor records the original transfer address. Both the async callee and the final destructor must see that exact address.
    TEST(CoroutineExecutionTest, SourceNonmovableArgumentHasOneAddressAcrossTransfer)
    {
        checkSourceCoroutine(R"ink(
#[abi("C")] #[linkImport("ink_test_delay")] func delay(address: usize) -> void;
#[abi("C")] #[linkImport("ink_test_steps")] func steps(address: usize, mode: i32, trace: *const i32) -> i32;
#[nonmovable] struct File {
    var log: *i32;
    var saved: *usize;
    func __init__(&self) -> void { *self.saved = ptrAddr(&self); }
    func __deinit__(&self) -> void {
        if (*self.saved != ptrAddr(&self)) { *self.log = 90; }
        *self.log = *self.log * 10 + 1;
    }
}
async func send(file: File, port: i32) -> Task[i32] {
    if (ptrAddr(&file) != *file.saved) { return 9; }
    *file.log = *file.log * 10 + 2;
    return port;
}
async func port() -> Task[i32] { return 7; }
async func run(log: *i32) -> Task[i32] {
    var saved: usize = 0;
    var child = port();
    delay(ptrAddr(&child));
    return await send(File(log, &saved), await move(child));
}
func once(mode: i32) -> i32 {
    var trace: i32 = 0;
    const task = run(&trace);
    const result = steps(ptrAddr(&task), mode, &trace);
    return result * 100 + trace;
}
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    return once(0) * 1000000 + once(1) * 1000 + once(2);
}
)ink",
                             721721001, {"transfer.ready", "cancel.child", "cancel.cleanup"});
    }

    // The destination is located before the await. Repeated polling cannot repeat the selector or write on cancellation.
    TEST(CoroutineExecutionTest, SourceSuspendedWriteKeepsItsOriginalDestination)
    {
        checkSourceCoroutine(R"ink(
#[abi("C")] #[linkImport("ink_test_delay")] func delay(address: usize) -> void;
#[abi("C")] #[linkImport("ink_test_steps")] func steps(address: usize, mode: i32, trace: *const i32) -> i32;
func selectIndex(count: *i32) -> usize { *count += 1; return 1; }
async func next() -> Task[i32] { return 7; }
async func run(log: *i32) -> Task[i32] {
    var child = next();
    delay(ptrAddr(&child));
    var count: i32 = 0;
    var data: array[i32, 2] = [3, 4];
    defer { *log = count * 10 + data[1]; }
    data[selectIndex(&count)] = await move(child);
    return data[0];
}
func once(mode: i32) -> i32 {
    var trace: i32 = 0;
    const task = run(&trace);
    const result = steps(ptrAddr(&task), mode, &trace);
    return result * 100 + trace;
}
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    return once(0) * 1000000 + once(1) * 1000 + once(2);
}
)ink",
                             317317014, {"index.ok", "cancel.child", "cancel.cleanup"});
    }

    // op-builtin-eq-string. A pending right operand keeps the left address, then replaces the string before its first load.
    TEST(CoroutineExecutionTest, SourceStringLeftOperandSurvivesPendingReplacement)
    {
        checkSourceCoroutine(R"ink(
#[abi("C")] #[linkImport("ink_test_delay")] func delay(address: usize) -> void;
#[abi("C")] #[linkImport("ink_test_steps")] func steps(address: usize, mode: i32, trace: *const i32) -> i32;
func change(text: &string, value: i32) -> string {
    if (value == 7) { text = "B"; }
    return "X";
}
async func next() -> Task[i32] { return 7; }
async func run(log: *i32) -> Task[i32] {
    var child = next();
    delay(ptrAddr(&child));
    var text: string = "A";
    defer { if (text == "B") { *log = 2; } else { *log = 1; } }
    const combined = text + change(text, await move(child));
    if (combined == "BX") { return 3; }
    return 4;
}
func once(mode: i32) -> i32 {
    var trace: i32 = 0;
    const task = run(&trace);
    const result = steps(ptrAddr(&task), mode, &trace);
    return result * 10 + trace;
}
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    return once(0) * 10000 + once(1) * 100 + once(2);
}
)ink",
                             323201, {"cancel.child", "cancel.cleanup"});
    }

    // A branch can bypass an await, re-enter it twice, write through a reference result, then yield from an async generator.
    TEST(CoroutineExecutionTest, SourceLoopReentryReferenceAndAsyncYield)
    {
        checkSourceCoroutine(R"ink(
#[abi("C")] #[linkImport("ink_drive")] func drive(address: usize, mode: i32) -> i32;
async func selectRef(x: &i32) -> Task[&i32] { return x; }
async func tick(x: &i32) -> Task[bool] { x += 1; return true; }
async func read(x: &const i32) -> Task[i32] { return x; }
async func loopCount() -> Task[i32] {
    var n: i32 = 0;
    var i: i32 = 0;
    while (i < 3) {
        if (i != 0 && await tick(n)) { (await selectRef(n)) += 10; }
        i += 1;
    }
    return await read(n);
}
async generator func values() -> AsyncGenerator[i32] {
    yield await loopCount();
    yield 5;
    return;
}
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    const g = values();
    const first = drive(ptrAddr(&g), 2);
    const second = drive(ptrAddr(&g), 2);
    const end = drive(ptrAddr(&g), 2);
    return first * 100 + second * 10 + end;
}
)ink",
                             2249, {".poll(", ".resume(", ".set_active", "await.ref"});
    }

    // Abandoning or immediately cancelling a next task must leave the cursor at the first yield.
    TEST(CoroutineExecutionTest, SourceAsyncIterationReleasesEveryNext)
    {
        checkSourceCoroutine(R"ink(
#[abi("C")] #[linkImport("ink_drive")] func drive(address: usize, mode: i32) -> i32;
async generator func paced() -> AsyncGenerator[i32] {
    yield 3;
    yield 7;
    return;
}
async func sum() -> Task[i32] {
    var total: i32 = 0;
    for await (n in paced()) { total = total * 10 + n; }
    return total;
}
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    var g = paced();
    { const _ = g.next(); }
    const request = g.next();
    const cancelled = drive(ptrAddr(&request), 3);
    const first = drive(ptrAddr(&g), 2);
    const result = sum();
    return cancelled * 1000 + first * 100 + drive(ptrAddr(&result), 0);
}
)ink",
                             1337, {".next.poll", ".next.destroy", ".set_active", "unstarted.cancel"}, bindIntegerIteration);
    }

    // An untaken item belongs to the optional. After take only the binding
    // destroys it, and exhausting the generator has no payload to destroy.
    TEST(CoroutineExecutionTest, SourceOptionalTransfersOrDestroysEachPayloadOnce)
    {
        checkSourceCoroutine(R"ink(
#[abi("C")] #[linkImport("ink_drive")] func drive(address: usize, mode: i32) -> i32;
struct Payload {
    var trace: *i32;
    var digit: i32;
    func __deinit__(&self) -> void { *self.trace = *self.trace * 10 + self.digit; }
}
async generator func items(trace: *i32) -> AsyncGenerator[Payload] {
    const _ = Payload(trace, 9);
    yield Payload(trace, 1);
    yield Payload(trace, 2);
}
async func run(trace: *i32) -> Task[i32] {
    var g = items(trace);
    {
        const first = await g.next();
        if (!first.hasValue() || *trace != 0) { return -1; }
    }
    if (*trace != 1) { return -2; }
    {
        var second = await g.next();
        const item = second.take();
        if (second.hasValue() || item.digit != 2 || *trace != 1) { return -3; }
    }
    if (*trace != 12) { return -4; }
    const last = await g.next();
    if (last.hasValue() || *trace != 129) { return -5; }
    for await (item in items(trace)) {
        if (item.digit == 1) {
            if (*trace != 129) { return -6; }
            continue;
        }
        if (*trace != 1291) { return -7; }
    }
    return *trace;
}
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    var trace: i32 = 0;
    const task = run(&trace);
    const result = drive(ptrAddr(&task), 0);
    if (result != trace) { return -8; }
    return result;
}
)ink",
                             129129, {".next.poll", "yielded.value", "exhausted"}, bindPayloadIteration);
    }

    // The item taken from the optional survives Pending. Cancelling the loop
    // drops that binding before the suspended producer's local guard.
    TEST(CoroutineExecutionTest, SourceAwaitInLoopKeepsTakenPayloadUntilExit)
    {
        checkSourceCoroutine(R"ink(
#[abi("C")] #[linkImport("ink_test_delay")] func delay(address: usize) -> void;
#[abi("C")] #[linkImport("ink_test_steps")] func steps(address: usize, mode: i32, trace: *const i32) -> i32;
struct Payload {
    var trace: *i32;
    var digit: i32;
    func __deinit__(&self) -> void { *self.trace = *self.trace * 10 + self.digit; }
}
async generator func items(trace: *i32) -> AsyncGenerator[Payload] {
    const _ = Payload(trace, 2);
    yield Payload(trace, 1);
}
async func pause() -> Task[i32] { return 6; }
async func run(trace: *i32) -> Task[i32] {
    for await (item in items(trace)) {
        var task = pause();
        delay(ptrAddr(&task));
        const value = await move(task);
        return value + item.digit;
    }
    return -1;
}
func once(mode: i32) -> i32 {
    var trace: i32 = 0;
    const task = run(&trace);
    const result = steps(ptrAddr(&task), mode, &trace);
    return result * 100 + trace;
}
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    return once(0) * 1000000 + once(1) * 1000 + once(2);
}
)ink",
                             712712012, {".next.poll", "cancel.child", "cancel.cleanup"}, bindPayloadIteration);
    }

    // Cancellation while computing the second field must not destroy an
    // unconstructed yielded object or publish an engaged optional.
    TEST(CoroutineExecutionTest, SourceCancellationBeforeOptionalPayloadIsReady)
    {
        checkSourceCoroutine(R"ink(
#[abi("C")] #[linkImport("ink_test_delay")] func delay(address: usize) -> void;
#[abi("C")] #[linkImport("ink_test_steps")] func steps(address: usize, mode: i32, trace: *const i32) -> i32;
#[align(32)] struct Payload {
    var trace: *i32;
    var digit: i32;
    func __deinit__(&self) -> void { *self.trace = *self.trace * 10 + self.digit; }
}
async func fetch() -> Task[i32] { return 1; }
async generator func items(trace: *i32) -> AsyncGenerator[Payload] {
    const _ = Payload(trace, 2);
    var child = fetch();
    delay(ptrAddr(&child));
    yield Payload(trace, await move(child));
}
async func run(trace: *i32) -> Task[i32] {
    var source = items(trace);
    const result = await source.next();
    if (result.hasValue()) { return 7; }
    return -1;
}
func once(mode: i32) -> i32 {
    var trace: i32 = 0;
    const task = run(&trace);
    const result = steps(ptrAddr(&task), mode, &trace);
    return result * 100 + trace;
}
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    return once(0) * 1000000 + once(1) * 1000 + once(2);
}
)ink",
                             712712002, {".next.poll", "yielded.value", "cancel.child"}, bindPayloadIteration);
    }

    // Pending inside next() retains both frames. Cancellation waits for the child before dropping the generator guard.
    TEST(CoroutineExecutionTest, SourceAsyncIterationDrainsPendingChildOnCancellation)
    {
        checkSourceCoroutine(R"ink(
#[abi("C")] #[linkImport("ink_test_delay")] func delay(address: usize) -> void;
#[abi("C")] #[linkImport("ink_test_steps")] func steps(address: usize, mode: i32, trace: *const i32) -> i32;
struct Guard {
    var log: *i32;
    var digit: i32;
    func __deinit__(&self) -> void { *self.log = *self.log * 10 + self.digit; }
}
async func fetch() -> Task[i32] { return 7; }
async generator func values(log: *i32) -> AsyncGenerator[i32] {
    const _ = Guard(log, 1);
    var child = fetch();
    delay(ptrAddr(&child));
    yield await move(child);
    yield 8;
}
async func run(log: *i32) -> Task[i32] {
    const _ = Guard(log, 2);
    for await (n in values(log)) { return n; }
    return -1;
}
func once(mode: i32) -> i32 {
    var trace: i32 = 0;
    const task = run(&trace);
    const result = steps(ptrAddr(&task), mode, &trace);
    return result * 100 + trace;
}
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    return once(0) * 1000000 + once(1) * 1000 + once(2);
}
)ink",
                             712712012, {".next.poll", "cancel.child", "cancel.cleanup"}, bindIntegerIteration);
    }

    // A child completes during cancellation. Keep the undelivered payload until the group's later acknowledgement, then destroy it before the parent's defer.
    TEST(CoroutineExecutionTest, DropsRacingResultOnlyAfterGroupDrain)
    {
        checkSourceCoroutine(R"ink(
#[abi("C")] #[linkImport("ink_test_delay")] func delay(address: usize) -> void;
#[abi("C")] #[linkImport("ink_test_steps")] func steps(address: usize, mode: i32, trace: *const i32) -> i32;
struct Payload {
    var trace: *i32;
    func __deinit__(&self) -> void { *self.trace = *self.trace * 10 + 1; }
}
async func produce(trace: *i32) -> Task[Payload] { return Payload(trace); }
async func run(trace: *i32) -> Task[i32] {
    var task = produce(trace);
    delay(ptrAddr(&task));
    defer { *trace = *trace * 10 + 2; }
    var result = await move(task);
    *trace = *trace * 10 + 9;
    return 7;
}
func once(mode: i32) -> i32 {
    var trace: i32 = 0;
    const task = run(&trace);
    const result = steps(ptrAddr(&task), mode, &trace);
    return result * 1000 + trace;
}
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    if (once(0) != 7912 || once(1) != 7912 || once(2) != 2) { return -1; }
    return once(3);
}
)ink",
                             12, {"cancel.result", "cancel.drain", "cancel.cleanup"});
    }

    // Cancellation at each of two distinct awaits observes only the guards already constructed at that site.
    TEST(CoroutineExecutionTest, SourceCancellationUsesTheReachedCleanupPrefix)
    {
        checkSourceCoroutine(R"ink(
#[abi("C")] #[linkImport("ink_test_delay")] func delay(address: usize) -> void;
#[abi("C")] #[linkImport("ink_test_steps")] func steps(address: usize, mode: i32, trace: *const i32) -> i32;
struct Guard {
    var trace: *i32;
    var id: i32;
    func __deinit__(&self) -> void { *self.trace = *self.trace * 10 + self.id; }
}
async func fetch(n: i32) -> Task[i32] { return n; }
async func run(trace: *i32, site: i32) -> Task[i32] {
    const _ = Guard(trace, 1);
    var beginTask = fetch(5);
    if (site == 1) { delay(ptrAddr(&beginTask)); }
    const first = await move(beginTask);
    defer { *trace = *trace * 10 + 2; }
    const _ = Guard(trace, 3);
    var endTask = fetch(2);
    if (site == 2) { delay(ptrAddr(&endTask)); }
    return first + await move(endTask);
}
func once(site: i32, mode: i32) -> i32 {
    var trace: i32 = 0;
    const task = run(&trace, site);
    const result = steps(ptrAddr(&task), mode, &trace);
    return result * 1000 + trace;
}
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    if (once(1, 0) != 7321 || once(2, 0) != 7321) { return -1; }
    if (once(1, 1) != 7321 || once(2, 1) != 7321) { return -2; }
    return once(1, 2) * 1000 + once(2, 2);
}
)ink",
                             1321, {".poll(", "cancel.child", "cancel.cleanup"});
    }

    // Cancellation while dispatch is still pending must retain the switch
    // scrutinee temporary and both kinds of non-block header scope.
    TEST(CoroutineExecutionTest, SourceCancellationUnwindsSwitchAndForHeaders)
    {
        checkSourceCoroutine(R"ink(
#[abi("C")] #[linkImport("ink_test_delay")] func delay(address: usize) -> void;
#[abi("C")] #[linkImport("ink_test_steps")] func steps(address: usize, mode: i32, trace: *const i32) -> i32;
struct Guard {
    var trace: *i32;
    var id: i32;
    func __deinit__(&self) -> void { *self.trace = *self.trace * 10 + self.id; }
}
func check(g: &const Guard) -> bool { return *g.trace == 0; }
async func fetch() -> Task[i32] { return 7; }
async func run(trace: *i32, loop: bool) -> Task[i32] {
    var child = fetch();
    delay(ptrAddr(&child));
    if (loop) {
        for (const _ = Guard(trace, 3); (await move(child)) == 7; ) {
            return 7;
        }
        return -1;
    }
    switch (const _ = Guard(trace, 1); check(Guard(trace, 2)) && (await move(child)) == 7) {
        case true: { return 7; }
        default: { return -1; }
    }
}
func once(loop: bool, mode: i32) -> i32 {
    var trace: i32 = 0;
    const task = run(&trace, loop);
    const result = steps(ptrAddr(&task), mode, &trace);
    return result * 100 + trace;
}
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    if (once(false, 0) != 721 || once(true, 0) != 703) { return -1; }
    if (once(false, 1) != 721 || once(true, 1) != 703) { return -2; }
    return once(false, 2) * 100 + once(true, 2);
}
)ink",
                             2103, {".poll(", "cancel.child", "cancel.cleanup"});
    }

    // A completed temporary array is destroyed in reverse before the anonymous guard on every exit.
    TEST(CoroutineExecutionTest, SourceTemporaryArraySurvivesUntilHandoffOrCancellation)
    {
        checkSourceCoroutine(R"ink(
#[abi("C")] #[linkImport("ink_test_delay")] func delay(address: usize) -> void;
#[abi("C")] #[linkImport("ink_test_steps")] func steps(address: usize, mode: i32, trace: *const i32) -> i32;
struct File {
    var log: *i32;
    var tag: i32;
    func __deinit__(&self) -> void { *self.log = *self.log * 10 + self.tag; }
}
func consume(files: array[File, 2], port: i32) -> i32 {
    return port + files[0].tag + files[1].tag;
}
async func port() -> Task[i32] { return 4; }
async func run(log: *i32) -> Task[i32] {
    const _ = File(log, 9);
    var child = port();
    delay(ptrAddr(&child));
    return consume([File(log, 1), File(log, 2)], await move(child));
}
func once(mode: i32) -> i32 {
    var trace: i32 = 0;
    const task = run(&trace);
    const result = steps(ptrAddr(&task), mode, &trace);
    return result * 1000 + trace;
}
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    if (once(0) != 7219) { return -1; }
    if (once(1) != 7219) { return -2; }
    return once(2);
}
)ink",
                             219, {".poll(", "cancel.cleanup"});
    }

    // async-cleanup. Placement construction retains one external address and drops only initialized members upon cancellation.
    TEST(CoroutineExecutionTest, SourcePartialPlacementUsesBorrowedStorage)
    {
        checkSourceCoroutine(R"ink(
#[abi("C")] #[linkImport("ink_test_delay")] func delay(address: usize) -> void;
#[abi("C")] #[linkImport("ink_test_steps")] func steps(address: usize, mode: i32, trace: *const i32) -> i32;
struct File {
    var log: *i32;
    func __deinit__(&self) -> void { *self.log = *self.log * 10 + 1; }
}
struct Bundle {
    var file: File;
    var port: i32;
    func __deinit__(&self) -> void { *self.file.log = *self.file.log * 10 + 3; }
}
func locate(p: *Bundle, visits: *i32) -> *Bundle {
    *visits += 1;
    return p;
}
async func port() -> Task[i32] { return 7; }
async func run(raw: *Bundle, log: *i32, visits: *i32) -> Task[i32] {
    var child = port();
    delay(ptrAddr(&child));
    const bundle = new[locate(raw, visits)] Bundle(File(log), await move(child));
    const saved = bundle->port;
    (*bundle).__deinit__();
    return saved;
}
func once(mode: i32) -> i32 {
    var trace: i32 = 0;
    var visits: i32 = 0;
    const storage = allocBuffer[Bundle](1);
    const task = run(&storage[0], &trace, &visits);
    const result = steps(ptrAddr(&task), mode, &trace);
    freeBuffer[Bundle](storage);
    if (visits != 1) { return -1; }
    return result * 100 + trace;
}
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    return once(0) * 1000000 + once(1) * 1000 + once(2);
}
)ink",
                             731731001, {".poll(", "cancel.child", "cancel.cleanup"});
    }

    // Cancellation between field initializers destroys only the finished file. It cannot run the outer destructor.
    TEST(CoroutineExecutionTest, SourcePartialConstructionCancellation)
    {
        checkSourceCoroutine(R"ink(
#[abi("C")] #[linkImport("ink_test_delay")] func delay(address: usize) -> void;
#[abi("C")] #[linkImport("ink_test_steps")] func steps(address: usize, mode: i32, trace: *const i32) -> i32;
struct File {
    var log: *i32;
    func __deinit__(&self) -> void { *self.log = *self.log * 10 + 1; }
}
struct Bundle {
    var file: File;
    var port: i32;
    func __deinit__(&self) -> void { *self.file.log = *self.file.log * 10 + 3; }
}
async func port() -> Task[i32] { return 7; }
async func run(log: *i32) -> Task[i32] {
    var child = port();
    delay(ptrAddr(&child));
    var bundle = Bundle(File(log), await move(child));
    return bundle.port;
}
func once(mode: i32) -> i32 {
    var trace: i32 = 0;
    const task = run(&trace);
    const result = steps(ptrAddr(&task), mode, &trace);
    return result * 100 + trace;
}
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    return once(0) * 1000000 + once(1) * 1000 + once(2);
}
)ink",
                             731731001, {".poll(", "cancel.child", "cancel.cleanup"});
    }

#if INK_LLVM_HAS_X86
    // The dispatch table and the executor use C uint8_t for statuses and flags.
    // SysV x86 and x64 require extension on both sides, Windows x64 omits it.
    TEST(CoroutineExecutionTest, DispatchAndExecutorUseTargetUnsignedByteAbi)
    {
        const auto* Source = R"ink(
async func value() -> Task[i32] { return 7; }
async generator func sequence() -> AsyncGenerator[i32] { yield await value(); }
#[abi("C")] #[linkExport("entry")]
public func entry() -> void {
    var g = sequence();
    const _ = g.next();
}
)ink";
        for (const auto* Triple : {"x86_64-pc-windows-msvc", "x86_64-unknown-linux-gnu", "i686-unknown-linux-gnu"})
        {
            SCOPED_TRACE(Triple);
            INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({.Triple = Triple}));
            ink::test::TemporaryDirectory Temp;
            ASSERT_FALSE(Temp.path().empty());
            SourceCodegenFixture Fix(Spec);
            Fix.BindSourceModule = bindIntegerIteration;
            INK_ASSERT_OK_AND_ASSIGN(const auto Out, Fix.compileSourceAndEmitObj(Source, CodeGenOptLevel::O0, Temp.path() / "dispatch.o"));
            const bool Extend = Spec.Target.os() != target::TargetOS::Windows;
            const llvm::StringRef Ir(Out.PreOptIr);
            const auto Definition = Extend ? "define internal zeroext i8 @" : "define internal i8 @";
            const auto Poll = Extend ? "call zeroext i8 @\"\\01__ink_task_poll_child\"" : "call i8 @\"\\01__ink_task_poll_child\"";
            const auto Drained = Extend ? "call zeroext i8 @\"\\01__ink_groups_drained\"" : "call i8 @\"\\01__ink_groups_drained\"";
            EXPECT_TRUE(Ir.contains(Extend ? ".set_active(ptr %0, i8 zeroext %1)" : ".set_active(ptr %0, i8 %1)"));
            for (const auto* Entry : {".poll(", ".resume(", ".next.poll("})
            {
                const auto Line = Ir.split(Entry).first.rsplit('\n').second;
                EXPECT_TRUE(Line.starts_with(Definition)) << Line.str();
            }
            const auto Next = Ir.split(".next.poll(").second.split('}').first;
            const bool Narrow = Spec.Target.pointerByteWidth() == 4U;
            EXPECT_TRUE(Next.contains(Narrow ? "i8, ptr %1, i64 4" : "i8, ptr %1, i64 8")) << Next.str();
            EXPECT_TRUE(Next.contains(Narrow ? "i8, ptr %1, i64 8" : "i8, ptr %1, i64 16")) << Next.str();
            EXPECT_TRUE(Next.contains(Extend ? "call zeroext i8 %" : "call i8 %")) << Next.str();
            const auto Release = Next.split("call void %").second.split('\n').first;
            EXPECT_TRUE(Release.contains(Extend ? "i8 zeroext 0)" : "i8 0)")) << Release.str();
            EXPECT_EQ(Ir.count(Poll), 2U);
            EXPECT_EQ(Ir.count(Drained), 1U);
            EXPECT_TRUE(Ir.split(Poll).second.split('\n').first.contains(Extend ? "i8 zeroext 0" : "i8 0"));
            EXPECT_TRUE(Ir.rsplit(Poll).second.split('\n').first.contains(Extend ? "i8 zeroext 1" : "i8 1"));
            EXPECT_TRUE(Ir.contains(Extend ? "declare zeroext i8 @\"\\01__ink_task_poll_child\"(ptr, ptr, ptr, i8 zeroext, ptr)" : "declare i8 @\"\\01__ink_task_poll_child\"(ptr, ptr, ptr, i8, ptr)"));
        }
    }
#endif

    // The C11 driver owns and polls the generated frame, including two paths that must never enter user code.
    TEST(CoroutineExecutionTest, ManualTaskReadyUnstartedAndInitialCancellation)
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
            INK_ASSERT_OK_AND_ASSIGN(const auto Source, Fix.Sources.tryAddSource("app.ink", " "));
            INK_ASSERT_OK_AND_ASSIGN(const auto Module, Session.registerSourceModule("app", "app", "app.ink", false, Source, nullptr));
            ManualTask Sample(Session, Module, Source);
            Sample.build(false);
            Sample.build(true);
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
            EXPECT_THAT(Initial, ::testing::HasSubstr("__ink_groups_check_exit"));
            EXPECT_THAT(Initial, ::testing::HasSubstr("__ink_task_poll_child"));
            EXPECT_THAT(Initial, ::testing::HasSubstr(".set_active"));
            EXPECT_THAT(Initial, ::testing::HasSubstr("sret("));
            const auto Obj = Temp.path() / (Stem + Spec.ObjectFileExtension);
            const BackendOutputPaths Paths{.ObjectFilePath = Obj, .CaptureLlvmIr = true};
            INK_ASSERT_OK_AND_ASSIGN(const auto Result, Backend->emitAotObjectFile(Llvm, Paths, &Fix.Diagnostics));
            ASSERT_TRUE(Result.Succeeded);
            EXPECT_THAT(Result.EmittedLlvmIr, ::testing::HasSubstr("__ink_heap_free"));
#if INK_TEST_CAN_RUN_HOST
            const auto Exe = Temp.path() / (Stem + Spec.ExecutableExtension);
            ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_COROUTINE_DRIVER_OBJ, Exe));
            expectHostStatus(Exe, {"unstarted"}, InkHostSuccess);
            expectHostStatus(Exe, {"ready"}, InkHostSuccess);
            expectHostStatus(Exe, {"cancel"}, InkHostSuccess);
            expectHostStatus(Exe, {"generator"}, InkHostSuccess);
            for (const auto* Mode : {"direct", "indirect"})
            {
                for (const auto* Scenario : {"ready", "pending", "cancel", "draining", "unstarted"})
                {
                    expectHostStatus(Exe, {Mode, Scenario}, InkHostSuccess);
                }
            }
#endif
        }
    }

    // A local consumed before suspension stays on the poll stack. The partially constructed array survives both delayed polls.
    TEST(CoroutineExecutionTest, KeepsPollLocalOffFrameAndResumesTrivialAggregate)
    {
        checkSourceCoroutine(R"ink(
#[abi("C")] #[linkImport("ink_test_delay")] func delay(address: usize) -> void;
#[abi("C")] #[linkImport("ink_test_steps")] func steps(address: usize, mode: i32, trace: *const i32) -> i32;
async func child() -> Task[i32] { return 7; }
async func run() -> Task[i32] {
    var scratch: array[i32, 3] = [13, 17, 19];
    var task = child();
    delay(ptrAddr(&task));
    var data: array[i32, 2] = [scratch[1], await move(task)];
    return data[0] * 10 + data[1];
}
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    var trace: i32 = 0;
    const task = run();
    return steps(ptrAddr(&task), 1, &trace);
}
)ink",
                             177, {"poll.slot", "alloca [3 x i32]", "await.pending"});
    }

    // A pointer taken before a whole-slot move observes the rebuilt value at the same address after two pending polls.
    TEST(CoroutineExecutionTest, RebuildsAtTheBorrowedAddressAfterPending)
    {
        checkSourceCoroutine(R"ink(
#[abi("C")] #[linkImport("ink_test_delay")] func delay(address: usize) -> void;
#[abi("C")] #[linkImport("ink_test_steps")] func steps(address: usize, mode: i32, trace: *const i32) -> i32;
async func child() -> Task[i32] { return 7; }
async func run() -> Task[i32] {
    var task = child();
    delay(ptrAddr(&task));
    var x: i32 = 1;
    const p = &x;
    _ = move(x);
    const resumed = await move(task);
    x = resumed;
    if (ptrAddr(&x) != ptrAddr(p)) { return -1; }
    return *p;
}
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    var trace: i32 = 0;
    const task = run();
    return steps(ptrAddr(&task), 1, &trace);
}
)ink",
                             7, {"await.pending", ".poll("});
    }

    // Cancel a conditional assignment after its first field. The selected RHS and any earlier destination have distinct owners.
    TEST(CoroutineExecutionTest, CancelsPartialAssignmentAtSelectedAddress)
    {
        const auto* Source = R"ink(
#[abi("C")] #[linkImport("ink_test_delay")] func delay(address: usize) -> void;
#[abi("C")] #[linkImport("ink_test_steps")] func steps(address: usize, mode: i32, trace: *const i32) -> i32;
struct Part {
    var log: *i32;
    var id: i32;
    func __deinit__(&self) -> void { *self.log = *self.log * 10 + self.id; }
}
struct Pair {
    var part: Part;
    var count: i32;
    func __move_assign__(&self, other: &Self) -> void { self.count = other.count; }
}
async func child() -> Task[i32] { return 7; }
async func run(log: *i32, init: bool) -> Task[i32] {
    var task = child();
    delay(ptrAddr(&task));
    var pair: Pair;
    if (init) { pair = Pair(Part(log, 2), 9); }
    pair = Pair(Part(log, 1), await move(task));
    return pair.count;
}
func once(init: bool, mode: i32) -> i32 {
    var trace: i32 = 0;
    const task = run(&trace, init);
    const n = steps(ptrAddr(&task), mode, &trace);
    return n * 100 + trace;
}
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    return once(false, 2) * 1000000 + once(true, 2) * 1000 + once(true, 1);
}
)ink";
        checkSourceCoroutine(Source, 1012712, {"assign.destination", "assign.selected", "cancel.cleanup"});
    }
} // namespace ink::codegen::test
