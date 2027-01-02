// matmul — Dense FP64 matrix multiplication C = A * B with i-k-j loop order (HPC/GEMM kernel)
// Usage: matmul [N=768] [SAMPLES=7] [WARMUP=2]

use std::env;
use std::time::Instant;

fn init_matrices(n: usize, a: &mut [f64], b: &mut [f64]) {
    for i in 0..n {
        let row = i * n;
        for j in 0..n {
            let va = (((i * 131 + j * 17) & 1023) as i64) - 512;
            let vb = (((i * 29 + j * 97) & 1023) as i64) - 512;
            a[row + j] = (va as f64) / 512.0;
            b[row + j] = (vb as f64) / 512.0;
        }
    }
}

fn run_kernel(n: usize, a: &[f64], b: &[f64], c: &mut [f64]) -> f64 {
    c.fill(0.0);
    for i in 0..n {
        let row_a = i * n;
        let c_row = &mut c[row_a..row_a + n];
        for k in 0..n {
            let aik = a[row_a + k];
            let b_row = &b[k * n..k * n + n];
            for j in 0..n {
                c_row[j] += aik * b_row[j];
            }
        }
    }
    let mut acc = 0.0;
    for i in 0..n {
        acc += c[i * n + ((i * 7) % n)];
    }
    acc += c[(n / 2) * n + (n / 2)];
    acc
}

fn main() {
    let args: Vec<String> = env::args().collect();
    let n: usize = args.get(1).and_then(|s| s.parse().ok()).unwrap_or(768);
    let samples: usize = args.get(2).and_then(|s| s.parse().ok()).unwrap_or(7);
    let warmup: usize = args.get(3).and_then(|s| s.parse().ok()).unwrap_or(2);

    let total = n * n;
    let mut a = vec![0.0f64; total];
    let mut b = vec![0.0f64; total];
    let mut c = vec![0.0f64; total];
    init_matrices(n, &mut a, &mut b);

    let mut value = 0.0;
    for _ in 0..warmup {
        value = run_kernel(n, &a, &b, &mut c);
    }

    let mut times = vec![0u64; samples];
    for s in 0..samples {
        let t0 = Instant::now();
        value = run_kernel(n, &a, &b, &mut c);
        times[s] = t0.elapsed().as_nanos() as u64;
    }

    print!("{{\"benchmark\":\"matmul\",\"n\":{},\"value\":{:.12},\"samples_ns\":[", n, value);
    for (i, t) in times.iter().enumerate() {
        if i > 0 {
            print!(",");
        }
        print!("{}", t);
    }
    println!("]}}");
}
