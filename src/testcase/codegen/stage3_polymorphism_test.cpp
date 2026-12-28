#include "codegen_test_helpers.h"

#include "ink/core/support/macro_utils.h"

#include <llvm/IR/Constants.h>
#include <llvm/IR/GlobalVariable.h>

#include <string>

namespace ink::codegen::test
{
    namespace
    {
        void runNativeAtO0AndO2(const char* Source, const char* Tag, int ExpectedValue, const char* DriverObj = INK_TEST_HOST_STAGE3_DRIVER_OBJ)
        {
            INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
            ink::test::TemporaryDirectory Temp;
            ASSERT_FALSE(Temp.path().empty());
            for (const auto Opt : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
            {
                const std::string Suffix = std::string(Tag) + (Opt == CodeGenOptLevel::O0 ? "_o0" : "_o2");
                SCOPED_TRACE(Suffix);
                SourceCodegenFixture Fixture(HostSpec);
                const auto ObjPath = Temp.path() / (Suffix + HostSpec.ObjectFileExtension);
                const auto ExePath = Temp.path() / (Suffix + HostSpec.ExecutableExtension);
                BackendOutputPaths Paths{.ObjectFilePath = ObjPath};
                INK_ASSERT_OK_AND_ASSIGN(const auto EmitRes, Fixture.compileSourceAndEmitPackage(Source, Opt, Paths));
                EXPECT_TRUE(EmitRes.Succeeded);

                expectEmittedObject(ObjPath);
#if INK_TEST_CAN_RUN_HOST
                ASSERT_TRUE(linkHostExecutable(ObjPath, DriverObj, ExePath));
                expectHostStatus(ExePath, {"value", std::to_string(ExpectedValue)}, InkHostSuccess);
#endif
            }
        }
    } // namespace

    // class-inherit-vdispatch / class-super-dispatch / init-complete: verifies derived construction, super(...), root-to-derived __init__ seeing Derived virtuals, inherited virtual default args, covariant return, super.method, Base.method(d), and Derived->Base slicing copy at O0 and O2.
    TEST(Stage3PolymorphismTest, ClassInheritanceSuperAndVirtualDispatchAtO0AndO2)
    {
        const char* Source = R"ink(
class Base
{
    public var baseVal: i32;
    public var initSeen: i32 = 0;

    public func __construct__(&self, v: i32) -> void
    {
        self.baseVal = v;
    }

    func __init__(&self) -> void
    {
        self.initSeen = self.tag();
    }

    #[virtual]
    public func tag(&const self) -> i32
    {
        return self.baseVal;
    }

    #[virtual]
    public func scale(&const self, factor: i32 = 3) -> i32
    {
        return self.baseVal * factor;
    }

    #[virtual]
    public func selfPtr(&self) -> *Base
    {
        return &self;
    }
}

class Derived : Base
{
    public var extra: i32;

    public func __construct__(&self, v: i32, e: i32) -> void
    {
        super(v);
        self.extra = e;
    }

    func __init__(&self) -> void
    {
        self.extra += 1;
    }

    #[override]
    public func tag(&const self) -> i32
    {
        return super.tag() + self.extra;
    }

    #[override]
    public func scale(&const self, factor: i32) -> i32
    {
        return (self.baseVal + self.extra) * factor;
    }

    #[override]
    public func selfPtr(&self) -> *Derived
    {
        return &self;
    }
}

func readViaBase(b: &const Base) -> i32
{
    return b.tag() + b.scale();
}

#[abi("C")]
#[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32
{
    // a=9, b=4: baseVal=9, extra starts 4.
    // Base.__init__ calls Derived.tag() -> 9 + 4 = 13 -> initSeen = 13.
    // Derived.__init__ increments extra -> 5.
    var d = Derived(a, b);
    const initSeen = d.initSeen;                 // 13
    const dynSum = readViaBase(d);               // tag=14, scale(default 3)=(9+5)*3=42 => 56
    const qualBase = Base.tag(d);                // static Base.tag => 9
    const pBase: *Base = d.selfPtr();            // covariant *Derived -> *Base
    const viaCov = pBase->tag();                 // 14
    const sliced: Base = d;                      // ClassValueSliceCopy -> Base with BaseVTable
    const sliceTag = sliced.tag();               // 9
    return initSeen + dynSum + qualBase + viaCov + sliceTag; // 13 + 56 + 9 + 14 + 9 = 101
}
)ink";
        runNativeAtO0AndO2(Source, "class_super_vdispatch", 101);
    }

    // iface-polymorphism / iface-class-ref-self / iface-disambig: tests interface dispatch on struct, enum, union, and class, adopted defaults, explicit interface impls, diamond parent upcast, pointer equality, and addr/ptrData at O0 and O2.
    TEST(Stage3PolymorphismTest, InterfaceDispatchDefaultsExplicitImplAndDiamondAtO0AndO2)
    {
        const char* Source = R"ink(
interface IRoot
{
    func baseId(&const self) -> i32 { return 10; }
}

interface ILeft : IRoot
{
    func leftVal(&const self) -> i32;
    func clash(&const self) -> i32;
}

interface IRight : IRoot
{
    func rightVal(&const self) -> i32;
    func clash(&const self) -> i32;
}

interface IDiamond : ILeft, IRight {}

struct Split : IDiamond
{
    public var n: i32;
    public func leftVal(&const self) -> i32 { return self.n + 1; }
    public func rightVal(&const self) -> i32 { return self.n + 2; }
    func ILeft.clash(&const self) -> i32 { return 100; }
    func IRight.clash(&const self) -> i32 { return 200; }
}

enum Color : IRoot
{
    case Red = 1, Blue = 2;
    #[override]
    public func baseId(&const self) -> i32
    {
        if (self == Color.Red) { return 30; }
        return 40;
    }
}

union RawVal : IRoot
{
    public var i: i32;
    public var u: u32;
    #[override]
    public func baseId(&const self) -> i32 { return self.i; }
}

func callRoot(r: &const IRoot) -> i32 { return r.baseId(); }

template[T: type] interface Reader { func get(&const self) -> T; }
template[T: type] struct Cell : Reader[T] {
    public var value: T;
    public func get(&const self) -> T { return self.value; }
}
func readCell(c: &const Reader[i32]) -> i32 { return c.get(); }

#[abi("C")]
#[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32
{
    const s = Split(n = a);
    const d: &const IDiamond = s;
    const l: &const ILeft = d;
    const r: &const IRight = d;
    const rootFromL: &const IRoot = l;
    const rootFromR: &const IRoot = r;
    const p1: *const IDiamond = &d;
    const p2: *const IRoot = p1;
    const sameAddr: i32 = if (p1 == p2 && p1.addr() == p2.addr() && ptrData(p1) == ptrData(p2)) 1 else 0;

    const c = Color.Blue;
    const u = RawVal(i = b);
    // Split: adopted default baseId=10 (x2 via L and R = 20), leftVal=10, rightVal=11, clash L=100, R=200
    // Color.Blue: baseId=40; RawVal(4): baseId=4; sameAddr=1
    // A03 adds a dispatch between two concrete generic instances.
    const cell = Cell[i32](value = a);
    return callRoot(rootFromL) + callRoot(rootFromR) + l.leftVal() + r.rightVal() + l.clash() + r.clash() + callRoot(c) + callRoot(u) + sameAddr + readCell(cell);
}
)ink";
        runNativeAtO0AndO2(Source, "iface_diamond_explicit", 395);
    }

    // conv-dyncast / conv-checkcast / op-type-test-is / layout-type-desc: verifies dynCast, checkCast, is/!is on unreflected classes/interfaces/structs, nullptr safety, checkCast trap in isolated process, and cross-address identical TypeDesc lookup at O0 and O2.
    TEST(Stage3PolymorphismTest, DynCastCheckCastAndIsWithNullAndCrossAddressTypeDescAtO0AndO2)
    {
        const char* MainSource = R"ink(
interface I { func val(&const self) -> i32; }
interface J { func jval(&const self) -> i32; }
class Base : I
{
    public var x: i32 = 1;
    #[virtual]
    public func val(&const self) -> i32 { return self.x; }
}
class Mid : Base
{
    public var y: i32 = 2;
}
class Derived : Mid, J
{
    public var z: i32 = 3;
    #[override]
    public func val(&const self) -> i32 { return self.x + self.y + self.z; }
    public func jval(&const self) -> i32 { return self.z * 10; }
}
struct Record : I
{
    public var r: i32;
    public func val(&const self) -> i32 { return self.r; }
}

#[abi("C")]
#[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32
{
    var d = Derived();
    d.x = a;
    d.y = b;
    d.z = 5;
    var rec = Record(r = 77);

    const pBase: *Base = &d;
    const qI: *I = &d;
    const rI: *I = &rec;
    const nullBase: *Base = nullptr;
    const nullI: *I = nullptr;

    // Null pointer safety for dynCast and is
    if (dynCast[*Derived](nullBase) != nullptr) { return -1; }
    if (dynCast[*J](nullI) != nullptr) { return -2; }
    if (nullBase is *Derived) { return -3; }
    if (nullI is *J) { return -4; }

    // Dynamic type tests on pointers and places
    if (!(pBase is *Mid)) { return -5; }
    if (!((*pBase) is Derived)) { return -6; }
    if (!((*qI) is J)) { return -7; }
    if ((*rI) is Base) { return -8; }
    if (!((*rI) !is Base)) { return -9; }
    if (!((*rI) is Record)) { return -10; }

    // Cross-interface & downcast success/failure
    const backBase = dynCast[*Base](qI);
    const toJ = dynCast[*J](qI);
    const failBase = dynCast[*Base](rI);
    const okRec = dynCast[*Record](rI);
    if (backBase == nullptr || toJ == nullptr || failBase != nullptr || okRec == nullptr) { return -11; }

    // checkCast success path
    const mustDerived = checkCast[*Derived](pBase);
    const mustJ = checkCast[*J](qI);
    const mustRec = checkCast[*Record](rI);
    if (mustRec != okRec || mustRec->val() != 77) { return -12; }

    // 18 + 50 + 77 + 5 + 50 = 200
    return backBase->val() + toJ->jval() + okRec->val() + mustDerived->z + mustJ->jval();
}
)ink";
        runNativeAtO0AndO2(MainSource, "dyncast_is_ok", 200);

        // Verify checkCast dynamic mismatch triggers CheckCastFailed trap in isolated process at O0 and O2.
        const char* TrapSource = R"ink(
interface I { func v(&const self) -> i32; }
class Base : I { public func v(&const self) -> i32 { return 1; } }
struct Rec : I { public func v(&const self) -> i32 { return 2; } }
#[abi("C")]
#[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32
{
    var r = Rec();
    const p: *I = &r;
    const bad = checkCast[*Base](p);
    return bad->v() + a + b;
}
)ink";
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        for (const auto Opt : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            const std::string Suffix = Opt == CodeGenOptLevel::O0 ? "checkcast_trap_o0" : "checkcast_trap_o2";
            SCOPED_TRACE(Suffix);
            SourceCodegenFixture Fixture(HostSpec);
            const auto ObjPath = Temp.path() / (Suffix + HostSpec.ObjectFileExtension);
            const auto ExePath = Temp.path() / (Suffix + HostSpec.ExecutableExtension);
            BackendOutputPaths Paths{.ObjectFilePath = ObjPath};
            INK_ASSERT_OK_AND_ASSIGN(const auto EmitRes, Fixture.compileSourceAndEmitPackage(TrapSource, Opt, Paths));
            EXPECT_TRUE(EmitRes.Succeeded);

            expectEmittedObject(ObjPath);
#if INK_TEST_CAN_RUN_HOST
            ASSERT_TRUE(linkHostExecutable(ObjPath, INK_TEST_HOST_STAGE3_DRIVER_OBJ, ExePath));
            expectHostStatus(ExePath, {"trap"}, InkHostTrapBase + static_cast<int>(hir::HirTrapKind::CheckCastFailed));
#endif
        }

        // Cross-address identical TypeDesc verification: duplicate the target TypeDesc global with a distinct
        // symbol/address and identical TypeKey bytes, redirect the object's VTable header to the cloned TypeDesc,
        // and confirm `is`, `dynCast`, and effective interface lookup still succeed by TypeKey equality.
        const char* CrossAddrSource = R"ink(
public interface I { func id(&const self) -> i32; }
public class Base : I
{
    #[virtual]
    public func id(&const self) -> i32 { return 42; }
}
public class Derived : Base
{
    #[override]
    public func id(&const self) -> i32 { return 84; }
}
#[abi("C")]
#[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32
{
    var d = Derived();
    const p: *Base = &d;
    const q: *I = &d;
    const isOk: i32 = if (p is *Derived) 100 else 0;
    const back = dynCast[*Derived](q);
    const castOk: i32 = if (back != nullptr) back->id() else 0;
    return isOk + castOk + q->id() + a - a + b - b; // 100 + 84 + 84 = 268
}
)ink";
        for (const auto Opt : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            const std::string Suffix = Opt == CodeGenOptLevel::O0 ? "cross_tdesc_o0" : "cross_tdesc_o2";
            SCOPED_TRACE(Suffix);
            SourceCodegenFixture Fixture(HostSpec);
            INK_ASSERT_OK_AND_ASSIGN(const auto SemaOut, Fixture.checkSource(CrossAddrSource));
            const auto& Mangler = Fixture.Driver->mangler();
            const auto Opts = Fixture.backendOptions(Opt);
            const PackageSymbols Symbols{*Fixture.Session, SemaOut};
            INK_ASSERT_OK_AND_ASSIGN(auto Backend, BackendEmitter::create(Opts, &Symbols));
            llvm::LLVMContext Ctx;
            llvm::Module Mod("app", Ctx);
            Backend->configureModule(Mod);
            ASSERT_TRUE(emitCheckedModules(Mod, *Fixture.Session, Mangler, SemaOut).has_value());

            // Locate Derived's TypeDesc and VTable, clone TypeDesc to a distinct private global with identical contents,
            // and point Derived's VTable header field 0 to the clone so runtime live_desc != static query target_desc!
            hir::TypeId DerivedTy;
            const auto ModId = Fixture.Session->findModuleByPath("app");
            ASSERT_TRUE(ModId.has_value());
            for (const auto& Hdr : Fixture.Session->declHeadersInModule(*ModId))
            {
                if (core::NamePool::instance().text(Hdr.Name) == "Derived")
                {
                    DerivedTy = Fixture.Session->typeTable().findNominal(Hdr.Def).value_or(hir::TypeId{});
                    break;
                }
            }
            ASSERT_TRUE(DerivedTy.valid());
            auto* OrigDesc = Mod.getNamedGlobal(Mangler.mangleTypeDesc(DerivedTy));
            auto* VTableGV = Mod.getNamedGlobal(Mangler.mangleClassVTable(DerivedTy));
            ASSERT_NE(OrigDesc, nullptr);
            ASSERT_NE(VTableGV, nullptr);
            ASSERT_TRUE(OrigDesc->hasInitializer());
            ASSERT_TRUE(VTableGV->hasInitializer());

            auto* ClonedDesc = new llvm::GlobalVariable(Mod, OrigDesc->getValueType(), true, llvm::GlobalValue::InternalLinkage, OrigDesc->getInitializer(), ".ink.cloned_tdesc");
            ClonedDesc->setAlignment(OrigDesc->getAlign());
            auto* VTableInit = llvm::cast<llvm::ConstantStruct>(VTableGV->getInitializer());
            auto* HeaderInit = llvm::cast<llvm::ConstantStruct>(VTableInit->getOperand(0U));
            std::vector<llvm::Constant*> NewHeaderFields;
            for (unsigned I = 0U; I < HeaderInit->getNumOperands(); ++I)
            {
                NewHeaderFields.push_back(I == 0U ? static_cast<llvm::Constant*>(ClonedDesc) : HeaderInit->getOperand(I));
            }
            auto* NewHeader = llvm::ConstantStruct::get(HeaderInit->getType(), NewHeaderFields);
            VTableGV->setInitializer(llvm::ConstantStruct::get(VTableInit->getType(), {NewHeader, VTableInit->getOperand(1U)}));

            Backend->runMiddleEndOptimizations(Mod, &Fixture.Diagnostics);
            const auto ObjPath = Temp.path() / (Suffix + HostSpec.ObjectFileExtension);
            const auto ExePath = Temp.path() / (Suffix + HostSpec.ExecutableExtension);
            BackendOutputPaths Paths{.ObjectFilePath = ObjPath};
            INK_ASSERT_OK_AND_ASSIGN(const auto EmitRes, Backend->emitAotObjectFile(Mod, Paths, &Fixture.Diagnostics, &Symbols));
            EXPECT_TRUE(EmitRes.Succeeded);

            expectEmittedObject(ObjPath);
#if INK_TEST_CAN_RUN_HOST
            ASSERT_TRUE(linkHostExecutable(ObjPath, INK_TEST_HOST_STAGE3_DRIVER_OBJ, ExePath));
            expectHostStatus(ExePath, {"value", "268"}, InkHostSuccess);
#endif
        }
    }

    // drop-raii-aggregate / mem-new-delete: verifies destructor vptr rollback from Derived.tag to Base.tag BEFORE direct field dtors and Base.__deinit__, plus polymorphic delete via *Base and *I with custom globalAllocator verifying exact original address, concrete over-aligned size/align, reverse dtor order, and exact single free at O0 and O2.
    TEST(Stage3PolymorphismTest, DestructorVptrRollbackAndPolymorphicDeleteWithCustomAllocatorAtO0AndO2)
    {
        const char* Source = R"ink(
struct TrackAlloc
{
    #[mutable] public var arena: array[u8, 8192];
    #[mutable] public var offset: usize;
    #[mutable] public var allocCount: i32;
    #[mutable] public var freeCount: i32;
    #[mutable] public var lastAllocAddr: usize;
    #[mutable] public var lastAllocSize: usize;
    #[mutable] public var lastAllocAlign: usize;
    #[mutable] public var lastFreeAddr: usize;
    #[mutable] public var lastFreeSize: usize;
    #[mutable] public var lastFreeAlign: usize;
    #[mutable] public var eventCount: i32;
    #[mutable] public var events: array[i32, 32];

    public func log(&const self, code: i32) -> void
    {
        if (self.eventCount < 32)
        {
            self.events[cast[usize](self.eventCount)] = code;
            self.eventCount += 1;
        }
    }

    public func alloc(&const self, size: usize, align: usize) -> *u8
    {
        self.allocCount += 1;
        self.lastAllocSize = size;
        self.lastAllocAlign = align;
        const baseAddr = (&self.arena[0]).addr();
        const curAddr = baseAddr + self.offset;
        const rem = curAddr % align;
        const pad = if (rem == 0) cast[usize](0) else align - rem;
        const start = self.offset + pad;
        if (start + size > 8192)
        {
            return nullptr;
        }
        self.offset = start + size;
        const ptr = &self.arena[start];
        self.lastAllocAddr = ptr.addr();
        return ptr;
    }

    public func free(&const self, ptr: *u8, size: usize, align: usize) -> void
    {
        self.freeCount += 1;
        self.lastFreeAddr = ptr.addr();
        self.lastFreeSize = size;
        self.lastFreeAlign = align;
        self.log(99);
    }
}

#[globalAllocator]
const Heap: TrackAlloc = TrackAlloc(
    arena = [0; 8192], offset = 0, allocCount = 0, freeCount = 0,
    lastAllocAddr = 0, lastAllocSize = 0, lastAllocAlign = 0,
    lastFreeAddr = 0, lastFreeSize = 0, lastFreeAlign = 0,
    eventCount = 0, events = [0; 32]
);

interface ITag
{
    func tag(&const self) -> i32;
}

var SavedView: *ITag = nullptr;

struct FieldWatcher
{
    public var marker: i32;
    public func __deinit__(&self) -> void
    {
        // Direct field destructor runs AFTER vptr rolled back to BaseVTable -> must see Base.tag (1)!
        const observed = SavedView->tag();
        Heap.log(20 + observed);
    }
}

class Base : ITag
{
    public var basePayload: i64 = 7;

    func __init__(&self) -> void
    {
        SavedView = &self;
        // During __init__, vptr is Derived -> SavedView->tag() sees Derived.tag (2)!
        Heap.log(10 + SavedView->tag());
    }

    #[virtual]
    public func tag(&const self) -> i32 { return 1; }

    public func __deinit__(&self) -> void
    {
        // During Base.__deinit__, vptr is Base -> SavedView->tag() sees Base.tag (1)!
        Heap.log(30 + SavedView->tag());
    }
}

#[align(32)]
class Derived : Base
{
    public var watcher: FieldWatcher = FieldWatcher(marker = 5);
    public var padA: i64 = 11;
    public var padB: i64 = 22;

    #[override]
    public func tag(&const self) -> i32 { return 2; }

    public func __deinit__(&self) -> void
    {
        // During Derived.__deinit__, vptr is STILL Derived -> SavedView->tag() sees Derived.tag (2)!
        Heap.log(40 + SavedView->tag());
    }
}

#[abi("C")]
#[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32
{
    // Case 1: Delete Derived polymorphically through *Base.
    const d1: *Derived = new Derived();
    const expectedAddr1 = d1.addr();
    const expectedSize = Heap.lastAllocSize;
    const expectedAlign = Heap.lastAllocAlign;
    if (expectedAlign != 32 || expectedSize < 32) { return -1; }
    const pBase: *Base = d1;
    delete pBase;
    if (Heap.allocCount != 1 || Heap.freeCount != 1) { return -2; }
    if (Heap.lastFreeAddr != expectedAddr1 || Heap.lastFreeSize != expectedSize || Heap.lastFreeAlign != 32) { return -3; }

    // Expected events so far:
    // [0]: 12 (Base.__init__ sees Derived.tag=2)
    // [1]: 42 (Derived.__deinit__ sees Derived.tag=2)
    // [2]: 21 (FieldWatcher.__deinit__ sees Base.tag=1 after vptr rollback!)
    // [3]: 31 (Base.__deinit__ sees Base.tag=1)
    // [4]: 99 (__ink_heap_free called ONCE after all dtors)
    if (Heap.eventCount != 5) { return -4; }
    if (Heap.events[0] != 12 || Heap.events[1] != 42 || Heap.events[2] != 21 || Heap.events[3] != 31 || Heap.events[4] != 99) { return -5; }

    // Case 2: Delete Derived polymorphically through *ITag.
    const d2: *Derived = new Derived();
    const expectedAddr2 = d2.addr();
    const pIface: *ITag = d2;
    delete pIface;
    if (Heap.allocCount != 2 || Heap.freeCount != 2) { return -6; }
    if (Heap.lastFreeAddr != expectedAddr2 || Heap.lastFreeSize != expectedSize || Heap.lastFreeAlign != 32) { return -7; }
    if (Heap.eventCount != 10) { return -8; }
    if (Heap.events[5] != 12 || Heap.events[6] != 42 || Heap.events[7] != 21 || Heap.events[8] != 31 || Heap.events[9] != 99) { return -9; }

    // Null polymorphic deletes must be no-ops.
    const nullBase: *Base = nullptr;
    const nullIface: *ITag = nullptr;
    delete nullBase;
    delete nullIface;
    if (Heap.freeCount != 2) { return -10; }

    return a - b + 500; // 9 - 4 + 500 = 505
}
)ink";
        runNativeAtO0AndO2(Source, "vptr_rollback_poly_delete", 505);
    }
} // namespace ink::codegen::test
