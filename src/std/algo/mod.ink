// std.algo — Generic sorting, searching, partitioning, and sequence algorithms on slices.

from std.core import Ordering;
from std.collections import List;

// ============================================================================
// Comparison & predicate helpers
// ============================================================================

template[T: type] where (hasEq(T))
public func equal(a: slice[T], b: slice[T]) -> bool {
    return a.equals(b);
}

template[T: type] where (hasLt(T))
public func lexicographicalCompare(a: slice[T], b: slice[T]) -> Ordering {
    const minLen = if (a.len() < b.len()) a.len() else b.len();
    for (var i: usize = 0; i < minLen; i += 1) {
        if (a.getUnchecked(i) < b.getUnchecked(i)) {
            return Ordering.Less;
        }
        if (b.getUnchecked(i) < a.getUnchecked(i)) {
            return Ordering.Greater;
        }
    }
    if (a.len() < b.len()) { return Ordering.Less; }
    if (a.len() > b.len()) { return Ordering.Greater; }
    return Ordering.Equal;
}

template[T: type] where (hasLt(T))
public func isSorted(s: slice[T]) -> bool {
    const n = s.len();
    for (var i: usize = 1; i < n; i += 1) {
        if (s.getUnchecked(i) < s.getUnchecked(i - 1)) {
            return false;
        }
    }
    return true;
}

template[T: type] where (!typeInfo(T).isComptimeOnly)
public func isSortedBy(s: slice[T], cmp: func(&const T, &const T) -> Ordering) -> bool {
    const n = s.len();
    for (var i: usize = 1; i < n; i += 1) {
        if (cmp(s.getUnchecked(i), s.getUnchecked(i - 1)) == Ordering.Less) {
            return false;
        }
    }
    return true;
}

template[T: type] where (hasLt(T))
public func minElement(s: slice[T]) -> optional[usize] {
    const n = s.len();
    if (n == 0) {
        return optional[usize]();
    }
    var best: usize = 0;
    for (var i: usize = 1; i < n; i += 1) {
        if (s.getUnchecked(i) < s.getUnchecked(best)) {
            best = i;
        }
    }
    return optional[usize](best);
}

template[T: type] where (hasLt(T))
public func maxElement(s: slice[T]) -> optional[usize] {
    const n = s.len();
    if (n == 0) {
        return optional[usize]();
    }
    var best: usize = 0;
    for (var i: usize = 1; i < n; i += 1) {
        if (s.getUnchecked(best) < s.getUnchecked(i)) {
            best = i;
        }
    }
    return optional[usize](best);
}

// ============================================================================
// Binary search bounds
// ============================================================================

template[T: type] where (hasLt(T))
public func lowerBound(s: slice[T], value: &const T) -> usize {
    var lo: usize = 0;
    var hi = s.len();
    while (lo < hi) {
        const mid = lo + (hi - lo) / 2;
        if (s.getUnchecked(mid) < value) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

template[T: type] where (hasLt(T))
public func upperBound(s: slice[T], value: &const T) -> usize {
    var lo: usize = 0;
    var hi = s.len();
    while (lo < hi) {
        const mid = lo + (hi - lo) / 2;
        if (value < s.getUnchecked(mid)) {
            hi = mid;
        } else {
            lo = mid + 1;
        }
    }
    return lo;
}

template[T: type] where (hasLt(T))
public func binarySearch(s: slice[T], value: &const T) -> optional[usize] {
    const idx = lowerBound[T](s, value);
    if (idx < s.len() && !(value < s.getUnchecked(idx))) {
        return optional[usize](idx);
    }
    return optional[usize]();
}

// ============================================================================
// Mutation algorithms: reverse, rotate, partition, nthElement
// ============================================================================

template[T: type] where (isMovable(T))
public func reverse(s: mut_slice[T]) -> void {
    const n = s.len();
    if (n <= 1) {
        return;
    }
    var lo: usize = 0;
    var hi: usize = n - 1;
    while (lo < hi) {
        swap(s.getUnchecked(lo), s.getUnchecked(hi));
        lo += 1;
        hi -= 1;
    }
}

template[T: type] where (isMovable(T))
public func rotateLeft(s: mut_slice[T], mid: usize) -> void {
    const n = s.len();
    if (n <= 1) {
        return;
    }
    const k = mid % n;
    if (k == 0) {
        return;
    }
    reverse[T](s[0..k]);
    reverse[T](s[k..n]);
    reverse[T](s);
}

template[T: type] where (isMovable(T))
public func rotateRight(s: mut_slice[T], k: usize) -> void {
    const n = s.len();
    if (n <= 1) {
        return;
    }
    const shift = k % n;
    if (shift == 0) {
        return;
    }
    rotateLeft[T](s, n - shift);
}

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
public func partition(s: mut_slice[T], pred: func(&const T) -> bool) -> usize {
    const n = s.len();
    var w: usize = 0;
    for (var i: usize = 0; i < n; i += 1) {
        if (pred(s.getUnchecked(i))) {
            if (i != w) {
                swap(s.getUnchecked(i), s.getUnchecked(w));
            }
            w += 1;
        }
    }
    return w;
}

template[T: type] where (isMovable(T) && hasLt(T))
public func nthElement(s: mut_slice[T], nth: usize) -> void {
    const n = s.len();
    if (nth >= n || n <= 1) {
        return;
    }
    var lo: usize = 0;
    var hi: usize = n;
    while (hi - lo > 1) {
        const mid = lo + (hi - lo) / 2;
        const last = hi - 1;
        if (s.getUnchecked(mid) < s.getUnchecked(lo)) { swap(s.getUnchecked(mid), s.getUnchecked(lo)); }
        if (s.getUnchecked(last) < s.getUnchecked(lo)) { swap(s.getUnchecked(last), s.getUnchecked(lo)); }
        if (s.getUnchecked(last) < s.getUnchecked(mid)) { swap(s.getUnchecked(last), s.getUnchecked(mid)); }
        swap(s.getUnchecked(mid), s.getUnchecked(last));
        var store = lo;
        for (var i = lo; i < last; i += 1) {
            if (s.getUnchecked(i) < s.getUnchecked(last)) {
                swap(s.getUnchecked(i), s.getUnchecked(store));
                store += 1;
            }
        }
        swap(s.getUnchecked(store), s.getUnchecked(last));
        if (nth == store) {
            return;
        }
        if (nth < store) {
            hi = store;
        } else {
            lo = store + 1;
        }
    }
}

// ============================================================================
// Introsort (Quicksort + Heapsort fallback + Insertion sort) — guaranteed O(n log n)
// ============================================================================

template[T: type] where (isMovable(T) && hasLt(T))
private func siftDownRange(s: mut_slice[T], lo: usize, start: usize, end: usize) -> void {
    var root = start;
    while (true) {
        const left = lo + (root - lo) * 2 + 1;
        if (left >= end) {
            break;
        }
        var largest = root;
        if (s.getUnchecked(largest) < s.getUnchecked(left)) {
            largest = left;
        }
        const right = left + 1;
        if (right < end && s.getUnchecked(largest) < s.getUnchecked(right)) {
            largest = right;
        }
        if (largest == root) {
            break;
        }
        swap(s.getUnchecked(root), s.getUnchecked(largest));
        root = largest;
    }
}

template[T: type] where (isMovable(T) && hasLt(T))
private func heapSortRange(s: mut_slice[T], lo: usize, hi: usize) -> void {
    const count = hi - lo;
    if (count <= 1) {
        return;
    }
    var i = count / 2;
    while (i > 0) {
        i -= 1;
        siftDownRange[T](s, lo, lo + i, hi);
    }
    var end = hi;
    while (end > lo + 1) {
        end -= 1;
        swap(s.getUnchecked(lo), s.getUnchecked(end));
        siftDownRange[T](s, lo, lo, end);
    }
}

template[T: type] where (isMovable(T) && hasLt(T))
private func introSortLoop(s: mut_slice[T], lo: usize, hi: usize, depthLimit: u32) -> void {
    var left = lo;
    var right = hi;
    var depth = depthLimit;
    while (right - left > 16) {
        if (depth == 0) {
            heapSortRange[T](s, left, right);
            return;
        }
        depth -= 1;
        const mid = left + (right - left) / 2;
        const last = right - 1;
        if (s.getUnchecked(mid) < s.getUnchecked(left)) { swap(s.getUnchecked(mid), s.getUnchecked(left)); }
        if (s.getUnchecked(last) < s.getUnchecked(left)) { swap(s.getUnchecked(last), s.getUnchecked(left)); }
        if (s.getUnchecked(last) < s.getUnchecked(mid)) { swap(s.getUnchecked(last), s.getUnchecked(mid)); }
        swap(s.getUnchecked(mid), s.getUnchecked(last));
        var store = left;
        for (var i = left; i < last; i += 1) {
            if (s.getUnchecked(i) < s.getUnchecked(last)) {
                swap(s.getUnchecked(i), s.getUnchecked(store));
                store += 1;
            }
        }
        swap(s.getUnchecked(store), s.getUnchecked(last));
        // Recurse on smaller partition to bound stack depth.
        if (store - left < right - (store + 1)) {
            introSortLoop[T](s, left, store, depth);
            left = store + 1;
        } else {
            introSortLoop[T](s, store + 1, right, depth);
            right = store;
        }
    }
    var i = left + 1;
    while (i < right) {
        var j = i;
        while (j > left && s.getUnchecked(j) < s.getUnchecked(j - 1)) {
            swap(s.getUnchecked(j), s.getUnchecked(j - 1));
            j -= 1;
        }
        i += 1;
    }
}

private func maxDepthForLen(n: usize) -> u32 {
    var d: u32 = 0;
    var x = n;
    while (x > 1) {
        x = x >> 1;
        d += 1;
    }
    return d * 2;
}

template[T: type] where (isMovable(T) && hasLt(T))
public func sort(s: mut_slice[T]) -> void {
    const n = s.len();
    if (n <= 1) {
        return;
    }
    introSortLoop[T](s, 0, n, maxDepthForLen(n));
}

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
private func siftDownByRange(s: mut_slice[T], lo: usize, start: usize, end: usize, cmp: func(&const T, &const T) -> Ordering) -> void {
    var root = start;
    while (true) {
        const left = lo + (root - lo) * 2 + 1;
        if (left >= end) {
            break;
        }
        var largest = root;
        if (cmp(s.getUnchecked(largest), s.getUnchecked(left)) == Ordering.Less) {
            largest = left;
        }
        const right = left + 1;
        if (right < end && cmp(s.getUnchecked(largest), s.getUnchecked(right)) == Ordering.Less) {
            largest = right;
        }
        if (largest == root) {
            break;
        }
        swap(s.getUnchecked(root), s.getUnchecked(largest));
        root = largest;
    }
}

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
private func heapSortByRange(s: mut_slice[T], lo: usize, hi: usize, cmp: func(&const T, &const T) -> Ordering) -> void {
    const count = hi - lo;
    if (count <= 1) {
        return;
    }
    var i = count / 2;
    while (i > 0) {
        i -= 1;
        siftDownByRange[T](s, lo, lo + i, hi, cmp);
    }
    var end = hi;
    while (end > lo + 1) {
        end -= 1;
        swap(s.getUnchecked(lo), s.getUnchecked(end));
        siftDownByRange[T](s, lo, lo, end, cmp);
    }
}

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
private func introSortByLoop(s: mut_slice[T], lo: usize, hi: usize, depthLimit: u32, cmp: func(&const T, &const T) -> Ordering) -> void {
    var left = lo;
    var right = hi;
    var depth = depthLimit;
    while (right - left > 16) {
        if (depth == 0) {
            heapSortByRange[T](s, left, right, cmp);
            return;
        }
        depth -= 1;
        const mid = left + (right - left) / 2;
        const last = right - 1;
        swap(s.getUnchecked(mid), s.getUnchecked(last));
        var store = left;
        for (var i = left; i < last; i += 1) {
            if (cmp(s.getUnchecked(i), s.getUnchecked(last)) == Ordering.Less) {
                swap(s.getUnchecked(i), s.getUnchecked(store));
                store += 1;
            }
        }
        swap(s.getUnchecked(store), s.getUnchecked(last));
        if (store - left < right - (store + 1)) {
            introSortByLoop[T](s, left, store, depth, cmp);
            left = store + 1;
        } else {
            introSortByLoop[T](s, store + 1, right, depth, cmp);
            right = store;
        }
    }
    var i = left + 1;
    while (i < right) {
        var j = i;
        while (j > left && cmp(s.getUnchecked(j), s.getUnchecked(j - 1)) == Ordering.Less) {
            swap(s.getUnchecked(j), s.getUnchecked(j - 1));
            j -= 1;
        }
        i += 1;
    }
}

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
public func sortBy(s: mut_slice[T], cmp: func(&const T, &const T) -> Ordering) -> void {
    const n = s.len();
    if (n <= 1) {
        return;
    }
    introSortByLoop[T](s, 0, n, maxDepthForLen(n), cmp);
}

// ============================================================================
// Stable Merge Sort (O(n log n), preserves equal-element relative order)
// ============================================================================

template[T: type] where (isCopyConstructible(T) && hasLt(T))
private func mergeSortRange(s: mut_slice[T], lo: usize, hi: usize, scratch: &List[T]) -> void {
    if (hi - lo <= 16) {
        var i = lo + 1;
        while (i < hi) {
            var j = i;
            while (j > lo && s.getUnchecked(j) < s.getUnchecked(j - 1)) {
                swap(s.getUnchecked(j), s.getUnchecked(j - 1));
                j -= 1;
            }
            i += 1;
        }
        return;
    }
    const mid = lo + (hi - lo) / 2;
    mergeSortRange[T](s, lo, mid, scratch);
    mergeSortRange[T](s, mid, hi, scratch);
    if (!(s.getUnchecked(mid) < s.getUnchecked(mid - 1))) {
        return;
    }
    scratch.clear();
    var l = lo;
    var r = mid;
    while (l < mid && r < hi) {
        if (s.getUnchecked(r) < s.getUnchecked(l)) {
            scratch.push(s.getUnchecked(r));
            r += 1;
        } else {
            scratch.push(s.getUnchecked(l));
            l += 1;
        }
    }
    while (l < mid) {
        scratch.push(s.getUnchecked(l));
        l += 1;
    }
    while (r < hi) {
        scratch.push(s.getUnchecked(r));
        r += 1;
    }
    for (var k: usize = 0; k < scratch.len(); k += 1) {
        s.getUnchecked(lo + k) = scratch[k];
    }
}

template[T: type] where (isCopyConstructible(T) && hasLt(T))
public func stableSort(s: mut_slice[T]) -> void {
    const n = s.len();
    if (n <= 1) {
        return;
    }
    var scratch = List[T].withCapacity(n);
    mergeSortRange[T](s, 0, n, scratch);
}

template[T: type] where (isCopyConstructible(T) && !typeInfo(T).isComptimeOnly)
private func mergeSortByRange(s: mut_slice[T], lo: usize, hi: usize, scratch: &List[T], cmp: func(&const T, &const T) -> Ordering) -> void {
    if (hi - lo <= 16) {
        var i = lo + 1;
        while (i < hi) {
            var j = i;
            while (j > lo && cmp(s.getUnchecked(j), s.getUnchecked(j - 1)) == Ordering.Less) {
                swap(s.getUnchecked(j), s.getUnchecked(j - 1));
                j -= 1;
            }
            i += 1;
        }
        return;
    }
    const mid = lo + (hi - lo) / 2;
    mergeSortByRange[T](s, lo, mid, scratch, cmp);
    mergeSortByRange[T](s, mid, hi, scratch, cmp);
    scratch.clear();
    var l = lo;
    var r = mid;
    while (l < mid && r < hi) {
        if (cmp(s.getUnchecked(r), s.getUnchecked(l)) == Ordering.Less) {
            scratch.push(s.getUnchecked(r));
            r += 1;
        } else {
            scratch.push(s.getUnchecked(l));
            l += 1;
        }
    }
    while (l < mid) {
        scratch.push(s.getUnchecked(l));
        l += 1;
    }
    while (r < hi) {
        scratch.push(s.getUnchecked(r));
        r += 1;
    }
    for (var k: usize = 0; k < scratch.len(); k += 1) {
        s.getUnchecked(lo + k) = scratch[k];
    }
}

template[T: type] where (isCopyConstructible(T) && !typeInfo(T).isComptimeOnly)
public func stableSortBy(s: mut_slice[T], cmp: func(&const T, &const T) -> Ordering) -> void {
    const n = s.len();
    if (n <= 1) {
        return;
    }
    var scratch = List[T].withCapacity(n);
    mergeSortByRange[T](s, 0, n, scratch, cmp);
}
