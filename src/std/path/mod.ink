// std.path — Cross-platform Windows & POSIX filesystem path manipulation (PathBuf and helpers).

from std.core import Display, TextSink, fromUtf8Lossy;
from std.collections import List;
from std.fmt import StringBuilder;

#[abi("C"), linkImport("__ink_os_platform_id")]
private func rtOsPlatformId() -> u32;

public func isWindowsHost() -> bool {
    return rtOsPlatformId() == 1;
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

private func rootPrefixLen(bytes: slice[u8]) -> usize {
    const n = bytes.len();
    if (n == 0) {
        return 0;
    }
    if (isWindowsHost()) {
        if (isAsciiDrivePrefix(bytes)) {
            if (n >= 3 && isSeparatorByte(bytes[2])) {
                return 3;
            }
            return 2;
        }
        // UNC prefix: \\server\share or //server/share
        if (n >= 2 && isSeparatorByte(bytes[0]) && isSeparatorByte(bytes[1])) {
            var pos: usize = 2;
            while (pos < n && !isSeparatorByte(bytes[pos])) { pos += 1; }
            if (pos < n) { pos += 1; }
            while (pos < n && !isSeparatorByte(bytes[pos])) { pos += 1; }
            if (pos < n && isSeparatorByte(bytes[pos])) { pos += 1; }
            return pos;
        }
    }
    if (isSeparatorByte(bytes[0])) {
        return 1;
    }
    return 0;
}

private func trimTrailingSeps(bytes: slice[u8]) -> usize {
    const rootLen = rootPrefixLen(bytes);
    var end = bytes.len();
    while (end > rootLen && isSeparatorByte(bytes[end - 1])) {
        end -= 1;
    }
    return end;
}

// ============================================================================
// PathBuf — Owned mutable cross-platform path
// ============================================================================

public struct PathBuf : Display {
    private var raw: string;

    public func __construct__(&self, path: string = "") -> void {
        self.raw = move(path);
    }

    public static func fromString(path: &const string) -> Self {
        return Self(path);
    }

    public func asString(&const self) -> &const string {
        return self.raw;
    }

    public func toString(&const self) -> string {
        return self.raw;
    }

    public func isEmpty(&const self) -> bool {
        return self.raw.isEmpty();
    }

    public func isAbsolute(&const self) -> bool {
        const bytes = self.raw.bytes();
        if (bytes.len() == 0) {
            return false;
        }
        if (isWindowsHost()) {
            if (isAsciiDrivePrefix(bytes)) {
                return bytes.len() >= 3 && isSeparatorByte(bytes[2]);
            }
            return bytes.len() >= 2 && isSeparatorByte(bytes[0]) && isSeparatorByte(bytes[1]);
        }
        return bytes[0] == 47;
    }

    public func isRelative(&const self) -> bool {
        return !self.isAbsolute();
    }

    public func hasRoot(&const self) -> bool {
        return rootPrefixLen(self.raw.bytes()) > 0;
    }

    public func push(&self, part: &const string) -> void {
        if (part.isEmpty()) {
            return;
        }
        const pb = PathBuf(part);
        if (pb.isAbsolute() || pb.hasRoot()) {
            self.raw = part;
            return;
        }
        if (self.raw.isEmpty()) {
            self.raw = part;
            return;
        }
        const curBytes = self.raw.bytes();
        if (isSeparatorByte(curBytes[curBytes.len() - 1])) {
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

    public func parent(&const self) -> optional[PathBuf] {
        const bytes = self.raw.bytes();
        if (bytes.len() == 0) {
            return optional[PathBuf]();
        }
        const rootLen = rootPrefixLen(bytes);
        const end = trimTrailingSeps(bytes);
        if (end <= rootLen) {
            return optional[PathBuf]();
        }
        var cut = end;
        while (cut > rootLen && !isSeparatorByte(bytes[cut - 1])) {
            cut -= 1;
        }
        if (cut <= rootLen) {
            if (rootLen > 0) {
                return optional[PathBuf](PathBuf(fromUtf8Lossy(bytes[0..rootLen])));
            }
            return optional[PathBuf](PathBuf(""));
        }
        var parentEnd = cut;
        while (parentEnd > rootLen && isSeparatorByte(bytes[parentEnd - 1])) {
            parentEnd -= 1;
        }
        if (parentEnd < rootLen) {
            parentEnd = rootLen;
        }
        return optional[PathBuf](PathBuf(fromUtf8Lossy(bytes[0..parentEnd])));
    }

    public func pop(&self) -> bool {
        const p = self.parent();
        if (!p.hasValue()) {
            return false;
        }
        self.raw = p.value().toString();
        return true;
    }

    public func fileName(&const self) -> optional[string] {
        const bytes = self.raw.bytes();
        const rootLen = rootPrefixLen(bytes);
        const end = trimTrailingSeps(bytes);
        if (end <= rootLen) {
            return optional[string]();
        }
        var start = end;
        while (start > rootLen && !isSeparatorByte(bytes[start - 1])) {
            start -= 1;
        }
        const name = fromUtf8Lossy(bytes[start..end]);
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
                return optional[string](fromUtf8Lossy(nb[(i + 1)..nb.len()]));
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
                return optional[string](fromUtf8Lossy(nb[0..i]));
            }
        }
        return optional[string](name);
    }

    public func withFileName(&const self, newName: &const string) -> PathBuf {
        const p = self.parent();
        if (!p.hasValue() || p.value().isEmpty()) {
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

    public func components(&const self) -> List[string] {
        var out = List[string]();
        const bytes = self.raw.bytes();
        const n = bytes.len();
        const rootLen = rootPrefixLen(bytes);
        if (rootLen > 0) {
            out.push(fromUtf8Lossy(bytes[0..rootLen]));
        }
        var pos = rootLen;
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
            const seg = fromUtf8Lossy(bytes[start..pos]);
            if (seg != ".") {
                out.push(move(seg));
            }
        }
        return out;
    }

    public func normalize(&const self) -> PathBuf {
        const bytes = self.raw.bytes();
        const n = bytes.len();
        const rootLen = rootPrefixLen(bytes);
        const rootStr = if (rootLen > 0) fromUtf8Lossy(bytes[0..rootLen]) else "";
        const isAbs = self.isAbsolute();
        var stack = List[string]();
        var pos = rootLen;
        while (pos < n) {
            while (pos < n && isSeparatorByte(bytes[pos])) { pos += 1; }
            if (pos >= n) { break; }
            const start = pos;
            while (pos < n && !isSeparatorByte(bytes[pos])) { pos += 1; }
            const seg = fromUtf8Lossy(bytes[start..pos]);
            if (seg == ".") {
                continue;
            }
            if (seg == "..") {
                if (!stack.isEmpty() && stack[stack.len() - 1] != "..") {
                    _ = stack.pop();
                } elif (!isAbs) {
                    stack.push("..");
                }
            } else {
                stack.push(move(seg));
            }
        }
        var sb = StringBuilder.withCapacity(n);
        sb.writeStr(rootStr);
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
        const bytes = self.raw.bytes();
        var sb = StringBuilder.withCapacity(bytes.len());
        for (var i: usize = 0; i < bytes.len(); i += 1) {
            const b = bytes[i];
            sb.pushByte(if (b == 92) cast[u8](47) else b);
        }
        return sb.toString();
    }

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
        if (!self.startsWith(prefix)) {
            return optional[PathBuf]();
        }
        const a = self.components();
        const b = prefix.components();
        var out = PathBuf();
        for (var i = b.len(); i < a.len(); i += 1) {
            out.push(a[i]);
        }
        return optional[PathBuf](move(out));
    }

    public func clone(&const self) -> PathBuf {
        return PathBuf(self.raw);
    }

    public func formatTo(&const self, out: &TextSink) -> void {
        out.writeStr(self.raw);
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.raw == other.raw;
    }
}

// ============================================================================
// Top-level convenience path helpers
// ============================================================================

public func join(a: &const string, b: &const string) -> string {
    return PathBuf(a).join(b).toString();
}

public func parent(p: &const string) -> optional[string] {
    const res = PathBuf(p).parent();
    if (!res.hasValue()) {
        return optional[string]();
    }
    return optional[string](res.value().toString());
}

public func fileName(p: &const string) -> optional[string] {
    return PathBuf(p).fileName();
}

public func fileStem(p: &const string) -> optional[string] {
    return PathBuf(p).fileStem();
}

public func extension(p: &const string) -> optional[string] {
    return PathBuf(p).extension();
}

public func normalize(p: &const string) -> string {
    return PathBuf(p).normalize().toString();
}

public func isAbsolute(p: &const string) -> bool {
    return PathBuf(p).isAbsolute();
}

public func withExtension(p: &const string, ext: &const string) -> string {
    return PathBuf(p).withExtension(ext).toString();
}
