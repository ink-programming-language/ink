#ifndef INK_CORE_SUPPORT_GRAPH_SCC_H
#define INK_CORE_SUPPORT_GRAPH_SCC_H

#include <algorithm>
#include <cstddef>
#include <functional>
#include <queue>
#include <span>
#include <vector>

namespace ink::core
{
    struct CondensationGraph
    {
            std::vector<std::vector<std::size_t>> Components;
            std::vector<std::size_t> ComponentOf;
            std::vector<std::vector<std::size_t>> ComponentAdj;
            std::vector<std::size_t> ComponentInDegree;
    };

    template <typename VertexLess = std::less<std::size_t>>
    CondensationGraph computeCondensationGraph(std::size_t VertexCount, std::span<const std::vector<std::size_t>> Adjacency, VertexLess Less = {})
    {
        CondensationGraph Result;
        Result.ComponentOf.assign(VertexCount, 0U);

        std::vector<int> Disc(VertexCount, -1);
        std::vector<int> Low(VertexCount, 0);
        std::vector<bool> OnStack(VertexCount, false);
        std::vector<std::size_t> Stack;
        int Timer = 0;

        auto Dfs = [&](auto&& Self, std::size_t U) -> void
        {
            Disc[U] = Low[U] = Timer++;
            Stack.push_back(U);
            OnStack[U] = true;
            for (const std::size_t V : Adjacency[U])
            {
                if (Disc[V] == -1)
                {
                    Self(Self, V);
                    Low[U] = std::min(Low[U], Low[V]);
                }
                else if (OnStack[V])
                {
                    Low[U] = std::min(Low[U], Disc[V]);
                }
            }
            if (Low[U] == Disc[U])
            {
                const std::size_t CompId = Result.Components.size();
                Result.Components.emplace_back();
                while (true)
                {
                    const std::size_t W = Stack.back();
                    Stack.pop_back();
                    OnStack[W] = false;
                    Result.ComponentOf[W] = CompId;
                    Result.Components.back().push_back(W);
                    if (W == U)
                    {
                        break;
                    }
                }
                std::sort(Result.Components.back().begin(), Result.Components.back().end(), Less);
            }
        };

        for (std::size_t I = 0U; I < VertexCount; ++I)
        {
            if (Disc[I] == -1)
            {
                Dfs(Dfs, I);
            }
        }

        const std::size_t CompCount = Result.Components.size();
        Result.ComponentAdj.resize(CompCount);
        Result.ComponentInDegree.assign(CompCount, 0U);
        for (std::size_t U = 0U; U < VertexCount; ++U)
        {
            for (const std::size_t V : Adjacency[U])
            {
                if (Result.ComponentOf[U] != Result.ComponentOf[V])
                {
                    Result.ComponentAdj[Result.ComponentOf[U]].push_back(Result.ComponentOf[V]);
                }
            }
        }
        for (std::size_t I = 0U; I < CompCount; ++I)
        {
            auto& Neighbors = Result.ComponentAdj[I];
            std::sort(Neighbors.begin(), Neighbors.end());
            Neighbors.erase(std::unique(Neighbors.begin(), Neighbors.end()), Neighbors.end());
            for (const std::size_t V : Neighbors)
            {
                ++Result.ComponentInDegree[V];
            }
        }
        return Result;
    }

    template <typename CompLess = std::less<std::size_t>>
    std::vector<std::size_t> topologicalOrderCondensation(const CondensationGraph& Graph, CompLess Less = {})
    {
        const std::size_t CompCount = Graph.Components.size();
        std::vector<std::size_t> InDeg = Graph.ComponentInDegree;
        auto HeapCmp = [&](std::size_t Left, std::size_t Right)
        {
            return Less(Right, Left);
        };
        std::priority_queue<std::size_t, std::vector<std::size_t>, decltype(HeapCmp)> Heap(HeapCmp);
        for (std::size_t I = 0U; I < CompCount; ++I)
        {
            if (InDeg[I] == 0U)
            {
                Heap.push(I);
            }
        }

        std::vector<std::size_t> Order;
        Order.reserve(CompCount);
        while (!Heap.empty())
        {
            const std::size_t CompId = Heap.top();
            Heap.pop();
            Order.push_back(CompId);
            for (const std::size_t Next : Graph.ComponentAdj[CompId])
            {
                if (--InDeg[Next] == 0U)
                {
                    Heap.push(Next);
                }
            }
        }
        return Order;
    }
} // namespace ink::core

#endif
