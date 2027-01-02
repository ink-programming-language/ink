// fannkuch_redux — Permutation flipping benchmark (CLBG integer / indexing benchmark)
// Usage: fannkuch_redux [N=10] [SAMPLES=7] [WARMUP=2]

use std::env;
use std::time::Instant;

fn run_once(n: usize) -> (i64, i64) {
    let mut perm = vec![0usize; n];
    let mut perm1: Vec<usize> = (0..n).collect();
    let mut count = vec![0usize; n];

    let mut max_flips: i64 = 0;
    let mut checksum: i64 = 0;
    let mut perm_count: u64 = 0;
    let mut r = n;

    loop {
        while r != 1 {
            count[r - 1] = r;
            r -= 1;
        }
        perm.copy_from_slice(&perm1);
        let mut flips: i64 = 0;
        let mut k = perm[0];
        while k != 0 {
            let mut lo = 0;
            let mut hi = k;
            while lo < hi {
                perm.swap(lo, hi);
                lo += 1;
                hi -= 1;
            }
            flips += 1;
            k = perm[0];
        }
        if flips > max_flips {
            max_flips = flips;
        }
        if (perm_count & 1) == 0 {
            checksum += flips;
        } else {
            checksum -= flips;
        }
        perm_count += 1;

        loop {
            if r == n {
                return (checksum, max_flips);
            }
            let p0 = perm1[0];
            let mut i = 0;
            while i < r {
                perm1[i] = perm1[i + 1];
                i += 1;
            }
            perm1[r] = p0;
            count[r] -= 1;
            if count[r] > 0 {
                break;
            }
            r += 1;
        }
    }
}

fn main() {
    let args: Vec<String> = env::args().collect();
    let n: usize = args.get(1).and_then(|s| s.parse().ok()).unwrap_or(10);
    let samples: usize = args.get(2).and_then(|s| s.parse().ok()).unwrap_or(7);
    let warmup: usize = args.get(3).and_then(|s| s.parse().ok()).unwrap_or(2);

    let mut checksum = 0i64;
    let mut max_flips = 0i64;
    for _ in 0..warmup {
        let res = run_once(n);
        checksum = res.0;
        max_flips = res.1;
    }

    let mut times = vec![0u64; samples];
    for s in 0..samples {
        let t0 = Instant::now();
        let res = run_once(n);
        times[s] = t0.elapsed().as_nanos() as u64;
        checksum = res.0;
        max_flips = res.1;
    }

    print!("{{\"benchmark\":\"fannkuch_redux\",\"n\":{},\"checksum\":{},\"max_flips\":{},\"samples_ns\":[", n, checksum, max_flips);
    for (i, t) in times.iter().enumerate() {
        if i > 0 {
            print!(",");
        }
        print!("{}", t);
    }
    println!("]}}");
}
