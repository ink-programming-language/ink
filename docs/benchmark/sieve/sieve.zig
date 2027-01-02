// sieve — Sieve of Eratosthenes byte-array prime sieve (cache & memory bandwidth benchmark)
// Usage: sieve [N=50000000] [SAMPLES=7] [WARMUP=2]

const std = @import("std");

fn runOnce(alloc: std.mem.Allocator, n: usize) !struct { u64, u64 } {
    if (n < 2) return .{ 0, 0 };
    const comp = try alloc.alloc(u8, n + 1);
    defer alloc.free(comp);
    @memset(comp, 0);
    comp[0] = 1;
    comp[1] = 1;

    var i: usize = 2;
    while (i * i <= n) : (i += 1) {
        if (comp[i] == 0) {
            var j = i * i;
            while (j <= n) : (j += i) {
                comp[j] = 1;
            }
        }
    }

    var count: u64 = 0;
    var sum: u64 = 0;
    for (2..(n + 1)) |k| {
        if (comp[k] == 0) {
            count += 1;
            sum += @as(u64, k);
        }
    }
    return .{ count, sum };
}

pub fn main(init: std.process.Init) !void {
    const alloc = init.gpa;
    const io = init.io;
    const args = try init.minimal.args.toSlice(init.arena.allocator());

    var n: usize = 50000000;
    var samples: usize = 7;
    var warmup: usize = 2;
    if (args.len > 1) n = try std.fmt.parseInt(usize, args[1], 10);
    if (args.len > 2) samples = try std.fmt.parseInt(usize, args[2], 10);
    if (args.len > 3) warmup = try std.fmt.parseInt(usize, args[3], 10);

    var count: u64 = 0;
    var checksum: u64 = 0;
    for (0..warmup) |_| {
        const res = try runOnce(alloc, n);
        count = res[0];
        checksum = res[1];
    }

    const times = try alloc.alloc(u64, samples);
    defer alloc.free(times);
    for (0..samples) |s| {
        const t0 = std.Io.Clock.awake.now(io);
        const res = try runOnce(alloc, n);
        const dt = t0.durationTo(std.Io.Clock.awake.now(io));
        times[s] = @intCast(dt.nanoseconds);
        count = res[0];
        checksum = res[1];
    }

    var out_buf: [4096]u8 = undefined;
    var stdout_w = std.Io.File.stdout().writerStreaming(io, &out_buf);
    const out = &stdout_w.interface;
    try out.print("{{\"benchmark\":\"sieve\",\"n\":{d},\"count\":{d},\"checksum\":{d},\"samples_ns\":[", .{ n, count, checksum });
    for (times, 0..) |t, i| {
        if (i > 0) try out.writeAll(",");
        try out.print("{d}", .{t});
    }
    try out.writeAll("]}\n");
    try out.flush();
}
