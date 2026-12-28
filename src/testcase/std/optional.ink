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

#[nonmovable]
public struct CopyOnlyPinned {
    public var id: i32;

    public func __copy__(&const self) -> Self {
        return CopyOnlyPinned(self.id);
    }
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
        if (owner.asPtr() != nullptr || owner.asMutPtr() != nullptr) {
            compileError("empty optional pointers must be null");
        }
        _ = owner.emplace(&drops);
        if (owner.asPtr() == nullptr || owner.asMutPtr() == nullptr) {
            compileError("engaged optional pointers must be non-null");
        }
        _ = owner.emplace(&drops);
        var movedTarget: optional[Resource];
        movedTarget = move(owner);
        const resource = movedTarget.take();
        movedTarget.reset();
        if (drops != 1 || movedTarget.hasValue()) { compileError("take must transfer ownership"); }
    }
    if (drops != 2) { compileError("each resource must be destroyed exactly once"); }

    var pinned = optional[Pinned]();
    if (isMovable(typeof(pinned))) { compileError("inactive fields still affect mobility"); }
    _ = pinned.emplace(cast[i32](42));
    if (pinned.value().id != 42) { compileError("in-place construction failed"); }
    pinned.reset();

    var copyOnly = optional[CopyOnlyPinned]();
    if (isMovable(typeof(copyOnly)) || !isCopyConstructible(typeof(copyOnly))) {
        compileError("nonmovable copyable T must yield nonmovable copyable optional[T]");
    }
    const copySrc = CopyOnlyPinned(cast[i32](99));
    const copiedOpt = optional[CopyOnlyPinned](copySrc);
    if (!copiedOpt.hasValue() || copiedOpt.value().id != 99) {
        compileError("copy-constructing optional of nonmovable copyable T failed");
    }

    var calls: i32 = 0;
    const callback: func_ptr(i32) -> i32 = nullptr;
    if ((callback?.(increment(&calls)) orelse 7) != 7 || calls != 0) {
        compileError("a skipped call must not evaluate its argument");
    }
}
