// binary_trees — Dynamic per-node heap allocation & recursive tree traversal (CLBG)
// Usage: binary_trees [MAX_DEPTH=15] [SAMPLES=7] [WARMUP=2]

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace
{
    struct Node
    {
        Node* Left;
        Node* Right;

        Node(Node* LeftNode, Node* RightNode)
            : Left(LeftNode),
              Right(RightNode)
        {
        }
    };

    Node* makeTree(std::uint32_t Depth)
    {
        if (Depth == 0)
        {
            return new Node(nullptr, nullptr);
        }
        return new Node(makeTree(Depth - 1), makeTree(Depth - 1));
    }

    std::int64_t checkTree(const Node* Current)
    {
        if (Current->Left == nullptr)
        {
            return 1;
        }
        return 1 + checkTree(Current->Left) + checkTree(Current->Right);
    }

    void freeTree(Node* Current)
    {
        if (Current->Left != nullptr)
        {
            freeTree(Current->Left);
            freeTree(Current->Right);
        }
        delete Current;
    }

    std::int64_t runOnce(std::uint32_t ReqDepth)
    {
        constexpr std::uint32_t MinDepth = 4;
        const std::uint32_t MaxDepth = ReqDepth < MinDepth + 2 ? MinDepth + 2 : ReqDepth;
        const std::uint32_t StretchDepth = MaxDepth + 1;

        Node* StretchTree = makeTree(StretchDepth);
        std::int64_t Total = checkTree(StretchTree);
        freeTree(StretchTree);

        Node* LongLivedTree = makeTree(MaxDepth);

        for (std::uint32_t Depth = MinDepth; Depth <= MaxDepth; Depth += 2)
        {
            const std::uint64_t Iterations = 1ULL << (MaxDepth - Depth + MinDepth);
            std::int64_t Check = 0;
            for (std::uint64_t I = 0; I < Iterations; ++I)
            {
                Node* Tree = makeTree(Depth);
                Check += checkTree(Tree);
                freeTree(Tree);
            }
            Total += Check;
        }

        Total += checkTree(LongLivedTree);
        freeTree(LongLivedTree);
        return Total;
    }
} // namespace

int main(int Argc, char** Argv)
{
    const std::uint32_t MaxDepth = Argc > 1 ? static_cast<std::uint32_t>(std::strtoull(Argv[1], nullptr, 10)) : 15U;
    const std::size_t Samples = Argc > 2 ? static_cast<std::size_t>(std::strtoull(Argv[2], nullptr, 10)) : 7U;
    const std::size_t Warmup = Argc > 3 ? static_cast<std::size_t>(std::strtoull(Argv[3], nullptr, 10)) : 2U;

    std::int64_t Checksum = 0;
    for (std::size_t W = 0; W < Warmup; ++W)
    {
        Checksum = runOnce(MaxDepth);
    }

    std::vector<std::uint64_t> Times(Samples, 0);
    for (std::size_t S = 0; S < Samples; ++S)
    {
        const auto T0 = std::chrono::steady_clock::now();
        Checksum = runOnce(MaxDepth);
        const auto T1 = std::chrono::steady_clock::now();
        Times[S] = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(T1 - T0).count());
    }

    std::printf("{\"benchmark\":\"binary_trees\",\"n\":%u,\"checksum\":%lld,\"samples_ns\":[", MaxDepth, static_cast<long long>(Checksum));
    for (std::size_t S = 0; S < Samples; ++S)
    {
        if (S > 0)
        {
            std::printf(",");
        }
        std::printf("%llu", static_cast<unsigned long long>(Times[S]));
    }
    std::printf("]}\n");
    return 0;
}
