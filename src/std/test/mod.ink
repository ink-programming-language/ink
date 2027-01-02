// std.test — Formal test assertion helpers for #[test] unit and integration suites.

from std.atomic import Atomic, MemoryOrder, atomicThreadFence;
from std.core import Result;
from std.debug import panic;
from std.fmt import format;
from std.math import approxEq, approxEqF32;

#[noreturn]
private func failDetail(detail: &const string, msg: &const string) -> void {
    if (msg.isEmpty()) {
        panic(detail);
    }
    panic(detail + " (" + msg + ")");
}

#[noreturn]
public func fail(msg: &const string) -> void {
    panic("test failed: " + msg);
}

public func assert(cond: bool, msg: &const string = "assertion failed") -> void {
    if (!cond) {
        panic("test assertion failed: " + msg);
    }
}

public func assertTrue(cond: bool, msg: &const string = "") -> void {
    if (!cond) {
        failDetail("assertTrue failed: expected true, got false", msg);
    }
}

public func assertFalse(cond: bool, msg: &const string = "") -> void {
    if (cond) {
        failDetail("assertFalse failed: expected false, got true", msg);
    }
}

template[T: type] where (hasEq(T))
public func assertEq(left: &const T, right: &const T, msg: &const string = "") -> void {
    if (left != right) {
        failDetail(format("assertEq failed: left = {:?}, right = {:?}", left, right), msg);
    }
}

template[T: type] where (hasEq(T))
public func assertNe(left: &const T, right: &const T, msg: &const string = "") -> void {
    if (left == right) {
        failDetail(format("assertNe failed: both sides equal {:?}", left), msg);
    }
}

template[T: type] where (hasLt(T))
public func assertLt(left: &const T, right: &const T, msg: &const string = "") -> void {
    if (!(left < right)) {
        failDetail(format("assertLt failed: expected {:?} < {:?}", left, right), msg);
    }
}

template[T: type] where (hasLe(T))
public func assertLe(left: &const T, right: &const T, msg: &const string = "") -> void {
    if (!(left <= right)) {
        failDetail(format("assertLe failed: expected {:?} <= {:?}", left, right), msg);
    }
}

template[T: type] where (hasGt(T))
public func assertGt(left: &const T, right: &const T, msg: &const string = "") -> void {
    if (!(left > right)) {
        failDetail(format("assertGt failed: expected {:?} > {:?}", left, right), msg);
    }
}

template[T: type] where (hasGe(T))
public func assertGe(left: &const T, right: &const T, msg: &const string = "") -> void {
    if (!(left >= right)) {
        failDetail(format("assertGe failed: expected {:?} >= {:?}", left, right), msg);
    }
}

public func assertApproxEq(left: f64, right: f64, epsilon: f64 = 1e-9, msg: &const string = "") -> void {
    if (!approxEq(left, right, epsilon)) {
        failDetail(format("assertApproxEq failed: left = {}, right = {}, eps = {}", left, right, epsilon), msg);
    }
}

public func assertApproxEqF32(left: f32, right: f32, epsilon: f32 = 1e-5, msg: &const string = "") -> void {
    if (!approxEqF32(left, right, epsilon)) {
        failDetail(format("assertApproxEqF32 failed: left = {}, right = {}, eps = {}", left, right, epsilon), msg);
    }
}

template[T: type] where (hasEq(T))
public func assertSliceEq(left: slice[T], right: slice[T], msg: &const string = "") -> void {
    if (left.len() != right.len()) {
        failDetail(format("assertSliceEq failed: length mismatch (left = {}, right = {})", left.len(), right.len()), msg);
    }
    for (var i: usize = 0; i < left.len(); i += 1) {
        if (left[i] != right[i]) {
            failDetail(format("assertSliceEq failed at index {}: left = {:?}, right = {:?}", i, left[i], right[i]), msg);
        }
    }
}

template[T: type]
public func assertSome(opt: &const optional[T], msg: &const string = "") -> void {
    if (!opt.hasValue()) {
        failDetail("assertSome failed: expected Some(...), got None", msg);
    }
}

template[T: type]
public func assertNone(opt: &const optional[T], msg: &const string = "") -> void {
    if (opt.hasValue()) {
        failDetail(format("assertNone failed: expected None, got Some({:?})", opt.value()), msg);
    }
}

template[T: type, E: type]
public func assertOk(res: &const Result[T, E], msg: &const string = "") -> void {
    if (!res.isOk()) {
        failDetail(format("assertOk failed: expected Ok, got Err({:?})", res.error()), msg);
    }
}

template[T: type, E: type]
public func assertErr(res: &const Result[T, E], msg: &const string = "") -> void {
    if (!res.isErr()) {
        failDetail(format("assertErr failed: expected Err, got Ok({:?})", res.value()), msg);
    }
}

public func assertContains(haystack: &const string, needle: &const string, msg: &const string = "") -> void {
    if (!(needle in haystack)) {
        failDetail(format("assertContains failed: {:?} does not contain {:?}", haystack, needle), msg);
    }
}

public func assertStartsWith(haystack: &const string, prefix: &const string, msg: &const string = "") -> void {
    if (!haystack.startsWith(prefix)) {
        failDetail(format("assertStartsWith failed: {:?} does not start with {:?}", haystack, prefix), msg);
    }
}

public func assertEndsWith(haystack: &const string, suffix: &const string, msg: &const string = "") -> void {
    if (!haystack.endsWith(suffix)) {
        failDetail(format("assertEndsWith failed: {:?} does not end with {:?}", haystack, suffix), msg);
    }
}

private const blackBoxSink: Atomic[usize] = Atomic[usize](0);

#[inline("never")]
private func blackBoxBarrier(ptr: *const u8) -> void {
    blackBoxSink.store(ptrAddr(ptr), MemoryOrder.Release);
    atomicThreadFence(MemoryOrder.SeqCst);
}

// Optimizer barrier for benchmarks: prevents constant-folding or dead-code elimination of `value`.
template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
public func blackBox(value: T) -> T {
    var slot = move(value);
    blackBoxBarrier(ptrCast[*const u8](addrOf(slot)));
    return move(slot);
}
