// std.path — Cross-platform Windows & POSIX filesystem path manipulation (Path, PathBuf, and helpers).

from std.core import Debug, Display, Hashable, Hasher, TextSink, fromUtf8Lossy;
from std.platform import isWindowsHost as platformIsWindowsHost;
from std.collections import List;
from std.fmt import StringBuilder;

public func isWindowsHost() -> bool {
    return platformIsWindowsHost();
}

public func mainSeparator() -> char {
    return if (isWindowsHost()) '\\' else '/';
}

public func mainSeparatorStr() -> string {
    return if (isWindowsHost()) "\\" else "/";
}

public func isSeparatorByte(b: u8) -> bool {
    if (b == 47) { // '/'
        return true;
    }
    return isWindowsHost() && b == 92; // '\\'
}

private func isAsciiDrivePrefix(bytes: slice[u8]) -> bool {
    if (bytes.len() < 2) {
        return false;
    }
    const c = bytes[0];
    const isLetter = (c >= 65 && c <= 90) || (c >= 97 && c <= 122);
    return isLetter && bytes[1] == 58; // ':'
}

private func sliceStrRange(s: &const string, start: usize, end: usize) -> string {
    var r = s.sliceUtf8(start, end);
    if (r.isOk()) {
        return r.take();
    }
    return fromUtf8Lossy(s.bytes()[start..end]);
}

private struct ParsedRoot {
    public var prefixLen: usize; // Drive/UNC/verbatim prefix length (excluding trailing root separator)
    public var rootLen: usize;   // Total prefix + root separator length
    public var hasRootDir: bool; // True iff a root separator (\ or /) is present
    public var isAbs: bool;      // True iff fully anchored (Windows: drive+root or UNC/verbatim; POSIX: leading /)
    public var isVerbatim: bool; // True iff Windows \\?\ or \\.\ verbatim/device namespace path
}

private func parsePathRoot(bytes: slice[u8]) -> ParsedRoot {
    const n = bytes.len();
    if (n == 0) {
        return ParsedRoot(prefixLen = 0, rootLen = 0, hasRootDir = false, isAbs = false, isVerbatim = false);
    }
    if (isWindowsHost()) {
        // Verbatim / device namespace prefixes require backslashes: \\?\... or \\.\...
        if (n >= 4 && bytes[0] == 92 && bytes[1] == 92 && (bytes[2] == 63 || bytes[2] == 46) && bytes[3] == 92) {
            const verbatim = bytes[2] == 63;
            // Check verbatim UNC: \\?\UNC\server\share
            if (n >= 8 && (bytes[4] == 85 || bytes[4] == 117) && (bytes[5] == 78 || bytes[5] == 110) && (bytes[6] == 67 || bytes[6] == 99) && bytes[7] == 92) {
                var pos: usize = 8;
                const serverStart = pos;
                while (pos < n && bytes[pos] != 92) { pos += 1; }
                if (pos > serverStart && pos < n) {
                    while (pos < n && bytes[pos] == 92) { pos += 1; }
                    const shareStart = pos;
                    while (pos < n && bytes[pos] != 92) { pos += 1; }
                    if (pos > shareStart) {
                        const pref = pos;
                        if (pos < n && bytes[pos] == 92) {
                            return ParsedRoot(prefixLen = pref, rootLen = pos + 1, hasRootDir = true, isAbs = true, isVerbatim = verbatim);
                        }
                        return ParsedRoot(prefixLen = pref, rootLen = pref, hasRootDir = true, isAbs = true, isVerbatim = verbatim);
                    }
                }
            }
            // Verbatim drive or device: \\?\C:\... or \\.\COM1
            var pos: usize = 4;
            while (pos < n && bytes[pos] != 92) { pos += 1; }
            const pref = pos;
            if (pos < n && bytes[pos] == 92) {
                return ParsedRoot(prefixLen = pref, rootLen = pos + 1, hasRootDir = true, isAbs = true, isVerbatim = verbatim);
            }
            return ParsedRoot(prefixLen = pref, rootLen = pref, hasRootDir = true, isAbs = true, isVerbatim = verbatim);
        }
        // Standard drive prefix: C: or C:\...
        if (isAsciiDrivePrefix(bytes)) {
            if (n >= 3 && isSeparatorByte(bytes[2])) {
                return ParsedRoot(prefixLen = 2, rootLen = 3, hasRootDir = true, isAbs = true, isVerbatim = false);
            }
            return ParsedRoot(prefixLen = 2, rootLen = 2, hasRootDir = false, isAbs = false, isVerbatim = false);
        }
        // Standard UNC prefix: \\server\share\... (requires non-empty server and share, and not \\\foo)
        if (n >= 3 && isSeparatorByte(bytes[0]) && isSeparatorByte(bytes[1]) && !isSeparatorByte(bytes[2])) {
            var pos: usize = 2;
            while (pos < n && !isSeparatorByte(bytes[pos])) { pos += 1; }
            if (pos < n) {
                while (pos < n && isSeparatorByte(bytes[pos])) { pos += 1; }
                const shareStart = pos;
                while (pos < n && !isSeparatorByte(bytes[pos])) { pos += 1; }
                if (pos > shareStart) {
                    const pref = pos;
                    if (pos < n && isSeparatorByte(bytes[pos])) {
                        return ParsedRoot(prefixLen = pref, rootLen = pos + 1, hasRootDir = true, isAbs = true, isVerbatim = false);
                    }
                    return ParsedRoot(prefixLen = pref, rootLen = pref, hasRootDir = true, isAbs = true, isVerbatim = false);
                }
            }
        }
        // Root-relative without drive: \foo or /foo
        if (isSeparatorByte(bytes[0])) {
            return ParsedRoot(prefixLen = 0, rootLen = 1, hasRootDir = true, isAbs = false, isVerbatim = false);
        }
        return ParsedRoot(prefixLen = 0, rootLen = 0, hasRootDir = false, isAbs = false, isVerbatim = false);
    }
    if (bytes[0] == 47) {
        return ParsedRoot(prefixLen = 0, rootLen = 1, hasRootDir = true, isAbs = true, isVerbatim = false);
    }
    return ParsedRoot(prefixLen = 0, rootLen = 0, hasRootDir = false, isAbs = false, isVerbatim = false);
}

private func trimTrailingSepsEnd(bytes: slice[u8], endIn: usize, rootLen: usize) -> usize {
    var end = endIn;
    while (end > rootLen && isSeparatorByte(bytes.getUnchecked(end - 1))) {
        end -= 1;
    }
    return end;
}

// Strips redundant trailing "." components (e.g. "a/b/." -> "a/b", "/." -> "/") while keeping a bare ".".
private func effectivePathEnd(bytes: slice[u8], root: &const ParsedRoot) -> usize {
    var end = trimTrailingSepsEnd(bytes, bytes.len(), root.rootLen);
    while (end > root.rootLen) {
        var segStart = end;
        while (segStart > root.rootLen && !isSeparatorByte(bytes.getUnchecked(segStart - 1))) {
            segStart -= 1;
        }
        if (end - segStart == 1 && bytes.getUnchecked(segStart) == 46) { // "."
            if (segStart > root.rootLen || root.hasRootDir) {
                end = trimTrailingSepsEnd(bytes, segStart, root.rootLen);
                continue;
            }
        }
        break;
    }
    return end;
}

private func pathParent(raw: &const string) -> optional[PathBuf] {
    const bytes = raw.bytes();
    if (bytes.len() == 0) {
        return optional[PathBuf]();
    }
    const root = parsePathRoot(bytes);
    const end = effectivePathEnd(bytes, root);
    if (end <= root.rootLen) {
        return optional[PathBuf]();
    }
    var cut = end;
    while (cut > root.rootLen && !isSeparatorByte(bytes.getUnchecked(cut - 1))) {
        cut -= 1;
    }
    if (cut <= root.rootLen) {
        if (root.rootLen > 0) {
            return optional[PathBuf](PathBuf(sliceStrRange(raw, 0, root.rootLen)));
        }
        return optional[PathBuf](PathBuf(""));
    }
    var parentEnd = trimTrailingSepsEnd(bytes, cut, root.rootLen);
    if (parentEnd < root.rootLen) {
        parentEnd = root.rootLen;
    }
    return optional[PathBuf](PathBuf(sliceStrRange(raw, 0, parentEnd)));
}

private func pathFileNameRange(bytes: slice[u8]) -> optional[tuple[usize, usize]] {
    const root = parsePathRoot(bytes);
    const end = effectivePathEnd(bytes, root);
    if (end <= root.rootLen) {
        return optional[tuple[usize, usize]]();
    }
    var start = end;
    while (start > root.rootLen && !isSeparatorByte(bytes.getUnchecked(start - 1))) {
        start -= 1;
    }
    const len = end - start;
    if ((len == 1 && bytes.getUnchecked(start) == 46) || (len == 2 && bytes.getUnchecked(start) == 46 && bytes.getUnchecked(start + 1) == 46)) {
        return optional[tuple[usize, usize]]();
    }
    return optional[tuple[usize, usize]]((start, end));
}

private func pathFileName(raw: &const string) -> optional[string] {
    const rng = pathFileNameRange(raw.bytes());
    if (!rng.hasValue()) {
        return optional[string]();
    }
    const (start, end) = rng.value();
    return optional[string](sliceStrRange(raw, start, end));
}

private func pathExtension(raw: &const string) -> optional[string] {
    const bytes = raw.bytes();
    const rng = pathFileNameRange(bytes);
    if (!rng.hasValue()) {
        return optional[string]();
    }
    const (start, end) = rng.value();
    var i = end;
    while (i > start + 1) {
        i -= 1;
        if (bytes.getUnchecked(i) == 46) { // '.'
            return optional[string](sliceStrRange(raw, i + 1, end));
        }
    }
    return optional[string]();
}

private func pathFileStem(raw: &const string) -> optional[string] {
    const bytes = raw.bytes();
    const rng = pathFileNameRange(bytes);
    if (!rng.hasValue()) {
        return optional[string]();
    }
    const (start, end) = rng.value();
    var i = end;
    while (i > start + 1) {
        i -= 1;
        if (bytes.getUnchecked(i) == 46) {
            return optional[string](sliceStrRange(raw, start, i));
        }
    }
    return optional[string](sliceStrRange(raw, start, end));
}

private struct ComponentCursor {
    private var bytes: slice[u8];
    private var rootLen: usize;
    private var pos: usize;
    private var emittedRoot: bool;

    public func __construct__(&self, bytes: slice[u8]) -> void {
        self.bytes = bytes;
        self.rootLen = parsePathRoot(bytes).rootLen;
        self.pos = 0;
        self.emittedRoot = false;
    }

    public func next(&self) -> optional[tuple[usize, usize, bool]] {
        if (!self.emittedRoot) {
            self.emittedRoot = true;
            if (self.rootLen > 0) {
                self.pos = self.rootLen;
                return optional[tuple[usize, usize, bool]]((0, self.rootLen, true));
            }
        }
        const n = self.bytes.len();
        while (self.pos < n) {
            while (self.pos < n && isSeparatorByte(self.bytes.getUnchecked(self.pos))) {
                self.pos += 1;
            }
            if (self.pos >= n) {
                break;
            }
            const start = self.pos;
            while (self.pos < n && !isSeparatorByte(self.bytes.getUnchecked(self.pos))) {
                self.pos += 1;
            }
            const len = self.pos - start;
            if (len == 1 && self.bytes.getUnchecked(start) == 46) {
                // Preserve a leading "." component (e.g. "." or "./a") while normalizing interior "/./".
                if (self.rootLen == 0 && start == 0) {
                    return optional[tuple[usize, usize, bool]]((start, self.pos, false));
                }
                continue;
            }
            return optional[tuple[usize, usize, bool]]((start, self.pos, false));
        }
        return optional[tuple[usize, usize, bool]]();
    }
}

private func asciiLowerByte(b: u8) -> u8 {
    if (b >= 65 && b <= 90) {
        return b + 32;
    }
    return b;
}

private func isRootSepForCmp(b: u8) -> bool {
    return b == 47 || b == 92;
}

private func componentRangesEqual(a: slice[u8], aStart: usize, aEnd: usize, aRoot: bool, b: slice[u8], bStart: usize, bEnd: usize, bRoot: bool) -> bool {
    if (aRoot != bRoot) {
        return false;
    }
    if (aRoot && isWindowsHost()) {
        // Normalize trailing root separator on UNC/verbatim prefixes (e.g. \\server\share\ == \\server\share)
        // while keeping drive-relative C: distinct from anchored C:\.
        var ae = aEnd;
        var be = bEnd;
        const aIsDriveOnly = (ae - aStart == 2 && isAsciiDrivePrefix(a[aStart..ae]));
        const bIsDriveOnly = (be - bStart == 2 && isAsciiDrivePrefix(b[bStart..be]));
        const aIsDriveRoot = (ae - aStart == 3 && isAsciiDrivePrefix(a[aStart..ae]) && isRootSepForCmp(a.getUnchecked(aStart + 2)));
        const bIsDriveRoot = (be - bStart == 3 && isAsciiDrivePrefix(b[bStart..be]) && isRootSepForCmp(b.getUnchecked(bStart + 2)));
        if (aIsDriveOnly != bIsDriveOnly || aIsDriveRoot != bIsDriveRoot) {
            return false;
        }
        if (aIsDriveOnly || aIsDriveRoot) {
            return asciiLowerByte(a.getUnchecked(aStart)) == asciiLowerByte(b.getUnchecked(bStart));
        }
        if (ae - aStart > 1 && isRootSepForCmp(a.getUnchecked(ae - 1))) { ae -= 1; }
        if (be - bStart > 1 && isRootSepForCmp(b.getUnchecked(be - 1))) { be -= 1; }
        const len = ae - aStart;
        if (len != be - bStart) {
            return false;
        }
        for (var i: usize = 0; i < len; i += 1) {
            var ca = a.getUnchecked(aStart + i);
            var cb = b.getUnchecked(bStart + i);
            if (ca == 47) { ca = 92; }
            if (cb == 47) { cb = 92; }
            if (asciiLowerByte(ca) != asciiLowerByte(cb)) {
                return false;
            }
        }
        return true;
    }
    const len = aEnd - aStart;
    if (len != bEnd - bStart) {
        return false;
    }
    for (var i: usize = 0; i < len; i += 1) {
        if (a.getUnchecked(aStart + i) != b.getUnchecked(bStart + i)) {
            return false;
        }
    }
    return true;
}

public enum PathComponentKind {
    case Prefix, RootDir, CurDir, ParentDir, Normal;
}

public struct PathComponent {
    public var kind: PathComponentKind;
    public var text: string;

    public func __construct__(&self, kind: PathComponentKind, text: string) -> void {
        self.kind = kind;
        self.text = move(text);
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.kind == other.kind && self.text == other.text;
    }
}

private func pathTypedComponents(raw: &const string) -> List[PathComponent] {
    var out = List[PathComponent]();
    const bytes = raw.bytes();
    const root = parsePathRoot(bytes);
    if (root.prefixLen > 0) {
        out.push(PathComponent(PathComponentKind.Prefix, sliceStrRange(raw, 0, root.prefixLen)));
    }
    if (root.hasRootDir) {
        if (root.rootLen > root.prefixLen) {
            out.push(PathComponent(PathComponentKind.RootDir, sliceStrRange(raw, root.prefixLen, root.rootLen)));
        } else {
            out.push(PathComponent(PathComponentKind.RootDir, mainSeparatorStr()));
        }
    }
    var cursor = ComponentCursor(bytes);
    while (true) {
        const comp = cursor.next();
        if (!comp.hasValue()) {
            break;
        }
        const (start, end, isRoot) = comp.value();
        if (isRoot) {
            continue;
        }
        const segLen = end - start;
        if (segLen == 1 && bytes.getUnchecked(start) == 46) {
            out.push(PathComponent(PathComponentKind.CurDir, "."));
        } elif (segLen == 2 && bytes.getUnchecked(start) == 46 && bytes.getUnchecked(start + 1) == 46) {
            out.push(PathComponent(PathComponentKind.ParentDir, ".."));
        } else {
            out.push(PathComponent(PathComponentKind.Normal, sliceStrRange(raw, start, end)));
        }
    }
    return out;
}

private func pathNormalize(raw: &const string) -> PathBuf {
    const bytes = raw.bytes();
    const n = bytes.len();
    const root = parsePathRoot(bytes);
    // Windows verbatim paths (\\?\...) bypass Win32 normalization and must preserve slashes, "." and ".." verbatim.
    if (root.isVerbatim) {
        return PathBuf(raw);
    }
    var stack = List[tuple[usize, usize]]();
    var pos = root.rootLen;
    while (pos < n) {
        while (pos < n && isSeparatorByte(bytes.getUnchecked(pos))) { pos += 1; }
        if (pos >= n) { break; }
        const start = pos;
        while (pos < n && !isSeparatorByte(bytes.getUnchecked(pos))) { pos += 1; }
        const segLen = pos - start;
        if (segLen == 1 && bytes.getUnchecked(start) == 46) {
            continue;
        }
        if (segLen == 2 && bytes.getUnchecked(start) == 46 && bytes.getUnchecked(start + 1) == 46) {
            var topIsDotDot = false;
            if (!stack.isEmpty()) {
                const (ts, te) = stack[stack.len() - 1];
                topIsDotDot = (te - ts == 2 && bytes.getUnchecked(ts) == 46 && bytes.getUnchecked(ts + 1) == 46);
            }
            if (!stack.isEmpty() && !topIsDotDot) {
                _ = stack.pop();
            } elif (!root.hasRootDir) {
                stack.push((start, pos));
            }
        } else {
            stack.push((start, pos));
        }
    }
    var sb = StringBuilder.withCapacity(n);
    if (root.rootLen > 0) {
        if (isWindowsHost()) {
            for (var i: usize = 0; i < root.rootLen; i += 1) {
                const b = bytes.getUnchecked(i);
                sb.pushByte(if (b == 47) cast[u8](92) else b);
            }
        } else {
            sb.writeBytes(bytes[0..root.rootLen]);
        }
    }
    const sepByte: u8 = if (isWindowsHost()) 92 else 47;
    for (var i: usize = 0; i < stack.len(); i += 1) {
        if (i > 0) {
            sb.pushByte(sepByte);
        }
        const (ss, se) = stack[i];
        sb.writeBytes(bytes[ss..se]);
    }
    if (sb.isEmpty()) {
        return PathBuf(".");
    }
    return PathBuf(sb.toString());
}

private func pathComponents(raw: &const string) -> List[string] {
    var out = List[string]();
    var cursor = ComponentCursor(raw.bytes());
    while (true) {
        const comp = cursor.next();
        if (!comp.hasValue()) {
            break;
        }
        const (start, end, _) = comp.value();
        out.push(sliceStrRange(raw, start, end));
    }
    return out;
}

private func isSingleValidFileName(name: &const string) -> bool {
    const b = name.bytes();
    const n = b.len();
    if (n == 0) { return false; }
    if ((n == 1 && b.getUnchecked(0) == 46) || (n == 2 && b.getUnchecked(0) == 46 && b.getUnchecked(1) == 46)) {
        return false;
    }
    for (var i: usize = 0; i < n; i += 1) {
        if (isSeparatorByte(b.getUnchecked(i)) || b.getUnchecked(i) == 0) {
            return false;
        }
    }
    return true;
}

private func pathRelativeTo(targetRaw: &const string, baseRaw: &const string) -> optional[PathBuf] {
    const normTarget = pathNormalize(targetRaw);
    const normBase = pathNormalize(baseRaw);
    const tBytes = normTarget.asString().bytes();
    const bBytes = normBase.asString().bytes();
    const tRoot = parsePathRoot(tBytes);
    const bRoot = parsePathRoot(bBytes);
    if (tRoot.isAbs != bRoot.isAbs || tRoot.hasRootDir != bRoot.hasRootDir) {
        return optional[PathBuf]();
    }
    if (tRoot.rootLen > 0 || bRoot.rootLen > 0) {
        if (!componentRangesEqual(tBytes, 0, tRoot.rootLen, true, bBytes, 0, bRoot.rootLen, true)) {
            return optional[PathBuf]();
        }
    }
    var tComps = List[tuple[usize, usize]]();
    var bComps = List[tuple[usize, usize]]();
    var tc = ComponentCursor(tBytes);
    while (true) {
        const c = tc.next();
        if (!c.hasValue()) { break; }
        const (s, e, isR) = c.value();
        if (!isR && !(e - s == 1 && tBytes.getUnchecked(s) == 46)) {
            tComps.push((s, e));
        }
    }
    var bc = ComponentCursor(bBytes);
    while (true) {
        const c = bc.next();
        if (!c.hasValue()) { break; }
        const (s, e, isR) = c.value();
        if (!isR && !(e - s == 1 && bBytes.getUnchecked(s) == 46)) {
            bComps.push((s, e));
        }
    }
    var common: usize = 0;
    while (common < tComps.len() && common < bComps.len()) {
        const (ts, te) = tComps[common];
        const (bs, be) = bComps[common];
        if (!componentRangesEqual(tBytes, ts, te, false, bBytes, bs, be, false)) {
            break;
        }
        common += 1;
    }
    var out = PathBuf();
    for (var i = common; i < bComps.len(); i += 1) {
        out.push("..");
    }
    for (var i = common; i < tComps.len(); i += 1) {
        const (ts, te) = tComps[i];
        out.push(sliceStrRange(normTarget.asString(), ts, te));
    }
    if (out.isEmpty()) {
        return optional[PathBuf](PathBuf("."));
    }
    return optional[PathBuf](move(out));
}

private func pathToSlash(raw: &const string) -> string {
    if (!isWindowsHost()) {
        return raw;
    }
    const bytes = raw.bytes();
    var sb = StringBuilder.withCapacity(bytes.len());
    for (var i: usize = 0; i < bytes.len(); i += 1) {
        const b = bytes.getUnchecked(i);
        sb.pushByte(if (b == 92) cast[u8](47) else b);
    }
    return sb.toString();
}

// ============================================================================
// Path — Lightweight immutable path view
// ============================================================================

public struct Path : Display, Debug, Hashable {
    private var raw: string;

    public func __construct__(&self, path: string = "") -> void {
        self.raw = move(path);
    }

    public static func of(path: &const string) -> Self {
        return Self(path);
    }

    public func asString(&const self) -> &const string { return self.raw; }
    public func toString(&const self) -> string { return self.raw; }
    public func toPathBuf(&const self) -> PathBuf { return PathBuf(self.raw); }
    public func isEmpty(&const self) -> bool { return self.raw.isEmpty(); }
    public func isAbsolute(&const self) -> bool { return parsePathRoot(self.raw.bytes()).isAbs; }
    public func isRelative(&const self) -> bool { return !self.isAbsolute(); }
    public func hasRoot(&const self) -> bool { return parsePathRoot(self.raw.bytes()).hasRootDir; }

    public func join(&const self, part: &const string) -> PathBuf {
        var copy = PathBuf(self.raw);
        copy.push(part);
        return copy;
    }

    public func parent(&const self) -> optional[PathBuf] { return pathParent(self.raw); }
    public func fileName(&const self) -> optional[string] { return pathFileName(self.raw); }
    public func extension(&const self) -> optional[string] { return pathExtension(self.raw); }
    public func fileStem(&const self) -> optional[string] { return pathFileStem(self.raw); }
    public func withFileName(&const self, newName: &const string) -> PathBuf { return PathBuf(self.raw).withFileName(newName); }
    public func tryWithFileName(&const self, newName: &const string) -> optional[PathBuf] { return PathBuf(self.raw).tryWithFileName(newName); }
    public func withExtension(&const self, ext: &const string) -> PathBuf { return PathBuf(self.raw).withExtension(ext); }
    public func components(&const self) -> List[string] { return pathComponents(self.raw); }
    public func typedComponents(&const self) -> List[PathComponent] { return pathTypedComponents(self.raw); }
    public func normalize(&const self) -> PathBuf { return pathNormalize(self.raw); }
    public func toSlash(&const self) -> string { return pathToSlash(self.raw); }
    public func startsWith(&const self, prefix: &const PathBuf) -> bool { return PathBuf(self.raw).startsWith(prefix); }
    public func startsWith(&const self, prefix: &const Path) -> bool { return PathBuf(self.raw).startsWith(prefix.toPathBuf()); }
    public func endsWith(&const self, suffix: &const PathBuf) -> bool { return PathBuf(self.raw).endsWith(suffix); }
    public func endsWith(&const self, suffix: &const Path) -> bool { return PathBuf(self.raw).endsWith(suffix.toPathBuf()); }
    public func stripPrefix(&const self, prefix: &const PathBuf) -> optional[PathBuf] { return PathBuf(self.raw).stripPrefix(prefix); }
    public func stripPrefix(&const self, prefix: &const Path) -> optional[PathBuf] { return PathBuf(self.raw).stripPrefix(prefix.toPathBuf()); }
    public func relativeTo(&const self, base: &const PathBuf) -> optional[PathBuf] { return pathRelativeTo(self.raw, base.asString()); }
    public func relativeTo(&const self, base: &const Path) -> optional[PathBuf] { return pathRelativeTo(self.raw, base.raw); }

    public func formatTo(&const self, out: &TextSink) -> void { out.writeStr(self.raw); }
    public func debugTo(&const self, out: &TextSink) -> void {
        out.writeStr("Path(\"");
        out.writeStr(self.raw);
        out.writeStr("\")");
    }
    public func hash(&const self, hasher: &Hasher) -> void { hasher.write(self.raw.bytes()); }
    public func __eq__(&const self, other: &const Self) -> bool { return self.raw == other.raw; }
    public func __lt__(&const self, other: &const Self) -> bool { return self.raw < other.raw; }
    public func __le__(&const self, other: &const Self) -> bool { return self.raw <= other.raw; }
    public func __gt__(&const self, other: &const Self) -> bool { return self.raw > other.raw; }
    public func __ge__(&const self, other: &const Self) -> bool { return self.raw >= other.raw; }
}

// ============================================================================
// PathBuf — Owned mutable cross-platform path
// ============================================================================

public struct PathBuf : Display, Debug, Hashable {
    private var raw: string;

    public func __construct__(&self, path: string = "") -> void {
        self.raw = move(path);
    }

    public static func fromString(path: &const string) -> Self { return Self(path); }
    public func asPath(&const self) -> Path { return Path(self.raw); }
    public func asString(&const self) -> &const string { return self.raw; }
    public func toString(&const self) -> string { return self.raw; }
    public func isEmpty(&const self) -> bool { return self.raw.isEmpty(); }
    public func isAbsolute(&const self) -> bool { return parsePathRoot(self.raw.bytes()).isAbs; }
    public func isRelative(&const self) -> bool { return !self.isAbsolute(); }
    public func hasRoot(&const self) -> bool { return parsePathRoot(self.raw.bytes()).hasRootDir; }

    public func push(&self, part: &const string) -> void {
        if (part.isEmpty()) {
            return;
        }
        const partBytes = part.bytes();
        const partRoot = parsePathRoot(partBytes);
        if (partRoot.isAbs || partRoot.prefixLen > 0) {
            self.raw = part;
            return;
        }
        if (partRoot.hasRootDir) {
            // On Windows, pushing "\abs" onto "C:foo" or "C:\foo" preserves the drive prefix ("C:\abs").
            const selfBytes = self.raw.bytes();
            const selfRoot = parsePathRoot(selfBytes);
            if (isWindowsHost() && selfRoot.prefixLen > 0) {
                var sb = StringBuilder.withCapacity(selfRoot.prefixLen + partBytes.len());
                sb.writeBytes(selfBytes[0..selfRoot.prefixLen]);
                sb.writeStr(part);
                self.raw = sb.toString();
                return;
            }
            self.raw = part;
            return;
        }
        if (self.raw.isEmpty()) {
            self.raw = part;
            return;
        }
        const curBytes = self.raw.bytes();
        const selfRoot = parsePathRoot(curBytes);
        const needSep = !(isSeparatorByte(curBytes.getUnchecked(curBytes.len() - 1)) || (selfRoot.prefixLen == curBytes.len() && !selfRoot.hasRootDir));
        var sb = StringBuilder.withCapacity(curBytes.len() + partBytes.len() + (if (needSep) cast[usize](1) else cast[usize](0)));
        sb.writeStr(self.raw);
        if (needSep) {
            sb.pushByte(if (isWindowsHost()) cast[u8](92) else cast[u8](47));
        }
        sb.writeStr(part);
        self.raw = sb.toString();
    }

    public func join(&const self, part: &const string) -> PathBuf {
        var copy = PathBuf(self.raw);
        copy.push(part);
        return copy;
    }

    public func parent(&const self) -> optional[PathBuf] { return pathParent(self.raw); }

    public func pop(&self) -> bool {
        const p = self.parent();
        if (!p.hasValue()) {
            return false;
        }
        self.raw = p.value().toString();
        return true;
    }

    public func fileName(&const self) -> optional[string] { return pathFileName(self.raw); }
    public func extension(&const self) -> optional[string] { return pathExtension(self.raw); }
    public func fileStem(&const self) -> optional[string] { return pathFileStem(self.raw); }

    public func withFileName(&const self, newName: &const string) -> PathBuf {
        if (newName.isEmpty()) {
            const p = self.parent();
            return if (p.hasValue()) p.value() else PathBuf();
        }
        if (!pathFileNameRange(self.raw.bytes()).hasValue()) {
            return self.join(newName);
        }
        const p = self.parent();
        if (!p.hasValue() || p.value().isEmpty()) {
            return PathBuf(newName);
        }
        return p.value().join(newName);
    }

    public func tryWithFileName(&const self, newName: &const string) -> optional[PathBuf] {
        if (!isSingleValidFileName(newName)) {
            return optional[PathBuf]();
        }
        return optional[PathBuf](self.withFileName(newName));
    }

    public func withExtension(&const self, ext: &const string) -> PathBuf {
        const stemOpt = self.fileStem();
        if (!stemOpt.hasValue()) {
            return PathBuf(self.raw);
        }
        if (ext.isEmpty()) {
            return self.withFileName(stemOpt.value());
        }
        var sb = StringBuilder.withCapacity(stemOpt.value().len() + 1 + ext.len());
        sb.writeStr(stemOpt.value());
        sb.pushByte(46); // '.'
        sb.writeStr(ext);
        return self.withFileName(sb.toString());
    }

    public func components(&const self) -> List[string] { return pathComponents(self.raw); }
    public func typedComponents(&const self) -> List[PathComponent] { return pathTypedComponents(self.raw); }
    public func normalize(&const self) -> PathBuf { return pathNormalize(self.raw); }
    public func toSlash(&const self) -> string { return pathToSlash(self.raw); }
    public func relativeTo(&const self, base: &const PathBuf) -> optional[PathBuf] { return pathRelativeTo(self.raw, base.raw); }
    public func relativeTo(&const self, base: &const Path) -> optional[PathBuf] { return pathRelativeTo(self.raw, base.asString()); }

    public func startsWith(&const self, prefix: &const PathBuf) -> bool {
        const aBytes = self.raw.bytes();
        const bBytes = prefix.raw.bytes();
        var ca = ComponentCursor(aBytes);
        var cb = ComponentCursor(bBytes);
        while (true) {
            const bx = cb.next();
            if (!bx.hasValue()) {
                return true;
            }
            const ax = ca.next();
            if (!ax.hasValue()) {
                return false;
            }
            const (as0, ae0, ar0) = ax.value();
            const (bs0, be0, br0) = bx.value();
            if (!componentRangesEqual(aBytes, as0, ae0, ar0, bBytes, bs0, be0, br0)) {
                return false;
            }
        }
    }

    public func endsWith(&const self, suffix: &const PathBuf) -> bool {
        const aBytes = self.raw.bytes();
        const bBytes = suffix.raw.bytes();
        var aCount: usize = 0;
        var caCount = ComponentCursor(aBytes);
        while (caCount.next().hasValue()) {
            aCount += 1;
        }
        var bCount: usize = 0;
        var cbCount = ComponentCursor(bBytes);
        while (cbCount.next().hasValue()) {
            bCount += 1;
        }
        if (bCount > aCount) {
            return false;
        }
        var ca = ComponentCursor(aBytes);
        var skip = aCount - bCount;
        while (skip > 0) {
            _ = ca.next();
            skip -= 1;
        }
        var cb = ComponentCursor(bBytes);
        while (true) {
            const bx = cb.next();
            if (!bx.hasValue()) {
                return true;
            }
            const ax = ca.next();
            if (!ax.hasValue()) {
                return false;
            }
            const (as0, ae0, ar0) = ax.value();
            const (bs0, be0, br0) = bx.value();
            if (!componentRangesEqual(aBytes, as0, ae0, ar0, bBytes, bs0, be0, br0)) {
                return false;
            }
        }
    }

    public func stripPrefix(&const self, prefix: &const PathBuf) -> optional[PathBuf] {
        const aBytes = self.raw.bytes();
        const bBytes = prefix.raw.bytes();
        var ca = ComponentCursor(aBytes);
        var cb = ComponentCursor(bBytes);
        while (true) {
            const bx = cb.next();
            if (!bx.hasValue()) {
                break;
            }
            const ax = ca.next();
            if (!ax.hasValue()) {
                return optional[PathBuf]();
            }
            const (as0, ae0, ar0) = ax.value();
            const (bs0, be0, br0) = bx.value();
            if (!componentRangesEqual(aBytes, as0, ae0, ar0, bBytes, bs0, be0, br0)) {
                return optional[PathBuf]();
            }
        }
        var out = PathBuf();
        while (true) {
            const ax = ca.next();
            if (!ax.hasValue()) {
                break;
            }
            const (as0, ae0, _) = ax.value();
            out.push(sliceStrRange(self.raw, as0, ae0));
        }
        return optional[PathBuf](move(out));
    }

    public func clone(&const self) -> PathBuf { return PathBuf(self.raw); }
    public func formatTo(&const self, out: &TextSink) -> void { out.writeStr(self.raw); }
    public func debugTo(&const self, out: &TextSink) -> void {
        out.writeStr("PathBuf(\"");
        out.writeStr(self.raw);
        out.writeStr("\")");
    }
    public func hash(&const self, hasher: &Hasher) -> void { hasher.write(self.raw.bytes()); }
    public func __eq__(&const self, other: &const Self) -> bool { return self.raw == other.raw; }
    public func __lt__(&const self, other: &const Self) -> bool { return self.raw < other.raw; }
    public func __le__(&const self, other: &const Self) -> bool { return self.raw <= other.raw; }
    public func __gt__(&const self, other: &const Self) -> bool { return self.raw > other.raw; }
    public func __ge__(&const self, other: &const Self) -> bool { return self.raw >= other.raw; }
}

// ============================================================================
// Top-level convenience path helpers
// ============================================================================

public func join(a: &const string, b: &const string) -> string { return PathBuf(a).join(b).toString(); }

public func parent(p: &const string) -> optional[string] {
    const res = pathParent(p);
    if (!res.hasValue()) {
        return optional[string]();
    }
    return optional[string](res.value().toString());
}

public func fileName(p: &const string) -> optional[string] { return pathFileName(p); }
public func fileStem(p: &const string) -> optional[string] { return pathFileStem(p); }
public func extension(p: &const string) -> optional[string] { return pathExtension(p); }
public func normalize(p: &const string) -> string { return pathNormalize(p).toString(); }
public func isAbsolute(p: &const string) -> bool { return parsePathRoot(p.bytes()).isAbs; }
public func withExtension(p: &const string, ext: &const string) -> string { return PathBuf(p).withExtension(ext).toString(); }
