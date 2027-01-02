// binary_trees — Dynamic per-node heap allocation & recursive tree traversal (CLBG)
// Usage: binary_trees [MAX_DEPTH=15] [SAMPLES=7] [WARMUP=2]

from std.io import print, printlnFmt;
from std.time import Instant;
from std.fmt import parseU64;

struct Node {
    public var left: *Node;
    public var right: *Node;

    public func __construct__(&self, left: *Node, right: *Node) -> void {
        self.left = left;
        self.right = right;
    }
}

func makeTree(depth: u32) -> *Node {
    if (depth == 0) {
        return new Node(nullptr, nullptr);
    }
    return new Node(makeTree(depth - 1), makeTree(depth - 1));
}

func checkTree(node: *const Node) -> i64 {
    if (node->left == nullptr) {
        return 1;
    }
    return 1 + checkTree(node->left) + checkTree(node->right);
}

func freeTree(node: *Node) -> void {
    if (node->left != nullptr) {
        freeTree(node->left);
        freeTree(node->right);
    }
    delete node;
}

func runOnce(reqDepth: u32) -> i64 {
    const minDepth: u32 = 4;
    const maxDepth: u32 = if (reqDepth < minDepth + 2) (minDepth + 2) else reqDepth;
    const stretchDepth = maxDepth + 1;

    const stretchTree = makeTree(stretchDepth);
    var total: i64 = checkTree(stretchTree);
    freeTree(stretchTree);

    const longLivedTree = makeTree(maxDepth);

    var depth = minDepth;
    while (depth <= maxDepth) {
        const iterations: u64 = cast[u64](1) << (maxDepth - depth + minDepth);
        var check: i64 = 0;
        for (var i: u64 = 0; i < iterations; i += 1) {
            const t = makeTree(depth);
            check += checkTree(t);
            freeTree(t);
        }
        total += check;
        depth += 2;
    }

    total += checkTree(longLivedTree);
    freeTree(longLivedTree);
    return total;
}

func main(args: slice[string]) -> i32 {
    var maxDepth: u32 = 15;
    var samples: usize = 7;
    var warmup: usize = 2;
    if (args.len() > 0) {
        const p = parseU64(args[0]);
        if (p.isOk()) { maxDepth = cast[u32](p.value()); }
    }
    if (args.len() > 1) {
        const p = parseU64(args[1]);
        if (p.isOk()) { samples = cast[usize](p.value()); }
    }
    if (args.len() > 2) {
        const p = parseU64(args[2]);
        if (p.isOk()) { warmup = cast[usize](p.value()); }
    }

    var checksum: i64 = 0;
    for (var w: usize = 0; w < warmup; w += 1) {
        checksum = runOnce(maxDepth);
    }

    const times = allocBuffer[u64](samples);
    for (var s: usize = 0; s < samples; s += 1) {
        const t0 = Instant.now();
        checksum = runOnce(maxDepth);
        times[s] = t0.elapsed().asNanos();
    }

    print("{\"benchmark\":\"binary_trees\",\"n\":");
    print(maxDepth.toString());
    print(",\"checksum\":");
    print(checksum.toString());
    print(",\"samples_ns\":[");
    for (var s: usize = 0; s < samples; s += 1) {
        if (s > 0) { print(","); }
        print(times[s].toString());
    }
    printlnFmt("]}");
    freeBuffer[u64](times);
    return 0;
}
