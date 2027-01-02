// std.algo — Generic sorting, searching, partitioning, and sequence algorithms on slices.
// Zero dependency on std.collections; supports move-only types for both sort and stableSort.

from std.core import Ordering, Result, compareBytes, copyNonOverlapping;

// ============================================================================
// Internal comparator adapters (zero overhead for default < ordering)
// ============================================================================

template[T: type] where (hasLt(T))
private struct LessComparator {
    public func __construct__(&self) -> void {}

    #[inline("always")]
    public func isLess(&const self, a: &const T, b: &const T) -> bool {
        return a < b;
    }

    #[inline("always")]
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
    comptime if (T == u8) ${
        if (minLen > 0) {
            const cmp = compareBytes(a.asPtr(), b.asPtr(), minLen);
            if (cmp < 0) { return Ordering.Less; }
            if (cmp > 0) { return Ordering.Greater; }
        }
    } else ${
        for (var i: usize = 0; i < minLen; i += 1) {
            if (a.getUnchecked(i) < b.getUnchecked(i)) {
                return Ordering.Less;
            }
            if (b.getUnchecked(i) < a.getUnchecked(i)) {
                return Ordering.Greater;
            }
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

template[T: type] where (!typeInfo(T).isComptimeOnly)
public func minElementBy(s: slice[T], cmp: func(&const T, &const T) -> Ordering) -> optional[usize] {
    const n = s.len();
    if (n == 0) {
        return optional[usize]();
    }
    var best: usize = 0;
    for (var i: usize = 1; i < n; i += 1) {
        if (cmp(s.getUnchecked(i), s.getUnchecked(best)) == Ordering.Less) {
            best = i;
        }
    }
    return optional[usize](best);
}

template[T: type] where (!typeInfo(T).isComptimeOnly)
public func maxElementBy(s: slice[T], cmp: func(&const T, &const T) -> Ordering) -> optional[usize] {
    const n = s.len();
    if (n == 0) {
        return optional[usize]();
    }
    var best: usize = 0;
    for (var i: usize = 1; i < n; i += 1) {
        if (cmp(s.getUnchecked(best), s.getUnchecked(i)) == Ordering.Less) {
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
public func equalRange(s: slice[T], value: &const T) -> tuple[usize, usize] {
    return (lowerBound[T](s, value), upperBound[T](s, value));
}

template[T: type] where (!typeInfo(T).isComptimeOnly)
public func lowerBoundBy(s: slice[T], probe: func(&const T) -> Ordering) -> usize {
    var lo: usize = 0;
    var hi = s.len();
    while (lo < hi) {
        const mid = lo + ((hi - lo) >> 1);
        if (probe(s.getUnchecked(mid)) == Ordering.Less) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

template[T: type] where (!typeInfo(T).isComptimeOnly)
public func upperBoundBy(s: slice[T], probe: func(&const T) -> Ordering) -> usize {
    var lo: usize = 0;
    var hi = s.len();
    while (lo < hi) {
        const mid = lo + ((hi - lo) >> 1);
        if (probe(s.getUnchecked(mid)) == Ordering.Greater) {
            hi = mid;
        } else {
            lo = mid + 1;
        }
    }
    return lo;
}

template[T: type] where (hasLt(T))
public func binarySearch(s: slice[T], value: &const T) -> Result[usize, usize] {
    const n = s.len();
    comptime if (T == f32 || T == f64) ${
        if (value != value) {
            return Result[usize, usize].err(n);
        }
    }
    const idx = lowerBound[T](s, value);
    if (idx < n && !(value < s.getUnchecked(idx))) {
        return Result[usize, usize].ok(idx);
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

template[T: type, K: type] where (hasLt(K) && !typeInfo(T).isComptimeOnly && !typeInfo(K).isComptimeOnly)
public func binarySearchByKey(s: slice[T], target: &const K, keyFn: func(&const T) -> K) -> Result[usize, usize] {
    var lo: usize = 0;
    var hi = s.len();
    while (lo < hi) {
        const mid = lo + ((hi - lo) >> 1);
        const k = keyFn(s.getUnchecked(mid));
        if (k < target) {
            lo = mid + 1;
        } elif (target < k) {
            hi = mid;
        } else {
            return Result[usize, usize].ok(mid);
        }
    }
    return Result[usize, usize].err(lo);
}

template[T: type] where (!typeInfo(T).isComptimeOnly)
public func partitionPoint(s: slice[T], pred: func(&const T) -> bool) -> usize {
    var lo: usize = 0;
    var hi = s.len();
    while (lo < hi) {
        const mid = lo + ((hi - lo) >> 1);
        if (pred(s.getUnchecked(mid))) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

template[T: type] where (!typeInfo(T).isComptimeOnly)
public func isPartitioned(s: slice[T], pred: func(&const T) -> bool) -> bool {
    var seenFalse = false;
    const n = s.len();
    for (var i: usize = 0; i < n; i += 1) {
        if (pred(s.getUnchecked(i))) {
            if (seenFalse) {
                return false;
            }
        } else {
            seenFalse = true;
        }
    }
    return true;
}

// ============================================================================
// Mutation algorithms: reverse, rotate, partition, unique, 3-way nthElement
// ============================================================================

template[T: type] where (isMovable(T))
#[allow(manual_move)]
#[inline("always")]
private func moveElem(src: *T, dst: *T) -> void {
    var val = move(*src);
    _ = new[dst] T(move(val));
}

template[T: type] where (isMovable(T))
#[allow(manual_move)]
#[inline("always")]
private func takeElem(src: *T) -> T {
    return move(*src);
}

template[T: type] where (isMovable(T))
#[allow(manual_move)]
#[inline("always")]
private func swapElems(a: *T, b: *T) -> void {
    if (a == b) {
        return;
    }
    comptime if (isMoveAssignable(T)) ${
        swap(*a, *b);
    } else ${
        var tmp = takeElem[T](a);
        moveElem[T](b, a);
        _ = new[b] T(move(tmp));
    }
}

template[T: type] where (isMovable(T))
public func reverse(s: mut_slice[T]) -> void {
    const n = s.len();
    if (n <= 1) {
        return;
    }
    const base = s.asMutPtr();
    var lo: usize = 0;
    var hi: usize = n - 1;
    while (lo < hi) {
        swapElems[T](base.add(cast[isize](lo)), base.add(cast[isize](hi)));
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
    const base = s.asMutPtr();
    var w: usize = 0;
    for (var i: usize = 0; i < n; i += 1) {
        if (pred(s.getUnchecked(i))) {
            if (i != w) {
                swapElems[T](base.add(cast[isize](i)), base.add(cast[isize](w)));
            }
            w += 1;
        }
    }
    return w;
}

// Moves consecutive duplicate elements to the tail and returns the length of the unique prefix.
template[T: type] where (isMovable(T) && hasEq(T))
public func unique(s: mut_slice[T]) -> usize {
    const n = s.len();
    if (n <= 1) {
        return n;
    }
    const base = s.asMutPtr();
    var w: usize = 1;
    for (var r: usize = 1; r < n; r += 1) {
        if (!(s.getUnchecked(r) == s.getUnchecked(w - 1))) {
            if (w != r) {
                swapElems[T](base.add(cast[isize](r)), base.add(cast[isize](w)));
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
    const base = s.asMutPtr();
    const mid = lo + ((hi - lo) >> 1);
    const last = hi - 1;
    if (cmp.isLess(s.getUnchecked(mid), s.getUnchecked(lo))) { swapElems[T](base.add(cast[isize](mid)), base.add(cast[isize](lo))); }
    if (cmp.isLess(s.getUnchecked(last), s.getUnchecked(lo))) { swapElems[T](base.add(cast[isize](last)), base.add(cast[isize](lo))); }
    if (cmp.isLess(s.getUnchecked(last), s.getUnchecked(mid))) { swapElems[T](base.add(cast[isize](last)), base.add(cast[isize](mid))); }
    // Pivot now sits at `mid`; move it to `lo` as the reference equal element.
    swapElems[T](base.add(cast[isize](lo)), base.add(cast[isize](mid)));
    var lt = lo;
    var i = lo + 1;
    var gt = hi;
    while (i < gt) {
        const ord = cmp.compare(s.getUnchecked(i), s.getUnchecked(lt));
        if (ord == Ordering.Less) {
            swapElems[T](base.add(cast[isize](lt)), base.add(cast[isize](i)));
            lt += 1;
            i += 1;
        } elif (ord == Ordering.Greater) {
            gt -= 1;
            swapElems[T](base.add(cast[isize](i)), base.add(cast[isize](gt)));
        } else {
            i += 1;
        }
    }
    return (lt, gt);
}

// 2-way Hoare partition with median-of-3 pivot (pdqsort-style: 1 comparison per step).
// Returns (pivotPos, alreadyPartitioned).
template[T: type, C: type] where (isMovable(T))
private func partition2Way(s: mut_slice[T], lo: usize, hi: usize, cmp: &const C) -> tuple[usize, bool] {
    const base = s.asMutPtr();
    const mid = lo + ((hi - lo) >> 1);
    const last = hi - 1;
    if (cmp.isLess(s.getUnchecked(mid), s.getUnchecked(lo))) { swapElems[T](base.add(cast[isize](mid)), base.add(cast[isize](lo))); }
    if (cmp.isLess(s.getUnchecked(last), s.getUnchecked(lo))) { swapElems[T](base.add(cast[isize](last)), base.add(cast[isize](lo))); }
    if (cmp.isLess(s.getUnchecked(last), s.getUnchecked(mid))) { swapElems[T](base.add(cast[isize](last)), base.add(cast[isize](mid))); }
    swapElems[T](base.add(cast[isize](lo)), base.add(cast[isize](mid)));

    var pivot = takeElem[T](base.add(cast[isize](lo)));
    var i = lo + 1;
    var j = hi;
    while (i < j && cmp.isLess(s.getUnchecked(i), pivot)) {
        i += 1;
    }
    while (j > i && !cmp.isLess(s.getUnchecked(j - 1), pivot)) {
        j -= 1;
    }
    const alreadyPartitioned = i >= j;
    while (i < j) {
        j -= 1;
        swapElems[T](base.add(cast[isize](i)), base.add(cast[isize](j)));
        i += 1;
        while (i < j && cmp.isLess(s.getUnchecked(i), pivot)) {
            i += 1;
        }
        while (j > i && !cmp.isLess(s.getUnchecked(j - 1), pivot)) {
            j -= 1;
        }
    }
    const pivotPos = i - 1;
    if (pivotPos != lo) {
        moveElem[T](base.add(cast[isize](pivotPos)), base.add(cast[isize](lo)));
    }
    _ = new[base.add(cast[isize](pivotPos))] T(move(pivot));
    return (pivotPos, alreadyPartitioned);
}

// Partial insertion sort for nearly-sorted ranges (aborts after 8 shifts).
template[T: type, C: type] where (isMovable(T))
private func partialInsertionSortRange(s: mut_slice[T], lo: usize, hi: usize, cmp: &const C) -> bool {
    const base = s.asMutPtr();
    var shifts: usize = 0;
    var i = lo + 1;
    while (i < hi) {
        if (cmp.isLess(s.getUnchecked(i), s.getUnchecked(i - 1))) {
            var val = takeElem[T](base.add(cast[isize](i)));
            var j = i;
            while (j > lo && cmp.isLess(val, s.getUnchecked(j - 1))) {
                moveElem[T](base.add(cast[isize](j - 1)), base.add(cast[isize](j)));
                j -= 1;
                shifts += 1;
            }
            _ = new[base.add(cast[isize](j))] T(move(val));
            if (shifts > 8) {
                return false;
            }
        }
        i += 1;
    }
    return true;
}

template[T: type, C: type] where (isMovable(T))
private func nthElementImpl(s: mut_slice[T], nth: usize, cmp: &const C) -> void {
    const n = s.len();
    if (nth >= n || n <= 1) {
        return;
    }
    var lo: usize = 0;
    var hi: usize = n;
    var depth = maxDepthForLen(n);
    while (hi - lo > 16) {
        if (depth == 0) {
            heapSortRange[T, C](s, lo, hi, cmp);
            return;
        }
        depth -= 1;
        const (lt, gt) = partition3Way[T, C](s, lo, hi, cmp);
        if (nth < lt) {
            hi = lt;
        } elif (nth >= gt) {
            lo = gt;
        } else {
            return;
        }
    }
    if (hi - lo > 1) {
        insertionSortRange[T, C](s, lo, hi, cmp);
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
// Unified pdqsort-style Introsort (2-way Hoare + 3-way fallback + Heapsort + Hole-shift Insertion)
// ============================================================================

template[T: type, C: type] where (isMovable(T))
private func insertionSortRange(s: mut_slice[T], lo: usize, hi: usize, cmp: &const C) -> void {
    const base = s.asMutPtr();
    var i = lo + 1;
    while (i < hi) {
        if (cmp.isLess(s.getUnchecked(i), s.getUnchecked(i - 1))) {
            var val = takeElem[T](base.add(cast[isize](i)));
            var j = i;
            while (j > lo && cmp.isLess(val, s.getUnchecked(j - 1))) {
                moveElem[T](base.add(cast[isize](j - 1)), base.add(cast[isize](j)));
                j -= 1;
            }
            _ = new[base.add(cast[isize](j))] T(move(val));
        }
        i += 1;
    }
}

template[T: type, C: type] where (isMovable(T))
private func siftDownRange(s: mut_slice[T], lo: usize, start: usize, end: usize, cmp: &const C) -> void {
    const count = end - lo;
    const half = count >> 1;
    const base = s.asMutPtr();
    var root = start;
    if (root - lo >= half) {
        return;
    }
    var holeVal = takeElem[T](base.add(cast[isize](root)));
    while (root - lo < half) {
        var child = lo + ((root - lo) << 1) + 1;
        const right = child + 1;
        if (right < end && cmp.isLess(s.getUnchecked(child), s.getUnchecked(right))) {
            child = right;
        }
        if (!cmp.isLess(holeVal, s.getUnchecked(child))) {
            break;
        }
        moveElem[T](base.add(cast[isize](child)), base.add(cast[isize](root)));
        root = child;
    }
    _ = new[base.add(cast[isize](root))] T(move(holeVal));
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
    const base = s.asMutPtr();
    var end = hi;
    while (end > lo + 1) {
        end -= 1;
        swapElems[T](base.add(cast[isize](lo)), base.add(cast[isize](end)));
        siftDownRange[T, C](s, lo, lo, end, cmp);
    }
}

template[T: type, C: type] where (isMovable(T))
private func introSortLoop(s: mut_slice[T], lo: usize, hi: usize, depthLimit: u32, cmp: &const C) -> void {
    var left = lo;
    var right = hi;
    var depth = depthLimit;
    while (right - left > 24) {
        if (depth == 0) {
            heapSortRange[T, C](s, left, right, cmp);
            return;
        }
        const (pivotPos, alreadyPartitioned) = partition2Way[T, C](s, left, right, cmp);
        if (alreadyPartitioned) {
            if (partialInsertionSortRange[T, C](s, left, pivotPos, cmp) && partialInsertionSortRange[T, C](s, pivotPos + 1, right, cmp)) {
                return;
            }
        }
        const leftLen = pivotPos - left;
        const rightLen = right - (pivotPos + 1);
        const total = right - left;
        // Detect highly unbalanced split (e.g. many equal keys or adversarial pivot).
        if (leftLen < (total >> 3) || rightLen < (total >> 3)) {
            depth -= 1;
            // Recurse on the smaller half and 3-way partition only the larger half to avoid discarding partition2Way work.
            if (leftLen < rightLen) {
                if (leftLen > 1) {
                    introSortLoop[T, C](s, left, pivotPos, depth, cmp);
                }
                const (lt, gt) = partition3Way[T, C](s, pivotPos + 1, right, cmp);
                if (lt - (pivotPos + 1) < right - gt) {
                    if (lt - (pivotPos + 1) > 1) {
                        introSortLoop[T, C](s, pivotPos + 1, lt, depth, cmp);
                    }
                    left = gt;
                } else {
                    if (right - gt > 1) {
                        introSortLoop[T, C](s, gt, right, depth, cmp);
                    }
                    left = pivotPos + 1;
                    right = lt;
                }
            } else {
                if (rightLen > 1) {
                    introSortLoop[T, C](s, pivotPos + 1, right, depth, cmp);
                }
                const (lt, gt) = partition3Way[T, C](s, left, pivotPos, cmp);
                if (lt - left < pivotPos - gt) {
                    if (lt - left > 1) {
                        introSortLoop[T, C](s, left, lt, depth, cmp);
                    }
                    left = gt;
                    right = pivotPos;
                } else {
                    if (pivotPos - gt > 1) {
                        introSortLoop[T, C](s, gt, pivotPos, depth, cmp);
                    }
                    right = lt;
                }
            }
            continue;
        }
        // Recurse on smaller half to bound stack depth to O(log n).
        if (leftLen < rightLen) {
            if (leftLen > 1) {
                introSortLoop[T, C](s, left, pivotPos, depth, cmp);
            }
            left = pivotPos + 1;
        } else {
            if (rightLen > 1) {
                introSortLoop[T, C](s, pivotPos + 1, right, depth, cmp);
            }
            right = pivotPos;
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
// Unified Stable Merge Sort (O(n log n), N/2 scratch, move-only safe, bulk memcpy)
// ============================================================================

template[T: type, C: type] where (isMovable(T))
private func mergeSortRange(s: mut_slice[T], lo: usize, hi: usize, scratch: *T, cmp: &const C) -> void {
    if (hi - lo <= 24) {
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
    const leftLen = mid - lo;
    // Copy only left half [lo..mid) into scratch (size <= N/2); remaining right-half tail stays in place.
    comptime if (isUnmanaged(T)) ${
        copyNonOverlapping[T](scratch, ptrCast[*const T](base.add(cast[isize](lo))), leftLen);
    } else ${
        for (var i: usize = 0; i < leftLen; i += 1) {
            moveElem[T](base.add(cast[isize](lo + i)), scratch.add(cast[isize](i)));
        }
    }
    var l: usize = 0;
    var r = mid;
    var out = lo;
    while (l < leftLen && r < hi) {
        if (cmp.isLess(s.getUnchecked(r), *scratch.add(cast[isize](l)))) {
            moveElem[T](base.add(cast[isize](r)), base.add(cast[isize](out)));
            r += 1;
        } else {
            moveElem[T](scratch.add(cast[isize](l)), base.add(cast[isize](out)));
            l += 1;
        }
        out += 1;
    }
    const remLeft = leftLen - l;
    if (remLeft > 0) {
        comptime if (isUnmanaged(T)) ${
            copyNonOverlapping[T](base.add(cast[isize](out)), ptrCast[*const T](scratch.add(cast[isize](l))), remLeft);
        } else ${
            while (l < leftLen) {
                moveElem[T](scratch.add(cast[isize](l)), base.add(cast[isize](out)));
                l += 1;
                out += 1;
            }
        }
    }
}

template[T: type] where (isMovable(T) && hasLt(T))
public func stableSort(s: mut_slice[T]) -> void {
    const n = s.len();
    if (n <= 1) {
        return;
    }
    const cmp = LessComparator[T]();
    if (n <= 24) {
        insertionSortRange[T, LessComparator[T]](s, 0, n, cmp);
        return;
    }
    const scratch = allocBuffer[T](n >> 1);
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
    if (n <= 24) {
        insertionSortRange[T, FnComparator[T]](s, 0, n, adapter);
        return;
    }
    const scratch = allocBuffer[T](n >> 1);
    mergeSortRange[T, FnComparator[T]](s, 0, n, scratch.asMutPtr(), adapter);
    freeBuffer[T](scratch);
}

template[T: type, K: type] where (isMovable(T) && hasLt(K) && !typeInfo(T).isComptimeOnly && !typeInfo(K).isComptimeOnly)
public func sortByKey(s: mut_slice[T], keyFn: func(&const T) -> K) -> void {
    sortBy[T](s, lambda[keyFn = move(keyFn)](a: &const T, b: &const T) -> Ordering {
        const ka = keyFn(a);
        const kb = keyFn(b);
        if (ka < kb) { return Ordering.Less; }
        if (kb < ka) { return Ordering.Greater; }
        return Ordering.Equal;
    });
}

template[T: type, K: type] where (isMovable(T) && hasLt(K) && !typeInfo(T).isComptimeOnly && !typeInfo(K).isComptimeOnly)
public func stableSortByKey(s: mut_slice[T], keyFn: func(&const T) -> K) -> void {
    stableSortBy[T](s, lambda[keyFn = move(keyFn)](a: &const T, b: &const T) -> Ordering {
        const ka = keyFn(a);
        const kb = keyFn(b);
        if (ka < kb) { return Ordering.Less; }
        if (kb < ka) { return Ordering.Greater; }
        return Ordering.Equal;
    });
}
