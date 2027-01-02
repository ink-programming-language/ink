// sieve — Sieve of Eratosthenes byte-array prime sieve (cache & memory bandwidth benchmark)
// Usage: sieve [N=50000000] [SAMPLES=7] [WARMUP=2]

use std::env;
use std::time::Instant;

fn run_once(n: usize) -> (u64, u64) {
    if n < 2 {
        return (0, 0);
    }
    let mut comp = vec![0u8; n + 1];
    comp[0] = 1;
    comp[1] = 1;

    let mut i = 2usize;
    while i * i <= n {
        if comp[i] == 0 {
            let mut j = i * i;
            while j <= n {
                comp[j] = 1;
                j += i;
            }
        }
        i += 1;
    }

    let mut count = 0u64;
    let mut sum = 0u64;
    for k in 2..=n {
        if comp[k] == 0 {
            count += 1;
            sum += k as u64;
        }
    }
    (count, sum)
}

fn main() {
    let args: Vec<String> = env::args().collect();
    let n: usize = args.get(1).and_then(|s| s.parse().ok()).unwrap_or(50_000_000);
    let samples: usize = args.get(2).and_then(|s| s.parse().ok()).unwrap_or(7);
    let warmup: usize = args.get(3).and_then(|s| s.parse().ok()).unwrap_or(2);

    let mut count = 0u64;
    let mut checksum = 0u64;
    for _ in 0..warmup {
        let res = run_once(n);
        count = res.0;
        checksum = res.1;
    }

    let mut times = vec![0u64; samples];
    for s in 0..samples {
        let t0 = Instant::now();
        let res = run_once(n);
        times[s] = t0.elapsed().as_nanos() as u64;
        count = res.0;
        checksum = res.1;
    }

    print!("{{\"benchmark\":\"sieve\",\"n\":{},\"count\":{},\"checksum\":{},\"samples_ns\":[", n, count, checksum);
    for (i, t) in times.iter().enumerate() {
        if i > 0 {
            print!(",");
        }
        print!("{}", t);
    }
    println!("]}}");
}
