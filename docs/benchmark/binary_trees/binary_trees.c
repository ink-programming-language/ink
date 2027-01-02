/* binary_trees — Dynamic per-node heap allocation & recursive tree traversal (CLBG)
 * Usage: binary_trees [MAX_DEPTH=15] [SAMPLES=7] [WARMUP=2]
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static uint64_t now_ns(void) {
    static LARGE_INTEGER freq = {0};
    LARGE_INTEGER counter;
    if (freq.QuadPart == 0) {
        QueryPerformanceFrequency(&freq);
    }
    QueryPerformanceCounter(&counter);
    return (uint64_t)((counter.QuadPart * 1000000000LL) / freq.QuadPart);
}
#else
#include <time.h>
static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}
#endif

typedef struct Node {
    struct Node* left;
    struct Node* right;
} Node;

static Node* make_tree(uint32_t depth) {
    Node* node = (Node*)malloc(sizeof(Node));
    if (depth == 0) {
        node->left = NULL;
        node->right = NULL;
    } else {
        node->left = make_tree(depth - 1);
        node->right = make_tree(depth - 1);
    }
    return node;
}

static int64_t check_tree(const Node* node) {
    if (node->left == NULL) {
        return 1;
    }
    return 1 + check_tree(node->left) + check_tree(node->right);
}

static void free_tree(Node* node) {
    if (node->left != NULL) {
        free_tree(node->left);
        free_tree(node->right);
    }
    free(node);
}

static int64_t run_once(uint32_t req_depth) {
    uint32_t min_depth = 4;
    uint32_t max_depth = req_depth < min_depth + 2 ? min_depth + 2 : req_depth;
    uint32_t stretch_depth = max_depth + 1;

    Node* stretch_tree = make_tree(stretch_depth);
    int64_t total = check_tree(stretch_tree);
    free_tree(stretch_tree);

    Node* long_lived_tree = make_tree(max_depth);

    for (uint32_t depth = min_depth; depth <= max_depth; depth += 2) {
        uint64_t iterations = 1ULL << (max_depth - depth + min_depth);
        int64_t check = 0;
        for (uint64_t i = 0; i < iterations; i++) {
            Node* t = make_tree(depth);
            check += check_tree(t);
            free_tree(t);
        }
        total += check;
    }

    total += check_tree(long_lived_tree);
    free_tree(long_lived_tree);
    return total;
}

int main(int argc, char** argv) {
    uint32_t max_depth = argc > 1 ? (uint32_t)strtoull(argv[1], NULL, 10) : 15;
    size_t samples = argc > 2 ? (size_t)strtoull(argv[2], NULL, 10) : 7;
    size_t warmup = argc > 3 ? (size_t)strtoull(argv[3], NULL, 10) : 2;

    int64_t checksum = 0;
    for (size_t w = 0; w < warmup; w++) {
        checksum = run_once(max_depth);
    }

    uint64_t* times = (uint64_t*)malloc(samples * sizeof(uint64_t));
    for (size_t s = 0; s < samples; s++) {
        uint64_t t0 = now_ns();
        checksum = run_once(max_depth);
        uint64_t t1 = now_ns();
        times[s] = t1 - t0;
    }

    printf("{\"benchmark\":\"binary_trees\",\"n\":%u,\"checksum\":%lld,\"samples_ns\":[", max_depth, (long long)checksum);
    for (size_t s = 0; s < samples; s++) {
        if (s > 0) { printf(","); }
        printf("%llu", (unsigned long long)times[s]);
    }
    printf("]}\n");
    free(times);
    return 0;
}
