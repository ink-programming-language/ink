// std.net — Cross-platform IPv4/IPv6 addresses (RFC 5952 + IPv4-mapped + scope IDs), DNS lookup, sync TCP/UDP, AsyncReader/AsyncWriter, and OS I/O reactor-backed AsyncTcpStream/AsyncTcpListener/AsyncUdpSocket.

from std.core import Debug, Display, Hashable, Hasher, Result, TextSink;
from std.core.util import decodeHexNibble, hexDigit;
from std.collections import List;
from std.memory import Arc;
from std.fmt import StringBuilder;
from std.io import Closer, IoError, IoErrorKind, Reader, Writer;
from std.time import Duration;
from std.task import AsyncReader as _AsyncReader, AsyncWriter as _AsyncWriter, PollEventRead, PollEventWrite, Task, ThreadPool, timeout, waitIoReady;

#[abi("C"), linkImport("__ink_os_err_to_io_kind")]
private func rtNetOsErrToIoKind(osErr: i32) -> u32;

private comptime const IoKindWouldBlock: u32 = 10;
private comptime const IoKindInterrupted: u32 = 15;

#[abi("C"), linkImport("__ink_net_tcp_listen")]
private func rtNetTcpListen(ipBytes: *const u8, isV6: u8, port: u16, backlog: i32, outPort: *u16, outErr: *i32) -> i64;

#[abi("C"), linkImport("__ink_net_tcp_accept")]
private func rtNetTcpAccept(listener: i64, outPeerIp: *u8, outPeerV6: *u8, outPeerPort: *u16, outErr: *i32) -> i64;

#[abi("C"), linkImport("__ink_net_tcp_connect")]
private func rtNetTcpConnect(ipBytes: *const u8, isV6: u8, port: u16, timeoutMs: u64, outErr: *i32) -> i64;

#[abi("C"), linkImport("__ink_net_tcp_connect_start")]
private func rtNetTcpConnectStart(ipBytes: *const u8, isV6: u8, port: u16, outConnected: *u8, outErr: *i32) -> i64;

#[abi("C"), linkImport("__ink_net_tcp_connect_finish")]
private func rtNetTcpConnectFinish(sock: i64, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_net_sock_read")]
private func rtNetSockRead(sock: i64, buf: *u8, len: usize, outErr: *i32) -> isize;

#[abi("C"), linkImport("__ink_net_sock_write")]
private func rtNetSockWrite(sock: i64, buf: *const u8, len: usize, outErr: *i32) -> isize;

#[abi("C"), linkImport("__ink_net_sock_shutdown")]
private func rtNetSockShutdown(sock: i64, how: u32, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_net_sock_close")]
private func rtNetSockClose(sock: i64) -> void;

#[abi("C"), linkImport("__ink_net_sock_local_addr")]
private func rtNetSockLocalAddr(sock: i64, outIp: *u8, outV6: *u8, outPort: *u16, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_net_sock_peer_addr")]
private func rtNetSockPeerAddr(sock: i64, outIp: *u8, outV6: *u8, outPort: *u16, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_net_sock_set_nodelay")]
private func rtNetSockSetNodelay(sock: i64, on: u8, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_net_sock_set_nonblocking")]
private func rtNetSockSetNonblocking(sock: i64, on: u8, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_net_sock_set_timeout")]
private func rtNetSockSetTimeout(sock: i64, isRead: u8, millis: u64, outErr: *i32) -> i32;

#[abi("C"), linkImport("__ink_net_udp_bind")]
private func rtNetUdpBind(ipBytes: *const u8, isV6: u8, port: u16, outPort: *u16, outErr: *i32) -> i64;

#[abi("C"), linkImport("__ink_net_udp_send_to")]
private func rtNetUdpSendTo(sock: i64, buf: *const u8, len: usize, ipBytes: *const u8, isV6: u8, port: u16, outErr: *i32) -> isize;

#[abi("C"), linkImport("__ink_net_udp_recv_from")]
private func rtNetUdpRecvFrom(sock: i64, buf: *u8, len: usize, outIp: *u8, outV6: *u8, outPort: *u16, outErr: *i32) -> isize;

#[abi("C"), linkImport("__ink_net_resolve_host")]
private func rtNetResolveHost(hostPtr: *const u8, hostLen: usize, port: u16, outIps: *u8, outV6s: *u8, outPorts: *u16, maxAddrs: usize, outCount: *usize, outErr: *i32) -> i32;

private func timeoutToMillis(timeout: Duration) -> u64 {
    var ms = timeout.asMillis();
    if (ms == 0 && !timeout.isZero()) {
        ms = 1;
    }
    return ms;
}

private func appendDecU16(dst: mut_slice[u8], pos: &usize, val: u16) -> void {
    var tmp: array[u8, 5] = [0; 5];
    var v = val;
    var n: usize = 0;
    while (true) {
        tmp[n] = cast[u8](48 + (v % 10));
        v = v / 10;
        n += 1;
        if (v == 0) { break; }
    }
    while (n > 0) {
        n -= 1;
        dst.getUnchecked(pos) = tmp[n];
        pos += 1;
    }
}

private func appendHexU16(dst: mut_slice[u8], pos: &usize, val: u16) -> void {
    var tmp: array[u8, 4] = [0; 4];
    var v = val;
    var n: usize = 0;
    while (true) {
        tmp[n] = hexDigit(cast[u8](v & 0x0F), false);
        v = v >> 4;
        n += 1;
        if (v == 0) { break; }
    }
    while (n > 0) {
        n -= 1;
        dst.getUnchecked(pos) = tmp[n];
        pos += 1;
    }
}
private func parsePortStrict(bytes: slice[u8]) -> optional[u16] {
    const n = bytes.len();
    if (n == 0 || n > 5 || (n > 1 && bytes[0] == 48)) {
        return optional[u16]();
    }
    var acc: u32 = 0;
    for (var i: usize = 0; i < n; i += 1) {
        const b = bytes[i];
        if (b < 48 || b > 57) {
            return optional[u16]();
        }
        acc = acc * 10 + cast[u32](b - 48);
        if (acc > 65535) {
            return optional[u16]();
        }
    }
    return optional[u16](cast[u16](acc));
}

// ============================================================================
// Async I/O interfaces (canonical definitions live in std.task)
// ============================================================================

public using AsyncReader = _AsyncReader;
public using AsyncWriter = _AsyncWriter;

// ============================================================================
// IPv4, IPv6, IpAddr, and SocketAddr
// ============================================================================

public struct Ipv4Addr : Display, Debug, Hashable {
    public var octets: array[u8, 4];

    public static comptime const LOCALHOST: Ipv4Addr = Ipv4Addr(127, 0, 0, 1);
    public static comptime const UNSPECIFIED: Ipv4Addr = Ipv4Addr(0, 0, 0, 0);
    public static comptime const BROADCAST: Ipv4Addr = Ipv4Addr(255, 255, 255, 255);

    public func __construct__(&self, a: u8, b: u8, c: u8, d: u8) -> void {
        self.octets = [a, b, c, d];
    }

    public func __construct__(&self, octets: array[u8, 4]) -> void {
        self.octets = octets;
    }

    public func isLoopback(&const self) -> bool { return self.octets[0] == 127; }
    public func isUnspecified(&const self) -> bool { return self.octets[0] == 0 && self.octets[1] == 0 && self.octets[2] == 0 && self.octets[3] == 0; }
    public func isPrivate(&const self) -> bool {
        if (self.octets[0] == 10) { return true; }
        if (self.octets[0] == 172 && self.octets[1] >= 16 && self.octets[1] <= 31) { return true; }
        return self.octets[0] == 192 && self.octets[1] == 168;
    }

    public static func parse(text: &const string) -> optional[Ipv4Addr] {
        return Self.parseBytes(text.bytes());
    }

    static func parseBytes(bytes: slice[u8]) -> optional[Ipv4Addr] {
        const n = bytes.len();
        var out: array[u8, 4] = [0; 4];
        var part: usize = 0;
        var pos: usize = 0;
        while (part < 4) {
            if (pos >= n) { return optional[Ipv4Addr](); }
            var val: u32 = 0;
            var digits: usize = 0;
            while (pos < n && bytes[pos] >= 48 && bytes[pos] <= 57) {
                if (digits > 0 && val == 0) { return optional[Ipv4Addr](); }
                val = val * 10 + cast[u32](bytes[pos] - 48);
                if (val > 255) { return optional[Ipv4Addr](); }
                digits += 1;
                pos += 1;
            }
            if (digits == 0) { return optional[Ipv4Addr](); }
            out[part] = cast[u8](val);
            part += 1;
            if (part < 4) {
                if (pos >= n || bytes[pos] != 46) { return optional[Ipv4Addr](); }
                pos += 1;
            }
        }
        if (pos != n) { return optional[Ipv4Addr](); }
        return optional[Ipv4Addr](Ipv4Addr(octets = out));
    }

    public func toString(&const self) -> string {
        var sb = StringBuilder.withCapacity(16);
        self.formatTo(sb);
        return sb.toString();
    }

    public func formatTo(&const self, out: &TextSink) -> void {
        var buf: array[u8, 16] = [0; 16];
        const m: mut_slice[u8] = buf;
        var pos: usize = 0;
        appendDecU16(m, pos, cast[u16](self.octets[0]));
        m.getUnchecked(pos) = 46; pos += 1;
        appendDecU16(m, pos, cast[u16](self.octets[1]));
        m.getUnchecked(pos) = 46; pos += 1;
        appendDecU16(m, pos, cast[u16](self.octets[2]));
        m.getUnchecked(pos) = 46; pos += 1;
        appendDecU16(m, pos, cast[u16](self.octets[3]));
        const view: slice[u8] = buf;
        out.writeBytes(view[0..pos]);
    }

    public func debugTo(&const self, out: &TextSink) -> void {
        out.writeStr("Ipv4Addr(");
        self.formatTo(out);
        out.writeStr(")");
    }

    public func hash(&const self, hasher: &Hasher) -> void {
        const view: slice[u8] = self.octets;
        hasher.write(view);
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.octets[0] == other.octets[0] && self.octets[1] == other.octets[1] && self.octets[2] == other.octets[2] && self.octets[3] == other.octets[3];
    }

    public func __lt__(&const self, other: &const Self) -> bool {
        for (var i: usize = 0; i < 4; i += 1) {
            if (self.octets[i] != other.octets[i]) {
                return self.octets[i] < other.octets[i];
            }
        }
        return false;
    }

    public func __le__(&const self, other: &const Self) -> bool { return !(other < self); }
    public func __gt__(&const self, other: &const Self) -> bool { return other < self; }
    public func __ge__(&const self, other: &const Self) -> bool { return !(self < other); }
}

public struct Ipv6Addr : Display, Debug, Hashable {
    public var octets: array[u8, 16];

    public static comptime const LOCALHOST: Ipv6Addr = Ipv6Addr(octets = [cast[u8](0), cast[u8](0), cast[u8](0), cast[u8](0), cast[u8](0), cast[u8](0), cast[u8](0), cast[u8](0), cast[u8](0), cast[u8](0), cast[u8](0), cast[u8](0), cast[u8](0), cast[u8](0), cast[u8](0), cast[u8](1)]);
    public static comptime const UNSPECIFIED: Ipv6Addr = Ipv6Addr(octets = [cast[u8](0); 16]);

    public func __construct__(&self, octets: array[u8, 16]) -> void {
        self.octets = octets;
    }

    public static func fromSegments(a: u16, b: u16, c: u16, d: u16, e: u16, f: u16, g: u16, h: u16) -> Self {
        return Self(octets = [
            cast[u8](a >> 8), cast[u8](a & 0xFF),
            cast[u8](b >> 8), cast[u8](b & 0xFF),
            cast[u8](c >> 8), cast[u8](c & 0xFF),
            cast[u8](d >> 8), cast[u8](d & 0xFF),
            cast[u8](e >> 8), cast[u8](e & 0xFF),
            cast[u8](f >> 8), cast[u8](f & 0xFF),
            cast[u8](g >> 8), cast[u8](g & 0xFF),
            cast[u8](h >> 8), cast[u8](h & 0xFF),
        ]);
    }

    public func segments(&const self) -> array[u16, 8] {
        var segs: array[u16, 8] = [0; 8];
        for (var i: usize = 0; i < 8; i += 1) {
            segs[i] = (cast[u16](self.octets[i * 2]) << 8) | cast[u16](self.octets[i * 2 + 1]);
        }
        return segs;
    }

    public func isLoopback(&const self) -> bool {
        return self == Self.LOCALHOST;
    }

    public func isUnspecified(&const self) -> bool {
        return self == Self.UNSPECIFIED;
    }

    // Supports RFC 4291 / RFC 5952 IPv6 notation including '::' compression and trailing IPv4-mapped form (e.g. ::ffff:127.0.0.1).
    public static func parse(text: &const string) -> optional[Ipv6Addr] {
        return Self.parseBytes(text.bytes());
    }

    static func parseBytes(bytes: slice[u8]) -> optional[Ipv6Addr] {
        const n = bytes.len();
        if (n < 2) { return optional[Ipv6Addr](); }
        var left: array[u16, 8] = [0; 8];
        var leftCount: usize = 0;
        var right: array[u16, 8] = [0; 8];
        var rightCount: usize = 0;
        var hasDouble = false;
        var pos: usize = 0;
        if (bytes[0] == 58) {
            if (bytes[1] != 58) { return optional[Ipv6Addr](); }
            hasDouble = true;
            pos = 2;
        }
        while (pos < n) {
            const segStart = pos;
            var val: u32 = 0;
            var digits: usize = 0;
            var sawDot = false;
            while (pos < n) {
                const b = bytes[pos];
                if (b == 46) { // '.' -> trailing IPv4-mapped segment
                    sawDot = true;
                    break;
                }
                const d = decodeHexNibble(b);
                if (d < 0) { break; }
                val = (val << 4) | cast[u32](d);
                digits += 1;
                if (digits > 4) { return optional[Ipv6Addr](); }
                pos += 1;
            }
            if (sawDot) {
                const v4Opt = Ipv4Addr.parseBytes(bytes[segStart..n]);
                if (!v4Opt.hasValue()) { return optional[Ipv6Addr](); }
                const v4 = v4Opt.value();
                const hiSeg = (cast[u16](v4.octets[0]) << 8) | cast[u16](v4.octets[1]);
                const loSeg = (cast[u16](v4.octets[2]) << 8) | cast[u16](v4.octets[3]);
                if (!hasDouble) {
                    if (leftCount + 2 > 8) { return optional[Ipv6Addr](); }
                    left[leftCount] = hiSeg;
                    left[leftCount + 1] = loSeg;
                    leftCount += 2;
                } else {
                    if (rightCount + 2 > 8) { return optional[Ipv6Addr](); }
                    right[rightCount] = hiSeg;
                    right[rightCount + 1] = loSeg;
                    rightCount += 2;
                }
                pos = n;
                break;
            }
            if (digits == 0) { return optional[Ipv6Addr](); }
            if (!hasDouble) {
                if (leftCount >= 8) { return optional[Ipv6Addr](); }
                left[leftCount] = cast[u16](val);
                leftCount += 1;
            } else {
                if (rightCount >= 8) { return optional[Ipv6Addr](); }
                right[rightCount] = cast[u16](val);
                rightCount += 1;
            }
            if (pos == n) { break; }
            if (bytes[pos] != 58) { return optional[Ipv6Addr](); }
            pos += 1;
            if (pos < n && bytes[pos] == 58) {
                if (hasDouble) { return optional[Ipv6Addr](); }
                hasDouble = true;
                pos += 1;
                if (pos == n) { break; }
            } elif (pos == n) {
                return optional[Ipv6Addr]();
            }
        }
        if (!hasDouble && leftCount != 8) { return optional[Ipv6Addr](); }
        if (hasDouble && leftCount + rightCount > 7) { return optional[Ipv6Addr](); }
        var segs: array[u16, 8] = [0; 8];
        for (var i: usize = 0; i < leftCount; i += 1) { segs[i] = left[i]; }
        const rightStart = 8 - rightCount;
        for (var i: usize = 0; i < rightCount; i += 1) { segs[rightStart + i] = right[i]; }
        var out: array[u8, 16] = [0; 16];
        for (var i: usize = 0; i < 8; i += 1) {
            out[i * 2] = cast[u8](segs[i] >> 8);
            out[i * 2 + 1] = cast[u8](segs[i] & 0xFF);
        }
        return optional[Ipv6Addr](Ipv6Addr(octets = out));
    }

    public func toString(&const self) -> string {
        var sb = StringBuilder.withCapacity(40);
        self.formatTo(sb);
        return sb.toString();
    }

    // RFC 5952 canonical formatting: compresses the longest run of >= 2 zero segments (leftmost on ties)
    // and renders IPv4-mapped addresses (::ffff:0:0/96) in mixed dotted-quad form (::ffff:a.b.c.d).
    public func formatTo(&const self, out: &TextSink) -> void {
        const segs = self.segments();
        if (segs[0] == 0 && segs[1] == 0 && segs[2] == 0 && segs[3] == 0 && segs[4] == 0 && segs[5] == 0xFFFF) {
            out.writeStr("::ffff:");
            Ipv4Addr(self.octets[12], self.octets[13], self.octets[14], self.octets[15]).formatTo(out);
            return;
        }
        var bestStart: usize = 8;
        var bestLen: usize = 0;
        var curStart: usize = 0;
        var curLen: usize = 0;
        for (var i: usize = 0; i < 8; i += 1) {
            if (segs[i] == 0) {
                if (curLen == 0) {
                    curStart = i;
                }
                curLen += 1;
                if (curLen > bestLen) {
                    bestLen = curLen;
                    bestStart = curStart;
                }
            } else {
                curLen = 0;
            }
        }
        if (bestLen < 2) {
            bestStart = 8;
            bestLen = 0;
        }
        var buf: array[u8, 40] = [0; 40];
        const m: mut_slice[u8] = buf;
        var pos: usize = 0;
        var i: usize = 0;
        while (i < 8) {
            if (i == bestStart) {
                m.getUnchecked(pos) = 58;
                m.getUnchecked(pos + 1) = 58;
                pos += 2;
                i += bestLen;
                continue;
            }
            if (i > 0 && i != bestStart + bestLen) {
                m.getUnchecked(pos) = 58;
                pos += 1;
            }
            appendHexU16(m, pos, segs[i]);
            i += 1;
        }
        const view: slice[u8] = buf;
        out.writeBytes(view[0..pos]);
    }

    public func debugTo(&const self, out: &TextSink) -> void {
        out.writeStr("Ipv6Addr(");
        self.formatTo(out);
        out.writeStr(")");
    }

    public func hash(&const self, hasher: &Hasher) -> void {
        const view: slice[u8] = self.octets;
        hasher.write(view);
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        for (var i: usize = 0; i < 16; i += 1) {
            if (self.octets[i] != other.octets[i]) { return false; }
        }
        return true;
    }

    public func __lt__(&const self, other: &const Self) -> bool {
        for (var i: usize = 0; i < 16; i += 1) {
            if (self.octets[i] != other.octets[i]) {
                return self.octets[i] < other.octets[i];
            }
        }
        return false;
    }

    public func __le__(&const self, other: &const Self) -> bool { return !(other < self); }
    public func __gt__(&const self, other: &const Self) -> bool { return other < self; }
    public func __ge__(&const self, other: &const Self) -> bool { return !(self < other); }
}

public struct IpAddr : Display, Debug, Hashable {
    private var bytes: array[u8, 16];
    private var isIpv6: bool;

    private func __construct__(&self, bytes: array[u8, 16], isIpv6: bool) -> void {
        self.bytes = bytes;
        self.isIpv6 = isIpv6;
    }

    public static func v4(addr: Ipv4Addr) -> Self {
        var b: array[u8, 16] = [0; 16];
        b[0] = addr.octets[0];
        b[1] = addr.octets[1];
        b[2] = addr.octets[2];
        b[3] = addr.octets[3];
        return Self(b, false);
    }

    public static func v6(addr: Ipv6Addr) -> Self {
        return Self(addr.octets, true);
    }

    public func isV4(&const self) -> bool { return !self.isIpv6; }
    public func isV6(&const self) -> bool { return self.isIpv6; }

    public func asV4(&const self) -> optional[Ipv4Addr] {
        if (self.isIpv6) { return optional[Ipv4Addr](); }
        return optional[Ipv4Addr](Ipv4Addr(self.bytes[0], self.bytes[1], self.bytes[2], self.bytes[3]));
    }

    public func asV6(&const self) -> optional[Ipv6Addr] {
        if (!self.isIpv6) { return optional[Ipv6Addr](); }
        return optional[Ipv6Addr](Ipv6Addr(octets = self.bytes));
    }

    func rawBytesPtr(&const self) -> *const u8 {
        const view: slice[u8] = self.bytes;
        return view.asPtr();
    }

    func rawIsV6(&const self) -> u8 {
        return if (self.isIpv6) cast[u8](1) else cast[u8](0);
    }

    public static func parse(text: &const string) -> optional[IpAddr] {
        const v4Opt = Ipv4Addr.parse(text);
        if (v4Opt.hasValue()) {
            return optional[IpAddr](Self.v4(v4Opt.value()));
        }
        const v6Opt = Ipv6Addr.parse(text);
        if (v6Opt.hasValue()) {
            return optional[IpAddr](Self.v6(v6Opt.value()));
        }
        return optional[IpAddr]();
    }

    public func toString(&const self) -> string {
        if (!self.isIpv6) {
            return Ipv4Addr(self.bytes[0], self.bytes[1], self.bytes[2], self.bytes[3]).toString();
        }
        return Ipv6Addr(octets = self.bytes).toString();
    }

    public func formatTo(&const self, out: &TextSink) -> void {
        if (!self.isIpv6) {
            Ipv4Addr(self.bytes[0], self.bytes[1], self.bytes[2], self.bytes[3]).formatTo(out);
        } else {
            Ipv6Addr(octets = self.bytes).formatTo(out);
        }
    }

    public func debugTo(&const self, out: &TextSink) -> void {
        out.writeStr("IpAddr(");
        self.formatTo(out);
        out.writeStr(")");
    }

    public func hash(&const self, hasher: &Hasher) -> void {
        hasher.writeU64(if (self.isIpv6) cast[u64](6) else cast[u64](4));
        const view: slice[u8] = self.bytes;
        const n: usize = if (self.isIpv6) 16 else 4;
        hasher.write(view[0..n]);
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        if (self.isIpv6 != other.isIpv6) { return false; }
        const n: usize = if (self.isIpv6) 16 else 4;
        for (var i: usize = 0; i < n; i += 1) {
            if (self.bytes[i] != other.bytes[i]) { return false; }
        }
        return true;
    }

    public func __lt__(&const self, other: &const Self) -> bool {
        if (self.isIpv6 != other.isIpv6) {
            return !self.isIpv6 && other.isIpv6;
        }
        const n: usize = if (self.isIpv6) 16 else 4;
        for (var i: usize = 0; i < n; i += 1) {
            if (self.bytes[i] != other.bytes[i]) {
                return self.bytes[i] < other.bytes[i];
            }
        }
        return false;
    }

    public func __le__(&const self, other: &const Self) -> bool { return !(other < self); }
    public func __gt__(&const self, other: &const Self) -> bool { return other < self; }
    public func __ge__(&const self, other: &const Self) -> bool { return !(self < other); }
}

private func parseScopeIdDigits(bytes: slice[u8]) -> optional[u32] {
    const n = bytes.len();
    if (n == 0 || n > 10) { return optional[u32](); }
    var acc: u64 = 0;
    for (var i: usize = 0; i < n; i += 1) {
        const b = bytes.getUnchecked(i);
        if (b < 48 || b > 57) { return optional[u32](); }
        acc = acc * 10 + cast[u64](b - 48);
        if (acc > cast[u64](u32.MAX)) { return optional[u32](); }
    }
    return optional[u32](cast[u32](acc));
}

public struct SocketAddr : Display, Debug, Hashable {
    public var ip: IpAddr;
    public var port: u16;
    public var scopeId: u32;

    public func __construct__(&self, ip: IpAddr, port: u16, scopeId: u32 = 0) -> void {
        self.ip = ip;
        self.port = port;
        self.scopeId = scopeId;
    }

    public static func v4(a: u8, b: u8, c: u8, d: u8, port: u16) -> Self {
        return Self(IpAddr.v4(Ipv4Addr(a, b, c, d)), port, 0);
    }

    public static func v6(addr: Ipv6Addr, port: u16, scopeId: u32 = 0) -> Self {
        return Self(IpAddr.v6(addr), port, scopeId);
    }

    public static func parse(text: &const string) -> optional[SocketAddr] {
        const bytes = text.bytes();
        const n = bytes.len();
        if (n < 3) { return optional[SocketAddr](); }
        if (bytes.getUnchecked(0) == 91) { // '[' for IPv6 (optionally with numeric %scopeId)
            var closeBracket: usize = 0;
            var pctPos: usize = 0;
            for (var i: usize = 1; i < n; i += 1) {
                const c = bytes.getUnchecked(i);
                if (c == 37 && pctPos == 0) { pctPos = i; }
                if (c == 93) { closeBracket = i; break; }
            }
            if (closeBracket == 0 || closeBracket + 2 >= n || bytes.getUnchecked(closeBracket + 1) != 58) {
                return optional[SocketAddr]();
            }
            const addrEnd = if (pctPos > 0) pctPos else closeBracket;
            var scope: u32 = 0;
            if (pctPos > 0) {
                const scOpt = parseScopeIdDigits(bytes[(pctPos + 1)..closeBracket]);
                if (!scOpt.hasValue()) { return optional[SocketAddr](); }
                scope = scOpt.value();
            }
            const v6 = Ipv6Addr.parseBytes(bytes[1..addrEnd]);
            const p = parsePortStrict(bytes[(closeBracket + 2)..n]);
            if (!v6.hasValue() || !p.hasValue()) { return optional[SocketAddr](); }
            return optional[SocketAddr](Self(IpAddr.v6(v6.value()), p.value(), scope));
        }
        var colon: usize = n;
        for (var i: usize = 0; i < n; i += 1) {
            if (bytes.getUnchecked(i) == 58) { colon = i; break; }
        }
        if (colon == n || colon == 0 || colon + 1 >= n) { return optional[SocketAddr](); }
        const v4 = Ipv4Addr.parseBytes(bytes[0..colon]);
        const p = parsePortStrict(bytes[(colon + 1)..n]);
        if (!v4.hasValue() || !p.hasValue()) { return optional[SocketAddr](); }
        return optional[SocketAddr](Self(IpAddr.v4(v4.value()), p.value(), 0));
    }

    public func toString(&const self) -> string {
        var sb = StringBuilder.withCapacity(56);
        self.formatTo(sb);
        return sb.toString();
    }

    public func formatTo(&const self, out: &TextSink) -> void {
        if (self.ip.isV6()) {
            out.writeStr("[");
            self.ip.formatTo(out);
            if (self.scopeId != 0) {
                out.writeStr("%");
                out.writeStr(self.scopeId.toString());
            }
            out.writeStr("]:");
        } else {
            self.ip.formatTo(out);
            out.writeStr(":");
        }
        var pBuf: array[u8, 6] = [0; 6];
        const m: mut_slice[u8] = pBuf;
        var pos: usize = 0;
        appendDecU16(m, pos, self.port);
        const view: slice[u8] = pBuf;
        out.writeBytes(view[0..pos]);
    }

    public func debugTo(&const self, out: &TextSink) -> void {
        out.writeStr("SocketAddr(");
        self.formatTo(out);
        out.writeStr(")");
    }

    public func hash(&const self, hasher: &Hasher) -> void {
        self.ip.hash(hasher);
        hasher.writeU64((cast[u64](self.port) << 32) | cast[u64](self.scopeId));
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.ip == other.ip && self.port == other.port && self.scopeId == other.scopeId;
    }

    public func __lt__(&const self, other: &const Self) -> bool {
        if (!(self.ip == other.ip)) { return self.ip < other.ip; }
        if (self.port != other.port) { return self.port < other.port; }
        return self.scopeId < other.scopeId;
    }

    public func __le__(&const self, other: &const Self) -> bool { return !(other < self); }
    public func __gt__(&const self, other: &const Self) -> bool { return other < self; }
    public func __ge__(&const self, other: &const Self) -> bool { return !(self < other); }
}

private func ipFromRaw(raw: array[u8, 16], isV6: u8) -> IpAddr {
    if (isV6 != 0) {
        return IpAddr.v6(Ipv6Addr(octets = raw));
    }
    return IpAddr.v4(Ipv4Addr(raw[0], raw[1], raw[2], raw[3]));
}

// ============================================================================
// DNS resolution
// ============================================================================

public func lookupHost(host: &const string, port: u16) -> Result[List[SocketAddr], IoError] {
    const hb = host.bytes();
    var ips: array[u8, 512] = [0; 512]; // 32 * 16
    var v6s: array[u8, 32] = [0; 32];
    var ports: array[u16, 32] = [0; 32];
    const ipsMut: mut_slice[u8] = ips;
    const v6sMut: mut_slice[u8] = v6s;
    const portsMut: mut_slice[u16] = ports;
    var count: usize = 0;
    var err: i32 = 0;
    if (rtNetResolveHost(hb.asPtr(), hb.len(), port, ipsMut.asMutPtr(), v6sMut.asMutPtr(), portsMut.asMutPtr(), 32, addrOf(count), addrOf(err)) != 0) {
        return Result[List[SocketAddr], IoError].err(IoError.fromOsError(err));
    }
    if (count <= 32) {
        var out = List[SocketAddr].withCapacity(count);
        for (var i: usize = 0; i < count; i += 1) {
            var raw: array[u8, 16] = [0; 16];
            for (var j: usize = 0; j < 16; j += 1) {
                raw[j] = ips[i * 16 + j];
            }
            out.push(SocketAddr(ipFromRaw(raw, v6s[i]), ports[i]));
        }
        return Result[List[SocketAddr], IoError].ok(move(out));
    }
    // Retry with a heap buffer sized to the full resolved address count reported by the runtime.
    const cap = count;
    const ipsBuf = allocBuffer[u8](cap * 16);
    const v6sBuf = allocBuffer[u8](cap);
    const portsBuf = allocBuffer[u16](cap);
    var count2: usize = 0;
    err = 0;
    const rc = rtNetResolveHost(hb.asPtr(), hb.len(), port, ipsBuf.asMutPtr(), v6sBuf.asMutPtr(), portsBuf.asMutPtr(), cap, addrOf(count2), addrOf(err));
    if (rc != 0) {
        freeBuffer[u8](ipsBuf);
        freeBuffer[u8](v6sBuf);
        freeBuffer[u16](portsBuf);
        return Result[List[SocketAddr], IoError].err(IoError.fromOsError(err));
    }
    const actual = if (count2 < cap) count2 else cap;
    var out = List[SocketAddr].withCapacity(actual);
    for (var i: usize = 0; i < actual; i += 1) {
        var raw: array[u8, 16] = [0; 16];
        for (var j: usize = 0; j < 16; j += 1) {
            raw[j] = ipsBuf.getUnchecked(i * 16 + j);
        }
        out.push(SocketAddr(ipFromRaw(raw, v6sBuf.getUnchecked(i)), portsBuf.getUnchecked(i)));
    }
    freeBuffer[u8](ipsBuf);
    freeBuffer[u8](v6sBuf);
    freeBuffer[u16](portsBuf);
    return Result[List[SocketAddr], IoError].ok(move(out));
}

// Non-blocking DNS resolution offloaded onto a caller-provided ThreadPool so async executor threads never block.
public func asyncLookupHost(host: string, port: u16, pool: &const ThreadPool) -> Task[Result[List[SocketAddr], IoError]] {
    return pool.submitClosure[Result[List[SocketAddr], IoError]](lambda[host = move(host), port]() -> Result[List[SocketAddr], IoError] {
        return lookupHost(host, port);
    });
}

// ============================================================================
// Shared internal RawSocket RAII wrapper (eliminates boilerplate + enforces closed guards)
// ============================================================================

public enum Shutdown {
    case Read = 0, Write = 1, Both = 2;
}

#[noncopyable]
private struct RawSocket {
    private var sock: i64;

    public func __construct__(&self, sock: i64) -> void {
        self.sock = sock;
    }

    public func raw(&const self) -> i64 { return self.sock; }
    public func isOpen(&const self) -> bool { return self.sock >= 0; }

    public func takeRaw(&self) -> i64 {
        const s = self.sock;
        self.sock = -1;
        return s;
    }

    public func read(&self, buf: mut_slice[u8]) -> Result[usize, IoError] {
        if (self.sock < 0) { return Result[usize, IoError].err(IoError(IoErrorKind.NotConnected, "socket is closed")); }
        if (buf.len() == 0) { return Result[usize, IoError].ok(0); }
        var err: i32 = 0;
        const n = rtNetSockRead(self.sock, buf.asMutPtr(), buf.len(), addrOf(err));
        if (n < 0) { return Result[usize, IoError].err(IoError.fromOsError(err)); }
        return Result[usize, IoError].ok(cast[usize](n));
    }

    public func write(&self, buf: slice[u8]) -> Result[usize, IoError] {
        if (self.sock < 0) { return Result[usize, IoError].err(IoError(IoErrorKind.NotConnected, "socket is closed")); }
        if (buf.len() == 0) { return Result[usize, IoError].ok(0); }
        var err: i32 = 0;
        const n = rtNetSockWrite(self.sock, buf.asPtr(), buf.len(), addrOf(err));
        if (n < 0) { return Result[usize, IoError].err(IoError.fromOsError(err)); }
        return Result[usize, IoError].ok(cast[usize](n));
    }

    public func shutdown(&self, how: Shutdown) -> Result[tuple[], IoError] {
        if (self.sock < 0) { return Result[tuple[], IoError].err(IoError(IoErrorKind.NotConnected, "socket is closed")); }
        var err: i32 = 0;
        if (rtNetSockShutdown(self.sock, cast[u32](how), addrOf(err)) != 0) {
            return Result[tuple[], IoError].err(IoError.fromOsError(err));
        }
        return Result[tuple[], IoError].ok(());
    }

    public func localAddr(&const self) -> Result[SocketAddr, IoError] {
        if (self.sock < 0) { return Result[SocketAddr, IoError].err(IoError(IoErrorKind.NotConnected, "socket is closed")); }
        var raw: array[u8, 16] = [0; 16];
        const rawMut: mut_slice[u8] = raw;
        var isV6: u8 = 0;
        var port: u16 = 0;
        var err: i32 = 0;
        if (rtNetSockLocalAddr(self.sock, rawMut.asMutPtr(), addrOf(isV6), addrOf(port), addrOf(err)) != 0) {
            return Result[SocketAddr, IoError].err(IoError.fromOsError(err));
        }
        return Result[SocketAddr, IoError].ok(SocketAddr(ipFromRaw(raw, isV6), port));
    }

    public func peerAddr(&const self) -> Result[SocketAddr, IoError] {
        if (self.sock < 0) { return Result[SocketAddr, IoError].err(IoError(IoErrorKind.NotConnected, "socket is closed")); }
        var raw: array[u8, 16] = [0; 16];
        const rawMut: mut_slice[u8] = raw;
        var isV6: u8 = 0;
        var port: u16 = 0;
        var err: i32 = 0;
        if (rtNetSockPeerAddr(self.sock, rawMut.asMutPtr(), addrOf(isV6), addrOf(port), addrOf(err)) != 0) {
            return Result[SocketAddr, IoError].err(IoError.fromOsError(err));
        }
        return Result[SocketAddr, IoError].ok(SocketAddr(ipFromRaw(raw, isV6), port));
    }

    public func setNodelay(&self, nodelay: bool) -> Result[tuple[], IoError] {
        if (self.sock < 0) { return Result[tuple[], IoError].err(IoError(IoErrorKind.NotConnected, "socket is closed")); }
        var err: i32 = 0;
        if (rtNetSockSetNodelay(self.sock, if (nodelay) cast[u8](1) else cast[u8](0), addrOf(err)) != 0) {
            return Result[tuple[], IoError].err(IoError.fromOsError(err));
        }
        return Result[tuple[], IoError].ok(());
    }

    public func setNonblocking(&self, nonblocking: bool) -> Result[tuple[], IoError] {
        if (self.sock < 0) { return Result[tuple[], IoError].err(IoError(IoErrorKind.NotConnected, "socket is closed")); }
        var err: i32 = 0;
        if (rtNetSockSetNonblocking(self.sock, if (nonblocking) cast[u8](1) else cast[u8](0), addrOf(err)) != 0) {
            return Result[tuple[], IoError].err(IoError.fromOsError(err));
        }
        return Result[tuple[], IoError].ok(());
    }

    public func setTimeout(&self, isRead: bool, timeout: optional[Duration]) -> Result[tuple[], IoError] {
        if (self.sock < 0) { return Result[tuple[], IoError].err(IoError(IoErrorKind.NotConnected, "socket is closed")); }
        if (timeout.hasValue() && timeout.value().isZero()) {
            return Result[tuple[], IoError].err(IoError(IoErrorKind.InvalidInput, "cannot set a zero timeout; pass None to clear timeout"));
        }
        const ms: u64 = if (timeout.hasValue()) timeoutToMillis(timeout.value()) else cast[u64](0);
        var err: i32 = 0;
        if (rtNetSockSetTimeout(self.sock, if (isRead) cast[u8](1) else cast[u8](0), ms, addrOf(err)) != 0) {
            return Result[tuple[], IoError].err(IoError.fromOsError(err));
        }
        return Result[tuple[], IoError].ok(());
    }

    public func close(&self) -> Result[tuple[], IoError] {
        if (self.sock >= 0) {
            rtNetSockClose(self.sock);
            self.sock = -1;
        }
        return Result[tuple[], IoError].ok(());
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) { return; }
        _ = self.close();
        self.sock = other.sock;
        other.sock = -1;
    }

    public func __deinit__(&self) -> void {
        _ = self.close();
    }
}

// ============================================================================
// Sync TcpStream, TcpListener, and UdpSocket
// ============================================================================

#[noncopyable]
public struct TcpStream : Reader, Writer, Closer {
    private var raw: RawSocket;

    private func __construct__(&self, raw: RawSocket) -> void {
        self.raw = move(raw);
    }

    public static func connect(addr: SocketAddr) -> Result[TcpStream, IoError] {
        var err: i32 = 0;
        const s = rtNetTcpConnect(addr.ip.rawBytesPtr(), addr.ip.rawIsV6(), addr.port, 0, addrOf(err));
        if (s < 0) {
            return Result[TcpStream, IoError].err(IoError.fromOsError(err));
        }
        return Result[TcpStream, IoError].ok(TcpStream(RawSocket(s)));
    }

    public static func connectTimeout(addr: SocketAddr, dur: Duration) -> Result[TcpStream, IoError] {
        if (dur.isZero()) {
            return Result[TcpStream, IoError].err(IoError(IoErrorKind.InvalidInput, "connect timeout must be greater than zero"));
        }
        var err: i32 = 0;
        const s = rtNetTcpConnect(addr.ip.rawBytesPtr(), addr.ip.rawIsV6(), addr.port, timeoutToMillis(dur), addrOf(err));
        if (s < 0) {
            return Result[TcpStream, IoError].err(IoError.fromOsError(err));
        }
        return Result[TcpStream, IoError].ok(TcpStream(RawSocket(s)));
    }

    func rawSocket(&const self) -> i64 { return self.raw.raw(); }
    func takeRawSocket(&self) -> i64 { return self.raw.takeRaw(); }

    public func read(&self, buf: mut_slice[u8]) -> Result[usize, IoError] { return self.raw.read(buf); }
    public func write(&self, buf: slice[u8]) -> Result[usize, IoError] { return self.raw.write(buf); }
    public func flush(&self) -> Result[tuple[], IoError] { return Result[tuple[], IoError].ok(()); }
    public func shutdown(&self, how: Shutdown) -> Result[tuple[], IoError] { return self.raw.shutdown(how); }
    public func localAddr(&const self) -> Result[SocketAddr, IoError] { return self.raw.localAddr(); }
    public func peerAddr(&const self) -> Result[SocketAddr, IoError] { return self.raw.peerAddr(); }
    public func setNodelay(&self, nodelay: bool) -> Result[tuple[], IoError] { return self.raw.setNodelay(nodelay); }
    public func setNonblocking(&self, nonblocking: bool) -> Result[tuple[], IoError] { return self.raw.setNonblocking(nonblocking); }

    public func setReadTimeout(&self, dur: optional[Duration]) -> Result[tuple[], IoError] {
        return self.raw.setTimeout(true, dur);
    }

    public func setReadTimeout(&self, dur: Duration) -> Result[tuple[], IoError] {
        return self.raw.setTimeout(true, optional[Duration](dur));
    }

    public func setWriteTimeout(&self, dur: optional[Duration]) -> Result[tuple[], IoError] {
        return self.raw.setTimeout(false, dur);
    }

    public func setWriteTimeout(&self, dur: Duration) -> Result[tuple[], IoError] {
        return self.raw.setTimeout(false, optional[Duration](dur));
    }

    public func close(&self) -> Result[tuple[], IoError] { return self.raw.close(); }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) { return; }
        _ = self.raw.close();
        swap(self.raw, other.raw);
    }
}

#[noncopyable]
public struct TcpListener : Closer {
    private var raw: RawSocket;
    private var boundAddr: SocketAddr;

    private func __construct__(&self, raw: RawSocket, boundAddr: SocketAddr) -> void {
        self.raw = move(raw);
        self.boundAddr = boundAddr;
    }

    public static func bind(addr: SocketAddr, backlog: i32 = 128) -> Result[TcpListener, IoError] {
        var boundPort: u16 = 0;
        var err: i32 = 0;
        const s = rtNetTcpListen(addr.ip.rawBytesPtr(), addr.ip.rawIsV6(), addr.port, backlog, addrOf(boundPort), addrOf(err));
        if (s < 0) {
            return Result[TcpListener, IoError].err(IoError.fromOsError(err));
        }
        return Result[TcpListener, IoError].ok(TcpListener(RawSocket(s), SocketAddr(addr.ip, boundPort)));
    }

    func rawSocket(&const self) -> i64 { return self.raw.raw(); }

    public func localAddr(&const self) -> SocketAddr {
        return self.boundAddr;
    }

    public func accept(&self) -> Result[tuple[TcpStream, SocketAddr], IoError] {
        if (!self.raw.isOpen()) {
            return Result[tuple[TcpStream, SocketAddr], IoError].err(IoError(IoErrorKind.NotConnected, "listener is closed"));
        }
        var rawIp: array[u8, 16] = [0; 16];
        const rawIpMut: mut_slice[u8] = rawIp;
        var isV6: u8 = 0;
        var peerPort: u16 = 0;
        var err: i32 = 0;
        const client = rtNetTcpAccept(self.raw.raw(), rawIpMut.asMutPtr(), addrOf(isV6), addrOf(peerPort), addrOf(err));
        if (client < 0) {
            return Result[tuple[TcpStream, SocketAddr], IoError].err(IoError.fromOsError(err));
        }
        return Result[tuple[TcpStream, SocketAddr], IoError].ok((TcpStream(RawSocket(client)), SocketAddr(ipFromRaw(rawIp, isV6), peerPort)));
    }

    public func setNonblocking(&self, nonblocking: bool) -> Result[tuple[], IoError] {
        return self.raw.setNonblocking(nonblocking);
    }

    public func close(&self) -> Result[tuple[], IoError] { return self.raw.close(); }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) { return; }
        _ = self.raw.close();
        swap(self.raw, other.raw);
        self.boundAddr = other.boundAddr;
    }
}

#[noncopyable]
public struct UdpSocket : Closer {
    private var raw: RawSocket;
    private var boundAddr: SocketAddr;

    private func __construct__(&self, raw: RawSocket, boundAddr: SocketAddr) -> void {
        self.raw = move(raw);
        self.boundAddr = boundAddr;
    }

    public static func bind(addr: SocketAddr) -> Result[UdpSocket, IoError] {
        var boundPort: u16 = 0;
        var err: i32 = 0;
        const s = rtNetUdpBind(addr.ip.rawBytesPtr(), addr.ip.rawIsV6(), addr.port, addrOf(boundPort), addrOf(err));
        if (s < 0) {
            return Result[UdpSocket, IoError].err(IoError.fromOsError(err));
        }
        return Result[UdpSocket, IoError].ok(UdpSocket(RawSocket(s), SocketAddr(addr.ip, boundPort)));
    }

    func rawSocket(&const self) -> i64 { return self.raw.raw(); }

    public func localAddr(&const self) -> SocketAddr {
        return self.boundAddr;
    }

    public func sendTo(&self, data: slice[u8], target: SocketAddr) -> Result[usize, IoError] {
        if (!self.raw.isOpen()) { return Result[usize, IoError].err(IoError(IoErrorKind.NotConnected, "udp socket is closed")); }
        var err: i32 = 0;
        const n = rtNetUdpSendTo(self.raw.raw(), data.asPtr(), data.len(), target.ip.rawBytesPtr(), target.ip.rawIsV6(), target.port, addrOf(err));
        if (n < 0) { return Result[usize, IoError].err(IoError.fromOsError(err)); }
        return Result[usize, IoError].ok(cast[usize](n));
    }

    public func recvFrom(&self, buf: mut_slice[u8]) -> Result[tuple[usize, SocketAddr], IoError] {
        if (!self.raw.isOpen()) { return Result[tuple[usize, SocketAddr], IoError].err(IoError(IoErrorKind.NotConnected, "udp socket is closed")); }
        var rawIp: array[u8, 16] = [0; 16];
        const rawIpMut: mut_slice[u8] = rawIp;
        var isV6: u8 = 0;
        var port: u16 = 0;
        var err: i32 = 0;
        const n = rtNetUdpRecvFrom(self.raw.raw(), buf.asMutPtr(), buf.len(), rawIpMut.asMutPtr(), addrOf(isV6), addrOf(port), addrOf(err));
        if (n < 0) { return Result[tuple[usize, SocketAddr], IoError].err(IoError.fromOsError(err)); }
        return Result[tuple[usize, SocketAddr], IoError].ok((cast[usize](n), SocketAddr(ipFromRaw(rawIp, isV6), port)));
    }

    public func setNonblocking(&self, nonblocking: bool) -> Result[tuple[], IoError] {
        return self.raw.setNonblocking(nonblocking);
    }

    public func setReadTimeout(&self, dur: optional[Duration]) -> Result[tuple[], IoError] {
        return self.raw.setTimeout(true, dur);
    }

    public func setReadTimeout(&self, dur: Duration) -> Result[tuple[], IoError] {
        return self.raw.setTimeout(true, optional[Duration](dur));
    }

    public func setWriteTimeout(&self, dur: optional[Duration]) -> Result[tuple[], IoError] {
        return self.raw.setTimeout(false, dur);
    }

    public func setWriteTimeout(&self, dur: Duration) -> Result[tuple[], IoError] {
        return self.raw.setTimeout(false, optional[Duration](dur));
    }

    public func close(&self) -> Result[tuple[], IoError] { return self.raw.close(); }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) { return; }
        _ = self.raw.close();
        swap(self.raw, other.raw);
        self.boundAddr = other.boundAddr;
    }
}

// ============================================================================
// OS I/O Reactor-backed AsyncTcpStream, AsyncTcpListener, and AsyncUdpSocket
// ============================================================================

private async func waitSocketReady(sock: i64, events: u32) -> Task[Result[u32, IoError]] {
    const res = await waitIoReady(sock, events);
    if (res.osErr != 0) {
        return Result[u32, IoError].err(IoError.fromOsError(res.osErr));
    }
    return Result[u32, IoError].ok(res.revents);
}

#[noncopyable]
public struct AsyncTcpStream : AsyncReader, AsyncWriter, Closer {
    private var inner: TcpStream;

    private func __construct__(&self, inner: TcpStream) -> void {
        self.inner = move(inner);
    }

    // True non-blocking connect integrated with the OS I/O reactor.
    public static async func connect(addr: SocketAddr) -> Task[Result[AsyncTcpStream, IoError]] {
        var connected: u8 = 0;
        var err: i32 = 0;
        const s = rtNetTcpConnectStart(addr.ip.rawBytesPtr(), addr.ip.rawIsV6(), addr.port, addrOf(connected), addrOf(err));
        if (s < 0) {
            return Result[AsyncTcpStream, IoError].err(IoError.fromOsError(err));
        }
        var stream = TcpStream(RawSocket(s));
        if (connected == 0) {
            var ready = await waitSocketReady(stream.rawSocket(), PollEventWrite);
            if (ready.isErr()) {
                return Result[AsyncTcpStream, IoError].err(ready.takeError());
            }
            var finErr: i32 = 0;
            if (rtNetTcpConnectFinish(stream.rawSocket(), addrOf(finErr)) != 0) {
                return Result[AsyncTcpStream, IoError].err(IoError.fromOsError(finErr));
            }
        }
        return Result[AsyncTcpStream, IoError].ok(AsyncTcpStream(move(stream)));
    }

    public static async func connectTimeout(addr: SocketAddr, dur: Duration) -> Task[Result[AsyncTcpStream, IoError]] {
        if (dur.isZero()) {
            return Result[AsyncTcpStream, IoError].err(IoError(IoErrorKind.InvalidInput, "connect timeout must be greater than zero"));
        }
        var timed = await timeout[Result[AsyncTcpStream, IoError]](Self.connect(addr), dur);
        if (timed.timedOut()) {
            return Result[AsyncTcpStream, IoError].err(IoError(IoErrorKind.TimedOut, "async tcp connect timed out"));
        }
        return move(timed).take();
    }

    public async func read(&self, buf: mut_slice[u8]) -> Task[Result[usize, IoError]] {
        if (buf.len() == 0) {
            if (self.inner.rawSocket() < 0) { return Result[usize, IoError].err(IoError(IoErrorKind.NotConnected, "socket is closed")); }
            return Result[usize, IoError].ok(0);
        }
        while (true) {
            // Re-read the socket descriptor on every poll iteration to catch close() / move across awaits.
            const sock = self.inner.rawSocket();
            if (sock < 0) { return Result[usize, IoError].err(IoError(IoErrorKind.NotConnected, "socket is closed")); }
            var err: i32 = 0;
            const n = rtNetSockRead(sock, buf.asMutPtr(), buf.len(), addrOf(err));
            if (n < 0) {
                const kindCode = rtNetOsErrToIoKind(err);
                if (kindCode == IoKindInterrupted) {
                    continue;
                }
                if (kindCode == IoKindWouldBlock) {
                    var ready = await waitSocketReady(sock, PollEventRead);
                    if (ready.isErr()) {
                        return Result[usize, IoError].err(ready.takeError());
                    }
                    continue;
                }
                return Result[usize, IoError].err(IoError.fromOsError(err));
            }
            return Result[usize, IoError].ok(cast[usize](n));
        }
    }

    public async func write(&self, buf: slice[u8]) -> Task[Result[usize, IoError]] {
        if (buf.len() == 0) {
            if (self.inner.rawSocket() < 0) { return Result[usize, IoError].err(IoError(IoErrorKind.NotConnected, "socket is closed")); }
            return Result[usize, IoError].ok(0);
        }
        while (true) {
            // Re-read the socket descriptor on every poll iteration to catch close() / move across awaits.
            const sock = self.inner.rawSocket();
            if (sock < 0) { return Result[usize, IoError].err(IoError(IoErrorKind.NotConnected, "socket is closed")); }
            var err: i32 = 0;
            const n = rtNetSockWrite(sock, buf.asPtr(), buf.len(), addrOf(err));
            if (n < 0) {
                const kindCode = rtNetOsErrToIoKind(err);
                if (kindCode == IoKindInterrupted) {
                    continue;
                }
                if (kindCode == IoKindWouldBlock) {
                    var ready = await waitSocketReady(sock, PollEventWrite);
                    if (ready.isErr()) {
                        return Result[usize, IoError].err(ready.takeError());
                    }
                    continue;
                }
                return Result[usize, IoError].err(IoError.fromOsError(err));
            }
            return Result[usize, IoError].ok(cast[usize](n));
        }
    }

    public async func flush(&self) -> Task[Result[tuple[], IoError]] {
        return Result[tuple[], IoError].ok(());
    }

    public async func readExact(&self, buf: mut_slice[u8]) -> Task[Result[tuple[], IoError]] {
        var offset: usize = 0;
        const total = buf.len();
        while (offset < total) {
            var r = await self.read(buf[offset..total]);
            if (r.isErr()) {
                if (r.error().kind == IoErrorKind.Interrupted) { continue; }
                return Result[tuple[], IoError].err(r.takeError());
            }
            const n = r.value();
            if (n == 0) {
                return Result[tuple[], IoError].err(IoError(IoErrorKind.UnexpectedEof, "unexpected EOF on async tcp stream"));
            }
            offset += n;
        }
        return Result[tuple[], IoError].ok(());
    }

    public async func readToEnd(&self) -> Task[Result[List[u8], IoError]] {
        var out = List[u8]();
        var chunk: array[u8, 8192] = [0; 8192];
        const chunkMut: mut_slice[u8] = chunk;
        const chunkView: slice[u8] = chunk;
        while (true) {
            var r = await self.read(chunkMut);
            if (r.isErr()) {
                if (r.error().kind == IoErrorKind.Interrupted) { continue; }
                return Result[List[u8], IoError].err(r.takeError());
            }
            const n = r.value();
            if (n == 0) {
                break;
            }
            out.extendFromSlice(chunkView[0..n]);
        }
        return Result[List[u8], IoError].ok(move(out));
    }

    public async func writeAll(&self, data: slice[u8]) -> Task[Result[tuple[], IoError]] {
        var offset: usize = 0;
        const total = data.len();
        while (offset < total) {
            var w = await self.write(data[offset..total]);
            if (w.isErr()) {
                if (w.error().kind == IoErrorKind.Interrupted) {
                    continue;
                }
                return Result[tuple[], IoError].err(w.takeError());
            }
            const n = w.value();
            if (n == 0) {
                return Result[tuple[], IoError].err(IoError(IoErrorKind.WriteZero, "async tcp write returned zero"));
            }
            offset += n;
        }
        return Result[tuple[], IoError].ok(());
    }

    public func localAddr(&const self) -> Result[SocketAddr, IoError] {
        return self.inner.localAddr();
    }

    public func peerAddr(&const self) -> Result[SocketAddr, IoError] {
        return self.inner.peerAddr();
    }

    public func setNodelay(&self, nodelay: bool) -> Result[tuple[], IoError] {
        return self.inner.setNodelay(nodelay);
    }

    public func shutdown(&self, how: Shutdown) -> Result[tuple[], IoError] {
        return self.inner.shutdown(how);
    }

    public func close(&self) -> Result[tuple[], IoError] {
        return self.inner.close();
    }

    public func intoSplit(self) -> tuple[AsyncTcpReadHalf, AsyncTcpWriteHalf] {
        var owned = move(self);
        const rawFd = owned.inner.takeRawSocket();
        var shared = Arc[SharedAsyncSocket].make(rawFd);
        var wr = AsyncTcpWriteHalf(shared.clone());
        var rd = AsyncTcpReadHalf(move(shared));
        return (move(rd), move(wr));
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) { return; }
        _ = self.inner.close();
        swap(self.inner, other.inner);
    }
}

#[noncopyable, nonmovable]
private struct SharedAsyncSocket {
    public var sock: i64;

    public func __construct__(&self, sock: i64) -> void {
        self.sock = sock;
    }

    public func localAddr(&const self) -> Result[SocketAddr, IoError] {
        if (self.sock < 0) { return Result[SocketAddr, IoError].err(IoError(IoErrorKind.NotConnected, "socket is closed")); }
        var ip: array[u8, 16] = [0; 16];
        var isV6: u8 = 0;
        var port: u16 = 0;
        var err: i32 = 0;
        const ipMut: mut_slice[u8] = ip;
        if (rtNetSockLocalAddr(self.sock, ipMut.asMutPtr(), addrOf(isV6), addrOf(port), addrOf(err)) != 0) {
            return Result[SocketAddr, IoError].err(IoError.fromOsError(err));
        }
        return Result[SocketAddr, IoError].ok(SocketAddr(ipFromRaw(ip, isV6), port));
    }

    public func peerAddr(&const self) -> Result[SocketAddr, IoError] {
        if (self.sock < 0) { return Result[SocketAddr, IoError].err(IoError(IoErrorKind.NotConnected, "socket is closed")); }
        var ip: array[u8, 16] = [0; 16];
        var isV6: u8 = 0;
        var port: u16 = 0;
        var err: i32 = 0;
        const ipMut: mut_slice[u8] = ip;
        if (rtNetSockPeerAddr(self.sock, ipMut.asMutPtr(), addrOf(isV6), addrOf(port), addrOf(err)) != 0) {
            return Result[SocketAddr, IoError].err(IoError.fromOsError(err));
        }
        return Result[SocketAddr, IoError].ok(SocketAddr(ipFromRaw(ip, isV6), port));
    }

    public func __deinit__(&self) -> void {
        if (self.sock >= 0) {
            rtNetSockClose(self.sock);
            self.sock = -1;
        }
    }
}

#[noncopyable]
public struct AsyncTcpReadHalf : AsyncReader {
    private var shared: Arc[SharedAsyncSocket];

    private func __construct__(&self, shared: Arc[SharedAsyncSocket]) -> void {
        self.shared = move(shared);
    }

    public async func read(&self, buf: mut_slice[u8]) -> Task[Result[usize, IoError]] {
        if (buf.len() == 0) {
            if (self.shared.get().sock < 0) { return Result[usize, IoError].err(IoError(IoErrorKind.NotConnected, "socket is closed")); }
            return Result[usize, IoError].ok(0);
        }
        while (true) {
            const sock = self.shared.get().sock;
            if (sock < 0) { return Result[usize, IoError].err(IoError(IoErrorKind.NotConnected, "socket is closed")); }
            var err: i32 = 0;
            const n = rtNetSockRead(sock, buf.asMutPtr(), buf.len(), addrOf(err));
            if (n < 0) {
                const kindCode = rtNetOsErrToIoKind(err);
                if (kindCode == IoKindInterrupted) {
                    continue;
                }
                if (kindCode == IoKindWouldBlock) {
                    var ready = await waitSocketReady(sock, PollEventRead);
                    if (ready.isErr()) {
                        return Result[usize, IoError].err(ready.takeError());
                    }
                    continue;
                }
                return Result[usize, IoError].err(IoError.fromOsError(err));
            }
            return Result[usize, IoError].ok(cast[usize](n));
        }
    }

    public async func readExact(&self, buf: mut_slice[u8]) -> Task[Result[tuple[], IoError]] {
        var offset: usize = 0;
        const total = buf.len();
        while (offset < total) {
            var r = await self.read(buf[offset..total]);
            if (r.isErr()) {
                if (r.error().kind == IoErrorKind.Interrupted) { continue; }
                return Result[tuple[], IoError].err(r.takeError());
            }
            const n = r.value();
            if (n == 0) {
                return Result[tuple[], IoError].err(IoError(IoErrorKind.UnexpectedEof, "unexpected EOF on async tcp read half"));
            }
            offset += n;
        }
        return Result[tuple[], IoError].ok(());
    }

    public async func readToEnd(&self) -> Task[Result[List[u8], IoError]] {
        var out = List[u8]();
        var chunk: array[u8, 8192] = [0; 8192];
        const chunkMut: mut_slice[u8] = chunk;
        const chunkView: slice[u8] = chunk;
        while (true) {
            var r = await self.read(chunkMut);
            if (r.isErr()) {
                if (r.error().kind == IoErrorKind.Interrupted) { continue; }
                return Result[List[u8], IoError].err(r.takeError());
            }
            const n = r.value();
            if (n == 0) {
                break;
            }
            out.extendFromSlice(chunkView[0..n]);
        }
        return Result[List[u8], IoError].ok(move(out));
    }

    public func localAddr(&const self) -> Result[SocketAddr, IoError] { return self.shared.get().localAddr(); }
    public func peerAddr(&const self) -> Result[SocketAddr, IoError] { return self.shared.get().peerAddr(); }
}

#[noncopyable]
public struct AsyncTcpWriteHalf : AsyncWriter {
    private var shared: Arc[SharedAsyncSocket];

    private func __construct__(&self, shared: Arc[SharedAsyncSocket]) -> void {
        self.shared = move(shared);
    }

    public async func write(&self, buf: slice[u8]) -> Task[Result[usize, IoError]] {
        if (buf.len() == 0) {
            if (self.shared.get().sock < 0) { return Result[usize, IoError].err(IoError(IoErrorKind.NotConnected, "socket is closed")); }
            return Result[usize, IoError].ok(0);
        }
        while (true) {
            const sock = self.shared.get().sock;
            if (sock < 0) { return Result[usize, IoError].err(IoError(IoErrorKind.NotConnected, "socket is closed")); }
            var err: i32 = 0;
            const n = rtNetSockWrite(sock, buf.asPtr(), buf.len(), addrOf(err));
            if (n < 0) {
                const kindCode = rtNetOsErrToIoKind(err);
                if (kindCode == IoKindInterrupted) {
                    continue;
                }
                if (kindCode == IoKindWouldBlock) {
                    var ready = await waitSocketReady(sock, PollEventWrite);
                    if (ready.isErr()) {
                        return Result[usize, IoError].err(ready.takeError());
                    }
                    continue;
                }
                return Result[usize, IoError].err(IoError.fromOsError(err));
            }
            return Result[usize, IoError].ok(cast[usize](n));
        }
    }

    public async func flush(&self) -> Task[Result[tuple[], IoError]] {
        return Result[tuple[], IoError].ok(());
    }

    public async func writeAll(&self, data: slice[u8]) -> Task[Result[tuple[], IoError]] {
        var offset: usize = 0;
        const total = data.len();
        while (offset < total) {
            var w = await self.write(data[offset..total]);
            if (w.isErr()) {
                if (w.error().kind == IoErrorKind.Interrupted) {
                    continue;
                }
                return Result[tuple[], IoError].err(w.takeError());
            }
            const n = w.value();
            if (n == 0) {
                return Result[tuple[], IoError].err(IoError(IoErrorKind.WriteZero, "async tcp write returned zero"));
            }
            offset += n;
        }
        return Result[tuple[], IoError].ok(());
    }

    public func shutdown(&self, how: Shutdown) -> Result[tuple[], IoError] {
        const sock = self.shared.get().sock;
        if (sock < 0) { return Result[tuple[], IoError].err(IoError(IoErrorKind.NotConnected, "socket is closed")); }
        var err: i32 = 0;
        if (rtNetSockShutdown(sock, cast[u32](how), addrOf(err)) != 0) {
            return Result[tuple[], IoError].err(IoError.fromOsError(err));
        }
        return Result[tuple[], IoError].ok(());
    }

    public func localAddr(&const self) -> Result[SocketAddr, IoError] { return self.shared.get().localAddr(); }
    public func peerAddr(&const self) -> Result[SocketAddr, IoError] { return self.shared.get().peerAddr(); }
}

#[noncopyable]
public struct AsyncTcpListener : Closer {
    private var inner: TcpListener;

    private func __construct__(&self, inner: TcpListener) -> void {
        self.inner = move(inner);
    }

    public static func bind(addr: SocketAddr, backlog: i32 = 128) -> Result[AsyncTcpListener, IoError] {
        var lRes = TcpListener.bind(addr, backlog);
        if (lRes.isErr()) {
            return Result[AsyncTcpListener, IoError].err(lRes.takeError());
        }
        var listener = lRes.take();
        var nb = listener.setNonblocking(true);
        if (nb.isErr()) {
            return Result[AsyncTcpListener, IoError].err(nb.takeError());
        }
        return Result[AsyncTcpListener, IoError].ok(AsyncTcpListener(move(listener)));
    }

    public func localAddr(&const self) -> SocketAddr {
        return self.inner.localAddr();
    }

    public async func accept(&self) -> Task[Result[tuple[AsyncTcpStream, SocketAddr], IoError]] {
        while (true) {
            const sock = self.inner.rawSocket();
            if (sock < 0) {
                return Result[tuple[AsyncTcpStream, SocketAddr], IoError].err(IoError(IoErrorKind.NotConnected, "listener is closed"));
            }
            var rawIp: array[u8, 16] = [0; 16];
            const rawIpMut: mut_slice[u8] = rawIp;
            var isV6: u8 = 0;
            var peerPort: u16 = 0;
            var err: i32 = 0;
            const client = rtNetTcpAccept(sock, rawIpMut.asMutPtr(), addrOf(isV6), addrOf(peerPort), addrOf(err));
            if (client < 0) {
                const kindCode = rtNetOsErrToIoKind(err);
                if (kindCode == IoKindInterrupted) {
                    continue;
                }
                if (kindCode == IoKindWouldBlock) {
                    var ready = await waitSocketReady(sock, PollEventRead);
                    if (ready.isErr()) {
                        return Result[tuple[AsyncTcpStream, SocketAddr], IoError].err(ready.takeError());
                    }
                    continue;
                }
                return Result[tuple[AsyncTcpStream, SocketAddr], IoError].err(IoError.fromOsError(err));
            }
            var stream = TcpStream(RawSocket(client));
            var nb = stream.setNonblocking(true);
            if (nb.isErr()) {
                return Result[tuple[AsyncTcpStream, SocketAddr], IoError].err(nb.takeError());
            }
            return Result[tuple[AsyncTcpStream, SocketAddr], IoError].ok((AsyncTcpStream(move(stream)), SocketAddr(ipFromRaw(rawIp, isV6), peerPort)));
        }
    }

    public func close(&self) -> Result[tuple[], IoError] {
        return self.inner.close();
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) { return; }
        _ = self.inner.close();
        swap(self.inner, other.inner);
    }
}

#[noncopyable]
public struct AsyncUdpSocket : Closer {
    private var inner: UdpSocket;

    private func __construct__(&self, inner: UdpSocket) -> void {
        self.inner = move(inner);
    }

    public static func bind(addr: SocketAddr) -> Result[AsyncUdpSocket, IoError] {
        var uRes = UdpSocket.bind(addr);
        if (uRes.isErr()) {
            return Result[AsyncUdpSocket, IoError].err(uRes.takeError());
        }
        var sock = uRes.take();
        var nb = sock.setNonblocking(true);
        if (nb.isErr()) {
            return Result[AsyncUdpSocket, IoError].err(nb.takeError());
        }
        return Result[AsyncUdpSocket, IoError].ok(AsyncUdpSocket(move(sock)));
    }

    public func localAddr(&const self) -> SocketAddr {
        return self.inner.localAddr();
    }

    public async func sendTo(&self, data: slice[u8], target: SocketAddr) -> Task[Result[usize, IoError]] {
        while (true) {
            const sock = self.inner.rawSocket();
            if (sock < 0) { return Result[usize, IoError].err(IoError(IoErrorKind.NotConnected, "udp socket is closed")); }
            var err: i32 = 0;
            const n = rtNetUdpSendTo(sock, data.asPtr(), data.len(), target.ip.rawBytesPtr(), target.ip.rawIsV6(), target.port, addrOf(err));
            if (n < 0) {
                const kindCode = rtNetOsErrToIoKind(err);
                if (kindCode == IoKindInterrupted) {
                    continue;
                }
                if (kindCode == IoKindWouldBlock) {
                    var ready = await waitSocketReady(sock, PollEventWrite);
                    if (ready.isErr()) {
                        return Result[usize, IoError].err(ready.takeError());
                    }
                    continue;
                }
                return Result[usize, IoError].err(IoError.fromOsError(err));
            }
            return Result[usize, IoError].ok(cast[usize](n));
        }
    }

    public async func recvFrom(&self, buf: mut_slice[u8]) -> Task[Result[tuple[usize, SocketAddr], IoError]] {
        while (true) {
            const sock = self.inner.rawSocket();
            if (sock < 0) { return Result[tuple[usize, SocketAddr], IoError].err(IoError(IoErrorKind.NotConnected, "udp socket is closed")); }
            var rawIp: array[u8, 16] = [0; 16];
            const rawIpMut: mut_slice[u8] = rawIp;
            var isV6: u8 = 0;
            var port: u16 = 0;
            var err: i32 = 0;
            const n = rtNetUdpRecvFrom(sock, buf.asMutPtr(), buf.len(), rawIpMut.asMutPtr(), addrOf(isV6), addrOf(port), addrOf(err));
            if (n < 0) {
                const kindCode = rtNetOsErrToIoKind(err);
                if (kindCode == IoKindInterrupted) {
                    continue;
                }
                if (kindCode == IoKindWouldBlock) {
                    var ready = await waitSocketReady(sock, PollEventRead);
                    if (ready.isErr()) {
                        return Result[tuple[usize, SocketAddr], IoError].err(ready.takeError());
                    }
                    continue;
                }
                return Result[tuple[usize, SocketAddr], IoError].err(IoError.fromOsError(err));
            }
            return Result[tuple[usize, SocketAddr], IoError].ok((cast[usize](n), SocketAddr(ipFromRaw(rawIp, isV6), port)));
        }
    }

    public func close(&self) -> Result[tuple[], IoError] {
        return self.inner.close();
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) { return; }
        _ = self.inner.close();
        swap(self.inner, other.inner);
    }
}
