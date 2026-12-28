struct Node {
    public var p: *const Self;
    public func __construct__(&self) -> void { self.p = nullptr; }
    public func __init__(&self) -> void { self.p = &self; }
    public func __copy__(&const self) -> Self { return Node(); }
}
struct Outer { public var n: Node; }
struct Data {
    public var v: i32;
    public func __init__(&self) -> void { self.v += 10; }
    public func __copy__(&const self) -> Self { return Data(self.v); }
}
func make() -> Node { return Node(); }
func check() -> bool {
    const x = Outer(Node()); const y = x;
    if (y.n.p != &y.n) { return false; }
    const a: array[Data, 1] = [Data(3)];
    const b: array[Data, 2] = [a..., a[0]];
    if (a[0].v != 13 || b[0].v != 23 || b[1].v != 23) { return false; }
    const matrix: array[array[i32, 2], 1] = [[3, 4]];
    const slices: array[slice[i32], 1] = [matrix...];
    return slices[0][1] == 4;
}
public func verify() -> bool {
    if (!check()) { return false; }
    const buf = allocBuffer[Node](1);
    const p = new[buf.asMutPtr()] Node(make());
    if (p->p != p) { return false; }
    p->__deinit__();
    freeBuffer[Node](buf);
    const rows = allocArray[array[i32, 2]](2);
    if (rows[1][1] != 0) { return false; }
    freeArray(rows);
    const nodes = allocArray[array[Node, 2]](3);
    if (nodes[2][1].p != &nodes[2][1]) { return false; }
    freeArray(nodes);
    const empty = allocArray[array[i32, 0]](1);
    freeArray(empty);
    return true;
}
comptime { if (!verify()) { compileError("construction, final address or spread"); } }
