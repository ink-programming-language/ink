struct Box {
    public var v: i32;
    public func __copy__(&const self) -> Self { return Box(self.v + 10); }
    public func __assign__(&self, rhs: &const Self) -> void { self.v = rhs.v + 20; }
    public func __move_assign__(&self, rhs: &Self) -> void { self.v = rhs.v + 30; }
}
struct Outer { public var b: Box; }
func change(x: &i32) -> i32 { x = 40; return 2; }
func use(x: Box) -> Box { return Box(x.v + 1); }
func choose(b: bool) -> i32 { var a = Box(2); a = if (b) use(move(a)) else Box(4); return a.v; }
template[T: type] func tick(x: &i32, cb: T) -> T { x += 10; return cb; }
func assignments() -> i32 {
    var x: i32 = 1; x += change(x);
    if (x != 42) { return 1; }
    var b: Box; const src = Box(2); b = src;
    if (b.v != 12) { return 2; }
    var a = Outer(Box(1)); const c = Outer(Box(2)); a = c;
    if (a.b.v != 22) { return 3; }
    var arr = [Box(1)]; const other = [Box(2)]; arr = other;
    if (arr[0].v != 22) { return 4; }
    const t = (Box(3), 0); const u = t;
    if (u[0].v != 13) { return 5; }
    const fp: func_ptr() -> i32 = tick(x, lambda() -> i32 => 7);
    if (x + fp() != 59) { return 6; }
    const cb = lambda[item = Box(3)]() -> i32 => item.v;
    const erased: func() -> i32 = cb;
    if (erased() != 13) { return 7; }
    return 0;
}
comptime {
    if (choose(true) != 3 || choose(false) != 34) { compileError("conditional update"); }
    if (assignments() != 0) { compileError("copy or assignment plan"); }
}

class Base {
    public var v: i32;
    func __construct__(&self, v: i32) -> void { self.v = v; }
    public func __copy__(&const self) -> Self { return Base(self.v + 10); }
    public func __assign__(&self, other: &const Self) -> void { self.v = other.v + 40; }
}
class Derived : Base { func __construct__(&self) -> void { super(3); } }
public func testCopies() -> bool {
    const d = Derived(); const b: Base = d; const copy: Derived = d;
    var a = Derived(); a = d;
    return b.v == 13 && copy.v == 13 && a.v == 43;
}
comptime { if (!testCopies()) { compileError("base subobject"); } }

func reset(s: &string) -> string { s = "B"; return "X"; }
func combine() -> string { var s = "A"; return s + reset(s); }
func append() -> string { var s = "A"; const r: &const string = s; s += reset(s); return r; }
comptime { if (combine() != "BX" || append() != "BX") { compileError("string refresh"); } }

// The only references to these copy methods come from implicit casts.
class Sliced {
    public var v: i32;
    func __construct__(&self, value: i32) -> void { self.v = value; }
    public func __copy__(&const self) -> Self { return Sliced(self.v + 10); }
}
class Child : Sliced { func __construct__(&self) -> void { super(2); } }
struct Captured {
    public var v: i32;
    public func __copy__(&const self) -> Self { return Captured(self.v + 20); }
}
func castCopies() -> bool {
    const child = Child();
    const base: Sliced = child;
    const cb = lambda[b = Captured(3)]() -> i32 => b.v;
    const erased: func() -> i32 = cb;
    return base.v == 12 && erased() == 23;
}
comptime { if (!castCopies()) { compileError("copy via implicit cast"); } }

public func verify() -> bool {
    return assignments() == 0 && choose(true) == 3 && choose(false) == 34 && testCopies() && castCopies() && combine() == "BX" && append() == "BX";
}
