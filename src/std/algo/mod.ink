// std.algo — Generic sorting, searching, partitioning, and sequence algorithms on slices.
// Zero dependency on std.collections; supports move-only types for both sort and stableSort.

from std.core import Ordering, Result;

// ============================================================================
// Internal comparator adapters (zero overhead for default < ordering)
// ============================================================================

template[T: type] where (hasLt(T))
private struct LessComparator {
    public func __construct__(&self) -> void {}

    public func isLess(&const self, a: &const T, b: &const T) -> bool {
        return a < b;
    }

    public func compare(&const self, a: &const T, b: &const T) -> Ordering {
        if (a < b) { return Ordering.Less; }
        if (b < a) { return Ordering.Greater; }
        return Ordering.Equal;
    }
}

template[T: type] where (!typeInfo(T).isComptimeOnly)
private struct FnComparator {
    public var cmp: func(&const T, &const T) -> Ordering;

    public func __construct__(&self, cmp: func(&const T, &const T) -> Ordering) -> void {
        self.cmp = move(cmp);
    }

    public func isLess(&const self, a: &const T, b: &const T) -> bool {
        return (self.cmp)(a, b) == Ordering.Less;
    }

    public func compare(&const self, a: &const T, b: &const T) -> Ordering {
        return (self.cmp)(a, b);
    }
}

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
// Binary search bounds (aligned with slice.binarySearch -> Result[usize, usize])
// ============================================================================

template[T: type] where (hasLt(T))
public func lowerBound(s: slice[T], value: &const T) -> usize {
    var lo: usize = 0;
    var hi = s.len();
    while (lo < hi) {
        const mid = lo + ((hi - lo) >> 1);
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
        const mid = lo + ((hi - lo) >> 1);
        if (value < s.getUnchecked(mid)) {
            hi = mid;
        } else {
            lo = mid + 1;
        }
    }
    return lo;
}

template[T: type] where (hasLt(T))
public func binarySearch(s: slice[T], value: &const T) -> Result[usize, usize] {
    const idx = lowerBound[T](s, value);
    if (idx < s.len() && !(value < s.getUnchecked(idx))) {
        comptime if (hasEq(T)) ${
            if (s.getUnchecked(idx) == value) {
                return Result[usize, usize].ok(idx);
            }
            return Result[usize, usize].err(idx);
        } else ${
            return Result[usize, usize].ok(idx);
        }
    }
    return Result[usize, usize].err(idx);
}

template[T: type] where (!typeInfo(T).isComptimeOnly)
public func binarySearchBy(s: slice[T], probe: func(&const T) -> Ordering) -> Result[usize, usize] {
    var lo: usize = 0;
    var hi = s.len();
    while (lo < hi) {
        const mid = lo + ((hi - lo) >> 1);
        const ord = probe(s.getUnchecked(mid));
        if (ord == Ordering.Less) {
            lo = mid + 1;
        } elif (ord == Ordering.Greater) {
            hi = mid;
        } else {
            return Result[usize, usize].ok(mid);
        }
    }
    return Result[usize, usize].err(lo);
}

// ============================================================================
// Mutation algorithms: reverse, rotate, partition, 3-way nthElement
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

// 3-way Dutch national flag partition on s[lo..hi) using median-of-3 pivot.
// Returns (ltEnd, gtStart) such that:
//   s[lo..ltEnd)    < pivot
//   s[ltEnd..gtStart) == pivot
//   s[gtStart..hi)  > pivot
template[T: type, C: type] where (isMovable(T))
private func partition3Way(s: mut_slice[T], lo: usize, hi: usize, cmp: &const C) -> tuple[usize, usize] {
    const mid = lo + ((hi - lo) >> 1);
    const last = hi - 1;
    if (cmp.isLess(s.getUnchecked(mid), s.getUnchecked(lo))) { swap(s.getUnchecked(mid), s.getUnchecked(lo)); }
    if (cmp.isLess(s.getUnchecked(last), s.getUnchecked(lo))) { swap(s.getUnchecked(last), s.getUnchecked(lo)); }
    if (cmp.isLess(s.getUnchecked(last), s.getUnchecked(mid))) { swap(s.getUnchecked(last), s.getUnchecked(mid)); }
    // Pivot now sits at `mid`; move it to `lo` as the reference equal element.
    swap(s.getUnchecked(lo), s.getUnchecked(mid));
    var lt = lo;
    var i = lo + 1;
    var gt = hi;
    while (i < gt) {
        const ord = cmp.compare(s.getUnchecked(i), s.getUnchecked(lt));
        if (ord == Ordering.Less) {
            swap(s.getUnchecked(lt), s.getUnchecked(i));
            lt += 1;
            i += 1;
        } elif (ord == Ordering.Greater) {
            gt -= 1;
            swap(s.getUnchecked(i), s.getUnchecked(gt));
        } else {
            i += 1;
        }
    }
    return (lt, gt);
}

template[T: type, C: type] where (isMovable(T))
private func nthElementImpl(s: mut_slice[T], nth: usize, cmp: &const C) -> void {
    const n = s.len();
    if (nth >= n || n <= 1) {
        return;
    }
    var lo: usize = 0;
    var hi: usize = n;
    while (hi - lo > 1) {
        const (lt, gt) = partition3Way[T, C](s, lo, hi, cmp);
        if (nth < lt) {
            hi = lt;
        } elif (nth >= gt) {
            lo = gt;
        } else {
            return;
        }
    }
}

template[T: type] where (isMovable(T) && hasLt(T))
public func nthElement(s: mut_slice[T], nth: usize) -> void {
    const cmp = LessComparator[T]();
    nthElementImpl[T, LessComparator[T]](s, nth, cmp);
}

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
public func nthElementBy(s: mut_slice[T], nth: usize, cmp: func(&const T, &const T) -> Ordering) -> void {
    const adapter = FnComparator[T](move(cmp));
    nthElementImpl[T, FnComparator[T]](s, nth, adapter);
}

// ============================================================================
// Unified 3-way Introsort (Quicksort + Heapsort fallback + Insertion sort)
// ============================================================================

template[T: type, C: type] where (isMovable(T))
private func insertionSortRange(s: mut_slice[T], lo: usize, hi: usize, cmp: &const C) -> void {
    var i = lo + 1;
    while (i < hi) {
        var j = i;
        while (j > lo && cmp.isLess(s.getUnchecked(j), s.getUnchecked(j - 1))) {
            swap(s.getUnchecked(j), s.getUnchecked(j - 1));
            j -= 1;
        }
        i += 1;
    }
}

template[T: type, C: type] where (isMovable(T))
private func siftDownRange(s: mut_slice[T], lo: usize, start: usize, end: usize, cmp: &const C) -> void {
    const count = end - lo;
    const half = count >> 1;
    var root = start;
    while (root - lo < half) {
        const left = lo + ((root - lo) << 1) + 1;
        var largest = root;
        if (cmp.isLess(s.getUnchecked(largest), s.getUnchecked(left))) {
            largest = left;
        }
        const right = left + 1;
        if (right < end && cmp.isLess(s.getUnchecked(largest), s.getUnchecked(right))) {
            largest = right;
        }
        if (largest == root) {
            break;
        }
        swap(s.getUnchecked(root), s.getUnchecked(largest));
        root = largest;
    }
}

template[T: type, C: type] where (isMovable(T))
private func heapSortRange(s: mut_slice[T], lo: usize, hi: usize, cmp: &const C) -> void {
    const count = hi - lo;
    if (count <= 1) {
        return;
    }
    var i = count >> 1;
    while (i > 0) {
        i -= 1;
        siftDownRange[T, C](s, lo, lo + i, hi, cmp);
    }
    var end = hi;
    while (end > lo + 1) {
        end -= 1;
        swap(s.getUnchecked(lo), s.getUnchecked(end));
        siftDownRange[T, C](s, lo, lo, end, cmp);
    }
}

template[T: type, C: type] where (isMovable(T))
private func introSortLoop(s: mut_slice[T], lo: usize, hi: usize, depthLimit: u32, cmp: &const C) -> void {
    var left = lo;
    var right = hi;
    var depth = depthLimit;
    while (right - left > 16) {
        if (depth == 0) {
            heapSortRange[T, C](s, left, right, cmp);
            return;
        }
        depth -= 1;
        const (lt, gt) = partition3Way[T, C](s, left, right, cmp);
        // Recurse on smaller non-equal partition to bound stack depth to O(log n).
        if (lt - left < right - gt) {
            if (lt - left > 1) {
                introSortLoop[T, C](s, left, lt, depth, cmp);
            }
            left = gt;
        } else {
            if (right - gt > 1) {
                introSortLoop[T, C](s, gt, right, depth, cmp);
            }
            right = lt;
        }
    }
    if (right - left > 1) {
        insertionSortRange[T, C](s, left, right, cmp);
    }
}

private func maxDepthForLen(n: usize) -> u32 {
    if (n <= 1) {
        return 0;
    }
    return (usize.BITS - 1 - n.leadingZeros()) * 2;
}

template[T: type] where (isMovable(T) && hasLt(T))
public func sort(s: mut_slice[T]) -> void {
    const n = s.len();
    if (n <= 1) {
        return;
    }
    const cmp = LessComparator[T]();
    introSortLoop[T, LessComparator[T]](s, 0, n, maxDepthForLen(n), cmp);
}

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
public func sortBy(s: mut_slice[T], cmp: func(&const T, &const T) -> Ordering) -> void {
    const n = s.len();
    if (n <= 1) {
        return;
    }
    const adapter = FnComparator[T](move(cmp));
    introSortLoop[T, FnComparator[T]](s, 0, n, maxDepthForLen(n), adapter);
}

// ============================================================================
// Unified Stable Merge Sort (O(n log n), move-only safe, zero std.collections dep)
// ============================================================================

template[T: type] where (isMovable(T))
#[allow(manual_move)]
private func moveElem(src: *T, dst: *T) -> void {
    var val = move(*src);
    _ = new[dst] T(move(val));
}

template[T: type, C: type] where (isMovable(T))
private func mergeSortRange(s: mut_slice[T], lo: usize, hi: usize, scratch: *T, cmp: &const C) -> void {
    if (hi - lo <= 16) {
        insertionSortRange[T, C](s, lo, hi, cmp);
        return;
    }
    const mid = lo + ((hi - lo) >> 1);
    mergeSortRange[T, C](s, lo, mid, scratch, cmp);
    mergeSortRange[T, C](s, mid, hi, scratch, cmp);
    if (!cmp.isLess(s.getUnchecked(mid), s.getUnchecked(mid - 1))) {
        return;
    }
    const base = s.asMutPtr();
    var l = lo;
    var r = mid;
    var k: usize = 0;
    while (l < mid && r < hi) {
        if (cmp.isLess(s.getUnchecked(r), s.getUnchecked(l))) {
            moveElem[T](base.add(cast[isize](r)), scratch.add(cast[isize](k)));
            r += 1;
        } else {
            moveElem[T](base.add(cast[isize](l)), scratch.add(cast[isize](k)));
            l += 1;
        }
        k += 1;
    }
    while (l < mid) {
        moveElem[T](base.add(cast[isize](l)), scratch.add(cast[isize](k)));
        l += 1;
        k += 1;
    }
    while (r < hi) {
        moveElem[T](base.add(cast[isize](r)), scratch.add(cast[isize](k)));
        r += 1;
        k += 1;
    }
    for (var i: usize = 0; i < k; i += 1) {
        moveElem[T](scratch.add(cast[isize](i)), base.add(cast[isize](lo + i)));
    }
}

template[T: type] where (isMovable(T) && hasLt(T))
public func stableSort(s: mut_slice[T]) -> void {
    const n = s.len();
    if (n <= 1) {
        return;
    }
    const cmp = LessComparator[T]();
    if (n <= 16) {
        insertionSortRange[T, LessComparator[T]](s, 0, n, cmp);
        return;
    }
    const scratch = allocBuffer[T](n);
    mergeSortRange[T, LessComparator[T]](s, 0, n, scratch.asMutPtr(), cmp);
    freeBuffer[T](scratch);
}

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
public func stableSortBy(s: mut_slice[T], cmp: func(&const T, &const T) -> Ordering) -> void {
    const n = s.len();
    if (n <= 1) {
        return;
    }
    const adapter = FnComparator[T](move(cmp));
    if (n <= 16) {
        insertionSortRange[T, FnComparator[T]](s, 0, n, adapter);
        return;
    }
    const scratch = allocBuffer[T](n);
    mergeSortRange[T, FnComparator[T]](s, 0, n, scratch.asMutPtr(), adapter);
    freeBuffer[T](scratch);
}
