// mandelbrot — Mandelbrot set PBM escape-time computation + FNV-1a 64-bit checksum (CLBG)
// Usage: mandelbrot [N=2000] [SAMPLES=7] [WARMUP=2]

const std = @import("std");

fn runOnce(alloc: std.mem.Allocator, n: usize) !u64 {
    const row_bytes = (n + 7) / 8;
    const total_bytes = row_bytes * n;
    const buf = try alloc.alloc(u8, total_bytes);
    defer alloc.free(buf);
    const inv_n = 2.0 / @as(f64, @floatFromInt(n));

    for (0..n) |y| {
        const ci = inv_n * @as(f64, @floatFromInt(y)) - 1.0;
        var byte_acc: u8 = 0;
        var bit_num: u4 = 0;
        var out_idx: usize = y * row_bytes;
        for (0..n) |x| {
            const cr = inv_n * @as(f64, @floatFromInt(x)) - 1.5;
            var zr: f64 = 0.0;
            var zi: f64 = 0.0;
            var tr: f64 = 0.0;
            var ti: f64 = 0.0;
            for (0..50) |_| {
                zi = 2.0 * zr * zi + ci;
                zr = tr - ti + cr;
                tr = zr * zr;
                ti = zi * zi;
                if (tr + ti > 4.0) break;
            }
            byte_acc <<= 1;
            if (tr + ti <= 4.0) byte_acc |= 1;
            bit_num += 1;
            if (bit_num == 8) {
                buf[out_idx] = byte_acc;
                out_idx += 1;
                byte_acc = 0;
                bit_num = 0;
            }
        }
        if (bit_num != 0) {
            byte_acc <<= @as(u3, @intCast(8 - bit_num));
            buf[out_idx] = byte_acc;
        }
    }

    var hash: u64 = 14695981039346656037;
    for (buf) |b| {
        hash = (hash ^ @as(u64, b)) *% 1099511628211;
    }
    return hash;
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

    var checksum: u64 = 0;
    for (0..warmup) |_| {
        checksum = try runOnce(alloc, n);
    }

    const times = try alloc.alloc(u64, samples);
    defer alloc.free(times);
    for (0..samples) |s| {
        const t0 = std.Io.Clock.awake.now(io);
        checksum = try runOnce(alloc, n);
        const dt = t0.durationTo(std.Io.Clock.awake.now(io));
        times[s] = @intCast(dt.nanoseconds);
    }

    var out_buf: [4096]u8 = undefined;
    var stdout_w = std.Io.File.stdout().writerStreaming(io, &out_buf);
    const out = &stdout_w.interface;
    try out.print("{{\"benchmark\":\"mandelbrot\",\"n\":{d},\"checksum\":{d},\"samples_ns\":[", .{ n, checksum });
    for (times, 0..) |t, i| {
        if (i > 0) try out.writeAll(",");
        try out.print("{d}", .{t});
    }
    try out.writeAll("]}\n");
    try out.flush();
}
