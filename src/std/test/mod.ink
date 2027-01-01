// std.test — Formal test assertion helpers for #[test] unit and integration suites.

from std.core import Result;
from std.debug import panic;
from std.fmt import format;
from std.math import approxEq;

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

template[T: type]
public func assertSome(opt: &const optional[T], msg: &const string = "expected optional to have value") -> void {
    if (!opt.hasValue()) {
        panic("assertSome failed: " + msg);
    }
}

template[T: type]
public func assertNone(opt: &const optional[T], msg: &const string = "expected optional to be empty") -> void {
    if (opt.hasValue()) {
        panic("assertNone failed: " + msg);
    }
}

template[T: type, E: type]
public func assertOk(res: &const Result[T, E], msg: &const string = "expected Result.ok") -> void {
    if (!res.isOk()) {
        panic("assertOk failed: " + msg);
    }
}

template[T: type, E: type]
public func assertErr(res: &const Result[T, E], msg: &const string = "expected Result.err") -> void {
    if (!res.isErr()) {
        panic("assertErr failed: " + msg);
    }
}

public func assertContains(haystack: &const string, needle: &const string, msg: &const string = "") -> void {
    if (!(needle in haystack)) {
        failDetail(format("assertContains failed: {:?} does not contain {:?}", haystack, needle), msg);
    }
}
