// spectral_norm — Spectral norm of an infinite matrix (CLBG FP64 dense loop benchmark)
// Usage: spectral_norm [N=2000] [SAMPLES=7] [WARMUP=2]

use std::env;
use std::time::Instant;

#[inline(always)]
fn eval_a(i: usize, j: usize) -> f64 {
    let sum = i + j;
    let denom = (sum * (sum + 1)) / 2 + i + 1;
    1.0 / (denom as f64)
}

fn eval_a_times_u(u: &[f64], au: &mut [f64]) {
    let n = u.len();
    for i in 0..n {
        let mut acc = 0.0;
        for j in 0..n {
            acc += eval_a(i, j) * u[j];
        }
        au[i] = acc;
    }
}

fn eval_at_times_u(u: &[f64], atu: &mut [f64]) {
    let n = u.len();
    for i in 0..n {
        let mut acc = 0.0;
        for j in 0..n {
            acc += eval_a(j, i) * u[j];
        }
        atu[i] = acc;
    }
}

fn eval_ata_times_u(u: &[f64], atau: &mut [f64], tmp: &mut [f64]) {
    eval_a_times_u(u, tmp);
    eval_at_times_u(tmp, atau);
}

fn run_once(n: usize) -> f64 {
    let mut u = vec![1.0f64; n];
    let mut v = vec![0.0f64; n];
    let mut tmp = vec![0.0f64; n];
    for _ in 0..10 {
        eval_ata_times_u(&u, &mut v, &mut tmp);
        eval_ata_times_u(&v, &mut u, &mut tmp);
    }
    let mut v_bv = 0.0;
    let mut vv = 0.0;
    for i in 0..n {
        v_bv += u[i] * v[i];
        vv += v[i] * v[i];
    }
    (v_bv / vv).sqrt()
}

fn main() {
    let args: Vec<String> = env::args().collect();
    let n: usize = args.get(1).and_then(|s| s.parse().ok()).unwrap_or(2000);
    let samples: usize = args.get(2).and_then(|s| s.parse().ok()).unwrap_or(7);
    let warmup: usize = args.get(3).and_then(|s| s.parse().ok()).unwrap_or(2);

    let mut value = 0.0;
    for _ in 0..warmup {
        value = run_once(n);
    }

    let mut times = vec![0u64; samples];
    for s in 0..samples {
        let t0 = Instant::now();
        value = run_once(n);
        times[s] = t0.elapsed().as_nanos() as u64;
    }

    print!("{{\"benchmark\":\"spectral_norm\",\"n\":{},\"value\":{:.12},\"samples_ns\":[", n, value);
    for (i, t) in times.iter().enumerate() {
        if i > 0 {
            print!(",");
        }
        print!("{}", t);
    }
    println!("]}}");
}
