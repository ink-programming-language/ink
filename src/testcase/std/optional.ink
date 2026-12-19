#[noncopyable]
public struct Resource {
    var drops: *i32;

    public func __construct__(&self, drops: *i32) -> void {
        self.drops = drops;
    }

    func __deinit__(&self) -> void {
        *self.drops += 1;
    }
}

#[nonmovable, noncopyable]
public struct Pinned {
    public var id: i32;
}

func increment(calls: *i32) -> i32 {
    *calls += 1;
    return *calls;
}

comptime {
    var empty = optional[*i32]();
    const present = optional[*i32](nullptr);
    if (empty.hasValue() || !present.hasValue() || present.value() != nullptr) {
        compileError("an empty optional and a stored null pointer must be distinct");
    }
    var nested = optional[optional[*i32]](empty);
    if (!nested.hasValue() || nested.value().hasValue()) {
        compileError("nested optionals must keep independent states");
    }

    var selected = optional[type]();
    _ = selected.emplace(i32);
    const snapshot = selected;
    _ = selected.emplace(u8);
    if (selected.take() != u8 || selected.hasValue() || snapshot.value() != i32) {
        compileError("the copied type must survive replacement and extraction");
    }
    if (typeInfo(typeof(selected)).kind != TypeKind.Struct || !typeInfo(typeof(selected)).isComptimeOnly) {
        compileError("optional[type] must remain a compile-time struct even when empty");
    }

    var dst = optional[i32]();
    var src = optional[i32](i32.MIN);
    dst = src;
    if (dst.value() != i32.MIN) { compileError("copy into empty storage failed"); }
    _ = src.emplace(i32.MAX);
    dst = src;
    if (dst.value() != i32.MAX) { compileError("assignment to a live value failed"); }
    src.reset();
    dst = src;
    if (dst.hasValue()) { compileError("copying an empty value must reset the destination"); }

    var drops: i32 = 0;
    {
        var owner = optional[Resource]();
        if (isCopyConstructible(typeof(owner)) || isCopyAssignable(typeof(owner))) {
            compileError("a move-only resource must not acquire a copy protocol");
        }
        _ = owner.emplace(&drops);
        _ = owner.emplace(&drops);
        const resource = owner.take();
        owner.reset();
        if (drops != 1 || owner.hasValue()) { compileError("take must transfer ownership"); }
    }
    if (drops != 2) { compileError("each resource must be destroyed exactly once"); }

    var pinned = optional[Pinned]();
    if (isMovable(typeof(pinned))) { compileError("inactive fields still affect mobility"); }
    _ = pinned.emplace(cast[i32](42));
    if (pinned.value().id != 42) { compileError("in-place construction failed"); }
    pinned.reset();

    var calls: i32 = 0;
    const callback: func_ptr(i32) -> i32 = nullptr;
    if ((callback?.(increment(&calls)) orelse 7) != 7 || calls != 0) {
        compileError("a skipped call must not evaluate its argument");
    }
}
