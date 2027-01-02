// spectral_norm — Spectral norm of an infinite matrix (CLBG FP64 dense loop benchmark)
// Usage: spectral_norm [N=2000] [SAMPLES=7] [WARMUP=2]

const std = @import("std");

inline fn evalA(i: usize, j: usize) f64 {
    const sum = i + j;
    const denom = (sum * (sum + 1)) / 2 + i + 1;
    return 1.0 / @as(f64, @floatFromInt(denom));
}

fn evalATimesU(u: []const f64, au: []f64) void {
    const n = u.len;
    for (0..n) |i| {
        var acc: f64 = 0.0;
        for (0..n) |j| {
            acc += evalA(i, j) * u[j];
        }
        au[i] = acc;
    }
}

fn evalAtTimesU(u: []const f64, atu: []f64) void {
    const n = u.len;
    for (0..n) |i| {
        var acc: f64 = 0.0;
        for (0..n) |j| {
            acc += evalA(j, i) * u[j];
        }
        atu[i] = acc;
    }
}

fn evalAtATimesU(u: []const f64, atau: []f64, tmp: []f64) void {
    evalATimesU(u, tmp);
    evalAtTimesU(tmp, atau);
}

fn runOnce(alloc: std.mem.Allocator, n: usize) !f64 {
    const u = try alloc.alloc(f64, n);
    defer alloc.free(u);
    const v = try alloc.alloc(f64, n);
    defer alloc.free(v);
    const tmp = try alloc.alloc(f64, n);
    defer alloc.free(tmp);

    @memset(u, 1.0);
    @memset(v, 0.0);
    @memset(tmp, 0.0);

    for (0..10) |_| {
        evalAtATimesU(u, v, tmp);
        evalAtATimesU(v, u, tmp);
    }
    var vBv: f64 = 0.0;
    var vv: f64 = 0.0;
    for (0..n) |i| {
        vBv += u[i] * v[i];
        vv += v[i] * v[i];
    }
    return @sqrt(vBv / vv);
}

pub fn main(init: std.process.Init) !void {
    const alloc = init.gpa;
    const io = init.io;
    const args = try init.minimal.args.toSlice(init.arena.allocator());

    var n: usize = 2000;
    var samples: usize = 7;
    var warmup: usize = 2;
    if (args.len > 1) n = try std.fmt.parseInt(usize, args[1], 10);
    if (args.len > 2) samples = try std.fmt.parseInt(usize, args[2], 10);
    if (args.len > 3) warmup = try std.fmt.parseInt(usize, args[3], 10);

    var value: f64 = 0.0;
    for (0..warmup) |_| {
        value = try runOnce(alloc, n);
    }

    const times = try alloc.alloc(u64, samples);
    defer alloc.free(times);
    for (0..samples) |s| {
        const t0 = std.Io.Clock.awake.now(io);
        value = try runOnce(alloc, n);
        const dt = t0.durationTo(std.Io.Clock.awake.now(io));
        times[s] = @intCast(dt.nanoseconds);
    }

    var out_buf: [4096]u8 = undefined;
    var stdout_w = std.Io.File.stdout().writerStreaming(io, &out_buf);
    const out = &stdout_w.interface;
    try out.print("{{\"benchmark\":\"spectral_norm\",\"n\":{d},\"value\":{d:.12},\"samples_ns\":[", .{ n, value });
    for (times, 0..) |t, i| {
        if (i > 0) try out.writeAll(",");
        try out.print("{d}", .{t});
    }
    try out.writeAll("]}\n");
    try out.flush();
}
