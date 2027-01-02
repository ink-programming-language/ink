// binary_trees — Dynamic per-node heap allocation & recursive tree traversal (CLBG)
// Usage: binary_trees [MAX_DEPTH=15] [SAMPLES=7] [WARMUP=2]

use std::env;
use std::time::Instant;

struct Node {
    left: Option<Box<Node>>,
    right: Option<Box<Node>>,
}

fn make_tree(depth: u32) -> Box<Node> {
    if depth == 0 {
        Box::new(Node { left: None, right: None })
    } else {
        Box::new(Node {
            left: Some(make_tree(depth - 1)),
            right: Some(make_tree(depth - 1)),
        })
    }
}

fn check_tree(node: &Node) -> i64 {
    match (&node.left, &node.right) {
        (Some(l), Some(r)) => 1 + check_tree(l) + check_tree(r),
        _ => 1,
    }
}

fn run_once(req_depth: u32) -> i64 {
    let min_depth: u32 = 4;
    let max_depth = if req_depth < min_depth + 2 { min_depth + 2 } else { req_depth };
    let stretch_depth = max_depth + 1;

    let mut total: i64 = {
        let stretch_tree = make_tree(stretch_depth);
        check_tree(&stretch_tree)
    };

    let long_lived_tree = make_tree(max_depth);

    let mut depth = min_depth;
    while depth <= max_depth {
        let iterations = 1u64 << (max_depth - depth + min_depth);
        let mut check: i64 = 0;
        for _ in 0..iterations {
            let t = make_tree(depth);
            check += check_tree(&t);
        }
        total += check;
        depth += 2;
    }

    total += check_tree(&long_lived_tree);
    total
}

fn main() {
    let args: Vec<String> = env::args().collect();
    let max_depth: u32 = args.get(1).and_then(|s| s.parse().ok()).unwrap_or(15);
    let samples: usize = args.get(2).and_then(|s| s.parse().ok()).unwrap_or(7);
    let warmup: usize = args.get(3).and_then(|s| s.parse().ok()).unwrap_or(2);

    let mut checksum = 0i64;
    for _ in 0..warmup {
        checksum = run_once(max_depth);
    }

    let mut times = vec![0u64; samples];
    for s in 0..samples {
        let t0 = Instant::now();
        checksum = run_once(max_depth);
        times[s] = t0.elapsed().as_nanos() as u64;
    }

    print!("{{\"benchmark\":\"binary_trees\",\"n\":{},\"checksum\":{},\"samples_ns\":[", max_depth, checksum);
    for (i, t) in times.iter().enumerate() {
        if i > 0 {
            print!(",");
        }
        print!("{}", t);
    }
    println!("]}}");
}
