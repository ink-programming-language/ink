// Runtime counterpart of src/testcase/std/optional.ink for Stage 5.5 semantic check and Stage 6.6 native linking.
// Excludes comptime-only scenarios (optional[type], typeInfo) per ct-only-types and exports C-ABI entry points per ffi-link-symbol.
//
// Expected Stage 6.6 native return values & cleanup invariants:
//   - ink_opt_empty_vs_null_ptr()         == 1   (empty vs stored nullptr distinct; nested optional states independent)
//   - ink_opt_copy_assign_matrix()        == 1   (all 4 empty/engaged copy-assignment cases + engaged->engaged pointer stability)
//   - ink_opt_move_assign_matrix()        == 3   (all 4 empty/engaged move-assignment cases; Resource drops: 1 on engaged->empty, 2 on engaged->engaged live-target update, total 3 on scope exit)
//   - ink_opt_resource_lifecycle()        == 2   (emplace x2 + move-assign + take -> drops == 1; after scope exit -> drops == 2)
//   - ink_opt_pinned_and_copy_only()      == 141 (Pinned emplace(42) + CopyOnlyPinned copy(99) == 141)
//   - ink_opt_null_callback_short_circuit == 7   (null func_ptr optional call skips arg evaluation; calls == 0; orelse returns 7)

#[noncopyable]
public struct Resource {
    public var id: i32;
    var drops: *i32;

    public func __construct__(&self, id: i32, drops: *i32) -> void {
        self.id = id;
        self.drops = drops;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        self.id = other.id;
        swap(self.drops, other.drops);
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

#[abi("C")]
#[linkExport]
public func ink_opt_empty_vs_null_ptr() -> i32 {
    var empty = optional[*i32]();
    const present = optional[*i32](nullptr);
    if (empty.hasValue() || !present.hasValue() || present.value() != nullptr) {
        return -1;
    }
    var nested = optional[optional[*i32]](empty);
    if (!nested.hasValue() || nested.value().hasValue()) {
        return -2;
    }
    return 1;
}

#[abi("C")]
#[linkExport]
public func ink_opt_copy_assign_matrix() -> i32 {
    var dst = optional[i32]();
    var src = optional[i32]();

    // Case 1: empty <- empty
    dst = src;
    if (dst.hasValue()) {
        return -1;
    }

    // Case 2: empty <- engaged
    _ = src.emplace(i32.MIN);
    dst = src;
    if (!dst.hasValue() || dst.value() != i32.MIN) {
        return -2;
    }

    // Case 3: engaged <- engaged (must update payload in place so existing pointer observes the new value)
    const livePtr = dst.asPtr();
    if (livePtr == nullptr || *livePtr != i32.MIN) {
        return -3;
    }
    _ = src.emplace(i32.MAX);
    dst = src;
    if (!dst.hasValue() || dst.value() != i32.MAX || *livePtr != i32.MAX) {
        return -4;
    }

    // Case 4: engaged <- empty
    src.reset();
    dst = src;
    if (dst.hasValue() || dst.asPtr() != nullptr) {
        return -5;
    }
    return 1;
}

#[abi("C")]
#[linkExport]
public func ink_opt_move_assign_matrix() -> i32 {
    var drops: i32 = 0;
    {
        var dst = optional[Resource]();
        var src = optional[Resource]();

        // Case 1: empty <- empty
        dst = move(src);
        if (dst.hasValue() || drops != 0) {
            return -1;
        }

        // Case 2: empty <- engaged
        src = optional[Resource]();
        _ = src.emplace(cast[i32](10), &drops);
        dst = move(src);
        if (!dst.hasValue() || dst.value().id != 10 || drops != 0) {
            return -2;
        }

        // Case 3: engaged <- engaged preserves dst payload address via in-place move assignment
        const livePtr = dst.asPtr();
        if (livePtr == nullptr || livePtr->id != 10) {
            return -3;
        }
        src = optional[Resource]();
        _ = src.emplace(cast[i32](20), &drops);
        dst = move(src);
        if (!dst.hasValue() || dst.value().id != 20 || livePtr->id != 20 || drops != 1) {
            return -4;
        }

        // Case 4: engaged <- empty drops dst payload
        src = optional[Resource]();
        dst = move(src);
        if (dst.hasValue() || drops != 2) {
            return -5;
        }

        // Re-engage once more to confirm scope-exit drop brings total to 3.
        _ = dst.emplace(cast[i32](30), &drops);
    }
    return drops;
}

#[abi("C")]
#[linkExport]
public func ink_opt_resource_lifecycle() -> i32 {
    var drops: i32 = 0;
    {
        var owner = optional[Resource]();
        if (owner.asPtr() != nullptr || owner.asMutPtr() != nullptr) {
            return -1;
        }
        _ = owner.emplace(cast[i32](1), &drops);
        if (owner.asPtr() == nullptr || owner.asMutPtr() == nullptr) {
            return -2;
        }
        _ = owner.emplace(cast[i32](2), &drops);
        var movedTarget = optional[Resource]();
        movedTarget = move(owner);
        const resource = movedTarget.take();
        movedTarget.reset();
        if (drops != 1 || movedTarget.hasValue() || resource.id != 2) {
            return -3;
        }
    }
    return drops;
}

#[abi("C")]
#[linkExport]
public func ink_opt_pinned_and_copy_only() -> i32 {
    var pinned = optional[Pinned]();
    _ = pinned.emplace(cast[i32](42));
    const pinnedVal = pinned.value().id;
    pinned.reset();

    const copySrc = CopyOnlyPinned(cast[i32](99));
    const copiedOpt = optional[CopyOnlyPinned](copySrc);
    if (!copiedOpt.hasValue()) {
        return -1;
    }
    return pinnedVal + copiedOpt.value().id;
}

#[abi("C")]
#[linkExport]
public func ink_opt_null_callback_short_circuit() -> i32 {
    var calls: i32 = 0;
    const callback: func_ptr(i32) -> i32 = nullptr;
    const res = callback?.(increment(&calls)) orelse 7;
    if (calls != 0) {
        return -1;
    }
    return res;
}
