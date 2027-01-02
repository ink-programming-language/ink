// mandelbrot — Mandelbrot set PBM escape-time computation + FNV-1a 64-bit checksum (CLBG)
// Usage: mandelbrot [N=2000] [SAMPLES=7] [WARMUP=2]

use std::env;
use std::time::Instant;

fn run_once(n: usize) -> u64 {
    let row_bytes = (n + 7) / 8;
    let total_bytes = row_bytes * n;
    let mut buf = vec![0u8; total_bytes];
    let inv_n = 2.0 / (n as f64);

    for y in 0..n {
        let ci = inv_n * (y as f64) - 1.0;
        let mut byte_acc: u8 = 0;
        let mut bit_num: u32 = 0;
        let mut out_idx = y * row_bytes;
        for x in 0..n {
            let cr = inv_n * (x as f64) - 1.5;
            let mut zr = 0.0f64;
            let mut zi = 0.0f64;
            let mut tr = 0.0f64;
            let mut ti = 0.0f64;
            for _ in 0..50 {
                zi = 2.0 * zr * zi + ci;
                zr = tr - ti + cr;
                tr = zr * zr;
                ti = zi * zi;
                if tr + ti > 4.0 {
                    break;
                }
            }
            byte_acc <<= 1;
            if tr + ti <= 4.0 {
                byte_acc |= 1;
            }
            bit_num += 1;
            if bit_num == 8 {
                buf[out_idx] = byte_acc;
                out_idx += 1;
                byte_acc = 0;
                bit_num = 0;
            }
        }
        if bit_num != 0 {
            byte_acc <<= 8 - bit_num;
            buf[out_idx] = byte_acc;
        }
    }

    let mut hash: u64 = 14695981039346656037;
    for &b in &buf {
        hash = (hash ^ (b as u64)).wrapping_mul(1099511628211);
    }
    hash
}

fn main() {
    let args: Vec<String> = env::args().collect();
    let n: usize = args.get(1).and_then(|s| s.parse().ok()).unwrap_or(2000);
    let samples: usize = args.get(2).and_then(|s| s.parse().ok()).unwrap_or(7);
    let warmup: usize = args.get(3).and_then(|s| s.parse().ok()).unwrap_or(2);

    let mut checksum = 0u64;
    for _ in 0..warmup {
        checksum = run_once(n);
    }

    let mut times = vec![0u64; samples];
    for s in 0..samples {
        let t0 = Instant::now();
        checksum = run_once(n);
        times[s] = t0.elapsed().as_nanos() as u64;
    }

    print!("{{\"benchmark\":\"mandelbrot\",\"n\":{},\"checksum\":{},\"samples_ns\":[", n, checksum);
    for (i, t) in times.iter().enumerate() {
        if i > 0 {
            print!(",");
        }
        print!("{}", t);
    }
    println!("]}}");
}
