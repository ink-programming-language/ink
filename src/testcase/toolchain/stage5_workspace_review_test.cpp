#include "stage5_workspace_helpers.h"

#include "ink/hir/hir_stmt.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/session/sema_context.h"

#include <type_traits>

namespace ink::toolchain::workspace::test
{
    namespace
    {
        using Snapshot = std::shared_ptr<const CheckedPackage>;
        using Comparer = inspect::HirSnapshotComparer;

        template <typename T>
        concept WritableModule = requires(const T& Package) {
            { Package.hirModules().front().get() } -> std::same_as<hir::HirModule*>;
        };

        static_assert(!WritableModule<CheckedPackage>);
        static_assert(std::is_same_v<decltype(std::declval<const CheckedPackage&>().findHirModule("")), const hir::HirModule*>);

        PackageCheckOutcome checkSource(const target::TargetContext& Target, std::string Name, std::string Text, std::vector<Snapshot> Dependencies = {}, driver::DriverBootstrapMode Mode = driver::DriverBootstrapMode::NoCore)
        {
            PackageCheckRequest Request;
            Request.Target = &Target;
            Request.Node.PackageName = Name;
            Request.Node.BootstrapMode = Mode;
            Request.Node.SourceFiles = {PackageSourceFile{.CanonicalModulePath = Name, .InMemoryContent = std::move(Text)}};
            Request.PinnedDependencies = std::move(Dependencies);
            return checkSourcePackage(Request);
        }
    } // namespace

    // Distinct replay arenas can allocate identical local substitution slots.
    TEST(Stage5WorkspaceReviewTest, ResolvesBorrowedQuoteOwner)
    {
        const auto Target = makeStage5Target();
        const auto Std = buildRealStdSnapshots(Target);
        constexpr auto Mode = driver::DriverBootstrapMode::Normal;
        const auto Library = checkSource(Target, "lib", R"ink(
comptime func make(n: i32) -> Code[CodeKind.Decl] {
    return quote[CodeKind.Decl] {
       template[T: type]
       public comptime func bump(x: T) -> i32 { return $(n); }
    };
}
$(make(7));
comptime func mkParam() -> Code[CodeKind.Param] {
    compileWarning("generated");
    return quote[CodeKind.Param] { a: i32 };
}
template[T: type] public comptime func first($(mkParam()), b:T) -> i32 { return a; }
)ink",
                                         {Std.Builtin, Std.Core}, Mode);
        ASSERT_TRUE(Library.Succeeded) << formatOutcomes(Library);
        EXPECT_TRUE(hasDiag(Library, core::DiagnosticKind::SemaUserCompileWarning)) << formatOutcomes(Library);
        for (const auto& Noise : {std::string{}, std::string(R"ink(
comptime func make(n: i32) -> Code[CodeKind.Decl] {
    return quote[CodeKind.Decl] {
       template[T: type]
       public comptime func fake(x: T) -> i32 { return $(n); }
    };
}
$(make(29));
)ink")})
        {
            const auto App = checkSource(Target, "app", "from lib import bump, first;\n" + Noise + R"ink(
public comptime const R: i32 = bump(1);
comptime {
    if (R != 7) { compileError("wrong captured value"); }
    if (first(7, true) + first(1, 10) != 8) { compileError("wrong expanded parameter"); }
}
)ink",
                                         {Std.Builtin, Std.Core, Library.Snapshot}, Mode);
            EXPECT_TRUE(App.Succeeded) << formatOutcomes(App);
            EXPECT_FALSE(hasDiag(App, core::DiagnosticKind::SemaUserCompileWarning)) << formatOutcomes(App);
        }
    }

    // The wrapper must replay the original call for each concrete interface implementation in the consumer.
    TEST(Stage5WorkspaceReviewTest, DispatchesBorrowedWrappedMethods)
    {
        const auto Target = makeStage5Target();
        const auto Std = buildRealStdSnapshots(Target);
        constexpr auto Mode = driver::DriverBootstrapMode::Normal;
        const auto Library = checkSource(Target, "lib", R"ink(
public decorator[target = MetaTarget.FuncBody, role = DecoratorRole.Wrap]
twice(w: WrapFuncInfo) -> Code[CodeKind.Stmt] {
    return quote[CodeKind.Stmt] { return $(w.originalCall) * 2; };
}
public interface I { func get(&const self) -> i32; }
template[N: i32] public struct S: I {
    @twice public func get(&const self) -> i32 { return N; }
}
)ink",
                                         {Std.Builtin, Std.Core}, Mode);
        ASSERT_TRUE(Library.Succeeded) << formatOutcomes(Library);
        const auto App = checkSource(Target, "app", R"ink(
from lib import S, I;
func call(a: &const I) -> i32 { return a.get(); }
func run() -> i32 {
    const a = S[3]();
    const b = S[5]();
    return call(a) * 10 + call(b);
}
comptime { if (run() != 70) { compileError("wrapped dispatch"); } }
)ink",
                                     {Std.Builtin, Std.Core, Library.Snapshot}, Mode);
        EXPECT_TRUE(App.Succeeded) << formatOutcomes(App);
    }

    // An imported specialization and a locally demanded specialization expose the same evaluated record.
    TEST(Stage5WorkspaceReviewTest, ImportsEvaluatedSpecializationAttributes)
    {
        const auto Target = makeStage5Target();
        const auto Std = buildRealStdSnapshots(Target);
        constexpr auto Mode = driver::DriverBootstrapMode::Normal;
        const auto Library = checkSource(Target, "lib", R"ink(
public attribute[target = MetaTarget.Struct] Tag(v: i32);
template[N: i32] #[Tag(N)] public struct Box { public var x: i32; }
public using W = Box[7];
public func force(x: W) -> void {}
)ink",
                                         {Std.Builtin, Std.Core}, Mode);
        ASSERT_TRUE(Library.Succeeded) << formatOutcomes(Library);
        for (const auto* Imports : {"from lib import Box,Tag;", "from lib import Box,Tag,W;"})
        {
            const auto App = checkSource(Target, "app", std::string(Imports) + R"ink(
comptime {
    const a = typeInfo(Box[7]).attrs[0];
    if (!a.isEvaluated) { compileError("unevaluated specialization attribute"); }
    const p = a.asRecord[Tag]();
    if (p == nullptr || p->v != 7) { compileError("wrong attribute record"); }
}
)ink",
                                         {Std.Builtin, Std.Core, Library.Snapshot}, Mode);
            EXPECT_TRUE(App.Succeeded) << formatOutcomes(App);
        }
    }

    // Two concrete packages cannot independently choose different global allocators.
    TEST(Stage5WorkspaceReviewTest, SharesDependencyAllocatorAcrossDiamond)
    {
        const auto Target = makeStage5Target();
        const auto Std = buildRealStdSnapshots(Target);
        constexpr auto Mode = driver::DriverBootstrapMode::Normal;
        constexpr auto Source = R"ink(
struct S {
    #[mutable] var n: i32;
    public func alloc(&const self, size: usize, align: usize) -> *u8 { return nullptr; }
    public func free(&const self, ptr: *u8, size: usize, align: usize) -> void {}
}
#[globalAllocator] const A: S = S(n = 0);
)ink";
        const auto Library = checkSource(Target, "lib", Source, {Std.Builtin, Std.Core}, Mode);
        ASSERT_TRUE(Library.Succeeded) << formatOutcomes(Library);
        const auto Middle = checkSource(Target, "mid", "public const value:i32 = 1;", {Std.Builtin, Std.Core, Library.Snapshot}, Mode);
        ASSERT_TRUE(Middle.Succeeded) << formatOutcomes(Middle);
        const std::vector<Snapshot> Dependencies{Std.Builtin, Std.Core, Library.Snapshot, Middle.Snapshot};
        const auto Single = checkSource(Target, "app", "public const value:i32 = 2;", Dependencies, Mode);
        ASSERT_TRUE(Single.Succeeded) << formatOutcomes(Single);
        const auto Duplicate = checkSource(Target, "app", Source, Dependencies, Mode);
        EXPECT_FALSE(Duplicate.Snapshot);
        EXPECT_TRUE(hasDiag(Duplicate, core::DiagnosticKind::SemaMultipleGlobalAllocators)) << formatOutcomes(Duplicate);
    }

    // Target sealing errors must reach a CheckOnly client with their source and target.
    TEST(Stage5WorkspaceReviewTest, DeliversTargetFailure)
    {
        const auto Target = makeStage5Target();
        const auto Std = buildRealStdSnapshots(Target);
        PackageCheckRequest Request;
        Request.Target = &Target;
        Request.NormalizedTriple = "x86_64-pc-windows-msvc";
        Request.Node.PackageName = "app";
        Request.Node.SourceFiles = {PackageSourceFile{.CanonicalModulePath = "app", .InMemoryContent = R"ink(
#[repr("C")] public struct Huge { public var data: array[u8, 4611686018427387904]; }
public struct Host {
    #[abi("vectorcall")] public static func bad(a: Huge, b: Huge, c: Huge, d: Huge, e: Huge) -> void {}
}
)ink"}};
        Request.PinnedDependencies = {Std.Builtin, Std.Core};
        const auto Failed = checkSourcePackage(Request);
        EXPECT_FALSE(Failed.Succeeded);
        EXPECT_FALSE(Failed.Snapshot);
        ASSERT_TRUE(hasDiag(Failed, core::DiagnosticKind::CodeGenTargetInitFailed)) << formatOutcomes(Failed);
        ASSERT_EQ(Failed.Diagnostics.size(), 1U);
        EXPECT_TRUE(Failed.Diagnostics.front().Source.valid());
        EXPECT_TRUE(formatOutcomes(Failed).contains(Request.NormalizedTriple));
    }

    // A local parser for replayed tokens must enforce the consumer's recursion limit.
    TEST(Stage5WorkspaceReviewTest, LimitsReplayedSyntax)
    {
        const auto Target = makeStage5Target();
        const auto Std = buildRealStdSnapshots(Target);
        PackageCheckRequest Request;
        Request.Target = &Target;
        Request.Node.PackageName = "app";
        Request.PinnedDependencies = {Std.Builtin, Std.Core};
        const auto Expr = std::string(32, '!') + "true";
        for (const auto& Source : {Expr, "$(quote[CodeKind.Expr] { " + Expr + " })"})
        {
            Request.Node.SourceFiles = {PackageSourceFile{.CanonicalModulePath = "app", .InMemoryContent = "public comptime const value: bool = " + Source + ";"}};
            Request.FrontendLimits.ParserMaxRecursionDepth = 16;
            const auto Failed = checkSourcePackage(Request);
            EXPECT_FALSE(Failed.Snapshot);
            EXPECT_FALSE(Failed.Diagnostics.empty());
            Request.FrontendLimits = {};
            const auto Passed = checkSourcePackage(Request);
            EXPECT_TRUE(Passed.Succeeded) << formatOutcomes(Passed);
        }
    }

    // Rechecking the same graph with different package features selects the new source branch.
    TEST(Stage5WorkspaceReviewTest, UsesPackagePreprocessorInputs)
    {
        const auto Target = makeStage5Target();
        WorkspaceCheckGraph Graph;
        PackageSourceNode Node;
        Node.PackageName = "app";
        Node.BootstrapMode = driver::DriverBootstrapMode::NoCore;
        Node.SourceFiles = {PackageSourceFile{.CanonicalModulePath = "app", .InMemoryContent = R"ink(
#if (feature.simd && ink.version == version(1, 3, 5))
public const valid: i32 = 1;
#else
public const invalid: Unknown = 1;
#endif
)ink"}};
        Graph.Nodes.push_back(Node);
        Graph.TopologicalOrder.push_back(0);
        Graph.NameToNode.emplace("app", 0);
        WorkspaceCheckOptions Options;
        Options.Target = &Target;
        auto& Env = Options.PackagePreprocessors["app"];
        Env.Target = Target;
        Env.InkVersion = core::Version(1, 3, 5);
        for (bool Enabled : {true, false, true})
        {
            Env.FeatureEntries = {{"simd", Enabled}};
            const auto Results = WorkspaceChecker::checkGraph(Graph, Options);
            ASSERT_EQ(Results.size(), 1U);
            EXPECT_EQ(Results.front().Succeeded, Enabled) << formatOutcomes(Results.front());
            if (Results.front().Snapshot)
            {
                ink::test::detail::recordLayer("source");
            }
        }
    }

    // Shifting source and declaration storage must preserve cleanup origins and source-stable ordinals.
    TEST(Stage5WorkspaceReviewTest, MapsDeferSourcesAndDeclarationOrdinals)
    {
        const auto Target = makeStage5Target();
        const auto Lib = checkSource(Target, "lib", "public func f(a:i32)->i32 { var v:i32 = a; defer { v += 1; } return v; }");
        ASSERT_TRUE(Lib.Succeeded) << formatOutcomes(Lib);
        const auto* Module = Lib.Snapshot->findHirModule("lib");
        ASSERT_NE(Module, nullptr);
        ASSERT_FALSE(Module->functions().empty());
        core::SourceManager Sources;
        ASSERT_TRUE(Sources.tryAddSource("padding.ink", ""));
        core::DiagnosticEngine Diags(Sources);
        frontend::FrontendContext Frontend(Sources, Diags, {});
        sema::SemaContext Context(Frontend, {});
        sema::SemaSession Session(Context, Target, {});
        const auto Map = std::make_shared<CrossSessionIdentityMap>(Session);
        ASSERT_TRUE(WorkspaceChecker::mountCheckedPackage(Session, Lib.Snapshot, Map));
        const auto* Original = Module->functions().front();
        const auto Mapped = Map->importFuncBody(*Lib.Snapshot, Original);
        ASSERT_TRUE(Mapped && *Mapped);
        const auto* Up = Lib.Snapshot->session().findLoadedDeclHeader(Original->OwnerDef);
        const auto* Down = Session.findLoadedDeclHeader((*Mapped)->OwnerDef);
        ASSERT_TRUE(Up && Down);
        EXPECT_NE(Up->StableDeclOrdinal, sema::SemDeclHeader::InvalidStableDeclOrdinal);
        EXPECT_EQ(Down->StableDeclOrdinal, Up->StableDeclOrdinal);
        EXPECT_NE(Original->Source, (*Mapped)->Source);
        bool Found = false;
        for (const auto& Scope : (*Mapped)->CleanupScopes)
        {
            for (const auto& Action : Scope.Actions)
            {
                if (!Action.DeferBody)
                {
                    continue;
                }
                Found = true;
                const auto* Origin = Session.findHirOrigin(Action.Origin);
                ASSERT_TRUE(Origin);
                EXPECT_EQ(Action.Source, (*Mapped)->Source);
                EXPECT_EQ(Action.Source, Action.DeferBody->source());
                EXPECT_EQ(Action.Source, Origin->Source);
                EXPECT_EQ(Action.Span, Origin->Span);
            }
        }
        EXPECT_TRUE(Found);
        if (Found)
        {
            ink::test::detail::recordLayer("hir");
        }
    }

    // A consumer must execute the generic host validation and report a generic block in its own source file.
    TEST(Stage5WorkspaceReviewTest, ValidatesBorrowedTemplateAtOriginalLocation)
    {
        const auto Target = makeStage5Target();
        const auto Std = buildRealStdSnapshots(Target);
        constexpr auto Mode = driver::DriverBootstrapMode::Normal;
        for (const auto* Source : {R"ink(
public decorator[target = MetaTarget.Struct] fail(_: TypeInfo) -> void { compileError("rejected"); }
template[T: type] @fail public struct Box { public var x: T; }
)ink",
                                   R"ink(
template[T: type] public struct Box { public var x: T; comptime { compileError("rejected"); } }
)ink"})
        {
            const auto Library = checkSource(Target, "lib", Source, {Std.Builtin, Std.Core}, Mode);
            ASSERT_TRUE(Library.Succeeded) << formatOutcomes(Library);
            const auto App = checkSource(Target, "app", "from lib import Box; public func run(v:Box[i32])->i32 { return v.x; }", {Std.Builtin, Std.Core, Library.Snapshot}, Mode);
            EXPECT_FALSE(App.Snapshot);
            ASSERT_TRUE(hasDiag(App, core::DiagnosticKind::SemaUserCompileError)) << formatOutcomes(App);
            EXPECT_TRUE(formatOutcomes(App).contains("compileError(\"rejected\")")) << formatOutcomes(App);
        }
    }

    // A queued chain shares its root's limit, while independent roots receive separate budgets.
    TEST(Stage5WorkspaceReviewTest, ChargesRecursiveDecoratorChains)
    {
        const auto Target = makeStage5Target();
        const auto Std = buildRealStdSnapshots(Target);
        PackageCheckRequest Request;
        Request.Target = &Target;
        Request.Node.PackageName = "app";
        Request.PinnedDependencies = {Std.Builtin, Std.Core};
        Request.SemaLimits.ComptimeMaxSteps = 128;
        for (bool Recursive : {false, true})
        {
            std::string Source;
            for (unsigned I = 0; I < 70; ++I)
            {
                const auto Name = std::to_string(I);
                const auto Next = Recursive && I < 69 ? "@d" + std::to_string(I + 1U) : "";
                Source += "public decorator[target = MetaTarget.Struct, role = DecoratorRole.TopLevel] d" + Name + "(_:TypeDeclInfo) -> Code[CodeKind.Decl] { return quote[CodeKind.Decl] { " + Next + " public struct Y" + Name + " {} }; }\n";
                if (!Recursive || I == 0)
                {
                    Source += "@d" + Name + " public struct X" + Name + " {}\n";
                }
            }
            Source += "public func run(y:Y69)->void {}";
            Request.Node.SourceFiles = {PackageSourceFile{.CanonicalModulePath = "app", .InMemoryContent = std::move(Source)}};
            const auto Out = checkSourcePackage(Request);
            EXPECT_EQ(Out.Succeeded, !Recursive) << formatOutcomes(Out);
            EXPECT_EQ(hasDiag(Out, core::DiagnosticKind::SemaComptimeStepLimitExceeded), Recursive) << formatOutcomes(Out);
        }
    }

    // Changing a single pattern, constructor argument or deferred action must survive origin-free canonicalization.
    TEST(Stage5WorkspaceReviewTest, StructuralSnapshotMutations)
    {
        const auto Target = makeStage5Target();
        for (std::string Source : {"public func f(x: i32) -> i32 { switch (x) { case 1: { return 8; } default: { return 9; } } }", "public func f() -> *i32 { return new i32(1); }", "public func f() -> i32 { var x: i32 = 0; defer { x += 1; } return x; }"})
        {
            const auto A = checkSource(Target, "lib", Source);
            ASSERT_TRUE(A.Succeeded) << formatOutcomes(A);
            const auto Pos = Source.find('1');
            ASSERT_NE(Pos, std::string::npos);
            Source[Pos] = '2';
            const auto B = checkSource(Target, "lib", Source);
            ASSERT_TRUE(B.Succeeded) << formatOutcomes(B);
            const auto Capture = [](const Snapshot& Package)
            {
                return Comparer::captureModule(Package->session(), *Package->findHirModule("lib"), {.IncludeOrigins = false});
            };
            const auto Before = Capture(A.Snapshot);
            EXPECT_TRUE(Comparer::compare(Before, Capture(A.Snapshot)).Equal);
            ASSERT_FALSE(Comparer::compare(Before, Capture(B.Snapshot)).Equal) << Source;
            ink::test::detail::recordLayer("hir");
        }
    }

    // Changing only a loop flag or its owning cleanup scope must change the canonical body.
    TEST(Stage5WorkspaceReviewTest, LoopExecutionAndCleanupIdentity)
    {
        const auto Target = makeStage5Target();
        const auto Result = checkSource(Target, "demo", "public func run(b: bool) -> i32 { while (b) { return 7; } return 1; }");
        ASSERT_TRUE(Result.Succeeded) << formatOutcomes(Result);
        const auto& Session = Result.Snapshot->session();
        const auto* Module = Result.Snapshot->findHirModule("demo");
        ASSERT_NE(Module, nullptr);
        ASSERT_EQ(Module->functions().size(), 1U);
        hir::HirFuncBody Body = *Module->functions().front();
        const auto Baseline = Comparer::captureFunction(Session, Body);
        ASSERT_TRUE(Baseline.CaptureError.empty()) << Baseline.CaptureError;
        auto Root = *Body.RootBlock;
        std::vector<const hir::HirStmt*> Statements(Root.Statements.begin(), Root.Statements.end());
        Root.Statements = Statements;
        Body.RootBlock = &Root;
        const auto It = std::ranges::find(Statements, hir::HirStmtKind::While, &hir::HirStmt::kind);
        ASSERT_NE(It, Statements.end());
        auto Loop = *hir::cast<hir::HirWhileStmt>(*It);
        *It = &Loop;
        const auto Compare = [&]()
        {
            return Comparer::compare(Baseline, Comparer::captureFunction(Session, Body));
        };
        EXPECT_TRUE(Compare().Equal);
        Loop.CondIsLiteralTrue = true;
        EXPECT_FALSE(Compare().Equal);
        Loop.CondIsLiteralTrue = false;
        Loop.OuterScope = {};
        EXPECT_FALSE(Compare().Equal);
        ink::test::detail::recordLayer("hir");
    }

    // Two local functions with the same name and signature have distinct definition points.
    TEST(Stage5WorkspaceReviewTest, LexicalOwnerKeysAndMissingOrigins)
    {
        const auto Target = makeStage5Target();
        const auto Result = checkSource(Target, "demo", "public func a()->i32 {var i:i32=0; {func b()->i32 {return 1;} i+=b();} {func b()->i32 {return 2;} i+=b();} return i;}");
        ASSERT_TRUE(Result.Succeeded) << formatOutcomes(Result);
        const auto& Session = Result.Snapshot->session();
        std::vector<const hir::HirFuncBody*> Locals;
        for (const auto* Body : Result.Snapshot->findHirModule("demo")->functions())
        {
            if (core::NamePool::instance().text(Session.findLoadedDeclHeader(Body->OwnerDef)->Name) == "b")
            {
                Locals.push_back(Body);
            }
        }
        ASSERT_EQ(Locals.size(), 2U);
        auto Body = *Locals[0];
        const auto A = Comparer::captureFunction(Session, Body);
        ASSERT_TRUE(A.CaptureError.empty()) << A.CaptureError;
        Body.OwnerDef = Locals[1]->OwnerDef;
        const auto B = Comparer::captureFunction(Session, Body);
        ASSERT_TRUE(B.CaptureError.empty()) << B.CaptureError;
        EXPECT_FALSE(Comparer::compare(A, B).Equal);
        const auto Missing = Comparer::captureFunction(Session, Body, {.ResolveDeclKey = [](hir::DefId, const hir::MonomorphKey*) -> std::string
                                                                       {
                                                                           return {};
                                                                       }});
        EXPECT_FALSE(Missing.CaptureError.empty());
        EXPECT_FALSE(Comparer::compare(Missing, Missing).Equal);
        ink::test::detail::recordLayer("hir");
    }

    // Equal numbers of globals do not imply equal contents, and a mismatch must name the changed entry.
    TEST(Stage5WorkspaceReviewTest, GlobalDifferenceIncludesPayload)
    {
        const auto Target = makeStage5Target();
        const auto A = checkSource(Target, "demo", "public const x: i32 = 1;");
        const auto B = checkSource(Target, "demo", "public const x: i32 = 2;");
        ASSERT_TRUE(A.Succeeded && B.Succeeded);
        const auto Capture = [](const Snapshot& Package)
        {
            return Comparer::captureModule(Package->session(), *Package->findHirModule("demo"));
        };
        const auto Diff = Comparer::compare(Capture(A.Snapshot), Capture(B.Snapshot));
        EXPECT_FALSE(Diff.Equal);
        EXPECT_EQ(Diff.NodePath, "globals[0]");
        EXPECT_NE(Diff.LeftDetail, Diff.RightDetail);
        ink::test::detail::recordLayer("hir");
    }

    // A quote can use private compile-time helpers and imported public functions of its origin only.
    TEST(Stage5WorkspaceReviewTest, DefinitionSiteUsesOriginBindings)
    {
        const auto Target = makeStage5Target();
        const auto Std = buildRealStdSnapshots(Target);
        constexpr auto Mode = driver::DriverBootstrapMode::Normal;
        const auto Source = checkSource(Target, "srcmod", "public func helper()->i32 { return 9; }", {Std.Builtin, Std.Core}, Mode);
        ASSERT_TRUE(Source.Succeeded) << formatOutcomes(Source);
        const auto Library = checkSource(Target, "lib", R"ink(
from srcmod import helper;
comptime func secret() -> i32 { return 4; }
public comptime func expr() -> Code[CodeKind.Expr] {
    return quote[CodeKind.Expr] { secret() + helper() };
}
)ink",
                                         {Std.Builtin, Std.Core, Source.Snapshot}, Mode);
        ASSERT_TRUE(Library.Succeeded) << formatOutcomes(Library);
        const std::vector<Snapshot> Dependencies{Std.Builtin, Std.Core, Library.Snapshot};
        const auto Consumer = checkSource(Target, "app", R"ink(
import lib;
public comptime func run()->i32 {return $(lib.expr());}
comptime { if (run() != 13) {compileError("origin");} }
)ink",
                                          Dependencies, Mode);
        ASSERT_TRUE(Consumer.Succeeded) << formatOutcomes(Consumer);
        for (const auto* Name : {"secret", "helper"})
        {
            const auto Rejected = checkSource(Target, "app", std::string("import lib; public comptime const X:i32 = lib.") + Name + "();", Dependencies, Mode);
            EXPECT_FALSE(Rejected.Succeeded) << Name;
            EXPECT_EQ(Rejected.Snapshot, nullptr);
        }
    }

    // Reject ambiguous generations and mismatched effective targets before exposing any package to the consumer.
    TEST(Stage5WorkspaceReviewTest, ValidatesClosureBeforeMount)
    {
        const auto Target = makeStage5Target();
        const auto A = checkSource(Target, "lib", "public func val() -> i32 { return 11; }");
        const auto B = checkSource(Target, "lib", "public func val() -> i32 { return 22; }");
        ASSERT_TRUE(A.Succeeded && B.Succeeded);
        const auto Mid = checkSource(Target, "middle", "from lib import val; public func relay() -> i32 { return val(); }", {A.Snapshot});
        ASSERT_TRUE(Mid.Succeeded) << formatOutcomes(Mid);
        const auto Check = [](const target::TargetContext& T, std::vector<Snapshot> Dependencies)
        {
            return checkSource(T, "app", "from lib import val; public comptime const ANSWER: i32 = val();", std::move(Dependencies));
        };
        const auto Reject = [](const PackageCheckOutcome& Result)
        {
            EXPECT_FALSE(Result.Succeeded);
            EXPECT_EQ(Result.Snapshot, nullptr);
            EXPECT_TRUE(hasDiag(Result, core::DiagnosticKind::InkMetaIncompatibleDependency)) << formatOutcomes(Result);
        };
        Reject(Check(Target, {A.Snapshot, B.Snapshot}));
        Reject(Check(Target, {B.Snapshot, A.Snapshot}));
        Reject(Check(Target, {Mid.Snapshot, B.Snapshot}));
        const auto Narrow = target::TargetContext::tryCreate(target::TargetArch::X86, target::TargetOS::Windows);
        ASSERT_TRUE(Narrow);
        Reject(Check(*Narrow, {A.Snapshot}));
        const auto OtherAbi = target::TargetContext::tryCreate(target::TargetArch::X86_64, target::TargetOS::Windows, target::ByteOrder::LittleEndian, true, {.AbiEnvironment = "gnu"});
        ASSERT_TRUE(OtherAbi);
        Reject(Check(*OtherAbi, {A.Snapshot}));
        const auto Same = Check(makeStage5Target(), {A.Snapshot, Mid.Snapshot, A.Snapshot});
        ASSERT_TRUE(Same.Succeeded) << formatOutcomes(Same);
        EXPECT_EQ(Same.Snapshot->findSnapshotInClosure(A.Snapshot->identity().SnapshotId), A.Snapshot);
        const auto ViaMid = Check(Target, {Mid.Snapshot});
        ASSERT_TRUE(ViaMid.Succeeded) << formatOutcomes(ViaMid);
        EXPECT_EQ(ViaMid.Snapshot->session().moduleCount(), Same.Snapshot->session().moduleCount());

        core::SourceManager Sources;
        core::DiagnosticEngine Diags(Sources);
        frontend::FrontendContext Frontend(Sources, Diags, {});
        sema::SemaContext Context(Frontend, {});
        sema::SemaSession Session(Context, Target, {});
        auto Map = std::make_shared<CrossSessionIdentityMap>(Session);
        ASSERT_TRUE(WorkspaceChecker::mountCheckedPackage(Session, Mid.Snapshot, Map));
        const auto Count = Session.moduleCount();
        EXPECT_TRUE(WorkspaceChecker::mountCheckedPackage(Session, A.Snapshot, Map));
        EXPECT_FALSE(WorkspaceChecker::mountCheckedPackage(Session, B.Snapshot, Map));
        EXPECT_EQ(Session.moduleCount(), Count);
        const auto& Origins = Mid.Snapshot->frozenOrigins().HygieneOrigins;
        ASSERT_FALSE(Origins.empty());
        for (const auto& [Hygiene, Origin] : Origins)
        {
            ASSERT_EQ(Origin.OriginSnapshotId, A.Snapshot->identity().SnapshotId);
            const auto Indirect = Map->importHygiene(*Mid.Snapshot, Hygiene);
            const auto Direct = Map->importHygiene(*A.Snapshot, sema::HygieneId{Origin.PrimaryIndex});
            ASSERT_TRUE(Indirect && Direct);
            EXPECT_EQ(*Indirect, *Direct);
        }
    }

    // Real task/generator plans stay in their owner session. A consumer imports the signature only.
    TEST(Stage5WorkspaceReviewTest, KeepsCoroutinePlansInTheirOwner)
    {
        const auto Target = makeStage5Target();
        const auto Std = buildRealStdSnapshots(Target, true);
        ASSERT_TRUE(Std.Iter);
        const auto Lib = checkSource(Target, "lib", R"ink(
from std.task import Task;
from std.iter import Generator;
public async func produce() -> Task[i32] { return 7; }
public generator func stream() -> Generator[i32] { var x: i32 = 8; var y: i32 = 9; yield x; yield x + y; }
public async func read() -> Task[i32] { return await produce(); }
)ink",
                                     {Std.Builtin, Std.Core, Std.Task, Std.Iter}, driver::DriverBootstrapMode::Normal);
        ASSERT_TRUE(Lib.Succeeded) << formatOutcomes(Lib);
        const auto* Module = Lib.Snapshot->findHirModule("lib");
        ASSERT_NE(Module, nullptr);
        core::SourceManager Sources;
        core::DiagnosticEngine Diags(Sources);
        frontend::FrontendContext Frontend(Sources, Diags, {});
        sema::SemaContext Context(Frontend, {});
        sema::SemaSession Session(Context, Target, {});
        const auto Map = std::make_shared<CrossSessionIdentityMap>(Session);
        ASSERT_TRUE(WorkspaceChecker::mountCheckedPackage(Session, Lib.Snapshot, Map));
        std::size_t Count = 0;
        bool ComparedSlots = false;
        for (const auto* Body : Module->functions())
        {
            if (Body->CoroutinePlan == nullptr)
            {
                continue;
            }
            ++Count;
            const auto Mapped = Map->importFuncBody(*Lib.Snapshot, Body);
            ASSERT_TRUE(Mapped);
            EXPECT_EQ(*Mapped, nullptr);
            const auto* Plan = Body->CoroutinePlan;
            if (!Plan->SuspendPoints.empty() && Body->LocalSlots.size() >= 2U)
            {
                auto Changed = *Body;
                auto PlanCopy = *Plan;
                std::vector<hir::HirSuspendPoint> Points(Plan->SuspendPoints.begin(), Plan->SuspendPoints.end());
                PlanCopy.SuspendPoints = Points;
                Changed.CoroutinePlan = &PlanCopy;
                // Keep cardinality, reachability and cleanup counts identical and vary only the live slot identity.
                Points.front().LiveSlots = {&Body->LocalSlots[0].Id, 1U};
                const auto First = Comparer::captureFunction(Lib.Snapshot->session(), Changed);
                Points.front().LiveSlots = {&Body->LocalSlots[1].Id, 1U};
                EXPECT_FALSE(Comparer::compare(First, Comparer::captureFunction(Lib.Snapshot->session(), Changed)).Equal);
                ComparedSlots = true;
            }
        }
        ASSERT_GE(Count, 3U);
        EXPECT_TRUE(ComparedSlots);
        ink::test::detail::recordLayer("hir");
    }

    // Disk aliases are rejected in either order, but identical contents and virtual paths have independent identities.
    TEST(Stage5WorkspaceReviewTest, DiskAliasesRespectPhysicalIdentity)
    {
        const auto Target = makeStage5Target();
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Source = Temp.path() / "mod.ink";
        const auto Copy = Temp.path() / "copy.ink";
        constexpr auto Code = "public func f() -> i32 { return 7; }";
        ASSERT_TRUE(std::ofstream(Source) << Code);
        ASSERT_TRUE(std::ofstream(Copy) << Code);
        PackageCheckRequest Request;
        Request.Target = &Target;
        Request.Node.PackageName = "demo";
        Request.Node.BootstrapMode = driver::DriverBootstrapMode::NoCore;
        Request.Node.SourceFiles = {{Source, "demo", true}, {Copy, "demo.copy", false}};
        auto Result = checkSourcePackage(Request);
        ASSERT_TRUE(Result.Succeeded) << formatOutcomes(Result);
        const auto CheckAlias = [&](const std::filesystem::path& Path)
        {
            Request.Node.SourceFiles[1].PhysicalPath = Path;
            for (unsigned I = 0; I < 2; ++I)
            {
                const auto Bad = checkSourcePackage(Request);
                EXPECT_FALSE(Bad.Snapshot);
                EXPECT_NE(formatOutcomes(Bad).find("INK-S0104"), std::string::npos) << formatOutcomes(Bad);
                std::ranges::reverse(Request.Node.SourceFiles);
            }
        };
        CheckAlias(Source);
        std::error_code Error;
        const auto Hard = Temp.path() / "hard.ink";
        std::filesystem::create_hard_link(Source, Hard, Error);
        if (!Error)
        {
            CheckAlias(Hard);
        }
        const auto Link = Temp.path() / "link.ink";
        std::filesystem::create_symlink(Source, Link, Error);
        if (!Error)
        {
            CheckAlias(Link);
        }
        Request.Node.SourceFiles[1].PhysicalPath = Temp.path() / "virtual.ink";
        Request.Node.SourceFiles[1].InMemoryContent = Code;
        const auto Virtual = checkSourcePackage(Request);
        EXPECT_TRUE(Virtual.Succeeded) << formatOutcomes(Virtual);
    }

    // A chain pins one direct edge per package. Each leaf still sees the exact transitive provider.
    TEST(Stage5WorkspaceReviewTest, PinsOnlyDirectGraphEdges)
    {
        const auto Target = makeStage5Target();
        WorkspaceCheckGraph Graph;
        for (std::uint32_t I = 0; I < 16; ++I)
        {
            PackageSourceNode Node;
            Node.PackageName = "pkg" + std::to_string(I);
            Node.BootstrapMode = driver::DriverBootstrapMode::NoCore;
            std::string Source = "public func f() -> i32 { return 7; }";
            if (I > 0)
            {
                Node.DirectDepIndices.push_back(I - 1U);
                Source = "import pkg" + std::to_string(I - 1U) + "; public func f() -> i32 { return pkg" + std::to_string(I - 1U) + ".f(); }";
            }
            Node.SourceFiles = {{.CanonicalModulePath = Node.PackageName, .InMemoryContent = Source}};
            Graph.NameToNode.emplace(Node.PackageName, I);
            Graph.Nodes.push_back(std::move(Node));
            Graph.TopologicalOrder.push_back(I);
        }
        WorkspaceCheckOptions Options;
        Options.Target = &Target;
        const auto Results = WorkspaceChecker::checkGraph(Graph, Options);
        ASSERT_EQ(Results.size(), Graph.Nodes.size());
        for (std::size_t I = 0; I < Results.size(); ++I)
        {
            ASSERT_TRUE(Results[I].Succeeded) << formatOutcomes(Results[I]);
            const auto Providers = Results[I].Snapshot->pinnedDependencies();
            ASSERT_EQ(Providers.size(), I == 0 ? 0U : 1U);
            if (I != 0)
            {
                EXPECT_EQ(Providers.front(), Results[I - 1].Snapshot);
                EXPECT_TRUE(Results[I].Snapshot->session().findModuleByPath("pkg0"));
            }
        }
        ink::test::detail::recordLayer("source");
        Graph.Nodes.front().SourceFiles.front().InMemoryContent = "public const invalid: Missing = 0;";
        const auto Failed = WorkspaceChecker::checkGraph(Graph, Options);
        ASSERT_EQ(Failed.size(), Results.size());
        for (const auto& Outcome : Failed)
        {
            EXPECT_FALSE(Outcome.Succeeded);
            EXPECT_FALSE(Outcome.Snapshot);
        }
    }
} // namespace ink::toolchain::workspace::test
