#include "ink/sema/session/type_display.h"
#include "ink/toolchain/inspect/hir_printer.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/quoted_string.h"
#include "ink/core/support/symbol_format.h"
#include "ink/hir/hir_expr.h"
#include "ink/hir/hir_stmt.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/session/sem_decl.h"

#include <charconv>
#include <locale>
#include <sstream>
#include <unordered_map>

namespace ink::toolchain::inspect
{
    namespace
    {
        std::string_view unaryOpName(hir::HirUnaryOpKind Op) noexcept
        {
            switch (Op)
            {
            case hir::HirUnaryOpKind::Plus:
                return "+";
            case hir::HirUnaryOpKind::Negate:
                return "-";
            case hir::HirUnaryOpKind::BitNot:
                return "~";
            case hir::HirUnaryOpKind::LogicalNot:
                return "!";
            }
            return "?";
        }

        std::string_view binaryOpName(hir::HirBinaryOpKind Op) noexcept
        {
            switch (Op)
            {
            case hir::HirBinaryOpKind::Add:
                return "+";
            case hir::HirBinaryOpKind::Sub:
                return "-";
            case hir::HirBinaryOpKind::Mul:
                return "*";
            case hir::HirBinaryOpKind::Div:
                return "/";
            case hir::HirBinaryOpKind::Mod:
                return "%";
            case hir::HirBinaryOpKind::BitAnd:
                return "&";
            case hir::HirBinaryOpKind::BitOr:
                return "|";
            case hir::HirBinaryOpKind::BitXor:
                return "^";
            case hir::HirBinaryOpKind::Shl:
                return "<<";
            case hir::HirBinaryOpKind::Shr:
                return ">>";
            case hir::HirBinaryOpKind::Eq:
                return "==";
            case hir::HirBinaryOpKind::Ne:
                return "!=";
            case hir::HirBinaryOpKind::Lt:
                return "<";
            case hir::HirBinaryOpKind::Le:
                return "<=";
            case hir::HirBinaryOpKind::Gt:
                return ">";
            case hir::HirBinaryOpKind::Ge:
                return ">=";
            }
            return "?";
        }

        std::string_view slotKindName(hir::LocalSlotKind Kind) noexcept
        {
            switch (Kind)
            {
            case hir::LocalSlotKind::Param:
                return "param";
            case hir::LocalSlotKind::ReceiverSelf:
                return "self";
            case hir::LocalSlotKind::ClosureEnv:
                return "closure_env";
            case hir::LocalSlotKind::SretTarget:
                return "sret";
            case hir::LocalSlotKind::LocalVar:
                return "local";
            case hir::LocalSlotKind::StmtTemporary:
                return "stmt_temp";
            case hir::LocalSlotKind::ScopeTemporary:
                return "scope_temp";
            case hir::LocalSlotKind::AwaitTask:
                return "await_task";
            case hir::LocalSlotKind::OuterComptimeVar:
                return "outer_comptime";
            }
            return "slot";
        }

        std::string_view castKindName(hir::HirCastKind Kind) noexcept
        {
            switch (Kind)
            {
            case hir::HirCastKind::IntExtendOrTrunc:
                return "int_cast";
            case hir::HirCastKind::FloatExtendOrTrunc:
                return "float_cast";
            case hir::HirCastKind::IntToFloat:
                return "int_to_float";
            case hir::HirCastKind::FloatToIntSaturating:
                return "float_to_int_sat";
            case hir::HirCastKind::BoolToInt:
                return "bool_to_int";
            case hir::HirCastKind::CharToInt:
                return "char_to_int";
            case hir::HirCastKind::U8ToChar:
                return "u8_to_char";
            case hir::HirCastKind::EnumToInt:
                return "enum_to_int";
            case hir::HirCastKind::BitCast:
                return "bitcast";
            case hir::HirCastKind::PtrToAddr:
                return "ptr_to_addr";
            case hir::HirCastKind::AddrToPtr:
                return "addr_to_ptr";
            case hir::HirCastKind::ExtractPtrData:
                return "extract_ptr_data";
            case hir::HirCastKind::PtrBitCast:
                return "ptr_bitcast";
            case hir::HirCastKind::ImplicitAddConst:
                return "add_const";
            case hir::HirCastKind::ExplicitConstCast:
                return "const_cast";
            case hir::HirCastKind::ClassPtrOrRefUpcast:
                return "class_upcast";
            case hir::HirCastKind::ClassValueSliceCopy:
                return "class_slice_copy";
            case hir::HirCastKind::MakeInterfaceFatPtr:
                return "make_iface_ptr";
            case hir::HirCastKind::ParentInterfaceUpcast:
                return "iface_upcast";
            case hir::HirCastKind::DynamicTypeTestIs:
                return "dyn_is";
            case hir::HirCastKind::DynamicCastPtr:
                return "dyn_cast";
            case hir::HirCastKind::FuncNameToFuncValue:
                return "func_name_to_val";
            case hir::HirCastKind::FuncPtrToFuncValue:
                return "func_ptr_to_val";
            case hir::HirCastKind::ClosureToFuncPtr:
                return "closure_to_ptr";
            case hir::HirCastKind::EraseClosureToFuncValue:
                return "erase_closure";
            case hir::HirCastKind::ArrayToSliceView:
                return "array_to_slice";
            }
            return "cast";
        }

        std::string_view trapKindName(hir::HirTrapKind Kind) noexcept
        {
            switch (Kind)
            {
            case hir::HirTrapKind::Unreachable:
                return "unreachable";
            case hir::HirTrapKind::DivideByZero:
                return "divide_by_zero";
            case hir::HirTrapKind::BoundsCheck:
                return "bounds_check";
            case hir::HirTrapKind::NullDeref:
                return "null_deref";
            case hir::HirTrapKind::NullFuncCall:
                return "null_func_call";
            case hir::HirTrapKind::NullFuncPtrToFunc:
                return "null_func_ptr_to_func";
            case hir::HirTrapKind::FromRawPartsNull:
                return "from_raw_parts_null";
            case hir::HirTrapKind::CheckCastFailed:
                return "check_cast_failed";
            case hir::HirTrapKind::CapacityOverflow:
                return "capacity_overflow";
            case hir::HirTrapKind::OutOfMemory:
                return "out_of_memory";
            case hir::HirTrapKind::AlignmentViolation:
                return "alignment_violation";
            case hir::HirTrapKind::ContractAssertion:
                return "contract_assertion";
            case hir::HirTrapKind::NegativeShift:
                return "negative_shift";
            }
            return "unknown_trap";
        }

        std::string_view intrinsicKindName(hir::HirIntrinsicKind Kind) noexcept
        {
            switch (Kind)
            {
            case hir::HirIntrinsicKind::None:
                return "none";
            case hir::HirIntrinsicKind::PtrAdd:
                return "ptr_add";
            case hir::HirIntrinsicKind::PtrByteOffset:
                return "ptr_byte_offset";
            case hir::HirIntrinsicKind::PtrAlignUp:
                return "ptr_align_up";
            case hir::HirIntrinsicKind::SliceFromRawParts:
                return "slice_from_raw_parts";
            case hir::HirIntrinsicKind::MutSliceFromRawParts:
                return "mut_slice_from_raw_parts";
            case hir::HirIntrinsicKind::IndexUnchecked:
                return "index_unchecked";
            case hir::HirIntrinsicKind::CharFromU32:
                return "char_from_u32";
            case hir::HirIntrinsicKind::Swap:
                return "swap";
            case hir::HirIntrinsicKind::DefaultInitElement:
                return "default_init_element";
            case hir::HirIntrinsicKind::CopyInitElement:
                return "copy_init_element";
            case hir::HirIntrinsicKind::FloatToString:
                return "float_to_string";
            case hir::HirIntrinsicKind::RawAlloc:
                return "raw_alloc";
            case hir::HirIntrinsicKind::RawFree:
                return "raw_free";
            case hir::HirIntrinsicKind::RawAllocArray:
                return "raw_alloc_array";
            case hir::HirIntrinsicKind::RawFreeArray:
                return "raw_free_array";
            case hir::HirIntrinsicKind::ReadFile:
                return "read_file";
            case hir::HirIntrinsicKind::ReadFileBytes:
                return "read_file_bytes";
            case hir::HirIntrinsicKind::AttrInfoAsRecord:
                return "attr_info_as_record";
            case hir::HirIntrinsicKind::RuntimeReflectOp:
                return "runtime_reflect_op";
            case hir::HirIntrinsicKind::AtomicOp:
                return "atomic_op";
            case hir::HirIntrinsicKind::MutexOp:
                return "mutex_op";
            case hir::HirIntrinsicKind::TakeBufferElement:
                return "take_buffer_element";
            }
            return "unknown_intrinsic";
        }

        std::string_view inlineHintName(hir::InlineHintKind Hint) noexcept
        {
            switch (Hint)
            {
            case hir::InlineHintKind::None:
                return {};
            case hir::InlineHintKind::Hint:
                return "inline";
            case hir::InlineHintKind::Always:
                return "inline_always";
            case hir::InlineHintKind::Never:
                return "inline_never";
            }
            return {};
        }

        std::string_view synthLifecycleName(hir::SynthLifecycleTag Tag) noexcept
        {
            switch (Tag)
            {
            case hir::SynthLifecycleTag::None:
                return core::symbol::synthTagName(core::symbol::SynthTag::None);
            case hir::SynthLifecycleTag::DefaultCtor:
                return core::symbol::synthTagName(core::symbol::SynthTag::DefaultCtor);
            case hir::SynthLifecycleTag::MemberwiseCopyCtor:
                return core::symbol::synthTagName(core::symbol::SynthTag::MemberwiseCopyCtor);
            case hir::SynthLifecycleTag::MemberwiseCopyAssign:
                return core::symbol::synthTagName(core::symbol::SynthTag::MemberwiseCopyAssign);
            case hir::SynthLifecycleTag::MemberwiseMoveAssign:
                return core::symbol::synthTagName(core::symbol::SynthTag::MemberwiseMoveAssign);
            case hir::SynthLifecycleTag::DynamicGlobalInit:
                return core::symbol::synthTagName(core::symbol::SynthTag::DynamicGlobalInit);
            case hir::SynthLifecycleTag::DropInPlace:
                return "drop_in_place";
            }
            return {};
        }

        std::string_view assignmentModeName(hir::AssignmentMode Mode) noexcept
        {
            switch (Mode)
            {
            case hir::AssignmentMode::Undetermined:
                return "undetermined";
            case hir::AssignmentMode::FirstOrRebuildInit:
                return "first_or_rebuild_init";
            case hir::AssignmentMode::Update:
                return "update";
            case hir::AssignmentMode::ConditionalInitOrUpdate:
                return "conditional_init_or_update";
            case hir::AssignmentMode::Unreachable:
                return "unreachable";
            }
            return "unknown";
        }

        template <typename Float>
        std::string formatFloat(Float Value)
        {
            char Text[64];
            const auto Result = std::to_chars(std::begin(Text), std::end(Text), Value);
            return Result.ec == std::errc{} ? std::string(Text, Result.ptr) : "<invalid float>";
        }

        std::string declDisplayName(const sema::SemaSession& Session, hir::DefId Def)
        {
            if (const sema::SemDeclHeader* Header = Session.findLoadedDeclHeader(Def))
            {
                if (Header->Name != core::NAME_None)
                {
                    return std::string(core::NamePool::instance().text(Header->Name));
                }
            }
            return "def#" + std::to_string(Def.ModuleIndex) + ":" + std::to_string(Def.LocalDefIndex);
        }

        class PrinterImpl final
        {
            public:
                PrinterImpl(const sema::SemaSession& Session, const HirPrintOptions& Options)
                    : Session(Session),
                      Options(Options)
                {
                    Out.imbue(std::locale::classic());
                }

                void writeIndent(std::size_t Level)
                {
                    for (std::size_t I = 0; I < Level; ++I)
                    {
                        Out << "    ";
                    }
                }

                void printFunction(const hir::HirFuncBody& Body)
                {
                    Out << "func " << declDisplayName(Session, Body.OwnerDef) << "(";
                    bool HasParams = false;
                    if (Body.Signature.ReceiverType.valid())
                    {
                        Out << "self: " << HirTextPrinter::formatType(Session, Body.Signature.ReceiverType);
                        HasParams = true;
                    }
                    for (std::size_t I = 0; I < Body.Signature.Params.size(); ++I)
                    {
                        if (HasParams)
                        {
                            Out << ", ";
                        }
                        Out << HirTextPrinter::formatType(Session, Body.Signature.Params[I].Type);
                        HasParams = true;
                    }
                    if (Body.Signature.IsCVariadic)
                    {
                        if (HasParams)
                        {
                            Out << ", ";
                        }
                        Out << "...";
                    }
                    Out << ") -> " << HirTextPrinter::formatType(Session, Body.Signature.ReturnType);
                    if (Body.Signature.Abi != hir::AbiKind::Ink)
                    {
                        Out << " [abi=\"" << hir::describeAbi(Body.Signature.Abi).DisplayName << "\"]";
                    }
                    if (const auto Synth = synthLifecycleName(Body.SynthTag); !Synth.empty())
                    {
                        Out << " [synth=" << Synth << "]";
                    }
                    if (const auto Hint = inlineHintName(Body.InlineHint); !Hint.empty())
                    {
                        Out << " [" << Hint << "]";
                    }
                    if (Body.IsCold)
                    {
                        Out << " [cold]";
                    }
                    if (Body.IsNoReturn)
                    {
                        Out << " [noreturn]";
                    }
                    if (Options.IncludeCleanupScopes && Body.ParamCleanupScope.valid())
                    {
                        Out << " [param_scope=s" << Body.ParamCleanupScope.Index << "]";
                    }
                    if (Body.DropFlagCount > 0U)
                    {
                        Out << " [drop_flags=" << Body.DropFlagCount << "]";
                    }
                    Out << "\n{\n";

                    if (Options.IncludeLocalSlots && !Body.LocalSlots.empty())
                    {
                        for (const hir::HirLocalSlot& Slot : Body.LocalSlots)
                        {
                            writeIndent(1U);
                            Out << "slot %" << Slot.Id.Index << " (" << slotKindName(Slot.Kind);
                            if (Slot.IsMutable)
                            {
                                Out << ", mut";
                            }
                            if (Slot.Name != core::NAME_None)
                            {
                                Out << ", name=" << core::NamePool::instance().text(Slot.Name);
                            }
                            Out << ") : " << HirTextPrinter::formatType(Session, Slot.Type) << "\n";
                        }
                    }

                    if (Options.IncludeCleanupScopes && !Body.CleanupScopes.empty())
                    {
                        for (const hir::HirCleanupScope& Scope : Body.CleanupScopes)
                        {
                            writeIndent(1U);
                            Out << "scope s" << Scope.Id.Index;
                            if (Scope.Parent.valid())
                            {
                                Out << " parent=s" << Scope.Parent.Index;
                            }
                            if (Scope.IsLoopBodyScope)
                            {
                                Out << " loop_body";
                            }
                            if (Scope.IsDeferBoundary)
                            {
                                Out << " defer_boundary";
                            }
                            Out << " actions=" << Scope.Actions.size() << "\n";
                            for (std::size_t I = 0U; I < Scope.Actions.size(); ++I)
                            {
                                const hir::HirCleanupAction& Action = Scope.Actions[I];
                                writeIndent(2U);
                                Out << "action #" << I << " ";
                                switch (Action.Kind)
                                {
                                case hir::CleanupActionKind::DropSlotUnconditional:
                                    Out << "drop %" << Action.TargetSlot.Index << "\n";
                                    break;
                                case hir::CleanupActionKind::DropSlotIfFlagged:
                                    Out << "drop_if f" << Action.ConditionFlag.Index << " %" << Action.TargetSlot.Index << "\n";
                                    break;
                                case hir::CleanupActionKind::DropSlotWithPartialExclusion:
                                    Out << "drop_partial %" << Action.TargetSlot.Index << " exclusions=" << Action.PartialMoveExclusions.size() << "\n";
                                    break;
                                case hir::CleanupActionKind::DeferStmtBlock:
                                    Out << "defer\n";
                                    if (Action.DeferBody != nullptr)
                                    {
                                        printBlock(*Action.DeferBody, 3U);
                                    }
                                    break;
                                case hir::CleanupActionKind::Inactive:
                                    Out << "inactive\n";
                                    break;
                                }
                            }
                        }
                    }

                    if (Body.RootBlock != nullptr)
                    {
                        printBlock(*Body.RootBlock, 1U);
                    }

                    Out << "}\n";
                }

                std::string str() const
                {
                    return Out.str();
                }

            private:
                void printSpan(const auto& Node)
                {
                    const auto Range = Node.span();
                    if (Options.IncludeSpans && Range.isValid())
                    {
                        const auto [It, Inserted] = SourceIndices.emplace(Node.source(), SourceIndices.size());
                        Out << "@f" << It->second << "[" << Range.getBegin().getByteOffset() << "," << Range.getEnd().getByteOffset() << ") ";
                    }
                }

                void printBlock(const hir::HirBlockStmt& Block, std::size_t Indent)
                {
                    writeIndent(Indent);
                    printSpan(Block);
                    Out << "block s" << Block.Scope.Index << " {\n";
                    for (const hir::HirStmt* Stmt : Block.Statements)
                    {
                        if (Stmt != nullptr)
                        {
                            printStmt(*Stmt, Indent + 1U);
                        }
                    }
                    writeIndent(Indent);
                    Out << "}\n";
                }

                void printStmt(const hir::HirStmt& Stmt, std::size_t Indent)
                {
                    switch (Stmt.kind())
                    {
                    case hir::HirStmtKind::Block:
                        printBlock(static_cast<const hir::HirBlockStmt&>(Stmt), Indent);
                        break;
                    case hir::HirStmtKind::SlotInit:
                        {
                            const auto& Init = static_cast<const hir::HirSlotInitStmt&>(Stmt);
                            writeIndent(Indent);
                            printSpan(Stmt);
                            Out << "slot_init %" << Init.Slot.Index << " = ";
                            printExpr(Init.InitValue, Indent);
                            Out << "\n";
                            break;
                        }
                    case hir::HirStmtKind::Assign:
                        {
                            const auto& Assign = static_cast<const hir::HirAssignStmt&>(Stmt);
                            writeIndent(Indent);
                            printSpan(Stmt);
                            Out << "assign ";
                            printExpr(Assign.Target, Indent);
                            Out << " ";
                            if (Assign.CompoundOp.has_value())
                            {
                                Out << binaryOpName(*Assign.CompoundOp) << "=";
                            }
                            else
                            {
                                Out << "=";
                            }
                            Out << " ";
                            printExpr(Assign.Value, Indent);
                            if (Assign.Mode != hir::AssignmentMode::Undetermined)
                            {
                                Out << " [mode=" << assignmentModeName(Assign.Mode) << "]";
                            }
                            Out << "\n";
                            break;
                        }
                    case hir::HirStmtKind::Expr:
                        {
                            const auto& ExprStmt = static_cast<const hir::HirExprStmt&>(Stmt);
                            writeIndent(Indent);
                            printSpan(Stmt);
                            Out << "expr ";
                            printExpr(ExprStmt.Expr, Indent);
                            Out << "\n";
                            break;
                        }
                    case hir::HirStmtKind::SetDropFlag:
                        {
                            const auto& Flag = static_cast<const hir::HirSetDropFlagStmt&>(Stmt);
                            writeIndent(Indent);
                            printSpan(Stmt);
                            Out << "set_drop_flag f" << Flag.Flag.Index << " = " << (Flag.Value ? "true" : "false") << "\n";
                            break;
                        }
                    case hir::HirStmtKind::If:
                        {
                            const auto& IfStmt = static_cast<const hir::HirIfStmt&>(Stmt);
                            writeIndent(Indent);
                            printSpan(Stmt);
                            Out << "if ";
                            printExpr(IfStmt.Cond, Indent);
                            Out << "\n";
                            if (IfStmt.ThenBlock != nullptr)
                            {
                                printBlock(*IfStmt.ThenBlock, Indent + 1U);
                            }
                            if (IfStmt.ElseBlock != nullptr)
                            {
                                writeIndent(Indent);
                                Out << "else\n";
                                printBlock(*IfStmt.ElseBlock, Indent + 1U);
                            }
                            break;
                        }
                    case hir::HirStmtKind::While:
                        {
                            const auto& WhileStmt = static_cast<const hir::HirWhileStmt&>(Stmt);
                            writeIndent(Indent);
                            printSpan(Stmt);
                            Out << "while ";
                            printExpr(WhileStmt.Cond, Indent);
                            Out << "\n";
                            if (WhileStmt.BodyBlock != nullptr)
                            {
                                printBlock(*WhileStmt.BodyBlock, Indent + 1U);
                            }
                            break;
                        }
                    case hir::HirStmtKind::DoWhile:
                        {
                            const auto& DoStmt = static_cast<const hir::HirDoWhileStmt&>(Stmt);
                            writeIndent(Indent);
                            printSpan(Stmt);
                            Out << "do_while ";
                            printExpr(DoStmt.Cond, Indent);
                            Out << "\n";
                            if (DoStmt.BodyBlock != nullptr)
                            {
                                printBlock(*DoStmt.BodyBlock, Indent + 1U);
                            }
                            break;
                        }
                    case hir::HirStmtKind::ForClassic:
                        {
                            const auto& ForStmt = static_cast<const hir::HirForClassicStmt&>(Stmt);
                            writeIndent(Indent);
                            printSpan(Stmt);
                            Out << "for_classic cond=";
                            printExpr(ForStmt.Cond, Indent);
                            Out << "\n";
                            for (const hir::HirStmt* InitS : ForStmt.InitStmts)
                            {
                                if (InitS != nullptr)
                                {
                                    printStmt(*InitS, Indent + 1U);
                                }
                            }
                            if (ForStmt.BodyBlock != nullptr)
                            {
                                printBlock(*ForStmt.BodyBlock, Indent + 1U);
                            }
                            if (ForStmt.StepBlock != nullptr)
                            {
                                writeIndent(Indent);
                                Out << "step\n";
                                printBlock(*ForStmt.StepBlock, Indent + 1U);
                            }
                            break;
                        }
                    case hir::HirStmtKind::Switch:
                        {
                            const auto& Sw = static_cast<const hir::HirSwitchStmt&>(Stmt);
                            for (const auto* Init : Sw.InitStmts)
                            {
                                if (Init != nullptr)
                                {
                                    printStmt(*Init, Indent);
                                }
                            }
                            writeIndent(Indent);
                            printSpan(Stmt);
                            Out << "switch ";
                            printExpr(Sw.Scrutinee, Indent);
                            Out << " {\n";
                            for (const hir::HirSwitchArm& Arm : Sw.Arms)
                            {
                                writeIndent(Indent + 1U);
                                Out << "case ";
                                for (std::size_t I = 0; I < Arm.Patterns.size(); ++I)
                                {
                                    if (I > 0U)
                                    {
                                        Out << ", ";
                                    }
                                    Out << HirTextPrinter::formatConstValue(Session, Arm.Patterns[I].LowOrSingle);
                                    if (Arm.Patterns[I].Kind == hir::SwitchPatternKind::ClosedRange)
                                    {
                                        Out << ".." << HirTextPrinter::formatConstValue(Session, Arm.Patterns[I].HighBound);
                                    }
                                }
                                Out << ":\n";
                                if (Arm.Body != nullptr)
                                {
                                    printBlock(*Arm.Body, Indent + 2U);
                                }
                            }
                            if (Sw.DefaultBlock != nullptr)
                            {
                                writeIndent(Indent + 1U);
                                Out << "default:\n";
                                printBlock(*Sw.DefaultBlock, Indent + 2U);
                            }
                            writeIndent(Indent);
                            Out << "}\n";
                            break;
                        }
                    case hir::HirStmtKind::Return:
                        {
                            const auto& Ret = static_cast<const hir::HirReturnStmt&>(Stmt);
                            writeIndent(Indent);
                            printSpan(Stmt);
                            Out << "return";
                            if (Ret.Value != nullptr)
                            {
                                Out << " ";
                                printExpr(Ret.Value, Indent);
                            }
                            if (Ret.TransferKind == hir::ReturnTransferKind::ImplicitMove)
                            {
                                Out << " [transfer=implicit_move]";
                            }
                            Out << "\n";
                            break;
                        }
                    case hir::HirStmtKind::Break:
                        {
                            const auto& J = static_cast<const hir::HirJumpStmt&>(Stmt);
                            writeIndent(Indent);
                            printSpan(Stmt);
                            Out << "break target=" << J.TargetLoopOrSwitchId << "\n";
                            break;
                        }
                    case hir::HirStmtKind::Continue:
                        {
                            const auto& J = static_cast<const hir::HirJumpStmt&>(Stmt);
                            writeIndent(Indent);
                            printSpan(Stmt);
                            Out << "continue target=" << J.TargetLoopOrSwitchId << "\n";
                            break;
                        }
                    case hir::HirStmtKind::DeferReg:
                        {
                            const auto& D = static_cast<const hir::HirDeferRegStmt&>(Stmt);
                            writeIndent(Indent);
                            printSpan(Stmt);
                            Out << "defer_reg s" << D.Scope.Index << "#" << D.ActionIndex << "\n";
                            break;
                        }
                    case hir::HirStmtKind::Yield:
                        {
                            const auto& Y = static_cast<const hir::HirYieldStmt&>(Stmt);
                            writeIndent(Indent);
                            printSpan(Stmt);
                            Out << "yield ";
                            printExpr(Y.Value, Indent);
                            Out << "\n";
                            break;
                        }
                    case hir::HirStmtKind::RollbackClassVptr:
                        {
                            const auto& R = static_cast<const hir::HirRollbackClassVptrStmt&>(Stmt);
                            writeIndent(Indent);
                            printSpan(Stmt);
                            Out << "rollback_vptr %" << R.SelfSlot.Index << " -> " << HirTextPrinter::formatType(Session, R.TargetBaseClass) << "\n";
                            break;
                        }
                    case hir::HirStmtKind::Unreachable:
                        writeIndent(Indent);
                        printSpan(Stmt);
                        Out << "unreachable\n";
                        break;
                    }
                }

                void printExpr(const hir::HirExpr* Expr, std::size_t Indent)
                {
                    if (Expr == nullptr)
                    {
                        Out << "<null>";
                        return;
                    }
                    printSpan(*Expr);
                    switch (Expr->kind())
                    {
                    case hir::HirExprKind::ConstVal:
                        {
                            const auto& C = static_cast<const hir::HirConstValExpr&>(*Expr);
                            Out << "const(" << HirTextPrinter::formatConstValue(Session, C.Value) << " : " << HirTextPrinter::formatType(Session, C.type()) << ")";
                            break;
                        }
                    case hir::HirExprKind::SlotRef:
                        {
                            const auto& S = static_cast<const hir::HirSlotRefExpr&>(*Expr);
                            Out << "%" << S.Slot.Index;
                            break;
                        }
                    case hir::HirExprKind::GlobalRef:
                        {
                            const auto& G = static_cast<const hir::HirGlobalRefExpr&>(*Expr);
                            Out << "@" << declDisplayName(Session, G.GlobalDef);
                            break;
                        }
                    case hir::HirExprKind::FuncRef:
                        {
                            const auto& F = static_cast<const hir::HirFuncRefExpr&>(*Expr);
                            Out << "&func(" << declDisplayName(Session, F.FuncDef) << ")";
                            break;
                        }
                    case hir::HirExprKind::UnaryArith:
                        {
                            const auto& U = static_cast<const hir::HirUnaryArithExpr&>(*Expr);
                            Out << "(" << unaryOpName(U.Op) << " ";
                            printExpr(U.Operand, Indent);
                            Out << ")";
                            break;
                        }
                    case hir::HirExprKind::BinaryArith:
                        {
                            const auto& B = static_cast<const hir::HirBinaryArithExpr&>(*Expr);
                            Out << "(";
                            printExpr(B.Lhs, Indent);
                            Out << " " << binaryOpName(B.Op) << " ";
                            printExpr(B.Rhs, Indent);
                            Out << " : " << HirTextPrinter::formatType(Session, B.type()) << ")";
                            break;
                        }
                    case hir::HirExprKind::ShortCircuitLogical:
                        {
                            const auto& L = static_cast<const hir::HirShortCircuitLogicalExpr&>(*Expr);
                            Out << "(";
                            printExpr(L.Lhs, Indent);
                            Out << (L.IsLogicalOr ? " || " : " && ");
                            printExpr(L.Rhs, Indent);
                            Out << ")";
                            break;
                        }
                    case hir::HirExprKind::Cast:
                        {
                            const auto& C = *hir::cast<hir::HirCastExpr>(Expr);
                            Out << castKindName(C.CastKind) << "(";
                            printExpr(C.Operand, Indent);
                            Out << " -> " << HirTextPrinter::formatType(Session, C.type());
                            if (C.TestedTargetType.valid())
                            {
                                Out << " tested=" << HirTextPrinter::formatType(Session, C.TestedTargetType);
                            }
                            Out << ")";
                            break;
                        }
                    case hir::HirExprKind::CheckCast:
                        {
                            const auto& C = *hir::cast<hir::HirCheckCastExpr>(Expr);
                            Out << "check_cast(";
                            printExpr(C.Operand, Indent);
                            Out << " -> " << HirTextPrinter::formatType(Session, C.TargetType) << ")";
                            break;
                        }
                    case hir::HirExprKind::Call:
                        {
                            const auto& Call = *hir::cast<hir::HirCallExpr>(Expr);
                            Out << "call ";
                            const auto* Direct = Call.directTarget();
                            if (Direct)
                            {
                                Out << declDisplayName(Session, Direct->Callee);
                            }
                            else if (const auto* Indirect = Call.indirectTarget())
                            {
                                printExpr(Indirect->Callee, Indent);
                            }
                            else if (const auto* Virtual = Call.virtualTarget())
                            {
                                Out << "virtual(";
                                printExpr(Virtual->Receiver, Indent);
                                Out << " slot=" << Virtual->SlotIndex;
                                if (Virtual->InterfaceType.has_value())
                                {
                                    Out << " iface=" << HirTextPrinter::formatType(Session, *Virtual->InterfaceType);
                                }
                                Out << ")";
                            }
                            else if (const auto* Intrinsic = Call.intrinsicTarget())
                            {
                                Out << "intrinsic(" << intrinsicKindName(Intrinsic->Kind);
                                if (Intrinsic->SubOp != 0U)
                                {
                                    Out << " subop=" << Intrinsic->SubOp;
                                }
                                if (Intrinsic->TargetType.valid())
                                {
                                    Out << " type=" << HirTextPrinter::formatType(Session, Intrinsic->TargetType);
                                }
                                if (Intrinsic->DirectCallee.valid())
                                {
                                    Out << " callee=" << declDisplayName(Session, Intrinsic->DirectCallee);
                                }
                                Out << ")";
                            }
                            else
                            {
                                Out << "<indirect>";
                            }
                            Out << "(";
                            for (std::size_t I = 0; I < Call.OrderedEvalArgs.size(); ++I)
                            {
                                if (I > 0U)
                                {
                                    Out << ", ";
                                }
                                printExpr(Call.OrderedEvalArgs[I], Indent);
                            }
                            Out << ")";
                            bool Identity = Call.VariadicEvalIndices.empty();
                            for (std::size_t I = 0; I < Call.ParamToEvalOrderMap.size(); ++I)
                            {
                                Identity = Identity && I == Call.ParamToEvalOrderMap[I];
                            }
                            auto PrintIndices = [&](std::string_view Label, std::span<const std::uint32_t> Indices)
                            {
                                Out << " " << Label << "=[";
                                for (std::size_t I = 0; I < Indices.size(); ++I)
                                {
                                    Out << (I ? "," : "") << Indices[I];
                                }
                                Out << "]";
                            };
                            if (!Identity)
                            {
                                PrintIndices("map", Call.ParamToEvalOrderMap);
                            }
                            if (!Call.VariadicEvalIndices.empty())
                            {
                                PrintIndices("varargs", Call.VariadicEvalIndices);
                            }
                            Out << " : " << HirTextPrinter::formatType(Session, Call.type());
                            if (Direct)
                            {
                                if (const auto* Header = Session.findLoadedDeclHeader(Direct->Callee))
                                {
                                    const auto* Module = Session.getModule(sema::ModuleId{Direct->Callee.ModuleIndex});
                                    if (Module)
                                    {
                                        Out << " target=" << Module->canonicalPath() << "." << declDisplayName(Session, Direct->Callee) << "@" << Header->Origin.KeywordTokenOrdinal << "." << Header->StableDeclOrdinal;
                                    }
                                }
                            }
                            break;
                        }
                    case hir::HirExprKind::Conditional:
                        {
                            const auto& Cond = static_cast<const hir::HirConditionalExpr&>(*Expr);
                            Out << "(";
                            printExpr(Cond.Cond, Indent);
                            Out << " ? ";
                            printExpr(Cond.ThenExpr, Indent);
                            Out << " : ";
                            printExpr(Cond.ElseExpr, Indent);
                            Out << ")";
                            break;
                        }
                    case hir::HirExprKind::Trap:
                        {
                            const auto& T = *hir::cast<hir::HirTrapExpr>(Expr);
                            Out << "trap(" << trapKindName(T.TrapKind) << ")";
                            break;
                        }
                    case hir::HirExprKind::Deref:
                        {
                            const auto& D = static_cast<const hir::HirDerefExpr&>(*Expr);
                            Out << "*(";
                            printExpr(D.PtrExpr, Indent);
                            Out << ")";
                            break;
                        }
                    case hir::HirExprKind::AddressOf:
                        {
                            const auto& A = static_cast<const hir::HirAddressOfExpr&>(*Expr);
                            Out << "&(";
                            printExpr(A.PlaceExpr, Indent);
                            Out << ")";
                            break;
                        }
                    case hir::HirExprKind::BindRef:
                        {
                            const auto& B = static_cast<const hir::HirBindRefExpr&>(*Expr);
                            Out << (B.IsConstRef ? "bind_const_ref(" : "bind_ref(");
                            printExpr(B.TargetPlace, Indent);
                            Out << ")";
                            break;
                        }
                    case hir::HirExprKind::MoveSlot:
                        {
                            const auto& M = static_cast<const hir::HirMoveSlotExpr&>(*Expr);
                            Out << "move(%" << M.Slot.Index << ")";
                            break;
                        }
                    case hir::HirExprKind::StmtExpr:
                        {
                            const auto& Statement = static_cast<const hir::HirStmtExpr&>(*Expr);
                            Out << "stmt_expr(\n";
                            if (Statement.Block)
                            {
                                printBlock(*Statement.Block, Indent + 1U);
                            }
                            writeIndent(Indent + 1U);
                            Out << "result=";
                            printExpr(Statement.ResultExpr, Indent);
                            Out << ")";
                            break;
                        }
                    default:
                        {
                            Out << hir::kindName(Expr->kind()) << "(" << HirTextPrinter::formatType(Session, Expr->type());
                            hir::visitHir(*Expr, [this](const auto& Node)
                                          {
                                              if constexpr (requires { Node.FieldIndex; })
                                              {
                                                  Out << " field=" << Node.FieldIndex;
                                              }
                                              if constexpr (requires { Node.ElementIndex; })
                                              {
                                                  Out << " element=" << Node.ElementIndex;
                                              }
                                              if constexpr (requires { Node.Unchecked; })
                                              {
                                                  Out << " unchecked=" << Node.Unchecked;
                                              }
                                              if constexpr (requires { Node.Inclusive; })
                                              {
                                                  Out << " inclusive=" << Node.Inclusive;
                                              }
                                              if constexpr (requires { Node.QueryKind; })
                                              {
                                                  Out << " query=" << static_cast<unsigned>(Node.QueryKind);
                                              }
                                          });
                            hir::forEachChild(*Expr, [this, Indent](const hir::HirExpr& Child)
                                              {
                                                  Out << ", ";
                                                  printExpr(&Child, Indent);
                                              },
                                              [this, Indent](const hir::HirStmt& Child)
                                              {
                                                  Out << "\n";
                                                  printStmt(Child, Indent + 1U);
                                              });
                            Out << ")";
                            break;
                        }
                    }
                }

                const sema::SemaSession& Session;
                const HirPrintOptions& Options;
                std::unordered_map<core::SourceId, std::size_t> SourceIndices;
                std::ostringstream Out;
        };
    } // namespace

    std::string HirTextPrinter::formatType(const sema::SemaSession& Session, hir::TypeId Type)
    {
        return sema::formatTypeName(Session, Type);
    }

    std::string HirTextPrinter::formatConstValue(const sema::SemaSession& Session, hir::ConstValId ConstId)
    {
        if (!ConstId.valid() || ConstId.Index >= Session.constValPool().size())
        {
            return "<invalid_const>";
        }
        const sema::ComptimeValue& Val = Session.constValPool().get(ConstId);
        switch (Val.Kind)
        {
        case sema::ComptimeValueKind::Void:
            return "void";
        case sema::ComptimeValueKind::Bool:
            return Val.boolValue() ? "true" : "false";
        case sema::ComptimeValueKind::Char:
            return "'" + std::to_string(static_cast<std::uint32_t>(Val.charValue())) + "'";
        case sema::ComptimeValueKind::SignedInt:
            return Val.intValue().toDecimalString(true);
        case sema::ComptimeValueKind::UnsignedInt:
            return Val.intValue().toDecimalString(false);
        case sema::ComptimeValueKind::Float32:
            return formatFloat(Val.float32Value());
        case sema::ComptimeValueKind::Float64:
            return formatFloat(Val.float64Value());
        case sema::ComptimeValueKind::String:
            return core::quotedString(Val.stringValue());
        case sema::ComptimeValueKind::NullPtr:
            return "null";
        case sema::ComptimeValueKind::MetaType:
            return formatType(Session, Val.metaTypeValue());
        case sema::ComptimeValueKind::FuncSym:
            return declDisplayName(Session, Val.funcSymValue().FuncDef);
        case sema::ComptimeValueKind::StaticGlobalAddr:
            return "&@" + declDisplayName(Session, Val.globalAddrValue().GlobalDef);
        default:
            return "<const>";
        }
    }

    std::string HirTextPrinter::printFunctionBody(const sema::SemaSession& Session, const hir::HirFuncBody& Body, const HirPrintOptions& Options)
    {
        PrinterImpl Printer(Session, Options);
        Printer.printFunction(Body);
        return Printer.str();
    }

    std::string HirTextPrinter::printModule(const sema::SemaSession& Session, const hir::HirModule& Module, const HirPrintOptions& Options)
    {
        std::ostringstream Out;
        Out.imbue(std::locale::classic());
        Out << "hir_module " << Module.canonicalPath() << "\n";
        for (const hir::HirGlobalVar& Global : Module.globals())
        {
            Out << "global " << declDisplayName(Session, Global.GlobalDef) << " : " << formatType(Session, Global.Type);
            if (Global.IsConst)
            {
                Out << " [const]";
            }
            if (Global.LinkAbi != hir::AbiKind::Ink)
            {
                Out << " [abi=\"" << hir::describeAbi(Global.LinkAbi).DisplayName << "\"]";
            }
            if (Global.ExplicitAlign > 0U)
            {
                Out << " [align=" << Global.ExplicitAlign << "]";
            }
            if (Global.IsLinkImport)
            {
                Out << " [link_import]";
            }
            if (Global.IsLinkExport)
            {
                Out << " [link_export]";
            }
            if (Global.MaterializedInit.valid())
            {
                Out << " = " << formatConstValue(Session, Global.MaterializedInit);
            }
            Out << "\n";
        }
        for (const hir::HirFuncBody* Body : Module.functions())
        {
            if (Body != nullptr)
            {
                Out << printFunctionBody(Session, *Body, Options);
            }
        }
        return Out.str();
    }
} // namespace ink::toolchain::inspect
