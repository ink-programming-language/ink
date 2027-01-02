// fannkuch_redux — Permutation flipping benchmark (CLBG integer / indexing benchmark)
// Usage: fannkuch_redux [N=10] [SAMPLES=7] [WARMUP=2]

const std = @import("std");

fn runOnce(alloc: std.mem.Allocator, n: usize) !struct { i64, i64 } {
    const perm = try alloc.alloc(usize, n);
    defer alloc.free(perm);
    const perm1 = try alloc.alloc(usize, n);
    defer alloc.free(perm1);
    const count = try alloc.alloc(usize, n);
    defer alloc.free(count);

    for (0..n) |i| {
        perm1[i] = i;
        perm[i] = 0;
        count[i] = 0;
    }

    var max_flips: i64 = 0;
    var checksum: i64 = 0;
    var perm_count: u64 = 0;
    var r: usize = n;

    while (true) {
        while (r != 1) {
            count[r - 1] = r;
            r -= 1;
        }
        @memcpy(perm, perm1);
        var flips: i64 = 0;
        var k = perm[0];
        while (k != 0) {
            var lo: usize = 0;
            var hi: usize = k;
            while (lo < hi) {
                const tmp = perm[lo];
                perm[lo] = perm[hi];
                perm[hi] = tmp;
                lo += 1;
                hi -= 1;
            }
            flips += 1;
            k = perm[0];
        }
        if (flips > max_flips) max_flips = flips;
        if ((perm_count & 1) == 0) {
            checksum += flips;
        } else {
            checksum -= flips;
        }
        perm_count += 1;

        while (true) {
            if (r == n) return .{ checksum, max_flips };
            const p0 = perm1[0];
            var i: usize = 0;
            while (i < r) {
                perm1[i] = perm1[i + 1];
                i += 1;
            }
            perm1[r] = p0;
            count[r] -= 1;
            if (count[r] > 0) break;
            r += 1;
        }
    }
}

pub fn main(init: std.process.Init) !void {
    const alloc = init.gpa;
    const io = init.io;
    const args = try init.minimal.args.toSlice(init.arena.allocator());

    var n: usize = 10;
    var samples: usize = 7;
    var warmup: usize = 2;
    if (args.len > 1) n = try std.fmt.parseInt(usize, args[1], 10);
    if (args.len > 2) samples = try std.fmt.parseInt(usize, args[2], 10);
    if (args.len > 3) warmup = try std.fmt.parseInt(usize, args[3], 10);

    var checksum: i64 = 0;
    var max_flips: i64 = 0;
    for (0..warmup) |_| {
        const res = try runOnce(alloc, n);
        checksum = res[0];
        max_flips = res[1];
    }

    const times = try alloc.alloc(u64, samples);
    defer alloc.free(times);
    for (0..samples) |s| {
        const t0 = std.Io.Clock.awake.now(io);
        const res = try runOnce(alloc, n);
        const dt = t0.durationTo(std.Io.Clock.awake.now(io));
        times[s] = @intCast(dt.nanoseconds);
        checksum = res[0];
        max_flips = res[1];
    }

    var out_buf: [4096]u8 = undefined;
    var stdout_w = std.Io.File.stdout().writerStreaming(io, &out_buf);
    const out = &stdout_w.interface;
    try out.print("{{\"benchmark\":\"fannkuch_redux\",\"n\":{d},\"checksum\":{d},\"max_flips\":{d},\"samples_ns\":[", .{ n, checksum, max_flips });
    for (times, 0..) |t, i| {
        if (i > 0) try out.writeAll(",");
        try out.print("{d}", .{t});
    }
    try out.writeAll("]}\n");
    try out.flush();
}
