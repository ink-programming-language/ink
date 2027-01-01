// std.path — Cross-platform Windows & POSIX filesystem path manipulation (Path, PathBuf, and helpers).

from std.core import Display, TextSink, fromUtf8Lossy;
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
}

private func parsePathRoot(bytes: slice[u8]) -> ParsedRoot {
    const n = bytes.len();
    if (n == 0) {
        return ParsedRoot(prefixLen = 0, rootLen = 0, hasRootDir = false, isAbs = false);
    }
    if (isWindowsHost()) {
        // Verbatim / device namespace prefixes: \\?\... or \\.\...
        if (n >= 4 && isSeparatorByte(bytes[0]) && isSeparatorByte(bytes[1]) && (bytes[2] == 63 || bytes[2] == 46) && isSeparatorByte(bytes[3])) {
            // Check verbatim UNC: \\?\UNC\server\share
            if (n >= 8 && (bytes[4] == 85 || bytes[4] == 117) && (bytes[5] == 78 || bytes[5] == 110) && (bytes[6] == 67 || bytes[6] == 99) && isSeparatorByte(bytes[7])) {
                var pos: usize = 8;
                while (pos < n && !isSeparatorByte(bytes[pos])) { pos += 1; }
                if (pos < n) { pos += 1; }
                while (pos < n && !isSeparatorByte(bytes[pos])) { pos += 1; }
                const pref = pos;
                if (pos < n && isSeparatorByte(bytes[pos])) {
                    return ParsedRoot(prefixLen = pref, rootLen = pos + 1, hasRootDir = true, isAbs = true);
                }
                return ParsedRoot(prefixLen = pref, rootLen = pref, hasRootDir = true, isAbs = true);
            }
            // Verbatim drive: \\?\C:\...
            var pos: usize = 4;
            while (pos < n && !isSeparatorByte(bytes[pos])) { pos += 1; }
            const pref = pos;
            if (pos < n && isSeparatorByte(bytes[pos])) {
                return ParsedRoot(prefixLen = pref, rootLen = pos + 1, hasRootDir = true, isAbs = true);
            }
            return ParsedRoot(prefixLen = pref, rootLen = pref, hasRootDir = true, isAbs = true);
        }
        // Standard drive prefix: C: or C:\...
        if (isAsciiDrivePrefix(bytes)) {
            if (n >= 3 && isSeparatorByte(bytes[2])) {
                return ParsedRoot(prefixLen = 2, rootLen = 3, hasRootDir = true, isAbs = true);
            }
            return ParsedRoot(prefixLen = 2, rootLen = 2, hasRootDir = false, isAbs = false);
        }
        // Standard UNC prefix: \\server\share\... (must not be \\\foo)
        if (n >= 3 && isSeparatorByte(bytes[0]) && isSeparatorByte(bytes[1]) && !isSeparatorByte(bytes[2])) {
            var pos: usize = 2;
            while (pos < n && !isSeparatorByte(bytes[pos])) { pos += 1; }
            if (pos < n) { pos += 1; }
            while (pos < n && !isSeparatorByte(bytes[pos])) { pos += 1; }
            const pref = pos;
            if (pos < n && isSeparatorByte(bytes[pos])) {
                return ParsedRoot(prefixLen = pref, rootLen = pos + 1, hasRootDir = true, isAbs = true);
            }
            return ParsedRoot(prefixLen = pref, rootLen = pref, hasRootDir = true, isAbs = true);
        }
        // Root-relative without drive: \foo or /foo
        if (isSeparatorByte(bytes[0])) {
            return ParsedRoot(prefixLen = 0, rootLen = 1, hasRootDir = true, isAbs = false);
        }
        return ParsedRoot(prefixLen = 0, rootLen = 0, hasRootDir = false, isAbs = false);
    }
    if (bytes[0] == 47) {
        return ParsedRoot(prefixLen = 0, rootLen = 1, hasRootDir = true, isAbs = true);
    }
    return ParsedRoot(prefixLen = 0, rootLen = 0, hasRootDir = false, isAbs = false);
}

private func trimTrailingSeps(bytes: slice[u8], rootLen: usize) -> usize {
    var end = bytes.len();
    while (end > rootLen && isSeparatorByte(bytes[end - 1])) {
        end -= 1;
    }
    return end;
}

// ============================================================================
// Path — Lightweight immutable path view
// ============================================================================

public struct Path : Display {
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

    public func isAbsolute(&const self) -> bool {
        return parsePathRoot(self.raw.bytes()).isAbs;
    }

    public func isRelative(&const self) -> bool {
        return !self.isAbsolute();
    }

    public func hasRoot(&const self) -> bool {
        return parsePathRoot(self.raw.bytes()).hasRootDir;
    }

    public func join(&const self, part: &const string) -> PathBuf {
        var copy = PathBuf(self.raw);
        copy.push(part);
        return copy;
    }

    public func parent(&const self) -> optional[PathBuf] {
        const bytes = self.raw.bytes();
        if (bytes.len() == 0) {
            return optional[PathBuf]();
        }
        const root = parsePathRoot(bytes);
        const end = trimTrailingSeps(bytes, root.rootLen);
        if (end <= root.rootLen) {
            return optional[PathBuf]();
        }
        var cut = end;
        while (cut > root.rootLen && !isSeparatorByte(bytes[cut - 1])) {
            cut -= 1;
        }
        if (cut <= root.rootLen) {
            if (root.rootLen > 0) {
                return optional[PathBuf](PathBuf(sliceStrRange(self.raw, 0, root.rootLen)));
            }
            return optional[PathBuf](PathBuf(""));
        }
        var parentEnd = cut;
        while (parentEnd > root.rootLen && isSeparatorByte(bytes[parentEnd - 1])) {
            parentEnd -= 1;
        }
        if (parentEnd < root.rootLen) {
            parentEnd = root.rootLen;
        }
        return optional[PathBuf](PathBuf(sliceStrRange(self.raw, 0, parentEnd)));
    }

    public func fileName(&const self) -> optional[string] {
        const bytes = self.raw.bytes();
        const root = parsePathRoot(bytes);
        const end = trimTrailingSeps(bytes, root.rootLen);
        if (end <= root.rootLen) {
            return optional[string]();
        }
        var start = end;
        while (start > root.rootLen && !isSeparatorByte(bytes[start - 1])) {
            start -= 1;
        }
        const name = sliceStrRange(self.raw, start, end);
        if (name == "." || name == "..") {
            return optional[string]();
        }
        return optional[string](move(name));
    }

    public func extension(&const self) -> optional[string] {
        const nameOpt = self.fileName();
        if (!nameOpt.hasValue()) {
            return optional[string]();
        }
        const name = nameOpt.value();
        const nb = name.bytes();
        var i = nb.len();
        while (i > 1) {
            i -= 1;
            if (nb[i] == 46) { // '.'
                return optional[string](sliceStrRange(name, i + 1, nb.len()));
            }
        }
        return optional[string]();
    }

    public func fileStem(&const self) -> optional[string] {
        const nameOpt = self.fileName();
        if (!nameOpt.hasValue()) {
            return optional[string]();
        }
        const name = nameOpt.value();
        const nb = name.bytes();
        var i = nb.len();
        while (i > 1) {
            i -= 1;
            if (nb[i] == 46) {
                return optional[string](sliceStrRange(name, 0, i));
            }
        }
        return optional[string](name);
    }

    public func components(&const self) -> List[string] {
        var out = List[string]();
        const bytes = self.raw.bytes();
        const n = bytes.len();
        const root = parsePathRoot(bytes);
        if (root.rootLen > 0) {
            out.push(sliceStrRange(self.raw, 0, root.rootLen));
        }
        var pos = root.rootLen;
        while (pos < n) {
            while (pos < n && isSeparatorByte(bytes[pos])) {
                pos += 1;
            }
            if (pos >= n) {
                break;
            }
            const start = pos;
            while (pos < n && !isSeparatorByte(bytes[pos])) {
                pos += 1;
            }
            const seg = sliceStrRange(self.raw, start, pos);
            if (seg != ".") {
                out.push(move(seg));
            }
        }
        return out;
    }

    public func normalize(&const self) -> PathBuf {
        const bytes = self.raw.bytes();
        const n = bytes.len();
        const root = parsePathRoot(bytes);
        const rootStr = if (root.rootLen > 0) sliceStrRange(self.raw, 0, root.rootLen) else "";
        var stack = List[string]();
        var pos = root.rootLen;
        while (pos < n) {
            while (pos < n && isSeparatorByte(bytes[pos])) { pos += 1; }
            if (pos >= n) { break; }
            const start = pos;
            while (pos < n && !isSeparatorByte(bytes[pos])) { pos += 1; }
            const seg = sliceStrRange(self.raw, start, pos);
            if (seg == ".") {
                continue;
            }
            if (seg == "..") {
                if (!stack.isEmpty() && stack[stack.len() - 1] != "..") {
                    _ = stack.pop();
                } elif (!root.hasRootDir) {
                    stack.push("..");
                }
            } else {
                stack.push(move(seg));
            }
        }
        var sb = StringBuilder.withCapacity(n);
        if (isWindowsHost()) {
            const rb = rootStr.bytes();
            for (var i: usize = 0; i < rb.len(); i += 1) {
                sb.pushByte(if (rb[i] == 47) cast[u8](92) else rb[i]);
            }
        } else {
            sb.writeStr(rootStr);
        }
        const sep = mainSeparatorStr();
        for (var i: usize = 0; i < stack.len(); i += 1) {
            if (i > 0) {
                sb.writeStr(sep);
            }
            sb.writeStr(stack[i]);
        }
        if (sb.isEmpty()) {
            return PathBuf(".");
        }
        return PathBuf(sb.toString());
    }

    public func toSlash(&const self) -> string {
        if (!isWindowsHost()) {
            return self.raw;
        }
        const bytes = self.raw.bytes();
        var sb = StringBuilder.withCapacity(bytes.len());
        for (var i: usize = 0; i < bytes.len(); i += 1) {
            const b = bytes[i];
            sb.pushByte(if (b == 92) cast[u8](47) else b);
        }
        return sb.toString();
    }

    public func formatTo(&const self, out: &TextSink) -> void { out.writeStr(self.raw); }
    public func __eq__(&const self, other: &const Self) -> bool { return self.raw == other.raw; }
}

// ============================================================================
// PathBuf — Owned mutable cross-platform path
// ============================================================================

public struct PathBuf : Display {
    private var raw: string;

    public func __construct__(&self, path: string = "") -> void {
        self.raw = move(path);
    }

    public static func fromString(path: &const string) -> Self { return Self(path); }
    public func asPath(&const self) -> Path { return Path(self.raw); }
    public func asString(&const self) -> &const string { return self.raw; }
    public func toString(&const self) -> string { return self.raw; }
    public func isEmpty(&const self) -> bool { return self.raw.isEmpty(); }
    public func isAbsolute(&const self) -> bool { return self.asPath().isAbsolute(); }
    public func isRelative(&const self) -> bool { return self.asPath().isRelative(); }
    public func hasRoot(&const self) -> bool { return self.asPath().hasRoot(); }

    public func push(&self, part: &const string) -> void {
        if (part.isEmpty()) {
            return;
        }
        const partRoot = parsePathRoot(part.bytes());
        if (partRoot.isAbs || partRoot.prefixLen > 0) {
            self.raw = part;
            return;
        }
        if (partRoot.hasRootDir) {
            // On Windows, pushing "\abs" onto "C:foo" or "C:\foo" preserves the drive prefix ("C:\abs").
            const selfRoot = parsePathRoot(self.raw.bytes());
            if (isWindowsHost() && selfRoot.prefixLen > 0) {
                self.raw = sliceStrRange(self.raw, 0, selfRoot.prefixLen) + part;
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
        if (isSeparatorByte(curBytes[curBytes.len() - 1]) || (selfRoot.prefixLen == curBytes.len() && !selfRoot.hasRootDir)) {
            // e.g. "C:" + "foo" -> "C:foo"; "a/" + "b" -> "a/b"
            self.raw = self.raw + part;
        } else {
            self.raw = self.raw + mainSeparatorStr() + part;
        }
    }

    public func join(&const self, part: &const string) -> PathBuf {
        var copy = PathBuf(self.raw);
        copy.push(part);
        return copy;
    }

    public func parent(&const self) -> optional[PathBuf] { return self.asPath().parent(); }

    public func pop(&self) -> bool {
        const p = self.parent();
        if (!p.hasValue()) {
            return false;
        }
        self.raw = p.value().toString();
        return true;
    }

    public func fileName(&const self) -> optional[string] { return self.asPath().fileName(); }
    public func extension(&const self) -> optional[string] { return self.asPath().extension(); }
    public func fileStem(&const self) -> optional[string] { return self.asPath().fileStem(); }

    public func withFileName(&const self, newName: &const string) -> PathBuf {
        const p = self.parent();
        if (!p.hasValue()) {
            const root = parsePathRoot(self.raw.bytes());
            if (root.rootLen > 0) {
                var out = PathBuf(sliceStrRange(self.raw, 0, root.rootLen));
                out.push(newName);
                return out;
            }
            return PathBuf(newName);
        }
        if (p.value().isEmpty()) {
            return PathBuf(newName);
        }
        return p.value().join(newName);
    }

    public func withExtension(&const self, ext: &const string) -> PathBuf {
        const stemOpt = self.fileStem();
        if (!stemOpt.hasValue()) {
            return PathBuf(self.raw);
        }
        const newName = if (ext.isEmpty()) stemOpt.value() else (stemOpt.value() + "." + ext);
        return self.withFileName(newName);
    }

    public func components(&const self) -> List[string] { return self.asPath().components(); }
    public func normalize(&const self) -> PathBuf { return self.asPath().normalize(); }
    public func toSlash(&const self) -> string { return self.asPath().toSlash(); }

    public func startsWith(&const self, prefix: &const PathBuf) -> bool {
        const a = self.components();
        const b = prefix.components();
        if (b.len() > a.len()) {
            return false;
        }
        for (var i: usize = 0; i < b.len(); i += 1) {
            if (a[i] != b[i]) {
                return false;
            }
        }
        return true;
    }

    public func endsWith(&const self, suffix: &const PathBuf) -> bool {
        const a = self.components();
        const b = suffix.components();
        if (b.len() > a.len()) {
            return false;
        }
        const offset = a.len() - b.len();
        for (var i: usize = 0; i < b.len(); i += 1) {
            if (a[offset + i] != b[i]) {
                return false;
            }
        }
        return true;
    }

    public func stripPrefix(&const self, prefix: &const PathBuf) -> optional[PathBuf] {
        const a = self.components();
        const b = prefix.components();
        if (b.len() > a.len()) {
            return optional[PathBuf]();
        }
        for (var i: usize = 0; i < b.len(); i += 1) {
            if (a[i] != b[i]) {
                return optional[PathBuf]();
            }
        }
        var out = PathBuf();
        for (var i = b.len(); i < a.len(); i += 1) {
            out.push(a[i]);
        }
        return optional[PathBuf](move(out));
    }

    public func clone(&const self) -> PathBuf { return PathBuf(self.raw); }
    public func formatTo(&const self, out: &TextSink) -> void { out.writeStr(self.raw); }
    public func __eq__(&const self, other: &const Self) -> bool { return self.raw == other.raw; }
}

// ============================================================================
// Top-level convenience path helpers
// ============================================================================

public func join(a: &const string, b: &const string) -> string { return PathBuf(a).join(b).toString(); }

public func parent(p: &const string) -> optional[string] {
    const res = Path(p).parent();
    if (!res.hasValue()) {
        return optional[string]();
    }
    return optional[string](res.value().toString());
}

public func fileName(p: &const string) -> optional[string] { return Path(p).fileName(); }
public func fileStem(p: &const string) -> optional[string] { return Path(p).fileStem(); }
public func extension(p: &const string) -> optional[string] { return Path(p).extension(); }
public func normalize(p: &const string) -> string { return Path(p).normalize().toString(); }
public func isAbsolute(p: &const string) -> bool { return Path(p).isAbsolute(); }
public func withExtension(p: &const string, ext: &const string) -> string { return PathBuf(p).withExtension(ext).toString(); }
