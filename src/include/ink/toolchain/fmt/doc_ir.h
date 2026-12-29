#ifndef INK_TOOLCHAIN_FMT_DOC_IR_H
#define INK_TOOLCHAIN_FMT_DOC_IR_H

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ink::toolchain::fmt
{
    // Wadler-Lindig algebraic document intermediate representation (Group / Concat / Line / SoftLine / HardLine / Indent / Text).
    class DocIrBuilder final
    {
        public:
            using NodeId = std::uint32_t;

            NodeId empty();
            NodeId text(std::string Content);
            NodeId line();
            NodeId softLine();
            NodeId hardLine();
            NodeId indent(NodeId Child, std::uint32_t Levels = 1U);
            NodeId group(NodeId Child);
            NodeId concat(std::vector<NodeId> Children);

            std::string render(NodeId Root, std::uint32_t MaxLineWidth, std::uint32_t IndentWidth, bool UseTabs, std::string_view Newline = "\n") const;
            std::string render(std::uint32_t MaxLineWidth, std::uint32_t IndentWidth, bool UseTabs) const;

            void setRoot(NodeId Root) noexcept
            {
                RootNode = Root;
            }

        private:
            enum class NodeKind : std::uint8_t
            {
                Empty,
                Text,
                Line,
                SoftLine,
                HardLine,
                Indent,
                Group,
                Concat,
            };

            struct Node
            {
                    NodeKind Kind = NodeKind::Empty;
                    std::string Text;
                    std::uint32_t IndentLevels = 0U;
                    std::vector<NodeId> Children;
            };

            std::vector<Node> Nodes;
            NodeId RootNode = 0U;
    };
} // namespace ink::toolchain::fmt

#endif
