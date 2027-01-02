// binary_trees — Dynamic per-node heap allocation & recursive tree traversal (CLBG)
// Usage: binary_trees [MAX_DEPTH=15] [SAMPLES=7] [WARMUP=2]

const std = @import("std");

const Node = struct {
    left: ?*Node,
    right: ?*Node,
};

fn makeTree(alloc: std.mem.Allocator, depth: u32) !*Node {
    const node = try alloc.create(Node);
    if (depth == 0) {
        node.* = .{ .left = null, .right = null };
    } else {
        node.* = .{
            .left = try makeTree(alloc, depth - 1),
            .right = try makeTree(alloc, depth - 1),
        };
    }
    return node;
}

fn checkTree(node: *const Node) i64 {
    if (node.left) |l| {
        return 1 + checkTree(l) + checkTree(node.right.?);
    }
    return 1;
}

fn freeTree(alloc: std.mem.Allocator, node: *Node) void {
    if (node.left) |l| {
        freeTree(alloc, l);
        freeTree(alloc, node.right.?);
    }
    alloc.destroy(node);
}

fn runOnce(alloc: std.mem.Allocator, req_depth: u32) !i64 {
    const min_depth: u32 = 4;
    const max_depth: u32 = if (req_depth < min_depth + 2) min_depth + 2 else req_depth;
    const stretch_depth = max_depth + 1;

    const stretch_tree = try makeTree(alloc, stretch_depth);
    var total: i64 = checkTree(stretch_tree);
    freeTree(alloc, stretch_tree);

    const long_lived_tree = try makeTree(alloc, max_depth);

    var depth = min_depth;
    while (depth <= max_depth) : (depth += 2) {
        const shift: u6 = @intCast(max_depth - depth + min_depth);
        const iterations: u64 = @as(u64, 1) << shift;
        var check: i64 = 0;
        for (0..iterations) |_| {
            const t = try makeTree(alloc, depth);
            check += checkTree(t);
            freeTree(alloc, t);
        }
        total += check;
    }

    total += checkTree(long_lived_tree);
    freeTree(alloc, long_lived_tree);
    return total;
}

pub fn main(init: std.process.Init) !void {
    const alloc = init.gpa;
    const io = init.io;
    const args = try init.minimal.args.toSlice(init.arena.allocator());

    var max_depth: u32 = 15;
    var samples: usize = 7;
    var warmup: usize = 2;
    if (args.len > 1) max_depth = try std.fmt.parseInt(u32, args[1], 10);
    if (args.len > 2) samples = try std.fmt.parseInt(usize, args[2], 10);
    if (args.len > 3) warmup = try std.fmt.parseInt(usize, args[3], 10);

    var checksum: i64 = 0;
    for (0..warmup) |_| {
        checksum = try runOnce(alloc, max_depth);
    }

    const times = try alloc.alloc(u64, samples);
    defer alloc.free(times);
    for (0..samples) |s| {
        const t0 = std.Io.Clock.awake.now(io);
        checksum = try runOnce(alloc, max_depth);
        const dt = t0.durationTo(std.Io.Clock.awake.now(io));
        times[s] = @intCast(dt.nanoseconds);
    }

    var out_buf: [4096]u8 = undefined;
    var stdout_w = std.Io.File.stdout().writerStreaming(io, &out_buf);
    const out = &stdout_w.interface;
    try out.print("{{\"benchmark\":\"binary_trees\",\"n\":{d},\"checksum\":{d},\"samples_ns\":[", .{ max_depth, checksum });
    for (times, 0..) |t, i| {
        if (i > 0) try out.writeAll(",");
        try out.print("{d}", .{t});
    }
    try out.writeAll("]}\n");
    try out.flush();
}
