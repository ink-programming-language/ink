// nbody — 5-body solar system orbital simulation (CLBG scalar FP64 benchmark)
// Usage: nbody [STEPS=2000000] [SAMPLES=7] [WARMUP=2]

const std = @import("std");

const PI: f64 = 3.141592653589793;
const SOLAR_MASS: f64 = 4.0 * PI * PI;
const DAYS_PER_YEAR: f64 = 365.24;

const Body = struct {
    x: f64,
    y: f64,
    z: f64,
    vx: f64,
    vy: f64,
    vz: f64,
    mass: f64,
};

fn initBodies() [5]Body {
    return .{
        .{ .x = 0.0, .y = 0.0, .z = 0.0, .vx = 0.0, .vy = 0.0, .vz = 0.0, .mass = SOLAR_MASS },
        .{
            .x = 4.84143144246472090e+00,
            .y = -1.16032004402742839e+00,
            .z = -1.03622044471123109e-01,
            .vx = 1.66007664274403694e-03 * DAYS_PER_YEAR,
            .vy = 7.69901118419740425e-03 * DAYS_PER_YEAR,
            .vz = -6.90460016972063023e-05 * DAYS_PER_YEAR,
            .mass = 9.54791938424326609e-04 * SOLAR_MASS,
        },
        .{
            .x = 8.34336671824457987e+00,
            .y = 4.12479856412430479e+00,
            .z = -4.03523417114321381e-01,
            .vx = -2.76742510726862411e-03 * DAYS_PER_YEAR,
            .vy = 4.99852801234917238e-03 * DAYS_PER_YEAR,
            .vz = 2.30417297573763929e-05 * DAYS_PER_YEAR,
            .mass = 2.85885980666130812e-04 * SOLAR_MASS,
        },
        .{
            .x = 1.28943695621391310e+01,
            .y = -1.51111514016986312e+01,
            .z = -2.23307578892655734e-01,
            .vx = 2.96460137564761618e-03 * DAYS_PER_YEAR,
            .vy = 2.37847173959480950e-03 * DAYS_PER_YEAR,
            .vz = -2.96589568540237556e-05 * DAYS_PER_YEAR,
            .mass = 4.36624404335156298e-05 * SOLAR_MASS,
        },
        .{
            .x = 1.53796971148509165e+01,
            .y = -2.59193146099879641e+01,
            .z = 1.79258772950371181e-01,
            .vx = 2.68067772490389322e-03 * DAYS_PER_YEAR,
            .vy = 1.62824170038242295e-03 * DAYS_PER_YEAR,
            .vz = -9.51592254519715870e-05 * DAYS_PER_YEAR,
            .mass = 5.15138902046611451e-05 * SOLAR_MASS,
        },
    };
}

fn offsetMomentum(bodies: *[5]Body) void {
    var px: f64 = 0.0;
    var py: f64 = 0.0;
    var pz: f64 = 0.0;
    for (bodies) |b| {
        px += b.vx * b.mass;
        py += b.vy * b.mass;
        pz += b.vz * b.mass;
    }
    bodies[0].vx = -px / SOLAR_MASS;
    bodies[0].vy = -py / SOLAR_MASS;
    bodies[0].vz = -pz / SOLAR_MASS;
}

fn energy(bodies: *const [5]Body) f64 {
    var e: f64 = 0.0;
    for (0..5) |i| {
        const bi = bodies[i];
        e += 0.5 * bi.mass * (bi.vx * bi.vx + bi.vy * bi.vy + bi.vz * bi.vz);
        for ((i + 1)..5) |j| {
            const bj = bodies[j];
            const dx = bi.x - bj.x;
            const dy = bi.y - bj.y;
            const dz = bi.z - bj.z;
            const distance = @sqrt(dx * dx + dy * dy + dz * dz);
            e -= (bi.mass * bj.mass) / distance;
        }
    }
    return e;
}

fn advance(bodies: *[5]Body, dt: f64) void {
    for (0..5) |i| {
        const ix = bodies[i].x;
        const iy = bodies[i].y;
        const iz = bodies[i].z;
        const imass = bodies[i].mass;
        var ivx = bodies[i].vx;
        var ivy = bodies[i].vy;
        var ivz = bodies[i].vz;
        for ((i + 1)..5) |j| {
            const dx = ix - bodies[j].x;
            const dy = iy - bodies[j].y;
            const dz = iz - bodies[j].z;
            const d2 = dx * dx + dy * dy + dz * dz;
            const mag = dt / (d2 * @sqrt(d2));
            const jmass = bodies[j].mass;
            ivx -= dx * jmass * mag;
            ivy -= dy * jmass * mag;
            ivz -= dz * jmass * mag;
            bodies[j].vx += dx * imass * mag;
            bodies[j].vy += dy * imass * mag;
            bodies[j].vz += dz * imass * mag;
        }
        bodies[i].vx = ivx;
        bodies[i].vy = ivy;
        bodies[i].vz = ivz;
    }
    for (bodies) |*b| {
        b.x += dt * b.vx;
        b.y += dt * b.vy;
        b.z += dt * b.vz;
    }
}

fn runOnce(steps: u64) struct { f64, f64 } {
    var bodies = initBodies();
    offsetMomentum(&bodies);
    const e0 = energy(&bodies);
    for (0..steps) |_| {
        advance(&bodies, 0.01);
    }
    const e1 = energy(&bodies);
    return .{ e0, e1 };
}

pub fn main(init: std.process.Init) !void {
    const alloc = init.gpa;
    const io = init.io;
    const args = try init.minimal.args.toSlice(init.arena.allocator());

    var steps: u64 = 2000000;
    var samples: usize = 7;
    var warmup: usize = 2;
    if (args.len > 1) steps = try std.fmt.parseInt(u64, args[1], 10);
    if (args.len > 2) samples = try std.fmt.parseInt(usize, args[2], 10);
    if (args.len > 3) warmup = try std.fmt.parseInt(usize, args[3], 10);

    var e0: f64 = 0.0;
    var e1: f64 = 0.0;
    for (0..warmup) |_| {
        const res = runOnce(steps);
        e0 = res[0];
        e1 = res[1];
    }

    const times = try alloc.alloc(u64, samples);
    defer alloc.free(times);
    for (0..samples) |s| {
        const t0 = std.Io.Clock.awake.now(io);
        const res = runOnce(steps);
        const dt = t0.durationTo(std.Io.Clock.awake.now(io));
        times[s] = @intCast(dt.nanoseconds);
        e0 = res[0];
        e1 = res[1];
    }

    var out_buf: [4096]u8 = undefined;
    var stdout_w = std.Io.File.stdout().writerStreaming(io, &out_buf);
    const out = &stdout_w.interface;
    try out.print("{{\"benchmark\":\"nbody\",\"n\":{d},\"e0\":{d:.12},\"e1\":{d:.12},\"samples_ns\":[", .{ steps, e0, e1 });
    for (times, 0..) |t, i| {
        if (i > 0) try out.writeAll(",");
        try out.print("{d}", .{t});
    }
    try out.writeAll("]}\n");
    try out.flush();
}
