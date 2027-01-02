// std.encoding.json — Strict RFC 8259 JSON DOM (tagged union with i64/u64/f64 fidelity & SipHash-protected objects), parser, serializer, and safe comptime reflection toJson/fromJson.

from std.core import Debug, Display, Error, MaybeUninit, Result, TextSink, fromUtf8, fromUtf8Unchecked;
from std.core.util import decodeHexNibble, hexDigit;
from std.collections import List, Map, Set;
from std.fmt import StringBuilder;
from std.fmt.strconv import parseF64Bytes, parseI64Bytes, parseU64Bytes;

public struct JsonError : Error, Display, Debug {
    public var msg: string;
    public var offset: usize;
    public var line: usize;
    public var column: usize;

    public func __construct__(&self, msg: string, offset: usize = 0, line: usize = 1, column: usize = 1) -> void {
        self.msg = move(msg);
        self.offset = offset;
        self.line = line;
        self.column = column;
    }

    public func message(&const self) -> string {
        return self.msg + " at line " + self.line.toString() + ", column " + self.column.toString() + " (offset " + self.offset.toString() + ")";
    }

    public func code(&const self) -> i32 {
        return 1;
    }

    public func formatTo(&const self, out: &TextSink) -> void {
        out.writeStr(self.message());
    }

    public func debugTo(&const self, out: &TextSink) -> void {
        out.writeStr("JsonError(\"");
        out.writeStr(self.message());
        out.writeStr("\")");
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.msg == other.msg && self.offset == other.offset && self.line == other.line && self.column == other.column;
    }
}

public struct ParseOptions {
    public var maxDepth: usize;
    public var rejectDuplicateKeys: bool;

    public func __construct__(&self, maxDepth: usize = 128, rejectDuplicateKeys: bool = false) -> void {
        self.maxDepth = maxDepth;
        self.rejectDuplicateKeys = rejectDuplicateKeys;
    }
}

public interface ToJson {
    func toJson(&const self) -> JsonValue;
}

public enum JsonKind {
    case Null = 0, Bool = 1, Number = 2, String = 3, Array = 4, Object = 5;
}

private enum JsonTag {
    case Null = 0, Bool = 1, NumI64 = 2, NumU64 = 3, NumF64 = 4, NumF64OutOfIntRange = 5, String = 6, Array = 7, Object = 8;
}

private union JsonPayload {
    var empty: u8 = 0;
    var boolVal: bool;
    var i64Val: i64;
    var u64Val: u64;
    var f64Val: f64;
    var strVal: string;
    var arrPtr: *u8;
    var objPtr: *u8;
}

private func i64EqualsF64Exact(iv: i64, fv: f64) -> bool {
    if (!fv.isFinite() || fv < -9223372036854775808.0 || fv >= 9223372036854775808.0) {
        return false;
    }
    const truncated = cast[i64](fv);
    return truncated == iv && cast[f64](truncated) == fv;
}

private func u64EqualsF64Exact(uv: u64, fv: f64) -> bool {
    if (!fv.isFinite() || fv < 0.0 || fv >= 18446744073709551616.0) {
        return false;
    }
    const truncated = cast[u64](fv);
    return truncated == uv && cast[f64](truncated) == fv;
}

// ============================================================================
// JsonValue — Tagged-union JSON DOM with exact i64/u64/f64 preservation
// ============================================================================

#[noncopyable]
public struct JsonValue : Display, Debug {
    private var tag: JsonTag;
    private var payload: JsonPayload;

    public func __construct__(&self) -> void {
        self.tag = JsonTag.Null;
        self.payload = JsonPayload();
    }

    public static func null() -> Self {
        return Self();
    }

    public static func fromBool(v: bool) -> Self {
        var j = Self();
        j.tag = JsonTag.Bool;
        j.payload.boolVal = v;
        return j;
    }

    public static func fromInt(v: i64) -> Self {
        var j = Self();
        j.tag = JsonTag.NumI64;
        j.payload.i64Val = v;
        return j;
    }

    public static func fromUInt(v: u64) -> Self {
        var j = Self();
        j.tag = JsonTag.NumU64;
        j.payload.u64Val = v;
        return j;
    }

    public static func fromFloat(v: f64) -> Self {
        var j = Self();
        if (!v.isFinite()) {
            return j;
        }
        j.tag = JsonTag.NumF64;
        j.payload.f64Val = v;
        return j;
    }

    private static func fromOutOfIntRangeFloat(v: f64) -> Self {
        var j = Self();
        if (!v.isFinite()) {
            return j;
        }
        j.tag = JsonTag.NumF64OutOfIntRange;
        j.payload.f64Val = v;
        return j;
    }

    public static func tryFromFloat(v: f64) -> Result[Self, JsonError] {
        if (!v.isFinite()) {
            return Result[Self, JsonError].err(JsonError("non-finite float is not valid JSON"));
        }
        var j = Self();
        j.tag = JsonTag.NumF64;
        j.payload.f64Val = v;
        return Result[Self, JsonError].ok(move(j));
    }

    public static func fromString(v: string) -> Self {
        var j = Self();
        j.tag = JsonTag.String;
        _ = new[addrOf(j.payload.strVal)] string(move(v));
        return j;
    }

    public static func array() -> Self {
        var j = Self();
        j.tag = JsonTag.Array;
        j.payload.arrPtr = ptrCast[*u8](new List[JsonValue]());
        return j;
    }

    public static func object() -> Self {
        var j = Self();
        j.tag = JsonTag.Object;
        // Use per-object 128-bit randomized SipHash keys to resist JSON key-collision HashDoS.
        const m = new Map[string, JsonValue]();
        *m = Map[string, JsonValue].withRandomState();
        j.payload.objPtr = ptrCast[*u8](m);
        return j;
    }

    public func kind(&const self) -> JsonKind {
        switch (self.tag) {
            case JsonTag.Null: { return JsonKind.Null; }
            case JsonTag.Bool: { return JsonKind.Bool; }
            case JsonTag.NumI64: { return JsonKind.Number; }
            case JsonTag.NumU64: { return JsonKind.Number; }
            case JsonTag.NumF64: { return JsonKind.Number; }
            case JsonTag.NumF64OutOfIntRange: { return JsonKind.Number; }
            case JsonTag.String: { return JsonKind.String; }
            case JsonTag.Array: { return JsonKind.Array; }
            case JsonTag.Object: { return JsonKind.Object; }
        }
    }

    public func isNull(&const self) -> bool { return self.tag == JsonTag.Null; }
    public func isBool(&const self) -> bool { return self.tag == JsonTag.Bool; }
    public func isNumber(&const self) -> bool { return self.tag == JsonTag.NumI64 || self.tag == JsonTag.NumU64 || self.tag == JsonTag.NumF64 || self.tag == JsonTag.NumF64OutOfIntRange; }
    public func isString(&const self) -> bool { return self.tag == JsonTag.String; }
    public func isArray(&const self) -> bool { return self.tag == JsonTag.Array; }
    public func isObject(&const self) -> bool { return self.tag == JsonTag.Object; }

    public func asBool(&const self) -> optional[bool] {
        if (self.tag != JsonTag.Bool) { return optional[bool](); }
        return optional[bool](self.payload.boolVal);
    }

    public func asI64(&const self) -> optional[i64] {
        if (self.tag == JsonTag.NumI64) {
            return optional[i64](self.payload.i64Val);
        }
        if (self.tag == JsonTag.NumU64) {
            if (self.payload.u64Val <= cast[u64](i64.MAX)) {
                return optional[i64](cast[i64](self.payload.u64Val));
            }
            return optional[i64]();
        }
        if (self.tag == JsonTag.NumF64) {
            const v = self.payload.f64Val;
            if (v.isFinite() && v >= -9223372036854775808.0 && v < 9223372036854775808.0) {
                const iv = cast[i64](v);
                if (cast[f64](iv) == v) {
                    return optional[i64](iv);
                }
            }
        }
        return optional[i64]();
    }

    public func asU64(&const self) -> optional[u64] {
        if (self.tag == JsonTag.NumU64) {
            return optional[u64](self.payload.u64Val);
        }
        if (self.tag == JsonTag.NumI64) {
            if (self.payload.i64Val >= 0) {
                return optional[u64](cast[u64](self.payload.i64Val));
            }
            return optional[u64]();
        }
        if (self.tag == JsonTag.NumF64) {
            const v = self.payload.f64Val;
            if (v.isFinite() && v >= 0.0 && v < 18446744073709551616.0) {
                const uv = cast[u64](v);
                if (cast[f64](uv) == v) {
                    return optional[u64](uv);
                }
            }
        }
        return optional[u64]();
    }

    public func asF64(&const self) -> optional[f64] {
        if (self.tag == JsonTag.NumF64 || self.tag == JsonTag.NumF64OutOfIntRange) {
            return optional[f64](self.payload.f64Val);
        }
        if (self.tag == JsonTag.NumI64) {
            return optional[f64](cast[f64](self.payload.i64Val));
        }
        if (self.tag == JsonTag.NumU64) {
            return optional[f64](cast[f64](self.payload.u64Val));
        }
        return optional[f64]();
    }

    public func asString(&const self) -> *const string {
        if (self.tag != JsonTag.String) { return nullptr; }
        return addrOf(self.payload.strVal);
    }

    private func resetStorage(&self) -> void {
        if (self.tag == JsonTag.String) {
            self.payload.strVal.__deinit__();
            self.payload = JsonPayload();
            self.tag = JsonTag.Null;
            return;
        }
        if ((self.tag != JsonTag.Array || self.payload.arrPtr == nullptr) && (self.tag != JsonTag.Object || self.payload.objPtr == nullptr)) {
            self.payload = JsonPayload();
            self.tag = JsonTag.Null;
            return;
        }
        // Iterative worklist destruction avoids call-stack overflow on arbitrarily deep JSON trees.
        var arrWork = List[*List[JsonValue]]();
        var objWork = List[*Map[string, JsonValue]]();
        if (self.tag == JsonTag.Array) {
            arrWork.push(ptrCast[*List[JsonValue]](self.payload.arrPtr));
            self.payload.arrPtr = nullptr;
        } else {
            objWork.push(ptrCast[*Map[string, JsonValue]](self.payload.objPtr));
            self.payload.objPtr = nullptr;
        }
        self.payload = JsonPayload();
        self.tag = JsonTag.Null;
        while (!arrWork.isEmpty() || !objWork.isEmpty()) {
            while (!arrWork.isEmpty()) {
                const lp = arrWork.pop().value();
                while (!lp->isEmpty()) {
                    var childOpt = lp->pop();
                    var child = childOpt.take();
                    if (child.tag == JsonTag.Array && child.payload.arrPtr != nullptr) {
                        arrWork.push(ptrCast[*List[JsonValue]](child.payload.arrPtr));
                        child.payload.arrPtr = nullptr;
                        child.tag = JsonTag.Null;
                    } elif (child.tag == JsonTag.Object && child.payload.objPtr != nullptr) {
                        objWork.push(ptrCast[*Map[string, JsonValue]](child.payload.objPtr));
                        child.payload.objPtr = nullptr;
                        child.tag = JsonTag.Null;
                    }
                }
                delete lp;
            }
            while (!objWork.isEmpty()) {
                const mp = objWork.pop().value();
                for (&entry in *mp) {
                    const vp = &entry.valueMut();
                    if (vp->tag == JsonTag.Array && vp->payload.arrPtr != nullptr) {
                        arrWork.push(ptrCast[*List[JsonValue]](vp->payload.arrPtr));
                        vp->payload.arrPtr = nullptr;
                        vp->tag = JsonTag.Null;
                    } elif (vp->tag == JsonTag.Object && vp->payload.objPtr != nullptr) {
                        objWork.push(ptrCast[*Map[string, JsonValue]](vp->payload.objPtr));
                        vp->payload.objPtr = nullptr;
                        vp->tag = JsonTag.Null;
                    }
                }
                delete mp;
            }
        }
    }

    public func push(&self, item: JsonValue) -> void {
        if (self.tag != JsonTag.Array || self.payload.arrPtr == nullptr) {
            self.resetStorage();
            self.tag = JsonTag.Array;
            self.payload.arrPtr = ptrCast[*u8](new List[JsonValue]());
        }
        ptrCast[*List[JsonValue]](self.payload.arrPtr)->push(move(item));
    }

    public func set(&self, key: string, val: JsonValue) -> void {
        if (self.tag != JsonTag.Object || self.payload.objPtr == nullptr) {
            self.resetStorage();
            self.tag = JsonTag.Object;
            const m = new Map[string, JsonValue]();
            *m = Map[string, JsonValue].withRandomState();
            self.payload.objPtr = ptrCast[*u8](m);
        }
        _ = ptrCast[*Map[string, JsonValue]](self.payload.objPtr)->insert(move(key), move(val));
    }

    public func get(&const self, key: &const string) -> *const JsonValue {
        const obj = self.asObject();
        if (obj == nullptr) { return nullptr; }
        return obj->get(key);
    }

    public func at(&const self, idx: usize) -> *const JsonValue {
        const arr = self.asArray();
        if (arr == nullptr) { return nullptr; }
        return arr->get(idx);
    }

    public func len(&const self) -> usize {
        if (self.tag == JsonTag.Array && self.payload.arrPtr != nullptr) { return self.asArray()->len(); }
        if (self.tag == JsonTag.Object && self.payload.objPtr != nullptr) { return self.asObject()->len(); }
        if (self.tag == JsonTag.String) { return self.payload.strVal.len(); }
        return 0;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) { return; }
        self.resetStorage();
        self.tag = other.tag;
        switch (other.tag) {
            case JsonTag.Null: {}
            case JsonTag.Bool: { self.payload.boolVal = other.payload.boolVal; }
            case JsonTag.NumI64: { self.payload.i64Val = other.payload.i64Val; }
            case JsonTag.NumU64: { self.payload.u64Val = other.payload.u64Val; }
            case JsonTag.NumF64: { self.payload.f64Val = other.payload.f64Val; }
            case JsonTag.NumF64OutOfIntRange: { self.payload.f64Val = other.payload.f64Val; }
            case JsonTag.String: {
                var movedStr: string = "";
                swap(movedStr, other.payload.strVal);
                _ = new[addrOf(self.payload.strVal)] string(move(movedStr));
                other.payload.strVal.__deinit__();
            }
            case JsonTag.Array: {
                self.payload.arrPtr = other.payload.arrPtr;
                other.payload.arrPtr = nullptr;
            }
            case JsonTag.Object: {
                self.payload.objPtr = other.payload.objPtr;
                other.payload.objPtr = nullptr;
            }
        }
        other.payload = JsonPayload();
        other.tag = JsonTag.Null;
    }

    public func __deinit__(&self) -> void {
        self.resetStorage();
    }

    private func cloneDepth(&const self, depth: usize) -> JsonValue {
        if (depth > MaxJsonDepth) {
            return Self.null();
        }
        switch (self.tag) {
            case JsonTag.Null: { return Self.null(); }
            case JsonTag.Bool: { return Self.fromBool(self.payload.boolVal); }
            case JsonTag.NumI64: { return Self.fromInt(self.payload.i64Val); }
            case JsonTag.NumU64: { return Self.fromUInt(self.payload.u64Val); }
            case JsonTag.NumF64: { return Self.fromFloat(self.payload.f64Val); }
            case JsonTag.NumF64OutOfIntRange: { return Self.fromOutOfIntRangeFloat(self.payload.f64Val); }
            case JsonTag.String: { return Self.fromString(self.payload.strVal); }
            case JsonTag.Array: {
                var arr = Self.array();
                const src = self.asArray();
                if (src != nullptr) {
                    for (var i: usize = 0; i < src->len(); i += 1) {
                        arr.push((*src)[i].cloneDepth(depth + 1));
                    }
                }
                return arr;
            }
            case JsonTag.Object: {
                var obj = Self.object();
                const src = self.asObject();
                if (src != nullptr) {
                    for (&const entry in *src) {
                        obj.set(entry.key, entry.value().cloneDepth(depth + 1));
                    }
                }
                return obj;
            }
        }
    }

    public func clone(&const self) -> JsonValue {
        return self.cloneDepth(0);
    }

    private func eqDepth(&const self, other: &const Self, depth: usize) -> bool {
        if (depth > MaxJsonDepth) { return false; }
        if (self.kind() != other.kind()) { return false; }
        switch (self.kind()) {
            case JsonKind.Null: { return true; }
            case JsonKind.Bool: { return self.payload.boolVal == other.payload.boolVal; }
            case JsonKind.Number: {
                if (self.tag == JsonTag.NumI64) {
                    if (other.tag == JsonTag.NumI64) { return self.payload.i64Val == other.payload.i64Val; }
                    if (other.tag == JsonTag.NumU64) { return self.payload.i64Val >= 0 && cast[u64](self.payload.i64Val) == other.payload.u64Val; }
                    if (other.tag == JsonTag.NumF64OutOfIntRange) { return false; }
                    return i64EqualsF64Exact(self.payload.i64Val, other.payload.f64Val);
                }
                if (self.tag == JsonTag.NumU64) {
                    if (other.tag == JsonTag.NumU64) { return self.payload.u64Val == other.payload.u64Val; }
                    if (other.tag == JsonTag.NumI64) { return other.payload.i64Val >= 0 && self.payload.u64Val == cast[u64](other.payload.i64Val); }
                    if (other.tag == JsonTag.NumF64OutOfIntRange) { return false; }
                    return u64EqualsF64Exact(self.payload.u64Val, other.payload.f64Val);
                }
                if (other.tag == JsonTag.NumF64 || other.tag == JsonTag.NumF64OutOfIntRange) {
                    return self.payload.f64Val == other.payload.f64Val;
                }
                if (self.tag == JsonTag.NumF64OutOfIntRange) { return false; }
                if (other.tag == JsonTag.NumI64) { return i64EqualsF64Exact(other.payload.i64Val, self.payload.f64Val); }
                return u64EqualsF64Exact(other.payload.u64Val, self.payload.f64Val);
            }
            case JsonKind.String: { return self.payload.strVal == other.payload.strVal; }
            case JsonKind.Array: {
                const a = self.asArray();
                const b = other.asArray();
                if (a == nullptr || b == nullptr) { return a == b; }
                if (a->len() != b->len()) { return false; }
                for (var i: usize = 0; i < a->len(); i += 1) {
                    if (!(*a)[i].eqDepth((*b)[i], depth + 1)) { return false; }
                }
                return true;
            }
            case JsonKind.Object: {
                const a = self.asObject();
                const b = other.asObject();
                if (a == nullptr || b == nullptr) { return a == b; }
                if (a->len() != b->len()) { return false; }
                for (&const entry in *a) {
                    const ov = b->get(entry.key);
                    if (ov == nullptr || !ov->eqDepth(entry.value(), depth + 1)) { return false; }
                }
                return true;
            }
        }
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.eqDepth(other, 0);
    }

    public func formatTo(&const self, out: &TextSink) -> void {
        out.writeStr(stringify(self));
    }

    public func debugTo(&const self, out: &TextSink) -> void {
        out.writeStr(stringify(self));
    }
}

extend JsonValue {
    public func asArray(&const self) -> *const List[JsonValue] {
        if (self.tag != JsonTag.Array || self.payload.arrPtr == nullptr) { return nullptr; }
        return ptrCast[*const List[JsonValue]](self.payload.arrPtr);
    }

    public func asArrayMut(&self) -> *List[JsonValue] {
        if (self.tag != JsonTag.Array || self.payload.arrPtr == nullptr) { return nullptr; }
        return ptrCast[*List[JsonValue]](self.payload.arrPtr);
    }

    public func asObject(&const self) -> *const Map[string, JsonValue] {
        if (self.tag != JsonTag.Object || self.payload.objPtr == nullptr) { return nullptr; }
        return ptrCast[*const Map[string, JsonValue]](self.payload.objPtr);
    }

    public func asObjectMut(&self) -> *Map[string, JsonValue] {
        if (self.tag != JsonTag.Object || self.payload.objPtr == nullptr) { return nullptr; }
        return ptrCast[*Map[string, JsonValue]](self.payload.objPtr);
    }
}

// ============================================================================
// RFC 8259 Parser
// ============================================================================

private comptime const MaxJsonDepth: usize = 128;

private func computeLineCol(bytes: slice[u8], offset: usize) -> tuple[usize, usize] {
    const limit = if (offset < bytes.len()) offset else bytes.len();
    var line: usize = 1;
    var col: usize = 1;
    for (var i: usize = 0; i < limit; i += 1) {
        if (bytes.getUnchecked(i) == 10) {
            line += 1;
            col = 1;
        } else {
            col += 1;
        }
    }
    return (line, col);
}

private struct JsonParser {
    private var bytes: slice[u8];
    private var pos: usize;
    private var opts: ParseOptions;

    public func __construct__(&self, bytes: slice[u8], opts: ParseOptions = ParseOptions()) -> void {
        self.bytes = bytes;
        self.pos = 0;
        self.opts = opts;
    }

    private func makeError(&const self, msg: string, off: usize) -> JsonError {
        const (ln, col) = computeLineCol(self.bytes, off);
        return JsonError(move(msg), off, ln, col);
    }

    private func skipWs(&self) -> void {
        const n = self.bytes.len();
        while (self.pos < n) {
            const b = self.bytes[self.pos];
            if (b == 32 || b == 9 || b == 10 || b == 13) {
                self.pos += 1;
            } else {
                break;
            }
        }
    }

    private func parseHex4(&self) -> Result[u32, JsonError] {
        if (self.pos + 4 > self.bytes.len()) {
            return Result[u32, JsonError].err(JsonError("incomplete \\uXXXX escape", self.pos));
        }
        var v: u32 = 0;
        for (var i: usize = 0; i < 4; i += 1) {
            const d = decodeHexNibble(self.bytes[self.pos + i]);
            if (d < 0) {
                return Result[u32, JsonError].err(JsonError("invalid hex digit in \\u escape", self.pos + i));
            }
            v = (v << 4) | cast[u32](d);
        }
        self.pos += 4;
        return Result[u32, JsonError].ok(v);
    }

    private func parseString(&self) -> Result[string, JsonError] {
        const n = self.bytes.len();
        if (self.pos >= n || self.bytes.getUnchecked(self.pos) != 34) {
            return Result[string, JsonError].err(JsonError("expected '\"'", self.pos));
        }
        self.pos += 1;
        // Fast path: scan unescaped strings directly from the already-validated UTF-8 source slice.
        const contentStart = self.pos;
        while (self.pos < n) {
            const b = self.bytes.getUnchecked(self.pos);
            if (b == 34) { // '"'
                const out = fromUtf8Unchecked(self.bytes[contentStart..self.pos]);
                self.pos += 1;
                return Result[string, JsonError].ok(move(out));
            }
            if (b < 0x20) {
                return Result[string, JsonError].err(JsonError("unescaped control character in JSON string", self.pos));
            }
            if (b == 92) { // '\\'
                break;
            }
            self.pos += 1;
        }
        if (self.pos >= n) {
            return Result[string, JsonError].err(JsonError("unterminated JSON string", self.pos));
        }
        var sb = StringBuilder.withCapacity((self.pos - contentStart) + 32);
        if (self.pos > contentStart) {
            sb.writeBytes(self.bytes[contentStart..self.pos]);
        }
        var chunkStart = self.pos;
        while (self.pos < n) {
            const b = self.bytes.getUnchecked(self.pos);
            if (b == 34) { // '"'
                if (self.pos > chunkStart) {
                    sb.writeBytes(self.bytes[chunkStart..self.pos]);
                }
                self.pos += 1;
                return Result[string, JsonError].ok(fromUtf8Unchecked(sb.asBytes()));
            }
            if (b < 0x20) {
                return Result[string, JsonError].err(JsonError("unescaped control character in JSON string", self.pos));
            }
            if (b == 92) { // '\\'
                if (self.pos > chunkStart) {
                    sb.writeBytes(self.bytes[chunkStart..self.pos]);
                }
                self.pos += 1;
                if (self.pos >= n) {
                    return Result[string, JsonError].err(JsonError("unterminated escape sequence", self.pos));
                }
                const esc = self.bytes.getUnchecked(self.pos);
                self.pos += 1;
                if (esc == 34) { sb.pushByte(34); }
                elif (esc == 92) { sb.pushByte(92); }
                elif (esc == 47) { sb.pushByte(47); }
                elif (esc == 98) { sb.pushByte(8); }
                elif (esc == 102) { sb.pushByte(12); }
                elif (esc == 110) { sb.pushByte(10); }
                elif (esc == 114) { sb.pushByte(13); }
                elif (esc == 116) { sb.pushByte(9); }
                elif (esc == 117) { // 'u'
                    var u1Res = self.parseHex4();
                    if (u1Res.isErr()) { return Result[string, JsonError].err(u1Res.takeError()); }
                    const u1 = u1Res.value();
                    if (u1 >= 0xD800 && u1 <= 0xDBFF) {
                        if (self.pos + 2 > n || self.bytes.getUnchecked(self.pos) != 92 || self.bytes.getUnchecked(self.pos + 1) != 117) {
                            return Result[string, JsonError].err(JsonError("unpaired high surrogate in JSON string", self.pos));
                        }
                        self.pos += 2;
                        var u2Res = self.parseHex4();
                        if (u2Res.isErr()) { return Result[string, JsonError].err(u2Res.takeError()); }
                        const u2 = u2Res.value();
                        if (u2 < 0xDC00 || u2 > 0xDFFF) {
                            return Result[string, JsonError].err(JsonError("invalid low surrogate in JSON string", self.pos));
                        }
                        const cp = 0x10000 + (((u1 - 0xD800) << 10) | (u2 - 0xDC00));
                        sb.pushChar(char.fromU32(cp).value());
                    } elif (u1 >= 0xDC00 && u1 <= 0xDFFF) {
                        return Result[string, JsonError].err(JsonError("unexpected low surrogate in JSON string", self.pos));
                    } else {
                        sb.pushChar(char.fromU32(u1).value());
                    }
                } else {
                    return Result[string, JsonError].err(JsonError("invalid escape character", self.pos - 1));
                }
                chunkStart = self.pos;
            } else {
                self.pos += 1;
            }
        }
        return Result[string, JsonError].err(JsonError("unterminated JSON string", self.pos));
    }

    private func parseNumber(&self) -> Result[JsonValue, JsonError] {
        const start = self.pos;
        const n = self.bytes.len();
        var isNegative = false;
        var isFloat = false;
        if (self.pos < n && self.bytes.getUnchecked(self.pos) == 45) {
            isNegative = true;
            self.pos += 1;
        }
        if (self.pos >= n) { return Result[JsonValue, JsonError].err(JsonError("invalid JSON number", start)); }
        if (self.bytes.getUnchecked(self.pos) == 48) {
            self.pos += 1;
            if (self.pos < n && self.bytes.getUnchecked(self.pos) >= 48 && self.bytes.getUnchecked(self.pos) <= 57) {
                return Result[JsonValue, JsonError].err(JsonError("leading zero in JSON number", start));
            }
        } elif (self.bytes.getUnchecked(self.pos) >= 49 && self.bytes.getUnchecked(self.pos) <= 57) {
            while (self.pos < n && self.bytes.getUnchecked(self.pos) >= 48 && self.bytes.getUnchecked(self.pos) <= 57) {
                self.pos += 1;
            }
        } else {
            return Result[JsonValue, JsonError].err(JsonError("invalid JSON number", start));
        }
        if (self.pos < n && self.bytes.getUnchecked(self.pos) == 46) {
            isFloat = true;
            self.pos += 1;
            const fracStart = self.pos;
            while (self.pos < n && self.bytes.getUnchecked(self.pos) >= 48 && self.bytes.getUnchecked(self.pos) <= 57) {
                self.pos += 1;
            }
            if (self.pos == fracStart) {
                return Result[JsonValue, JsonError].err(JsonError("missing digits after decimal point", self.pos));
            }
        }
        if (self.pos < n && (self.bytes.getUnchecked(self.pos) == 101 || self.bytes.getUnchecked(self.pos) == 69)) {
            isFloat = true;
            self.pos += 1;
            if (self.pos < n && (self.bytes.getUnchecked(self.pos) == 43 || self.bytes.getUnchecked(self.pos) == 45)) { self.pos += 1; }
            const expStart = self.pos;
            while (self.pos < n && self.bytes.getUnchecked(self.pos) >= 48 && self.bytes.getUnchecked(self.pos) <= 57) {
                self.pos += 1;
            }
            if (self.pos == expStart) {
                return Result[JsonValue, JsonError].err(JsonError("missing exponent digits", self.pos));
            }
        }
        const numSlice = self.bytes[start..self.pos];
        if (!isFloat) {
            const iv = parseI64Bytes(numSlice);
            if (iv.isOk()) {
                return Result[JsonValue, JsonError].ok(JsonValue.fromInt(iv.value()));
            }
            if (!isNegative) {
                const uv = parseU64Bytes(numSlice);
                if (uv.isOk()) {
                    return Result[JsonValue, JsonError].ok(JsonValue.fromUInt(uv.value()));
                }
            }
            const fvOverflow = parseF64Bytes(numSlice);
            if (fvOverflow.isErr() || !fvOverflow.value().isFinite()) {
                return Result[JsonValue, JsonError].err(JsonError("JSON number out of f64 range", start));
            }
            return Result[JsonValue, JsonError].ok(JsonValue.fromOutOfIntRangeFloat(fvOverflow.value()));
        }
        const fv = parseF64Bytes(numSlice);
        if (fv.isErr() || !fv.value().isFinite()) {
            return Result[JsonValue, JsonError].err(JsonError("JSON number out of f64 range", start));
        }
        return Result[JsonValue, JsonError].ok(JsonValue.fromFloat(fv.value()));
    }

    private func expectLiteral(&self, lit: &const string) -> bool {
        const lb = lit.bytes();
        if (self.pos + lb.len() > self.bytes.len()) { return false; }
        for (var i: usize = 0; i < lb.len(); i += 1) {
            if (self.bytes[self.pos + i] != lb[i]) { return false; }
        }
        self.pos += lb.len();
        return true;
    }

    public func parseValue(&self, depth: usize) -> Result[JsonValue, JsonError] {
        if (depth > self.opts.maxDepth) {
            return Result[JsonValue, JsonError].err(self.makeError("JSON nesting depth exceeded", self.pos));
        }
        self.skipWs();
        if (self.pos >= self.bytes.len()) {
            return Result[JsonValue, JsonError].err(self.makeError("unexpected end of JSON input", self.pos));
        }
        const b = self.bytes[self.pos];
        if (b == 110) { // 'n'
            if (self.expectLiteral("null")) { return Result[JsonValue, JsonError].ok(JsonValue.null()); }
            return Result[JsonValue, JsonError].err(self.makeError("expected 'null'", self.pos));
        }
        if (b == 116) { // 't'
            if (self.expectLiteral("true")) { return Result[JsonValue, JsonError].ok(JsonValue.fromBool(true)); }
            return Result[JsonValue, JsonError].err(self.makeError("expected 'true'", self.pos));
        }
        if (b == 102) { // 'f'
            if (self.expectLiteral("false")) { return Result[JsonValue, JsonError].ok(JsonValue.fromBool(false)); }
            return Result[JsonValue, JsonError].err(self.makeError("expected 'false'", self.pos));
        }
        if (b == 34) { // '"'
            var s = self.parseString();
            if (s.isErr()) { return Result[JsonValue, JsonError].err(s.takeError()); }
            return Result[JsonValue, JsonError].ok(JsonValue.fromString(s.take()));
        }
        if (b == 91) { // '['
            self.pos += 1;
            var arr = JsonValue.array();
            self.skipWs();
            if (self.pos < self.bytes.len() && self.bytes[self.pos] == 93) {
                self.pos += 1;
                return Result[JsonValue, JsonError].ok(move(arr));
            }
            while (true) {
                var item = self.parseValue(depth + 1);
                if (item.isErr()) { return Result[JsonValue, JsonError].err(item.takeError()); }
                arr.push(item.take());
                self.skipWs();
                if (self.pos >= self.bytes.len()) {
                    return Result[JsonValue, JsonError].err(self.makeError("unterminated JSON array", self.pos));
                }
                if (self.bytes[self.pos] == 93) {
                    self.pos += 1;
                    return Result[JsonValue, JsonError].ok(move(arr));
                }
                if (self.bytes[self.pos] != 44) {
                    return Result[JsonValue, JsonError].err(self.makeError("expected ',' or ']' in JSON array", self.pos));
                }
                self.pos += 1;
            }
        }
        if (b == 123) { // '{'
            self.pos += 1;
            var obj = JsonValue.object();
            self.skipWs();
            if (self.pos < self.bytes.len() && self.bytes[self.pos] == 125) {
                self.pos += 1;
                return Result[JsonValue, JsonError].ok(move(obj));
            }
            while (true) {
                self.skipWs();
                const keyStart = self.pos;
                var kRes = self.parseString();
                if (kRes.isErr()) { return Result[JsonValue, JsonError].err(kRes.takeError()); }
                var key = kRes.take();
                if (self.opts.rejectDuplicateKeys && obj.get(key) != nullptr) {
                    return Result[JsonValue, JsonError].err(self.makeError("duplicate JSON object key '" + key + "'", keyStart));
                }
                self.skipWs();
                if (self.pos >= self.bytes.len() || self.bytes[self.pos] != 58) {
                    return Result[JsonValue, JsonError].err(self.makeError("expected ':' after JSON object key", self.pos));
                }
                self.pos += 1;
                var vRes = self.parseValue(depth + 1);
                if (vRes.isErr()) { return Result[JsonValue, JsonError].err(vRes.takeError()); }
                obj.set(move(key), vRes.take());
                self.skipWs();
                if (self.pos >= self.bytes.len()) {
                    return Result[JsonValue, JsonError].err(self.makeError("unterminated JSON object", self.pos));
                }
                if (self.bytes[self.pos] == 125) {
                    self.pos += 1;
                    return Result[JsonValue, JsonError].ok(move(obj));
                }
                if (self.bytes[self.pos] != 44) {
                    return Result[JsonValue, JsonError].err(self.makeError("expected ',' or '}' in JSON object", self.pos));
                }
                self.pos += 1;
            }
        }
        if (b == 45 || (b >= 48 && b <= 57)) {
            return self.parseNumber();
        }
        return Result[JsonValue, JsonError].err(self.makeError("unexpected character in JSON input", self.pos));
    }

    public func expectEnd(&self) -> Result[tuple[], JsonError] {
        self.skipWs();
        if (self.pos != self.bytes.len()) {
            return Result[tuple[], JsonError].err(self.makeError("trailing characters after JSON value", self.pos));
        }
        return Result[tuple[], JsonError].ok(());
    }
}

public func parseWithOptions(text: &const string, opts: ParseOptions) -> Result[JsonValue, JsonError] {
    var parser = JsonParser(text.bytes(), opts);
    var val = parser.parseValue(0);
    if (val.isErr()) {
        return val;
    }
    var endCheck = parser.expectEnd();
    if (endCheck.isErr()) {
        return Result[JsonValue, JsonError].err(endCheck.takeError());
    }
    return val;
}

public func parse(text: &const string) -> Result[JsonValue, JsonError] {
    return parseWithOptions(text, ParseOptions());
}

public func parseBytesWithOptions(bytes: slice[u8], opts: ParseOptions) -> Result[JsonValue, JsonError] {
    var utf = fromUtf8(bytes);
    if (utf.isErr()) {
        const off = utf.error().validUpTo;
        const (ln, col) = computeLineCol(bytes, off);
        return Result[JsonValue, JsonError].err(JsonError("invalid UTF-8 in JSON byte input", off, ln, col));
    }
    const text = utf.take();
    return parseWithOptions(text, opts);
}

public func parseBytes(bytes: slice[u8]) -> Result[JsonValue, JsonError] {
    return parseBytesWithOptions(bytes, ParseOptions());
}

// ============================================================================
// Serializer (compact & pretty)
// ============================================================================

private func writeJsonEscaped(sb: &StringBuilder, s: &const string) -> void {
    sb.pushByte(34); // '"'
    const bytes = s.bytes();
    const n = bytes.len();
    var spanStart: usize = 0;
    for (var i: usize = 0; i < n; i += 1) {
        const b = bytes.getUnchecked(i);
        if (b == 34 || b == 92 || b < 0x20) {
            if (i > spanStart) {
                sb.writeBytes(bytes[spanStart..i]);
            }
            if (b == 34) { sb.writeStr("\\\""); }
            elif (b == 92) { sb.writeStr("\\\\"); }
            elif (b == 8) { sb.writeStr("\\b"); }
            elif (b == 12) { sb.writeStr("\\f"); }
            elif (b == 10) { sb.writeStr("\\n"); }
            elif (b == 13) { sb.writeStr("\\r"); }
            elif (b == 9) { sb.writeStr("\\t"); }
            else {
                sb.writeStr("\\u00");
                sb.pushByte(hexDigit(b >> 4, false));
                sb.pushByte(hexDigit(b & 0x0F, false));
            }
            spanStart = i + 1;
        }
    }
    if (n > spanStart) {
        sb.writeBytes(bytes[spanStart..n]);
    }
    sb.pushByte(34);
}

private func writeJsonValue(sb: &StringBuilder, val: &const JsonValue, pretty: bool, indentStep: usize, level: usize) -> void {
    if (level > MaxJsonDepth) {
        sb.writeStr("null");
        return;
    }
    switch (val.tag) {
        case JsonTag.Null: { sb.writeStr("null"); }
        case JsonTag.Bool: { sb.writeStr(if (val.payload.boolVal) "true" else "false"); }
        case JsonTag.NumI64: { sb.pushInt(val.payload.i64Val); }
        case JsonTag.NumU64: { sb.pushUInt(val.payload.u64Val); }
        case JsonTag.NumF64: { sb.pushFloat(val.payload.f64Val); }
        case JsonTag.NumF64OutOfIntRange: { sb.pushFloat(val.payload.f64Val); }
        case JsonTag.String: { writeJsonEscaped(sb, val.payload.strVal); }
        case JsonTag.Array: {
            const arr = val.asArray();
            if (arr == nullptr || arr->isEmpty()) {
                sb.writeStr("[]");
                return;
            }
            sb.pushByte(91); // '['
            for (var i: usize = 0; i < arr->len(); i += 1) {
                if (i > 0) { sb.pushByte(44); }
                if (pretty) {
                    sb.pushByte(10);
                    sb.pushRepeat(32, (level + 1) * indentStep);
                }
                writeJsonValue(sb, (*arr)[i], pretty, indentStep, level + 1);
            }
            if (pretty) {
                sb.pushByte(10);
                sb.pushRepeat(32, level * indentStep);
            }
            sb.pushByte(93); // ']'
        }
        case JsonTag.Object: {
            const obj = val.asObject();
            if (obj == nullptr || obj->isEmpty()) {
                sb.writeStr("{}");
                return;
            }
            sb.pushByte(123); // '{'
            var first = true;
            for (&const entry in *obj) {
                if (!first) { sb.pushByte(44); }
                first = false;
                if (pretty) {
                    sb.pushByte(10);
                    sb.pushRepeat(32, (level + 1) * indentStep);
                }
                writeJsonEscaped(sb, entry.key);
                sb.writeStr(if (pretty) ": " else ":");
                writeJsonValue(sb, entry.value(), pretty, indentStep, level + 1);
            }
            if (pretty) {
                sb.pushByte(10);
                sb.pushRepeat(32, level * indentStep);
            }
            sb.pushByte(125); // '}'
        }
    }
}

public func stringify(val: &const JsonValue) -> string {
    var sb = StringBuilder.withCapacity(64);
    writeJsonValue(sb, val, false, 0, 0);
    return sb.toString();
}

public func stringifyPretty(val: &const JsonValue, indent: usize = 2) -> string {
    var sb = StringBuilder.withCapacity(128);
    writeJsonValue(sb, val, true, indent, 0);
    return sb.toString();
}

// ============================================================================
// Comptime reflection serialization: toJson[T] / fromJson[T]
// ============================================================================

private comptime func isJsonOptionalType(T: type) -> bool {
    const info = typeInfo(T);
    if (info.kind != TypeKind.Struct) {
        return false;
    }
    const n = info.methods.len();
    for (var i: usize = 0; i < n; i += 1) {
        const m = info.methods[i];
        if (m.name == "asPtr" && m.retType.hasValue()) {
            const retInfo = typeInfo(m.retType.value());
            if (retInfo.kind == TypeKind.ConstPtr && retInfo.elemType.hasValue()) {
                if (T == optional[retInfo.elemType.value()]) {
                    return true;
                }
            }
        }
    }
    return false;
}

private comptime func jsonOptionalElemType(T: type) -> type {
    const info = typeInfo(T);
    const n = info.methods.len();
    for (var i: usize = 0; i < n; i += 1) {
        const m = info.methods[i];
        if (m.name == "asPtr" && m.retType.hasValue()) {
            const retInfo = typeInfo(m.retType.value());
            if (retInfo.kind == TypeKind.ConstPtr && retInfo.elemType.hasValue()) {
                if (T == optional[retInfo.elemType.value()]) {
                    return retInfo.elemType.value();
                }
            }
        }
    }
    return void;
}

private comptime func isJsonListType(T: type) -> bool {
    const info = typeInfo(T);
    if (info.kind != TypeKind.Struct) {
        return false;
    }
    const n = info.methods.len();
    for (var i: usize = 0; i < n; i += 1) {
        const m = info.methods[i];
        if (m.name == "asSlice" && m.retType.hasValue()) {
            const retInfo = typeInfo(m.retType.value());
            if (retInfo.kind == TypeKind.Slice && retInfo.elemType.hasValue()) {
                if (T == List[retInfo.elemType.value()]) {
                    return true;
                }
            }
        }
    }
    return false;
}

private comptime func jsonListElemType(T: type) -> type {
    const info = typeInfo(T);
    const n = info.methods.len();
    for (var i: usize = 0; i < n; i += 1) {
        const m = info.methods[i];
        if (m.name == "asSlice" && m.retType.hasValue()) {
            const retInfo = typeInfo(m.retType.value());
            if (retInfo.kind == TypeKind.Slice && retInfo.elemType.hasValue()) {
                if (T == List[retInfo.elemType.value()]) {
                    return retInfo.elemType.value();
                }
            }
        }
    }
    return void;
}

private comptime func isJsonStringMapType(T: type) -> bool {
    const info = typeInfo(T);
    if (info.kind != TypeKind.Struct) { return false; }
    for (var i: usize = 0; i < info.methods.len(); i += 1) {
        const m = info.methods[i];
        if (m.name == "get" && m.isPublic && !m.isStatic && m.params.len() == 1 && m.retType.hasValue()) {
            const retInfo = typeInfo(m.retType.value());
            if (retInfo.kind == TypeKind.ConstPtr && retInfo.elemType.hasValue()) {
                const valT = retInfo.elemType.value();
                if (typeInfo(valT).isMovable && T == Map[string, valT]) {
                    return true;
                }
            }
        }
    }
    return false;
}

private comptime func jsonStringMapValType(T: type) -> type {
    const info = typeInfo(T);
    for (var i: usize = 0; i < info.methods.len(); i += 1) {
        const m = info.methods[i];
        if (m.name == "get" && m.isPublic && !m.isStatic && m.params.len() == 1 && m.retType.hasValue()) {
            const retInfo = typeInfo(m.retType.value());
            if (retInfo.kind == TypeKind.ConstPtr && retInfo.elemType.hasValue()) {
                return retInfo.elemType.value();
            }
        }
    }
    return void;
}

private comptime func jsonSetElemTypeOpt(T: type) -> optional[type] {
    const info = typeInfo(T);
    if (info.kind != TypeKind.Struct) { return optional[type](); }
    var hasSubset = false;
    var iterType = optional[type]();
    for (var i: usize = 0; i < info.methods.len(); i += 1) {
        const m = info.methods[i];
        if (m.name == "isSubsetOf" && m.isPublic) { hasSubset = true; }
        if (m.name == "__iter_ref__" && m.isPublic && !m.isStatic && !m.isGeneric && m.params.len() == 0 && m.retType.hasValue()) {
            iterType = m.retType;
        }
    }
    if (!hasSubset || !iterType.hasValue()) { return optional[type](); }
    const iterInfo = typeInfo(iterType.value());
    if (iterInfo.kind != TypeKind.Struct) { return optional[type](); }
    for (var j: usize = 0; j < iterInfo.methods.len(); j += 1) {
        const nm = iterInfo.methods[j];
        if (nm.name == "__next__" && nm.isPublic && !nm.isStatic && nm.params.len() == 0 && nm.retType.hasValue()) {
            const retInfo = typeInfo(nm.retType.value());
            if (retInfo.kind == TypeKind.ConstPtr && retInfo.elemType.hasValue()) {
                return retInfo.elemType;
            }
        }
    }
    return optional[type]();
}

private comptime func isJsonSetType(T: type) -> bool {
    const elemOpt = jsonSetElemTypeOpt(T);
    if (!elemOpt.hasValue()) { return false; }
    return typeInfo(elemOpt.value()).isMovable && T == Set[elemOpt.value()];
}

private comptime func jsonSetElemType(T: type) -> type {
    const elemOpt = jsonSetElemTypeOpt(T);
    return if (elemOpt.hasValue()) elemOpt.value() else void;
}

private comptime func hasAllPublicFields(T: type) -> bool {
    const info = typeInfo(T);
    for (var i: usize = 0; i < info.fields.len(); i += 1) {
        if (!info.fields[i].isPublic) {
            return false;
        }
    }
    return true;
}

template[T: type]
public func toJson(value: &const T) -> JsonValue {
    comptime const info = typeInfo(T);
    comptime if (T == JsonValue) ${
        return value.clone();
    } elif (T is ToJson) ${
        return value.toJson();
    } elif (T == bool) ${
        return JsonValue.fromBool(value);
    } elif (info.kind == TypeKind.Int) ${
        return JsonValue.fromInt(cast[i64](value));
    } elif (info.kind == TypeKind.UInt) ${
        return JsonValue.fromUInt(cast[u64](value));
    } elif (info.kind == TypeKind.Float) ${
        return JsonValue.fromFloat(cast[f64](value));
    } elif (info.kind == TypeKind.Char) ${
        return JsonValue.fromString(value.toString());
    } elif (info.kind == TypeKind.String) ${
        return JsonValue.fromString(value);
    } elif (info.kind == TypeKind.Enum) ${
        comptime for (var i: usize = 0; i < info.variants.len(); i += 1) {
            comptime const v = info.variants[i];
            comptime if (v.discriminant.isSigned) ${
                if (cast[i64](value) == comptime(v.discriminant.signedVal)) {
                    return JsonValue.fromString(comptime(v.name));
                }
            } else ${
                if (cast[u64](value) == comptime(v.discriminant.unsignedVal)) {
                    return JsonValue.fromString(comptime(v.name));
                }
            }
        }
        comptime if (info.variants.len() > 0 && !info.variants[0].discriminant.isSigned) ${
            return JsonValue.fromUInt(cast[u64](value));
        } else ${
            return JsonValue.fromInt(cast[i64](value));
        }
    } elif (info.kind == TypeKind.Tuple) ${
        var arr = JsonValue.array();
        comptime for (var i: usize = 0; i < info.tupleElems.len(); i += 1) {
            arr.push(toJson(value[i]));
        }
        return arr;
    } elif (info.kind == TypeKind.Array || info.kind == TypeKind.Slice || info.kind == TypeKind.MutSlice) ${
        var arr = JsonValue.array();
        const n = value.len();
        for (var i: usize = 0; i < n; i += 1) {
            arr.push(toJson(value.getUnchecked(i)));
        }
        return arr;
    } elif (isJsonOptionalType(T)) ${
        if (!value.hasValue()) {
            return JsonValue.null();
        }
        return toJson(value.value());
    } elif (isJsonListType(T)) ${
        var arr = JsonValue.array();
        const n = value.len();
        for (var i: usize = 0; i < n; i += 1) {
            arr.push(toJson(value[i]));
        }
        return arr;
    } elif (isJsonStringMapType(T)) ${
        var obj = JsonValue.object();
        for (&const entry in value) {
            obj.set(entry.key, toJson(entry.value()));
        }
        return obj;
    } elif (isJsonSetType(T)) ${
        var arr = JsonValue.array();
        for (&const item in value) {
            arr.push(toJson(item));
        }
        return arr;
    } elif (info.kind == TypeKind.Struct) ${
        comptime if (!hasAllPublicFields(T)) ${
            compileError("toJson cannot reflect structs with private/internal fields; make all fields public or implement std.encoding.json.ToJson");
        }
        var obj = JsonValue.object();
        comptime for (f in typeInfo(T).fields) {
            obj.set(comptime(f.name), toJson(value.$#(f)));
        }
        return obj;
    } else ${
        compileError("toJson does not support this type");
    }
}

template[T: type]
public func toJsonString(value: &const T) -> string {
    const j = toJson[T](value);
    return stringify(j);
}

template[T: type]
public func toJsonStringPretty(value: &const T, indent: usize = 2) -> string {
    const j = toJson[T](value);
    return stringifyPretty(j, indent);
}

template[FT: type]
private func fromJsonFieldIntoAt(val: &const JsonValue, rawBase: *u8, offset: usize) -> Result[tuple[], JsonError] {
    var r = fromJson[FT](val);
    if (r.isErr()) {
        return Result[tuple[], JsonError].err(r.takeError());
    }
    const dst = ptrCast[*FT](rawBase.byteOffset(cast[isize](offset)));
    _ = new[dst] FT(r.take());
    return Result[tuple[], JsonError].ok(());
}

template[FT: type]
private func dropJsonFieldAt(rawBase: *u8, offset: usize) -> void {
    const dst = ptrCast[*FT](rawBase.byteOffset(cast[isize](offset)));
    dst->__deinit__();
}

template[T: type, Elem: type]
private func fromJsonArrayImpl(val: &const JsonValue) -> Result[T, JsonError] {
    comptime const Len = typeInfo(T).arrayLen.value();
    const arr = val.asArray();
    if (arr == nullptr) {
        return Result[T, JsonError].err(JsonError("expected JSON array"));
    }
    if (arr->len() != Len) {
        return Result[T, JsonError].err(JsonError("JSON array length mismatch for fixed array"));
    }
    var slot = MaybeUninit[T].uninit();
    const base = ptrCast[*Elem](slot.asMutPtr());
    var initCount: usize = 0;
    var errOpt = optional[JsonError]();
    for (var i: usize = 0; i < Len; i += 1) {
        var itemRes = fromJson[Elem]((*arr)[i]);
        if (itemRes.isErr()) {
            errOpt = optional[JsonError](itemRes.takeError());
            break;
        }
        _ = new[base.add(cast[isize](i))] Elem(itemRes.take());
        initCount += 1;
    }
    if (errOpt.hasValue()) {
        var j = initCount;
        while (j > 0) {
            j -= 1;
            base.add(cast[isize](j))->__deinit__();
        }
        return Result[T, JsonError].err(errOpt.take());
    }
    return Result[T, JsonError].ok(move(slot).assumeInit());
}

template[Elem: type]
private func fromJsonOptionalImpl(val: &const JsonValue) -> Result[optional[Elem], JsonError] {
    if (val.isNull()) {
        return Result[optional[Elem], JsonError].ok(optional[Elem]());
    }
    var inner = fromJson[Elem](val);
    if (inner.isErr()) {
        return Result[optional[Elem], JsonError].err(inner.takeError());
    }
    return Result[optional[Elem], JsonError].ok(optional[Elem](inner.take()));
}

template[Elem: type]
private func fromJsonListImpl(val: &const JsonValue) -> Result[List[Elem], JsonError] {
    const arr = val.asArray();
    if (arr == nullptr) {
        return Result[List[Elem], JsonError].err(JsonError("expected JSON array for List"));
    }
    var out = List[Elem].withCapacity(arr->len());
    for (var i: usize = 0; i < arr->len(); i += 1) {
        var itemRes = fromJson[Elem]((*arr)[i]);
        if (itemRes.isErr()) {
            return Result[List[Elem], JsonError].err(itemRes.takeError());
        }
        out.push(itemRes.take());
    }
    return Result[List[Elem], JsonError].ok(move(out));
}

template[Val: type]
private func fromJsonStringMapImpl(val: &const JsonValue) -> Result[Map[string, Val], JsonError] {
    const obj = val.asObject();
    if (obj == nullptr) {
        return Result[Map[string, Val], JsonError].err(JsonError("expected JSON object for Map[string, V]"));
    }
    var out = Map[string, Val].withRandomState(obj->len());
    for (&const entry in *obj) {
        var vRes = fromJson[Val](entry.value());
        if (vRes.isErr()) {
            return Result[Map[string, Val], JsonError].err(vRes.takeError());
        }
        _ = out.insert(entry.key, vRes.take());
    }
    return Result[Map[string, Val], JsonError].ok(move(out));
}

template[Elem: type]
private func fromJsonSetImpl(val: &const JsonValue) -> Result[Set[Elem], JsonError] {
    const arr = val.asArray();
    if (arr == nullptr) {
        return Result[Set[Elem], JsonError].err(JsonError("expected JSON array for Set"));
    }
    var out = Set[Elem].withRandomState(arr->len());
    for (var i: usize = 0; i < arr->len(); i += 1) {
        var itemRes = fromJson[Elem]((*arr)[i]);
        if (itemRes.isErr()) {
            return Result[Set[Elem], JsonError].err(itemRes.takeError());
        }
        _ = out.insert(itemRes.take());
    }
    return Result[Set[Elem], JsonError].ok(move(out));
}

template[T: type]
public func fromJson(val: &const JsonValue) -> Result[T, JsonError] {
    comptime const info = typeInfo(T);
    comptime if (T == JsonValue) ${
        return Result[T, JsonError].ok(val.clone());
    } elif (T == bool) ${
        const b = val.asBool();
        if (!b.hasValue()) { return Result[T, JsonError].err(JsonError("expected JSON bool")); }
        return Result[T, JsonError].ok(b.value());
    } elif (info.kind == TypeKind.Int) ${
        const iv = val.asI64();
        if (!iv.hasValue()) { return Result[T, JsonError].err(JsonError("expected exact JSON integer")); }
        const v = iv.value();
        comptime if (T != i64) ${
            if (v < cast[i64](T.MIN) || v > cast[i64](T.MAX)) {
                return Result[T, JsonError].err(JsonError("JSON integer out of range for target type"));
            }
            return Result[T, JsonError].ok(cast[T](v));
        } else ${
            return Result[T, JsonError].ok(v);
        }
    } elif (info.kind == TypeKind.UInt) ${
        const uv = val.asU64();
        if (!uv.hasValue()) { return Result[T, JsonError].err(JsonError("expected non-negative exact JSON integer")); }
        const v = uv.value();
        comptime if (T != u64) ${
            if (v > cast[u64](T.MAX)) {
                return Result[T, JsonError].err(JsonError("JSON unsigned integer out of range for target type"));
            }
            return Result[T, JsonError].ok(cast[T](v));
        } else ${
            return Result[T, JsonError].ok(v);
        }
    } elif (info.kind == TypeKind.Float) ${
        const fv = val.asF64();
        if (!fv.hasValue()) { return Result[T, JsonError].err(JsonError("expected JSON number")); }
        comptime if (T == f64) ${
            return Result[T, JsonError].ok(fv.value());
        } else ${
            const narrowed = cast[T](fv.value());
            if (!narrowed.isFinite()) {
                return Result[T, JsonError].err(JsonError("JSON number out of target float range"));
            }
            return Result[T, JsonError].ok(narrowed);
        }
    } elif (info.kind == TypeKind.Char) ${
        const sp = val.asString();
        if (sp == nullptr || sp->charCount() != 1) {
            return Result[T, JsonError].err(JsonError("expected single-character JSON string for char"));
        }
        var it = sp->chars();
        return Result[T, JsonError].ok(it.__next__().value());
    } elif (info.kind == TypeKind.String) ${
        const sp = val.asString();
        if (sp == nullptr) { return Result[T, JsonError].err(JsonError("expected JSON string")); }
        return Result[T, JsonError].ok(*sp);
    } elif (info.kind == TypeKind.Enum) ${
        const sp = val.asString();
        if (sp != nullptr) {
            comptime for (var i: usize = 0; i < info.variants.len(); i += 1) {
                comptime const v = info.variants[i];
                if (*sp == comptime(v.name)) {
                    return Result[T, JsonError].ok(T.$#(v.name));
                }
            }
            return Result[T, JsonError].err(JsonError("unknown enum variant name '" + *sp + "'"));
        }
        comptime if (info.variants.len() > 0 && !info.variants[0].discriminant.isSigned) ${
            const uv = val.asU64();
            if (!uv.hasValue()) { return Result[T, JsonError].err(JsonError("expected string or unsigned integer for enum")); }
            const target = uv.value();
            comptime for (var i: usize = 0; i < info.variants.len(); i += 1) {
                comptime const v = info.variants[i];
                if (target == comptime(v.discriminant.unsignedVal)) {
                    return Result[T, JsonError].ok(T.$#(v.name));
                }
            }
            return Result[T, JsonError].err(JsonError("unknown enum discriminant"));
        } else ${
            const iv = val.asI64();
            if (!iv.hasValue()) { return Result[T, JsonError].err(JsonError("expected string or integer for enum")); }
            const target = iv.value();
            comptime for (var i: usize = 0; i < info.variants.len(); i += 1) {
                comptime const v = info.variants[i];
                if (target == comptime(v.discriminant.signedVal)) {
                    return Result[T, JsonError].ok(T.$#(v.name));
                }
            }
            return Result[T, JsonError].err(JsonError("unknown enum discriminant"));
        }
    } elif (info.kind == TypeKind.Tuple) ${
        const arr = val.asArray();
        if (arr == nullptr) {
            return Result[T, JsonError].err(JsonError("expected JSON array for tuple"));
        }
        if (arr->len() != comptime(info.tupleElems.len())) {
            return Result[T, JsonError].err(JsonError("JSON array length mismatch for tuple"));
        }
        var slot = MaybeUninit[T].uninit();
        const rawBase = ptrCast[*u8](slot.asMutPtr());
        var errOpt = optional[JsonError]();
        var initCount: usize = 0;
        comptime for (var i: usize = 0; i < info.tupleElems.len(); i += 1) {
            if (!errOpt.hasValue()) {
                var eRes = fromJson[$(info.tupleElems[i])]((*arr)[i]);
                if (eRes.isErr()) {
                    errOpt = optional[JsonError](eRes.takeError());
                } else {
                    const elemPtr = addrOf((*slot.asMutPtr())[i]);
                    _ = new[elemPtr] $(info.tupleElems[i])(eRes.take());
                    initCount += 1;
                }
            }
        }
        _ = rawBase;
        if (errOpt.hasValue()) {
            var remaining = initCount;
            while (remaining > 0) {
                remaining -= 1;
                comptime for (var i: usize = 0; i < info.tupleElems.len(); i += 1) {
                    if (i == remaining) {
                        addrOf((*slot.asMutPtr())[i])->__deinit__();
                    }
                }
            }
            return Result[T, JsonError].err(errOpt.take());
        }
        return Result[T, JsonError].ok(move(slot).assumeInit());
    } elif (info.kind == TypeKind.Array) ${
        return fromJsonArrayImpl[T, $(info.elemType.value())](val);
    } elif (isJsonOptionalType(T)) ${
        return fromJsonOptionalImpl[$(jsonOptionalElemType(T))](val);
    } elif (isJsonListType(T)) ${
        return fromJsonListImpl[$(jsonListElemType(T))](val);
    } elif (isJsonStringMapType(T)) ${
        return fromJsonStringMapImpl[$(jsonStringMapValType(T))](val);
    } elif (isJsonSetType(T)) ${
        return fromJsonSetImpl[$(jsonSetElemType(T))](val);
    } elif (info.kind == TypeKind.Struct) ${
        comptime if (info.isPacked) ${
            compileError("fromJson does not support #[packed] structs");
        }
        comptime if (!hasAllPublicFields(T)) ${
            compileError("fromJson cannot construct structs with private/internal fields because bypassing constructors would break type invariants");
        }
        if (!val.isObject()) {
            return Result[T, JsonError].err(JsonError("expected JSON object for struct"));
        }
        var slot = MaybeUninit[T].uninit();
        const rawBase = ptrCast[*u8](slot.asMutPtr());
        var errOpt = optional[JsonError]();
        var initCount: usize = 0;
        comptime for (f in typeInfo(T).fields) {
            if (!errOpt.hasValue()) {
                const jsonField = val.get(comptime(f.name));
                if (jsonField == nullptr) {
                    comptime if (isJsonOptionalType(f.fieldType)) ${
                        const nullVal = JsonValue.null();
                        var fRes = fromJsonFieldIntoAt[$(f.fieldType)](nullVal, rawBase, comptime(f.offset.value()));
                        if (fRes.isErr()) {
                            errOpt = optional[JsonError](fRes.takeError());
                        } else {
                            initCount += 1;
                        }
                    } else ${
                        errOpt = optional[JsonError](JsonError("missing JSON field '" + comptime(f.name) + "'"));
                    }
                } else {
                    var fRes = fromJsonFieldIntoAt[$(f.fieldType)](*jsonField, rawBase, comptime(f.offset.value()));
                    if (fRes.isErr()) {
                        errOpt = optional[JsonError](fRes.takeError());
                    } else {
                        initCount += 1;
                    }
                }
            }
        }
        if (errOpt.hasValue()) {
            // Drop initialized fields in reverse declaration order.
            var remaining = initCount;
            while (remaining > 0) {
                remaining -= 1;
                var curIdx: usize = 0;
                comptime for (f in typeInfo(T).fields) {
                    if (curIdx == remaining) {
                        dropJsonFieldAt[$(f.fieldType)](rawBase, comptime(f.offset.value()));
                    }
                    curIdx += 1;
                }
            }
            return Result[T, JsonError].err(errOpt.take());
        }
        return Result[T, JsonError].ok(move(slot).assumeInit());
    } else ${
        return Result[T, JsonError].err(JsonError("unsupported type for fromJson"));
    }
}

template[T: type]
public func fromJsonString(text: &const string) -> Result[T, JsonError] {
    var parsed = parse(text);
    if (parsed.isErr()) {
        return Result[T, JsonError].err(parsed.takeError());
    }
    const dom = parsed.take();
    return fromJson[T](dom);
}
