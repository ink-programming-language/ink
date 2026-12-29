#include "ink/toolchain/fmt/doc_ir.h"

#include <vector>

namespace ink::toolchain::fmt
{
    namespace
    {
        enum class RenderMode : std::uint8_t
        {
            Flat,
            Break,
        };

        struct WorkItem
        {
                std::uint32_t Indent = 0U;
                RenderMode Mode = RenderMode::Flat;
                DocIrBuilder::NodeId Node = 0U;
        };
    } // namespace

    DocIrBuilder::NodeId DocIrBuilder::empty()
    {
        const NodeId Id = static_cast<NodeId>(Nodes.size());
        Nodes.push_back(Node{NodeKind::Empty, {}, 0U, {}});
        return Id;
    }

    DocIrBuilder::NodeId DocIrBuilder::text(std::string Content)
    {
        const NodeId Id = static_cast<NodeId>(Nodes.size());
        Nodes.push_back(Node{NodeKind::Text, std::move(Content), 0U, {}});
        return Id;
    }

    DocIrBuilder::NodeId DocIrBuilder::line()
    {
        const NodeId Id = static_cast<NodeId>(Nodes.size());
        Nodes.push_back(Node{NodeKind::Line, {}, 0U, {}});
        return Id;
    }

    DocIrBuilder::NodeId DocIrBuilder::softLine()
    {
        const NodeId Id = static_cast<NodeId>(Nodes.size());
        Nodes.push_back(Node{NodeKind::SoftLine, {}, 0U, {}});
        return Id;
    }

    DocIrBuilder::NodeId DocIrBuilder::hardLine()
    {
        const NodeId Id = static_cast<NodeId>(Nodes.size());
        Nodes.push_back(Node{NodeKind::HardLine, {}, 0U, {}});
        return Id;
    }

    DocIrBuilder::NodeId DocIrBuilder::indent(NodeId Child, std::uint32_t Levels)
    {
        const NodeId Id = static_cast<NodeId>(Nodes.size());
        Nodes.push_back(Node{NodeKind::Indent, {}, Levels, {Child}});
        return Id;
    }

    DocIrBuilder::NodeId DocIrBuilder::group(NodeId Child)
    {
        const NodeId Id = static_cast<NodeId>(Nodes.size());
        Nodes.push_back(Node{NodeKind::Group, {}, 0U, {Child}});
        return Id;
    }

    DocIrBuilder::NodeId DocIrBuilder::concat(std::vector<NodeId> Children)
    {
        const NodeId Id = static_cast<NodeId>(Nodes.size());
        Nodes.push_back(Node{NodeKind::Concat, {}, 0U, std::move(Children)});
        return Id;
    }

    std::string DocIrBuilder::render(NodeId Root, std::uint32_t MaxLineWidth, std::uint32_t IndentWidth, bool UseTabs, std::string_view Newline) const
    {
        if (Root >= Nodes.size())
        {
            return {};
        }

        auto Fits = [&](std::int64_t Remaining, const std::vector<WorkItem>& OuterStack, WorkItem First) -> bool
        {
            std::vector<WorkItem> Stack;
            Stack.push_back(First);
            std::size_t OuterCursor = OuterStack.size();
            while (Remaining >= 0)
            {
                WorkItem Cur;
                if (!Stack.empty())
                {
                    Cur = Stack.back();
                    Stack.pop_back();
                }
                else if (OuterCursor > 0U)
                {
                    Cur = OuterStack[--OuterCursor];
                }
                else
                {
                    return true;
                }
                if (Cur.Node >= Nodes.size())
                {
                    continue;
                }
                const Node& N = Nodes[Cur.Node];
                switch (N.Kind)
                {
                case NodeKind::Empty:
                    break;
                case NodeKind::Text:
                    Remaining -= static_cast<std::int64_t>(N.Text.size());
                    break;
                case NodeKind::Line:
                    if (Cur.Mode == RenderMode::Flat)
                    {
                        --Remaining;
                    }
                    else
                    {
                        return true;
                    }
                    break;
                case NodeKind::SoftLine:
                    if (Cur.Mode == RenderMode::Break)
                    {
                        return true;
                    }
                    break;
                case NodeKind::HardLine:
                    return true;
                case NodeKind::Indent:
                    if (!N.Children.empty())
                    {
                        Stack.push_back(WorkItem{Cur.Indent + N.IndentLevels, Cur.Mode, N.Children[0]});
                    }
                    break;
                case NodeKind::Group:
                    if (!N.Children.empty())
                    {
                        Stack.push_back(WorkItem{Cur.Indent, RenderMode::Flat, N.Children[0]});
                    }
                    break;
                case NodeKind::Concat:
                    for (std::size_t I = N.Children.size(); I > 0U; --I)
                    {
                        Stack.push_back(WorkItem{Cur.Indent, Cur.Mode, N.Children[I - 1U]});
                    }
                    break;
                }
            }
            return false;
        };

        std::string Out;
        std::uint32_t Column = 0U;
        std::vector<WorkItem> Stack;
        Stack.push_back(WorkItem{0U, RenderMode::Break, Root});

        while (!Stack.empty())
        {
            const WorkItem Cur = Stack.back();
            Stack.pop_back();
            if (Cur.Node >= Nodes.size())
            {
                continue;
            }
            const Node& N = Nodes[Cur.Node];
            switch (N.Kind)
            {
            case NodeKind::Empty:
                break;
            case NodeKind::Text:
                Out.append(N.Text);
                Column += static_cast<std::uint32_t>(N.Text.size());
                break;
            case NodeKind::Line:
                if (Cur.Mode == RenderMode::Flat)
                {
                    Out.push_back(' ');
                    ++Column;
                }
                else
                {
                    Out.append(Newline);
                    if (UseTabs)
                    {
                        Out.append(Cur.Indent, '\t');
                    }
                    else
                    {
                        Out.append(static_cast<std::size_t>(Cur.Indent) * IndentWidth, ' ');
                    }
                    Column = Cur.Indent * IndentWidth;
                }
                break;
            case NodeKind::SoftLine:
                if (Cur.Mode == RenderMode::Break)
                {
                    Out.append(Newline);
                    if (UseTabs)
                    {
                        Out.append(Cur.Indent, '\t');
                    }
                    else
                    {
                        Out.append(static_cast<std::size_t>(Cur.Indent) * IndentWidth, ' ');
                    }
                    Column = Cur.Indent * IndentWidth;
                }
                break;
            case NodeKind::HardLine:
                Out.append(Newline);
                if (UseTabs)
                {
                    Out.append(Cur.Indent, '\t');
                }
                else
                {
                    Out.append(static_cast<std::size_t>(Cur.Indent) * IndentWidth, ' ');
                }
                Column = Cur.Indent * IndentWidth;
                break;
            case NodeKind::Indent:
                if (!N.Children.empty())
                {
                    Stack.push_back(WorkItem{Cur.Indent + N.IndentLevels, Cur.Mode, N.Children[0]});
                }
                break;
            case NodeKind::Group:
                if (!N.Children.empty())
                {
                    const WorkItem FlatAttempt{Cur.Indent, RenderMode::Flat, N.Children[0]};
                    const std::int64_t Remaining = static_cast<std::int64_t>(MaxLineWidth) - static_cast<std::int64_t>(Column);
                    if (Fits(Remaining, Stack, FlatAttempt))
                    {
                        Stack.push_back(FlatAttempt);
                    }
                    else
                    {
                        Stack.push_back(WorkItem{Cur.Indent, RenderMode::Break, N.Children[0]});
                    }
                }
                break;
            case NodeKind::Concat:
                for (std::size_t I = N.Children.size(); I > 0U; --I)
                {
                    Stack.push_back(WorkItem{Cur.Indent, Cur.Mode, N.Children[I - 1U]});
                }
                break;
            }
        }
        return Out;
    }

    std::string DocIrBuilder::render(std::uint32_t MaxLineWidth, std::uint32_t IndentWidth, bool UseTabs) const
    {
        return render(RootNode, MaxLineWidth, IndentWidth, UseTabs, "\n");
    }
} // namespace ink::toolchain::fmt
