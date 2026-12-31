// std.encoding.json — Strict RFC 8259 JSON DOM, parser, serializer, and comptime reflection toJson/fromJson.

from std.core import Error, MaybeUninit, Result, fromUtf8Lossy;
from std.collections import List, Map;
from std.fmt import StringBuilder;
from std.fmt.strconv import parseF64, parseI64;

public struct JsonError : Error {
    public var msg: string;
    public var offset: usize;

    public func __construct__(&self, msg: string, offset: usize = 0) -> void {
        self.msg = move(msg);
        self.offset = offset;
    }

    public func message(&const self) -> string {
        return self.msg + " at offset " + self.offset.toString();
    }

    public func code(&const self) -> i32 {
        return 1;
    }
}

public enum JsonKind {
    case Null = 0, Bool = 1, Number = 2, String = 3, Array = 4, Object = 5;
}

// ============================================================================
// JsonValue — Complete JSON DOM value
// ============================================================================

#[noncopyable]
public struct JsonValue {
    private var tag: JsonKind;
    private var boolVal: bool;
    private var numVal: f64;
    private var intVal: i64;
    private var isInt: bool;
    private var strVal: string;
    private var arrRaw: *u8;
    private var objRaw: *u8;

    public func __construct__(&self) -> void {
        self.tag = JsonKind.Null;
        self.boolVal = false;
        self.numVal = 0.0;
        self.intVal = 0;
        self.isInt = false;
        self.strVal = "";
        self.arrRaw = nullptr;
        self.objRaw = nullptr;
    }

    public static func null() -> Self { return Self(); }

    public static func fromBool(v: bool) -> Self {
        var j = Self();
        j.tag = JsonKind.Bool;
        j.boolVal = v;
        return j;
    }

    public static func fromInt(v: i64) -> Self {
        var j = Self();
        j.tag = JsonKind.Number;
        j.intVal = v;
        j.numVal = cast[f64](v);
        j.isInt = true;
        return j;
    }

    public static func fromFloat(v: f64) -> Self {
        var j = Self();
        if (v.isNan() || v.isInfinite()) {
            j.tag = JsonKind.Null;
            return j;
        }
        j.tag = JsonKind.Number;
        j.numVal = v;
        j.isInt = false;
        return j;
    }

    public static func fromString(v: string) -> Self {
        var j = Self();
        j.tag = JsonKind.String;
        j.strVal = move(v);
        return j;
    }

    public static func array() -> Self {
        var j = Self();
        j.tag = JsonKind.Array;
        j.arrRaw = ptrCast[*u8](new List[JsonValue]());
        return j;
    }

    public static func object() -> Self {
        var j = Self();
        j.tag = JsonKind.Object;
        j.objRaw = ptrCast[*u8](new Map[string, JsonValue]());
        return j;
    }

    public func kind(&const self) -> JsonKind { return self.tag; }
    public func isNull(&const self) -> bool { return self.tag == JsonKind.Null; }
    public func isBool(&const self) -> bool { return self.tag == JsonKind.Bool; }
    public func isNumber(&const self) -> bool { return self.tag == JsonKind.Number; }
    public func isString(&const self) -> bool { return self.tag == JsonKind.String; }
    public func isArray(&const self) -> bool { return self.tag == JsonKind.Array; }
    public func isObject(&const self) -> bool { return self.tag == JsonKind.Object; }

    public func asBool(&const self) -> optional[bool] {
        if (self.tag != JsonKind.Bool) { return optional[bool](); }
        return optional[bool](self.boolVal);
    }

    public func asI64(&const self) -> optional[i64] {
        if (self.tag != JsonKind.Number) { return optional[i64](); }
        if (self.isInt) { return optional[i64](self.intVal); }
        return optional[i64](cast[i64](self.numVal));
    }

    public func asF64(&const self) -> optional[f64] {
        if (self.tag != JsonKind.Number) { return optional[f64](); }
        return optional[f64](self.numVal);
    }

    public func asString(&const self) -> *const string {
        if (self.tag != JsonKind.String) { return nullptr; }
        return &self.strVal;
    }

    private func resetStorage(&self) -> void {
        if (self.arrRaw != nullptr) {
            delete ptrCast[*List[JsonValue]](self.arrRaw);
            self.arrRaw = nullptr;
        }
        if (self.objRaw != nullptr) {
            delete ptrCast[*Map[string, JsonValue]](self.objRaw);
            self.objRaw = nullptr;
        }
    }

    public func push(&self, item: JsonValue) -> void {
        if (self.tag != JsonKind.Array || self.arrRaw == nullptr) {
            self.resetStorage();
            self.tag = JsonKind.Array;
            self.arrRaw = ptrCast[*u8](new List[JsonValue]());
        }
        ptrCast[*List[JsonValue]](self.arrRaw)->push(move(item));
    }

    public func set(&self, key: string, val: JsonValue) -> void {
        if (self.tag != JsonKind.Object || self.objRaw == nullptr) {
            self.resetStorage();
            self.tag = JsonKind.Object;
            self.objRaw = ptrCast[*u8](new Map[string, JsonValue]());
        }
        _ = ptrCast[*Map[string, JsonValue]](self.objRaw)->insert(move(key), move(val));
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
        if (self.tag == JsonKind.Array && self.arrRaw != nullptr) { return self.asArray()->len(); }
        if (self.tag == JsonKind.Object && self.objRaw != nullptr) { return self.asObject()->len(); }
        if (self.tag == JsonKind.String) { return self.strVal.len(); }
        return 0;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) { return; }
        self.resetStorage();
        self.tag = other.tag;
        self.boolVal = other.boolVal;
        self.numVal = other.numVal;
        self.intVal = other.intVal;
        self.isInt = other.isInt;
        self.strVal = other.strVal;
        self.arrRaw = other.arrRaw;
        self.objRaw = other.objRaw;
        other.arrRaw = nullptr;
        other.objRaw = nullptr;
        other.tag = JsonKind.Null;
    }

    public func __deinit__(&self) -> void {
        self.resetStorage();
    }

    public func clone(&const self) -> JsonValue {
        switch (self.tag) {
            case JsonKind.Null: { return Self.null(); }
            case JsonKind.Bool: { return Self.fromBool(self.boolVal); }
            case JsonKind.Number: {
                if (self.isInt) { return Self.fromInt(self.intVal); }
                return Self.fromFloat(self.numVal);
            }
            case JsonKind.String: { return Self.fromString(self.strVal); }
            case JsonKind.Array: {
                var arr = Self.array();
                const src = self.asArray();
                if (src != nullptr) {
                    for (var i: usize = 0; i < src->len(); i += 1) {
                        arr.push((*src)[i].clone());
                    }
                }
                return arr;
            }
            case JsonKind.Object: {
                var obj = Self.object();
                const src = self.asObject();
                if (src != nullptr) {
                    for (&const entry in *src) {
                        obj.set(entry.key, entry.value().clone());
                    }
                }
                return obj;
            }
        }
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        if (self.tag != other.tag) { return false; }
        switch (self.tag) {
            case JsonKind.Null: { return true; }
            case JsonKind.Bool: { return self.boolVal == other.boolVal; }
            case JsonKind.Number: {
                if (self.isInt && other.isInt) { return self.intVal == other.intVal; }
                return self.numVal == other.numVal;
            }
            case JsonKind.String: { return self.strVal == other.strVal; }
            case JsonKind.Array: {
                const a = self.asArray();
                const b = other.asArray();
                if (a == nullptr || b == nullptr) { return a == b; }
                if (a->len() != b->len()) { return false; }
                for (var i: usize = 0; i < a->len(); i += 1) {
                    if (!((*a)[i] == (*b)[i])) { return false; }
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
                    if (ov == nullptr || !(*ov == entry.value())) { return false; }
                }
                return true;
            }
        }
    }
}

extend JsonValue {
    public func asArray(&const self) -> *const List[JsonValue] {
        if (self.tag != JsonKind.Array || self.arrRaw == nullptr) { return nullptr; }
        return ptrCast[*const List[JsonValue]](self.arrRaw);
    }

    public func asArrayMut(&self) -> *List[JsonValue] {
        if (self.tag != JsonKind.Array || self.arrRaw == nullptr) { return nullptr; }
        return ptrCast[*List[JsonValue]](self.arrRaw);
    }

    public func asObject(&const self) -> *const Map[string, JsonValue] {
        if (self.tag != JsonKind.Object || self.objRaw == nullptr) { return nullptr; }
        return ptrCast[*const Map[string, JsonValue]](self.objRaw);
    }

    public func asObjectMut(&self) -> *Map[string, JsonValue] {
        if (self.tag != JsonKind.Object || self.objRaw == nullptr) { return nullptr; }
        return ptrCast[*Map[string, JsonValue]](self.objRaw);
    }
}

// ============================================================================
// RFC 8259 Parser
// ============================================================================

private comptime const MaxJsonDepth: usize = 128;

private struct JsonParser {
    private var bytes: slice[u8];
    private var pos: usize;

    public func __construct__(&self, bytes: slice[u8]) -> void {
        self.bytes = bytes;
        self.pos = 0;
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
            const b = self.bytes[self.pos + i];
            var d: u32 = 99;
            if (b >= 48 && b <= 57) { d = cast[u32](b - 48); }
            elif (b >= 65 && b <= 70) { d = cast[u32](b - 55); }
            elif (b >= 97 && b <= 102) { d = cast[u32](b - 87); }
            else { return Result[u32, JsonError].err(JsonError("invalid hex digit in \\u escape", self.pos + i)); }
            v = (v << 4) | d;
        }
        self.pos += 4;
        return Result[u32, JsonError].ok(v);
    }

    private func parseString(&self) -> Result[string, JsonError] {
        if (self.pos >= self.bytes.len() || self.bytes[self.pos] != 34) {
            return Result[string, JsonError].err(JsonError("expected '\"'", self.pos));
        }
        self.pos += 1;
        var sb = StringBuilder.withCapacity(32);
        const n = self.bytes.len();
        while (self.pos < n) {
            const b = self.bytes[self.pos];
            if (b == 34) { // '"'
                self.pos += 1;
                return Result[string, JsonError].ok(sb.toString());
            }
            if (b < 0x20) {
                return Result[string, JsonError].err(JsonError("unescaped control character in JSON string", self.pos));
            }
            if (b == 92) { // '\\'
                self.pos += 1;
                if (self.pos >= n) {
                    return Result[string, JsonError].err(JsonError("unterminated escape sequence", self.pos));
                }
                const esc = self.bytes[self.pos];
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
                        if (self.pos + 2 > n || self.bytes[self.pos] != 92 || self.bytes[self.pos + 1] != 117) {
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
            } else {
                sb.pushByte(b);
                self.pos += 1;
            }
        }
        return Result[string, JsonError].err(JsonError("unterminated JSON string", self.pos));
    }

    private func parseNumber(&self) -> Result[JsonValue, JsonError] {
        const start = self.pos;
        const n = self.bytes.len();
        var isFloat = false;
        if (self.pos < n && self.bytes[self.pos] == 45) { self.pos += 1; }
        if (self.pos >= n) { return Result[JsonValue, JsonError].err(JsonError("invalid JSON number", start)); }
        if (self.bytes[self.pos] == 48) {
            self.pos += 1;
            if (self.pos < n && self.bytes[self.pos] >= 48 && self.bytes[self.pos] <= 57) {
                return Result[JsonValue, JsonError].err(JsonError("leading zero in JSON number", start));
            }
        } elif (self.bytes[self.pos] >= 49 && self.bytes[self.pos] <= 57) {
            while (self.pos < n && self.bytes[self.pos] >= 48 && self.bytes[self.pos] <= 57) {
                self.pos += 1;
            }
        } else {
            return Result[JsonValue, JsonError].err(JsonError("invalid JSON number", start));
        }
        if (self.pos < n && self.bytes[self.pos] == 46) {
            isFloat = true;
            self.pos += 1;
            const fracStart = self.pos;
            while (self.pos < n && self.bytes[self.pos] >= 48 && self.bytes[self.pos] <= 57) {
                self.pos += 1;
            }
            if (self.pos == fracStart) {
                return Result[JsonValue, JsonError].err(JsonError("missing digits after decimal point", self.pos));
            }
        }
        if (self.pos < n && (self.bytes[self.pos] == 101 || self.bytes[self.pos] == 69)) {
            isFloat = true;
            self.pos += 1;
            if (self.pos < n && (self.bytes[self.pos] == 43 || self.bytes[self.pos] == 45)) { self.pos += 1; }
            const expStart = self.pos;
            while (self.pos < n && self.bytes[self.pos] >= 48 && self.bytes[self.pos] <= 57) {
                self.pos += 1;
            }
            if (self.pos == expStart) {
                return Result[JsonValue, JsonError].err(JsonError("missing exponent digits", self.pos));
            }
        }
        const rawStr = fromUtf8Lossy(self.bytes[start..self.pos]);
        if (!isFloat) {
            const iv = parseI64(rawStr);
            if (iv.isOk()) {
                return Result[JsonValue, JsonError].ok(JsonValue.fromInt(iv.value()));
            }
        }
        const fv = parseF64(rawStr);
        if (fv.isErr()) {
            return Result[JsonValue, JsonError].err(JsonError("failed to parse JSON number", start));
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
        if (depth > MaxJsonDepth) {
            return Result[JsonValue, JsonError].err(JsonError("JSON nesting depth exceeded", self.pos));
        }
        self.skipWs();
        if (self.pos >= self.bytes.len()) {
            return Result[JsonValue, JsonError].err(JsonError("unexpected end of JSON input", self.pos));
        }
        const b = self.bytes[self.pos];
        if (b == 110) { // 'n'
            if (self.expectLiteral("null")) { return Result[JsonValue, JsonError].ok(JsonValue.null()); }
            return Result[JsonValue, JsonError].err(JsonError("expected 'null'", self.pos));
        }
        if (b == 116) { // 't'
            if (self.expectLiteral("true")) { return Result[JsonValue, JsonError].ok(JsonValue.fromBool(true)); }
            return Result[JsonValue, JsonError].err(JsonError("expected 'true'", self.pos));
        }
        if (b == 102) { // 'f'
            if (self.expectLiteral("false")) { return Result[JsonValue, JsonError].ok(JsonValue.fromBool(false)); }
            return Result[JsonValue, JsonError].err(JsonError("expected 'false'", self.pos));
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
                    return Result[JsonValue, JsonError].err(JsonError("unterminated JSON array", self.pos));
                }
                if (self.bytes[self.pos] == 93) {
                    self.pos += 1;
                    return Result[JsonValue, JsonError].ok(move(arr));
                }
                if (self.bytes[self.pos] != 44) {
                    return Result[JsonValue, JsonError].err(JsonError("expected ',' or ']' in JSON array", self.pos));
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
                var kRes = self.parseString();
                if (kRes.isErr()) { return Result[JsonValue, JsonError].err(kRes.takeError()); }
                self.skipWs();
                if (self.pos >= self.bytes.len() || self.bytes[self.pos] != 58) {
                    return Result[JsonValue, JsonError].err(JsonError("expected ':' after JSON object key", self.pos));
                }
                self.pos += 1;
                var vRes = self.parseValue(depth + 1);
                if (vRes.isErr()) { return Result[JsonValue, JsonError].err(vRes.takeError()); }
                obj.set(kRes.take(), vRes.take());
                self.skipWs();
                if (self.pos >= self.bytes.len()) {
                    return Result[JsonValue, JsonError].err(JsonError("unterminated JSON object", self.pos));
                }
                if (self.bytes[self.pos] == 125) {
                    self.pos += 1;
                    return Result[JsonValue, JsonError].ok(move(obj));
                }
                if (self.bytes[self.pos] != 44) {
                    return Result[JsonValue, JsonError].err(JsonError("expected ',' or '}' in JSON object", self.pos));
                }
                self.pos += 1;
            }
        }
        if (b == 45 || (b >= 48 && b <= 57)) {
            return self.parseNumber();
        }
        return Result[JsonValue, JsonError].err(JsonError("unexpected character in JSON input", self.pos));
    }

    public func expectEnd(&self) -> Result[tuple[], JsonError] {
        self.skipWs();
        if (self.pos != self.bytes.len()) {
            return Result[tuple[], JsonError].err(JsonError("trailing characters after JSON value", self.pos));
        }
        return Result[tuple[], JsonError].ok(());
    }
}

public func parse(text: &const string) -> Result[JsonValue, JsonError] {
    var parser = JsonParser(text.bytes());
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

// ============================================================================
// Serializer (compact & pretty)
// ============================================================================

private func writeJsonEscaped(sb: &StringBuilder, s: &const string) -> void {
    sb.pushByte(34); // '"'
    const bytes = s.bytes();
    for (var i: usize = 0; i < bytes.len(); i += 1) {
        const b = bytes[i];
        if (b == 34) { sb.writeStr("\\\""); }
        elif (b == 92) { sb.writeStr("\\\\"); }
        elif (b == 8) { sb.writeStr("\\b"); }
        elif (b == 12) { sb.writeStr("\\f"); }
        elif (b == 10) { sb.writeStr("\\n"); }
        elif (b == 13) { sb.writeStr("\\r"); }
        elif (b == 9) { sb.writeStr("\\t"); }
        elif (b < 0x20) {
            sb.writeStr("\\u00");
            const hi = b >> 4;
            const lo = b & 0x0F;
            sb.pushByte(if (hi < 10) (48 + hi) else (97 + hi - 10));
            sb.pushByte(if (lo < 10) (48 + lo) else (97 + lo - 10));
        } else {
            sb.pushByte(b);
        }
    }
    sb.pushByte(34);
}

private func writeJsonValue(sb: &StringBuilder, val: &const JsonValue, pretty: bool, indentStep: usize, level: usize) -> void {
    switch (val.kind()) {
        case JsonKind.Null: { sb.writeStr("null"); }
        case JsonKind.Bool: { sb.writeStr(if (val.asBool().value()) "true" else "false"); }
        case JsonKind.Number: {
            if (val.isInt) {
                sb.pushInt(val.intVal);
            } else {
                sb.writeStr(val.numVal.toString());
            }
        }
        case JsonKind.String: { writeJsonEscaped(sb, *val.asString()); }
        case JsonKind.Array: {
            const arr = val.asArray();
            if (arr->isEmpty()) {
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
        case JsonKind.Object: {
            const obj = val.asObject();
            if (obj->isEmpty()) {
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

template[T: type]
public func toJson(value: &const T) -> JsonValue {
    comptime const info = typeInfo(T);
    comptime if (T == bool) ${
        return JsonValue.fromBool(value);
    } elif (info.kind == TypeKind.Int) ${
        return JsonValue.fromInt(cast[i64](value));
    } elif (info.kind == TypeKind.UInt) ${
        return JsonValue.fromInt(cast[i64](value));
    } elif (info.kind == TypeKind.Float) ${
        return JsonValue.fromFloat(cast[f64](value));
    } elif (info.kind == TypeKind.String) ${
        return JsonValue.fromString(value);
    } elif (info.kind == TypeKind.Enum) ${
        return JsonValue.fromInt(cast[i64](value));
    } elif (info.kind == TypeKind.Struct) ${
        var obj = JsonValue.object();
        comptime for (f in typeInfo(T).fields) {
            obj.set(comptime(f.name), toJson(value.$#(f)));
        }
        return obj;
    } else ${
        return JsonValue.null();
    }
}

template[T: type]
public func toJsonString(value: &const T) -> string {
    const j = toJson[T](value);
    return stringify(j);
}

template[FT: type]
private func fromJsonFieldInto(val: &const JsonValue, dst: *FT) -> Result[tuple[], JsonError] {
    var r = fromJson[FT](val);
    if (r.isErr()) {
        return Result[tuple[], JsonError].err(r.takeError());
    }
    _ = new[dst] FT(r.take());
    return Result[tuple[], JsonError].ok(());
}

template[T: type]
public func fromJson(val: &const JsonValue) -> Result[T, JsonError] {
    comptime const info = typeInfo(T);
    comptime if (T == bool) ${
        const b = val.asBool();
        if (!b.hasValue()) { return Result[T, JsonError].err(JsonError("expected JSON bool")); }
        return Result[T, JsonError].ok(b.value());
    } elif (info.kind == TypeKind.Int) ${
        const iv = val.asI64();
        if (!iv.hasValue()) { return Result[T, JsonError].err(JsonError("expected JSON integer")); }
        return Result[T, JsonError].ok(cast[T](iv.value()));
    } elif (info.kind == TypeKind.UInt) ${
        const iv = val.asI64();
        if (!iv.hasValue() || iv.value() < 0) { return Result[T, JsonError].err(JsonError("expected non-negative JSON integer")); }
        return Result[T, JsonError].ok(cast[T](iv.value()));
    } elif (info.kind == TypeKind.Float) ${
        const fv = val.asF64();
        if (!fv.hasValue()) { return Result[T, JsonError].err(JsonError("expected JSON number")); }
        return Result[T, JsonError].ok(cast[T](fv.value()));
    } elif (info.kind == TypeKind.String) ${
        const sp = val.asString();
        if (sp == nullptr) { return Result[T, JsonError].err(JsonError("expected JSON string")); }
        return Result[T, JsonError].ok(*sp);
    } elif (info.kind == TypeKind.Struct) ${
        if (!val.isObject()) {
            return Result[T, JsonError].err(JsonError("expected JSON object for struct"));
        }
        var slot = MaybeUninit[T].uninit();
        const dst: &T = slot.assumeInitMut();
        var errOpt = optional[JsonError]();
        var initCount: usize = 0;
        comptime for (f in typeInfo(T).fields) {
            if (!errOpt.hasValue()) {
                const fieldPtr = val.get(comptime(f.name));
                if (fieldPtr == nullptr) {
                    errOpt = optional[JsonError](JsonError("missing JSON field '" + comptime(f.name) + "'"));
                } else {
                    var fRes = fromJsonFieldInto(*fieldPtr, std.builtin.addrOf(dst.$#(f)));
                    if (fRes.isErr()) {
                        errOpt = optional[JsonError](fRes.takeError());
                    } else {
                        initCount += 1;
                    }
                }
            }
        }
        if (errOpt.hasValue()) {
            var curIdx: usize = 0;
            comptime for (f in typeInfo(T).fields) {
                if (curIdx < initCount) {
                    dst.$#(f).__deinit__();
                }
                curIdx += 1;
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
