#ifndef INK_FRONTEND_AST_AST_ARENA_H
#define INK_FRONTEND_AST_AST_ARENA_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace ink::frontend::ast
{
    // Monotonic bump-pointer allocator for trivially destructible AST nodes and arrays.
    // All allocations remain valid with stable addresses until the arena is destroyed.
    class ASTArena final
    {
        public:
            static constexpr std::size_t DefaultInitialSlabSize = 4096;
            static constexpr std::size_t MaxSlabSize = 65536;

            ASTArena() = default;
            ASTArena(const ASTArena&) = delete;
            ASTArena& operator=(const ASTArena&) = delete;
            ASTArena(ASTArena&&) noexcept = default;
            ASTArena& operator=(ASTArena&&) noexcept = default;

            void* allocateRaw(std::size_t Size, std::size_t Alignment)
            {
                const std::size_t EffectiveAlignment = std::max(Alignment, alignof(std::max_align_t));
                const std::size_t EffectiveSize = Size == 0 ? 1 : Size;
                if (!Slabs.empty())
                {
                    Slab& Active = Slabs.back();
                    const std::size_t AlignedOffset = alignUp(Active.Used, EffectiveAlignment);
                    if (AlignedOffset <= Active.Capacity && EffectiveSize <= Active.Capacity - AlignedOffset)
                    {
                        Active.Used = AlignedOffset + EffectiveSize;
                        return Active.Data.get() + AlignedOffset;
                    }
                }
                const std::size_t SlabCapacity = std::max(NextSlabSize, EffectiveSize + EffectiveAlignment);
                if (NextSlabSize < MaxSlabSize)
                {
                    NextSlabSize = std::min(NextSlabSize * 2, MaxSlabSize);
                }
                auto Buffer = std::make_unique<std::byte[]>(SlabCapacity);
                std::byte* RawBase = Buffer.get();
                const auto Address = reinterpret_cast<std::uintptr_t>(RawBase);
                const std::size_t Misalignment = static_cast<std::size_t>(Address % EffectiveAlignment);
                const std::size_t StartOffset = Misalignment == 0 ? 0 : EffectiveAlignment - Misalignment;
                Slabs.push_back(Slab{std::move(Buffer), SlabCapacity, StartOffset + EffectiveSize});
                return RawBase + StartOffset;
            }

            template <typename NodeType, typename... ArgumentTypes>
            NodeType* allocate(ArgumentTypes&&... Arguments)
            {
                static_assert(std::is_trivially_destructible_v<NodeType>, "ASTArena only owns trivially destructible types");
                void* Memory = allocateRaw(sizeof(NodeType), alignof(NodeType));
                return ::new (Memory) NodeType(std::forward<ArgumentTypes>(Arguments)...);
            }

            template <typename ElementType>
            std::span<ElementType> allocateArray(std::span<const ElementType> Elements)
            {
                static_assert(std::is_trivially_destructible_v<ElementType>, "ASTArena only owns trivially destructible arrays");
                if (Elements.empty())
                {
                    return {};
                }
                void* Memory = allocateRaw(sizeof(ElementType) * Elements.size(), alignof(ElementType));
                auto* Target = static_cast<ElementType*>(Memory);
                for (std::size_t Index = 0; Index < Elements.size(); ++Index)
                {
                    ::new (Target + Index) ElementType(Elements[Index]);
                }
                return {Target, Elements.size()};
            }

            std::string_view allocateString(std::string_view Text)
            {
                if (Text.empty())
                {
                    return {};
                }
                void* Memory = allocateRaw(Text.size(), alignof(char));
                std::memcpy(Memory, Text.data(), Text.size());
                return {static_cast<const char*>(Memory), Text.size()};
            }

        private:
            struct Slab
            {
                    std::unique_ptr<std::byte[]> Data;
                    std::size_t Capacity = 0;
                    std::size_t Used = 0;
            };

            static constexpr std::size_t alignUp(std::size_t Value, std::size_t Alignment) noexcept
            {
                return (Value + Alignment - 1) & ~(Alignment - 1);
            }

            std::vector<Slab> Slabs;
            std::size_t NextSlabSize = DefaultInitialSlabSize;
    };
} // namespace ink::frontend::ast

#endif
