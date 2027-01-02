// matmul — Dense FP64 matrix multiplication C = A * B with i-k-j loop order (HPC/GEMM kernel)
// Usage: matmul [N=768] [SAMPLES=7] [WARMUP=2]

const std = @import("std");

fn initMatrices(n: usize, a: []f64, b: []f64) void {
    for (0..n) |i| {
        const row = i * n;
        for (0..n) |j| {
            const va: i64 = @as(i64, @intCast((i * 131 + j * 17) & 1023)) - 512;
            const vb: i64 = @as(i64, @intCast((i * 29 + j * 97) & 1023)) - 512;
            a[row + j] = @as(f64, @floatFromInt(va)) / 512.0;
            b[row + j] = @as(f64, @floatFromInt(vb)) / 512.0;
        }
    }
}

fn runKernel(n: usize, a: []const f64, b: []const f64, c: []f64) f64 {
    @memset(c, 0.0);
    for (0..n) |i| {
        const row_a = i * n;
        const c_row = c[row_a .. row_a + n];
        for (0..n) |k| {
            const aik = a[row_a + k];
            const b_row = b[k * n .. k * n + n];
            for (0..n) |j| {
                c_row[j] += aik * b_row[j];
            }
        }
    }
    var acc: f64 = 0.0;
    for (0..n) |i| {
        acc += c[i * n + ((i * 7) % n)];
    }
    acc += c[(n / 2) * n + (n / 2)];
    return acc;
}

pub fn main(init: std.process.Init) !void {
    const alloc = init.gpa;
    const io = init.io;
    const args = try init.minimal.args.toSlice(init.arena.allocator());

    var n: usize = 768;
    var samples: usize = 7;
    var warmup: usize = 2;
    if (args.len > 1) n = try std.fmt.parseInt(usize, args[1], 10);
    if (args.len > 2) samples = try std.fmt.parseInt(usize, args[2], 10);
    if (args.len > 3) warmup = try std.fmt.parseInt(usize, args[3], 10);

    const total = n * n;
    const a = try alloc.alloc(f64, total);
    defer alloc.free(a);
    const b = try alloc.alloc(f64, total);
    defer alloc.free(b);
    const c = try alloc.alloc(f64, total);
    defer alloc.free(c);
    initMatrices(n, a, b);

    var value: f64 = 0.0;
    for (0..warmup) |_| {
        value = runKernel(n, a, b, c);
    }

    const times = try alloc.alloc(u64, samples);
    defer alloc.free(times);
    for (0..samples) |s| {
        const t0 = std.Io.Clock.awake.now(io);
        value = runKernel(n, a, b, c);
        const dt = t0.durationTo(std.Io.Clock.awake.now(io));
        times[s] = @intCast(dt.nanoseconds);
    }

    var out_buf: [4096]u8 = undefined;
    var stdout_w = std.Io.File.stdout().writerStreaming(io, &out_buf);
    const out = &stdout_w.interface;
    try out.print("{{\"benchmark\":\"matmul\",\"n\":{d},\"value\":{d:.12},\"samples_ns\":[", .{ n, value });
    for (times, 0..) |t, i| {
        if (i > 0) try out.writeAll(",");
        try out.print("{d}", .{t});
    }
    try out.writeAll("]}\n");
    try out.flush();
}
