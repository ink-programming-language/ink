// binary_trees — Dynamic per-node heap allocation & recursive tree traversal (CLBG)
// Usage: binary_trees [MAX_DEPTH=15] [SAMPLES=7] [WARMUP=2]

import core.stdc.stdio : printf;
import core.time : MonoTime;
import std.conv : to;

struct Node {
    Node* left;
    Node* right;
}

Node* makeTree(uint depth) {
    if (depth == 0) {
        return new Node(null, null);
    }
    return new Node(makeTree(depth - 1), makeTree(depth - 1));
}

long checkTree(const Node* node) {
    if (node.left is null) {
        return 1;
    }
    return 1 + checkTree(node.left) + checkTree(node.right);
}

long runOnce(uint reqDepth) {
    enum uint minDepth = 4;
    const uint maxDepth = reqDepth < minDepth + 2 ? minDepth + 2 : reqDepth;
    const uint stretchDepth = maxDepth + 1;

    long total = checkTree(makeTree(stretchDepth));
    auto longLivedTree = makeTree(maxDepth);

    for (uint depth = minDepth; depth <= maxDepth; depth += 2) {
        const ulong iterations = 1UL << (maxDepth - depth + minDepth);
        long check = 0;
        for (ulong i = 0; i < iterations; i++) {
            check += checkTree(makeTree(depth));
        }
        total += check;
    }

    total += checkTree(longLivedTree);
    return total;
}

int main(string[] args) {
    uint maxDepth = args.length > 1 ? to!uint(args[1]) : 15;
    size_t samples = args.length > 2 ? to!size_t(args[2]) : 7;
    size_t warmup = args.length > 3 ? to!size_t(args[3]) : 2;

    long checksum = 0;
    foreach (_; 0 .. warmup) {
        checksum = runOnce(maxDepth);
    }

    auto times = new ulong[](samples);
    foreach (s; 0 .. samples) {
        const t0 = MonoTime.currTime;
        checksum = runOnce(maxDepth);
        times[s] = cast(ulong)(MonoTime.currTime - t0).total!"nsecs";
    }

    printf("{\"benchmark\":\"binary_trees\",\"n\":%u,\"checksum\":%lld,\"samples_ns\":[", maxDepth, checksum);
    foreach (s; 0 .. samples) {
        if (s > 0) { printf(","); }
        printf("%llu", times[s]);
    }
    printf("]}\n");
    return 0;
}
