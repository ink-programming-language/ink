#include "ink/lexical/identifier.h"
#include "ink/toolchain/ffigen/clang_header_importer.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/ascii.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/native_path.h"
#include "ink/hir/hir_arena.h"
#include "ink/hir/layout.h"
#include "ink/hir/target_abi.h"
#include "ink/hir/types.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if defined(INK_ENABLE_CLANG_IMPORT) && INK_ENABLE_CLANG_IMPORT
#include <clang-c/Index.h>
#endif

namespace ink::toolchain::ffigen
{
    namespace
    {
        namespace fs = std::filesystem;

        std::optional<std::string> detectConflictingTargetArg(std::span<const std::string> ClangArgs, const target::TargetContext& Target)
        {
            for (std::size_t I = 0U; I < ClangArgs.size(); ++I)
            {
                const std::string_view Arg = ClangArgs[I];
                if (Arg == "-target" || Arg == "--target" || Arg.starts_with("--target=") || Arg.starts_with("-target="))
                {
                    return "passthrough Clang argument '" + std::string(Arg) + "' cannot override the resolved Ink target";
                }
                if (Arg == "-m32" && Target.pointerWidth() == target::PointerWidth::Bits64)
                {
                    return "passthrough Clang argument '-m32' conflicts with 64-bit Ink target";
                }
                if (Arg == "-m64" && Target.pointerWidth() == target::PointerWidth::Bits32)
                {
                    return "passthrough Clang argument '-m64' conflicts with 32-bit Ink target";
                }
                if (Arg == "-mbig-endian" && Target.byteOrder() == target::ByteOrder::LittleEndian)
                {
                    return "passthrough Clang argument '-mbig-endian' conflicts with little-endian Ink target";
                }
                if (Arg == "-mlittle-endian" && Target.byteOrder() == target::ByteOrder::BigEndian)
                {
                    return "passthrough Clang argument '-mlittle-endian' conflicts with big-endian Ink target";
                }
            }
            return std::nullopt;
        }

#if defined(INK_ENABLE_CLANG_IMPORT) && INK_ENABLE_CLANG_IMPORT
        // Exception-free pattern matcher supporting `^`, `$`, `.*`, `.+`, `*`, `?`, `|`, and substring matching.
        bool matchSimpleAtom(std::string_view Pattern, std::string_view Text) noexcept
        {
            std::size_t P = 0U;
            std::size_t T = 0U;
            std::size_t StarP = std::string_view::npos;
            std::size_t StarT = 0U;
            while (T < Text.size())
            {
                if (P + 1U < Pattern.size() && Pattern[P] == '.' && Pattern[P + 1U] == '*')
                {
                    StarP = P;
                    StarT = T;
                    P += 2U;
                }
                else if (P + 1U < Pattern.size() && Pattern[P] == '.' && Pattern[P + 1U] == '+')
                {
                    // `.+` requires at least one character, then matches zero or more.
                    ++T;
                    StarP = P;
                    StarT = T;
                    P += 2U;
                }
                else if (P < Pattern.size() && Pattern[P] == '*')
                {
                    StarP = P;
                    StarT = T;
                    ++P;
                }
                else if (P < Pattern.size() && (Pattern[P] == '?' || Pattern[P] == '.' || Pattern[P] == Text[T]))
                {
                    ++P;
                    ++T;
                }
                else if (StarP != std::string_view::npos)
                {
                    const bool IsTwoCharWild = (StarP + 1U < Pattern.size() && Pattern[StarP] == '.' && (Pattern[StarP + 1U] == '*' || Pattern[StarP + 1U] == '+'));
                    P = StarP + (IsTwoCharWild ? 2U : 1U);
                    T = ++StarT;
                }
                else
                {
                    return false;
                }
            }
            while (P < Pattern.size())
            {
                if (P + 1U < Pattern.size() && Pattern[P] == '.' && Pattern[P + 1U] == '*')
                {
                    P += 2U;
                }
                else if (Pattern[P] == '*')
                {
                    ++P;
                }
                else
                {
                    break;
                }
            }
            return P == Pattern.size();
        }

        bool matchesSinglePattern(std::string_view Pattern, std::string_view Text)
        {
            if (Pattern.empty())
            {
                return true;
            }
            // Split top-level alternation `a|b`.
            std::size_t Start = 0U;
            while (Start <= Pattern.size())
            {
                const std::size_t Bar = Pattern.find('|', Start);
                std::string_view Alt = (Bar == std::string_view::npos) ? Pattern.substr(Start) : Pattern.substr(Start, Bar - Start);
                bool AnchorStart = false;
                bool AnchorEnd = false;
                if (!Alt.empty() && Alt.front() == '^')
                {
                    AnchorStart = true;
                    Alt.remove_prefix(1U);
                }
                if (!Alt.empty() && Alt.back() == '$')
                {
                    AnchorEnd = true;
                    Alt.remove_suffix(1U);
                }
                const bool HasWildcard = (Alt.find('*') != std::string_view::npos || Alt.find('?') != std::string_view::npos || Alt.find('.') != std::string_view::npos);
                bool Matched = false;
                if (AnchorStart && AnchorEnd)
                {
                    Matched = matchSimpleAtom(Alt, Text);
                }
                else if (AnchorStart)
                {
                    Matched = HasWildcard ? matchSimpleAtom(std::string(Alt) + "*", Text) : Text.starts_with(Alt);
                }
                else if (AnchorEnd)
                {
                    Matched = HasWildcard ? matchSimpleAtom("*" + std::string(Alt), Text) : Text.ends_with(Alt);
                }
                else
                {
                    Matched = HasWildcard ? matchSimpleAtom("*" + std::string(Alt) + "*", Text) : (Text.find(Alt) != std::string_view::npos);
                }
                if (Matched)
                {
                    return true;
                }
                if (Bar == std::string_view::npos)
                {
                    break;
                }
                Start = Bar + 1U;
            }
            return false;
        }

        bool matchesAny(std::span<const std::string> Patterns, std::string_view Text)
        {
            for (const std::string& Pat : Patterns)
            {
                if (matchesSinglePattern(Pat, Text))
                {
                    return true;
                }
            }
            return false;
        }

        std::string safeInkIdent(std::string_view Raw)
        {
            std::string Out;
            Out.reserve(Raw.size() + 4U);
            for (const char Ch : Raw)
            {
                Out.push_back(core::isAsciiWordChar(Ch) ? Ch : '_');
            }
            if (Out.empty() || core::isAsciiDigit(Out[0]))
            {
                Out.insert(Out.begin(), '_');
            }
            if (lexical::isReservedIdentifier(Out))
            {
                Out.push_back('_');
            }
            return Out;
        }

        std::string takeCxString(CXString Str)
        {
            const char* Ptr = clang_getCString(Str);
            std::string Out = (Ptr != nullptr) ? std::string(Ptr) : std::string{};
            clang_disposeString(Str);
            return Out;
        }

        std::string canonicalRecordKey(CXType Ty)
        {
            const CXType Canon = clang_getCanonicalType(Ty);
            const CXCursor Decl = clang_getTypeDeclaration(Canon);
            if (clang_Cursor_isNull(Decl))
            {
                return takeCxString(clang_getTypeSpelling(Canon));
            }
            const std::string Usr = takeCxString(clang_getCursorUSR(Decl));
            return Usr.empty() ? takeCxString(clang_getTypeSpelling(Canon)) : Usr;
        }

        bool isUnsignedIntegerType(CXType Ty) noexcept
        {
            switch (clang_getCanonicalType(Ty).kind)
            {
            case CXType_Char_U:
            case CXType_UChar:
            case CXType_UShort:
            case CXType_UInt:
            case CXType_ULong:
            case CXType_ULongLong:
            case CXType_UInt128:
                return true;
            default:
                return false;
            }
        }

        std::string mapEnumBaseType(CXType IntegerType, std::int64_t SizeBytes)
        {
            const bool Unsigned = isUnsignedIntegerType(IntegerType);
            if (SizeBytes == 8)
            {
                return Unsigned ? "u64" : "i64";
            }
            if (SizeBytes == 2)
            {
                return Unsigned ? "u16" : "i16";
            }
            if (SizeBytes == 1)
            {
                return Unsigned ? "u8" : "i8";
            }
            return Unsigned ? "u32" : "i32";
        }

        struct ImportedField
        {
                std::string Name;
                CXType Type;
                bool IsBitField = false;
                bool HasExplicitAlign = false;
                std::int64_t ClangOffsetBits = -1;
        };

        struct ImportedRecord
        {
                std::string Key;
                std::string InkName;
                CXType RecordType{};
                bool IsUnion = false;
                bool HasDefinition = false;
                bool ForcedOpaque = false;
                bool HasBitField = false;
                bool IsPacked = false;
                bool HasExplicitAlign = false;
                std::int64_t ClangSize = -1;
                std::int64_t ClangAlign = -1;
                std::uint64_t EmittedExplicitAlign = 0U;
                std::vector<ImportedField> Fields;
        };

        struct ImportedEnumVariant
        {
                std::string Name;
                std::int64_t SignedValue = 0;
                std::uint64_t UnsignedValue = 0U;
        };

        struct ImportedEnum
        {
                std::string Key;
                std::string InkName;
                CXType IntegerType;
                std::int64_t SizeBytes = -1;
                std::int64_t AlignBytes = -1;
                std::vector<ImportedEnumVariant> Variants;
        };

        struct ImportedFunc
        {
                std::string RawName;
                std::string InkName;
                CXType ResultType;
                std::vector<std::pair<std::string, CXType>> Params;
                bool IsVariadic = false;
                bool IsDllImport = false;
                CXCallingConv CallConv = CXCallingConv_C;
        };

        struct ImportedVar
        {
                std::string RawName;
                std::string InkName;
                CXType VarType;
                bool IsConst = false;
                bool IsDllImport = false;
        };

        std::expected<hir::AbiKind, core::Diagnostic> mapCallingConvToAbi(CXCallingConv Cc, const target::TargetContext& Target, std::string_view PathTrace)
        {
            hir::AbiKind Kind = hir::AbiKind::C;
            switch (Cc)
            {
            case CXCallingConv_Default:
            case CXCallingConv_C:
                Kind = hir::AbiKind::C;
                break;
            case CXCallingConv_X86StdCall:
                Kind = hir::AbiKind::StdCall;
                break;
            case CXCallingConv_X86FastCall:
                Kind = hir::AbiKind::FastCall;
                break;
            case CXCallingConv_X86VectorCall:
                Kind = hir::AbiKind::VectorCall;
                break;
            case CXCallingConv_Win64:
                if (Target.arch() == target::TargetArch::X86_64 && Target.os() == target::TargetOS::Windows)
                {
                    Kind = hir::AbiKind::C;
                    break;
                }
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportUnsupported>({}, std::string(PathTrace), "Win64 calling convention is incompatible with target '" + Target.formatTriple() + "'"));
            case CXCallingConv_X86_64SysV:
                if (Target.arch() == target::TargetArch::X86_64 && Target.os() != target::TargetOS::Windows)
                {
                    Kind = hir::AbiKind::C;
                    break;
                }
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportUnsupported>({}, std::string(PathTrace), "SysV x86_64 calling convention is incompatible with target '" + Target.formatTriple() + "'"));
            case CXCallingConv_AAPCS:
                if (Target.arch() == target::TargetArch::AArch64)
                {
                    Kind = hir::AbiKind::C;
                    break;
                }
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportUnsupported>({}, std::string(PathTrace), "AAPCS calling convention is incompatible with target '" + Target.formatTriple() + "'"));
            default:
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportUnsupported>({}, std::string(PathTrace), "unsupported C calling convention (CXCallingConv=" + std::to_string(static_cast<int>(Cc)) + ")"));
            }
            if (!Target.supportsCallingConvention(hir::toCallingConvention(Kind)))
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportUnsupported>({}, std::string(PathTrace), "calling convention '" + std::string(hir::describeAbi(Kind).DisplayName) + "' is not supported on target '" + Target.formatTriple() + "'"));
            }
            return Kind;
        }

        struct ImporterState
        {
                const HeaderImportOptions& Options;
                const target::TargetContext& Target;
                std::unordered_map<std::string, ImportedRecord> Records;
                std::unordered_map<std::string, ImportedEnum> Enums;
                std::vector<std::string> RecordOrder;
                std::vector<std::string> EnumOrder;
                std::vector<ImportedFunc> Functions;
                std::vector<ImportedVar> Variables;
                std::unordered_set<std::string> SeenFuncNames;
                std::unordered_set<std::string> SeenVarNames;
                std::set<std::string> SelectedRecords;
                std::set<std::string> SelectedEnums;

                std::string mapBuiltinOrSimpleType(CXType Ty, bool AllowOpaqueByValue, std::string_view PathTrace, std::optional<core::Diagnostic>& ErrorOut)
                {
                    const CXType Canon = clang_getCanonicalType(Ty);
                    switch (Canon.kind)
                    {
                    case CXType_Void:
                        return "void";
                    case CXType_Bool:
                        return "bool";
                    case CXType_Char_S:
                    case CXType_SChar:
                        return "i8";
                    case CXType_Char_U:
                    case CXType_UChar:
                        return "u8";
                    case CXType_Short:
                        return "i16";
                    case CXType_UShort:
                        return "u16";
                    case CXType_Int:
                    case CXType_Long:
                    case CXType_LongLong:
                        {
                            const long long Sz = clang_Type_getSizeOf(Canon);
                            if (Sz == 2)
                            {
                                return "i16";
                            }
                            if (Sz == 4)
                            {
                                return "i32";
                            }
                            if (Sz == 8)
                            {
                                return "i64";
                            }
                            ErrorOut = core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportUnsupported>({}, std::string(PathTrace), "unsupported signed integer width (" + std::to_string(Sz) + " bytes)");
                            return {};
                        }
                    case CXType_UInt:
                    case CXType_ULong:
                    case CXType_ULongLong:
                        {
                            const long long Sz = clang_Type_getSizeOf(Canon);
                            if (Sz == 2)
                            {
                                return "u16";
                            }
                            if (Sz == 4)
                            {
                                return "u32";
                            }
                            if (Sz == 8)
                            {
                                return "u64";
                            }
                            ErrorOut = core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportUnsupported>({}, std::string(PathTrace), "unsupported unsigned integer width (" + std::to_string(Sz) + " bytes)");
                            return {};
                        }
                    case CXType_Float:
                        return "f32";
                    case CXType_Double:
                        return "f64";
                    case CXType_Pointer:
                        {
                            const CXType Pointee = clang_getPointeeType(Canon);
                            const CXType PointeeCanon = clang_getCanonicalType(Pointee);
                            const bool IsConst = clang_isConstQualifiedType(Pointee) != 0;
                            if (PointeeCanon.kind == CXType_FunctionProto || PointeeCanon.kind == CXType_FunctionNoProto)
                            {
                                return mapFunctionPointerType(PointeeCanon, PathTrace, ErrorOut);
                            }
                            const std::string Inner = mapBuiltinOrSimpleType(Pointee, true, PathTrace, ErrorOut);
                            if (ErrorOut.has_value())
                            {
                                return {};
                            }
                            return IsConst ? ("*const " + Inner) : ("*" + Inner);
                        }
                    case CXType_ConstantArray:
                        {
                            const CXType Elem = clang_getArrayElementType(Canon);
                            const long long Count = clang_getArraySize(Canon);
                            const std::string Inner = mapBuiltinOrSimpleType(Elem, false, PathTrace, ErrorOut);
                            if (ErrorOut.has_value())
                            {
                                return {};
                            }
                            return "array[" + Inner + ", " + std::to_string(Count) + "]";
                        }
                    case CXType_IncompleteArray:
                        {
                            const CXType Elem = clang_getArrayElementType(Canon);
                            const bool IsConst = clang_isConstQualifiedType(Elem) != 0;
                            const std::string Inner = mapBuiltinOrSimpleType(Elem, true, PathTrace, ErrorOut);
                            if (ErrorOut.has_value())
                            {
                                return {};
                            }
                            return IsConst ? ("*const " + Inner) : ("*" + Inner);
                        }
                    case CXType_Record:
                        {
                            const std::string Key = canonicalRecordKey(Canon);
                            auto It = Records.find(Key);
                            if (It == Records.end())
                            {
                                const CXCursor Decl = clang_getTypeDeclaration(Canon);
                                ImportedRecord Rec;
                                Rec.Key = Key;
                                const std::string Spelling = takeCxString(clang_getCursorSpelling(Decl));
                                Rec.InkName = safeInkIdent(Spelling.empty() ? ("AnonRecord_" + std::to_string(Records.size())) : Spelling);
                                Rec.IsUnion = (clang_getCursorKind(Decl) == CXCursor_UnionDecl);
                                Rec.HasDefinition = false;
                                Rec.ForcedOpaque = true;
                                Records.emplace(Key, Rec);
                                RecordOrder.push_back(Key);
                                It = Records.find(Key);
                            }
                            SelectedRecords.insert(Key);
                            const ImportedRecord& Rec = It->second;
                            const bool MustBeOpaque = Rec.ForcedOpaque || !Rec.HasDefinition || Rec.HasBitField;
                            if (MustBeOpaque && !AllowOpaqueByValue)
                            {
                                std::string Why = Rec.HasBitField ? "contains bitfield(s)" : (Rec.ForcedOpaque ? "marked opaque via --opaque-type" : "has incomplete definition");
                                ErrorOut = core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportUnsupported>({}, std::string(PathTrace), "by-value use of non-representable/opaque C record '" + Rec.InkName + "' (" + Why + ")");
                                return {};
                            }
                            return Rec.InkName;
                        }
                    case CXType_Enum:
                        {
                            const std::string Key = canonicalRecordKey(Canon);
                            if (const auto It = Enums.find(Key); It != Enums.end())
                            {
                                SelectedEnums.insert(Key);
                                return It->second.InkName;
                            }
                            const CXCursor Decl = clang_getTypeDeclaration(Canon);
                            const CXType IntTy = clang_Cursor_isNull(Decl) ? Canon : clang_getEnumDeclIntegerType(Decl);
                            return mapEnumBaseType(IntTy, clang_Type_getSizeOf(Canon));
                        }
                    default:
                        ErrorOut = core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportUnsupported>({}, std::string(PathTrace), "unsupported C type '" + takeCxString(clang_getTypeSpelling(Ty)) + "'");
                        return {};
                    }
                }

                std::string mapFunctionPointerType(CXType FnTy, std::string_view PathTrace, std::optional<core::Diagnostic>& ErrorOut)
                {
                    const CXType Ret = clang_getResultType(FnTy);
                    const std::string RetStr = mapBuiltinOrSimpleType(Ret, false, std::string(PathTrace) + " -> return", ErrorOut);
                    if (ErrorOut.has_value())
                    {
                        return {};
                    }
                    const int NumArgs = clang_getNumArgTypes(FnTy);
                    std::string Out;
                    const CXCallingConv Cc = clang_getFunctionTypeCallingConv(FnTy);
                    auto MappedAbi = mapCallingConvToAbi(Cc, Target, PathTrace);
                    if (!MappedAbi)
                    {
                        ErrorOut = std::move(MappedAbi.error());
                        return {};
                    }
                    if (*MappedAbi != hir::AbiKind::C)
                    {
                        Out.append("#[abi(\"");
                        Out.append(hir::describeAbi(*MappedAbi).DisplayName);
                        Out.append("\")] ");
                    }
                    Out.append("func_ptr(");
                    for (int I = 0; I < NumArgs; ++I)
                    {
                        if (I > 0)
                        {
                            Out.append(", ");
                        }
                        const CXType ArgTy = clang_getArgType(FnTy, static_cast<unsigned>(I));
                        const std::string ArgStr = mapBuiltinOrSimpleType(ArgTy, false, std::string(PathTrace) + " -> param[" + std::to_string(I) + "]", ErrorOut);
                        if (ErrorOut.has_value())
                        {
                            return {};
                        }
                        Out.append(ArgStr);
                    }
                    if (clang_isFunctionTypeVariadic(FnTy) != 0)
                    {
                        if (NumArgs > 0)
                        {
                            Out.append(", ");
                        }
                        Out.append("...");
                    }
                    Out.append(") -> ");
                    Out.append(RetStr);
                    return Out;
                }
        };

        struct RoundTripVerifier
        {
                const ImporterState& State;
                const target::TargetContext& Target;
                hir::HirArena Arena;
                hir::TypeTable Types;
                hir::LayoutTable Layouts;
                std::unordered_map<std::string, hir::TypeId> RecordTypes;
                std::unordered_map<std::string, hir::TypeId> EnumTypes;
                std::unordered_set<std::string> ActiveRecords;
                std::uint32_t NextSyntheticDef = 1U;

                RoundTripVerifier(const ImporterState& State, const target::TargetContext& Target)
                    : State(State),
                      Target(Target),
                      Types(Arena, Target),
                      Layouts(Arena, Types)
                {
                }

                std::expected<std::pair<std::uint64_t, std::uint64_t>, core::Diagnostic> sizeAndAlignOf(hir::TypeId Ty, std::string_view PathTrace)
                {
                    if (const auto* Layout = Layouts.findLayout(Ty); Layout != nullptr)
                    {
                        return std::make_pair(Layout->ByteSize, Layout->ByteAlign);
                    }
                    const auto& Info = Types.get(Ty);
                    if (const auto Prim = hir::primitiveLayout(Types, Info, Target); Prim.has_value())
                    {
                        return *Prim;
                    }
                    if (Info.Kind == hir::SemTypeKind::Array)
                    {
                        INK_TRY_ASSIGN(const auto Elem, sizeAndAlignOf(Info.ElementType, PathTrace));
                        return std::make_pair(Elem.first * Info.ArrayCount, Elem.second);
                    }
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportUnsupported>({}, std::string(PathTrace), "unable to determine Ink layout for round-trip verification"));
                }

                std::expected<hir::TypeId, core::Diagnostic> lowerType(CXType Ty, std::string_view PathTrace)
                {
                    const CXType Canon = clang_getCanonicalType(Ty);
                    switch (Canon.kind)
                    {
                    case CXType_Void:
                        return hir::TypeTable::builtinVoid();
                    case CXType_Bool:
                        return hir::TypeTable::builtinBool();
                    case CXType_Char_S:
                    case CXType_SChar:
                        return Types.builtinInt(8U, hir::Signedness::Signed);
                    case CXType_Char_U:
                    case CXType_UChar:
                        return Types.builtinInt(8U, hir::Signedness::Unsigned);
                    case CXType_Short:
                        return Types.builtinInt(16U, hir::Signedness::Signed);
                    case CXType_UShort:
                        return Types.builtinInt(16U, hir::Signedness::Unsigned);
                    case CXType_Int:
                    case CXType_Long:
                    case CXType_LongLong:
                        {
                            const long long Sz = clang_Type_getSizeOf(Canon);
                            if (Sz == 2 || Sz == 4 || Sz == 8)
                            {
                                return Types.builtinInt(static_cast<std::uint16_t>(Sz * 8), hir::Signedness::Signed);
                            }
                            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportUnsupported>({}, std::string(PathTrace), "unsupported signed integer width in layout check"));
                        }
                    case CXType_UInt:
                    case CXType_ULong:
                    case CXType_ULongLong:
                        {
                            const long long Sz = clang_Type_getSizeOf(Canon);
                            if (Sz == 2 || Sz == 4 || Sz == 8)
                            {
                                return Types.builtinInt(static_cast<std::uint16_t>(Sz * 8), hir::Signedness::Unsigned);
                            }
                            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportUnsupported>({}, std::string(PathTrace), "unsupported unsigned integer width in layout check"));
                        }
                    case CXType_Float:
                        return Types.builtinFloat(32U);
                    case CXType_Double:
                        return Types.builtinFloat(64U);
                    case CXType_Pointer:
                        {
                            const CXType Pointee = clang_getPointeeType(Canon);
                            const CXType PointeeCanon = clang_getCanonicalType(Pointee);
                            if (PointeeCanon.kind == CXType_FunctionProto || PointeeCanon.kind == CXType_FunctionNoProto)
                            {
                                INK_TRY_ASSIGN(const auto Sig, lowerFuncSig(PointeeCanon, clang_getFunctionTypeCallingConv(PointeeCanon), PathTrace));
                                const hir::TargetAbiClassifier Classifier(Types, Layouts);
                                if (!Classifier.classifyFunctionSignature(Sig, false).has_value())
                                {
                                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportUnsupported>({}, std::string(PathTrace), "target ABI classifier rejected callback function pointer signature"));
                                }
                                return Types.internFunc(Sig);
                            }
                            INK_TRY_ASSIGN(const auto Inner, lowerType(Pointee, PathTrace));
                            return Types.internPointer(Inner, clang_isConstQualifiedType(Pointee) != 0 ? hir::Qualifier::Const : hir::Qualifier::Mut);
                        }
                    case CXType_ConstantArray:
                        {
                            INK_TRY_ASSIGN(const auto Elem, lowerType(clang_getArrayElementType(Canon), PathTrace));
                            const long long Count = clang_getArraySize(Canon);
                            if (Count < 0)
                            {
                                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportUnsupported>({}, std::string(PathTrace), "negative constant array size"));
                            }
                            return Types.internArray(Elem, static_cast<std::uint64_t>(Count));
                        }
                    case CXType_IncompleteArray:
                        {
                            const CXType Elem = clang_getArrayElementType(Canon);
                            INK_TRY_ASSIGN(const auto Inner, lowerType(Elem, PathTrace));
                            return Types.internPointer(Inner, clang_isConstQualifiedType(Elem) != 0 ? hir::Qualifier::Const : hir::Qualifier::Mut);
                        }
                    case CXType_Enum:
                        {
                            const std::string Key = canonicalRecordKey(Canon);
                            if (const auto It = EnumTypes.find(Key); It != EnumTypes.end())
                            {
                                return It->second;
                            }
                            const auto EnIt = State.Enums.find(Key);
                            const CXType IntTy = EnIt != State.Enums.end() ? EnIt->second.IntegerType : clang_getEnumDeclIntegerType(clang_getTypeDeclaration(Canon));
                            const long long ClangSz = clang_Type_getSizeOf(Canon);
                            const long long ClangAl = clang_Type_getAlignOf(Canon);
                            const bool Unsigned = isUnsignedIntegerType(IntTy);
                            if (ClangSz != 1 && ClangSz != 2 && ClangSz != 4 && ClangSz != 8)
                            {
                                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportUnsupported>({}, std::string(PathTrace), "unsupported enum storage size (" + std::to_string(ClangSz) + " bytes)"));
                            }
                            const hir::TypeId StorageTy = Types.builtinInt(static_cast<std::uint16_t>(ClangSz * 8), Unsigned ? hir::Signedness::Unsigned : hir::Signedness::Signed);
                            INK_TRY_ASSIGN(const auto StorageLayout, sizeAndAlignOf(StorageTy, PathTrace));
                            if (ClangSz != static_cast<long long>(StorageLayout.first) || (ClangAl > 0 && ClangAl != static_cast<long long>(StorageLayout.second)))
                            {
                                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportUnsupported>({}, std::string(PathTrace), "enum size/alignment mismatch between Clang and Ink layout"));
                            }
                            const hir::DefId Def{0U, NextSyntheticDef++};
                            const hir::TypeId EnumTy = Types.internNominal(Def, hir::TypeFlags::IsFfiSafe);
                            hir::TypeLayout Layout;
                            Layout.ByteSize = StorageLayout.first;
                            Layout.ByteAlign = StorageLayout.second;
                            Layout.RequiredAlign = StorageLayout.second;
                            Layout.IsReprC = true;
                            Layout.EnumStorageType = StorageTy;
                            Layouts.storeLayout(EnumTy, std::move(Layout));
                            EnumTypes.emplace(Key, EnumTy);
                            return EnumTy;
                        }
                    case CXType_Record:
                        {
                            const std::string Key = canonicalRecordKey(Canon);
                            if (const auto It = RecordTypes.find(Key); It != RecordTypes.end())
                            {
                                return It->second;
                            }
                            const auto RecIt = State.Records.find(Key);
                            if (RecIt == State.Records.end() || RecIt->second.ForcedOpaque || !RecIt->second.HasDefinition || RecIt->second.HasBitField)
                            {
                                const hir::DefId Def{0U, NextSyntheticDef++};
                                const hir::TypeId OpaqueTy = Types.internNominal(Def, hir::TypeFlags::IsOpaqueFfi);
                                RecordTypes.emplace(Key, OpaqueTy);
                                return OpaqueTy;
                            }
                            const ImportedRecord& Rec = RecIt->second;
                            const hir::DefId Def{0U, NextSyntheticDef++};
                            const hir::TypeId NomTy = Types.internNominal(Def, hir::TypeFlags::IsFfiSafe);
                            RecordTypes.emplace(Key, NomTy);
                            if (!ActiveRecords.insert(Key).second)
                            {
                                return NomTy;
                            }
                            INK_TRY(verifyRecordLayout(Rec, NomTy));
                            ActiveRecords.erase(Key);
                            return NomTy;
                        }
                    default:
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportUnsupported>({}, std::string(PathTrace), "unsupported C type during layout verification"));
                    }
                }

                std::expected<void, core::Diagnostic> verifyRecordLayout(const ImportedRecord& Rec, hir::TypeId NomTy)
                {
                    if (Rec.ClangSize < 0 || Rec.ClangAlign <= 0)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportUnsupported>({}, Rec.InkName, "unable to query Clang size/alignment for record '" + Rec.InkName + "'"));
                    }
                    std::vector<hir::FieldLayout> InkFields;
                    InkFields.reserve(Rec.Fields.size());
                    std::uint64_t CurOffset = 0U;
                    std::uint64_t MaxFieldAlign = 1U;
                    std::uint64_t MaxUnionSize = 0U;
                    for (std::size_t I = 0U; I < Rec.Fields.size(); ++I)
                    {
                        const ImportedField& F = Rec.Fields[I];
                        if (F.HasExplicitAlign)
                        {
                            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportUnsupported>({}, Rec.InkName + "." + F.Name, "field-level alignment attribute cannot be proven identical without explicit field layout verification"));
                        }
                        if (F.ClangOffsetBits < 0 || (F.ClangOffsetBits % 8) != 0)
                        {
                            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportUnsupported>({}, Rec.InkName + "." + F.Name, "non-byte-aligned field offset in record '" + Rec.InkName + "'"));
                        }
                        INK_TRY_ASSIGN(const auto FieldTy, lowerType(F.Type, Rec.InkName + "." + F.Name));
                        INK_TRY_ASSIGN(const auto FieldSA, sizeAndAlignOf(FieldTy, Rec.InkName + "." + F.Name));
                        const std::uint64_t EffAlign = Rec.IsPacked ? 1U : FieldSA.second;
                        MaxFieldAlign = std::max(MaxFieldAlign, EffAlign);
                        std::uint64_t FieldOff = 0U;
                        if (Rec.IsUnion)
                        {
                            FieldOff = 0U;
                            MaxUnionSize = std::max(MaxUnionSize, FieldSA.first);
                        }
                        else
                        {
                            CurOffset = (CurOffset + EffAlign - 1U) & ~(EffAlign - 1U);
                            FieldOff = CurOffset;
                            CurOffset += FieldSA.first;
                        }
                        const auto ClangOffBytes = static_cast<std::uint64_t>(F.ClangOffsetBits / 8);
                        if (FieldOff != ClangOffBytes)
                        {
                            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportUnsupported>({}, Rec.InkName + "." + F.Name, "layout offset mismatch for '" + Rec.InkName + "." + F.Name + "' (Ink=" + std::to_string(FieldOff) + ", Clang=" + std::to_string(ClangOffBytes) + "; e.g. #pragma pack or custom alignment)"));
                        }
                        hir::FieldLayout Fl;
                        Fl.FieldType = FieldTy;
                        Fl.ByteOffset = FieldOff;
                        Fl.ByteSize = FieldSA.first;
                        Fl.EffectiveAlign = EffAlign;
                        InkFields.push_back(Fl);
                    }
                    const std::uint64_t ExplicitAlign = Rec.EmittedExplicitAlign;
                    const std::uint64_t FinalAlign = Rec.IsPacked ? 1U : std::max(MaxFieldAlign, ExplicitAlign);
                    const std::uint64_t RawSize = Rec.IsUnion ? MaxUnionSize : CurOffset;
                    const std::uint64_t FinalSize = RawSize == 0U ? 0U : ((RawSize + FinalAlign - 1U) & ~(FinalAlign - 1U));
                    if (FinalSize != static_cast<std::uint64_t>(Rec.ClangSize) || FinalAlign != static_cast<std::uint64_t>(Rec.ClangAlign))
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportUnsupported>({}, Rec.InkName, "layout mismatch for record '" + Rec.InkName + "' (Ink size=" + std::to_string(FinalSize) + " align=" + std::to_string(FinalAlign) + ", Clang size=" + std::to_string(Rec.ClangSize) + " align=" + std::to_string(Rec.ClangAlign) + ")"));
                    }
                    hir::TypeLayout Layout;
                    Layout.ByteSize = FinalSize;
                    Layout.ByteAlign = FinalAlign;
                    Layout.RequiredAlign = FinalAlign;
                    Layout.IsPacked = Rec.IsPacked;
                    Layout.IsReprC = true;
                    Layout.IsUnion = Rec.IsUnion;
                    Layout.Fields = Arena.copySlice<hir::FieldLayout>(InkFields);
                    Layouts.storeLayout(NomTy, std::move(Layout));
                    return {};
                }

                std::expected<hir::SemFuncSig, core::Diagnostic> lowerFuncSig(CXType FnTy, CXCallingConv Cc, std::string_view PathTrace)
                {
                    INK_TRY_ASSIGN(const auto Abi, mapCallingConvToAbi(Cc, Target, PathTrace));
                    INK_TRY_ASSIGN(const auto RetTy, lowerType(clang_getResultType(FnTy), std::string(PathTrace) + " -> return"));
                    std::vector<hir::SemFuncParam> Params;
                    const int NumArgs = clang_getNumArgTypes(FnTy);
                    for (int I = 0; I < NumArgs; ++I)
                    {
                        INK_TRY_ASSIGN(const auto ArgTy, lowerType(clang_getArgType(FnTy, static_cast<unsigned>(I)), std::string(PathTrace) + " -> param[" + std::to_string(I) + "]"));
                        Params.push_back(hir::SemFuncParam{ArgTy});
                    }
                    hir::SemFuncSig Sig;
                    Sig.Abi = Abi;
                    Sig.ReturnType = RetTy;
                    Sig.Params = Arena.copySlice<hir::SemFuncParam>(Params);
                    Sig.IsCVariadic = (clang_isFunctionTypeVariadic(FnTy) != 0);
                    return Sig;
                }
        };
#endif
    } // namespace

    bool ClangHeaderImporter::isClangImportEnabled() noexcept
    {
#if defined(INK_ENABLE_CLANG_IMPORT) && INK_ENABLE_CLANG_IMPORT
        return true;
#else
        return false;
#endif
    }

    std::expected<std::string, core::Diagnostic> ClangHeaderImporter::importHeader(std::string_view HeaderPath, const HeaderImportOptions& Options)
    {
        auto ResolvedTarget = driver::TargetSpecResolver::resolve(Options.TargetSpec);
        if (!ResolvedTarget)
        {
            return std::unexpected(std::move(ResolvedTarget.error()));
        }
        const auto& Target = ResolvedTarget->Target;
        const std::string& Triple = ResolvedTarget->NormalizedTriple;

        if (auto Conflict = detectConflictingTargetArg(Options.ClangArgs, Target); Conflict.has_value())
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidTargetSpec>({}, Triple, *Conflict));
        }

        std::error_code ExistEc;
        const auto HeaderFile = core::pathFromUtf8(HeaderPath);
        if (!HeaderFile || HeaderFile->empty() || !fs::exists(*HeaderFile, ExistEc))
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportParseFailed>({}, std::string(HeaderPath), "C header file does not exist"));
        }

#if !(defined(INK_ENABLE_CLANG_IMPORT) && INK_ENABLE_CLANG_IMPORT)
        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportParseFailed>({}, std::string(HeaderPath), "Clang header import is disabled in this build; reconfigure with -DINK_ENABLE_CLANG_IMPORT=ON"));
#else
        std::vector<std::string> ArgStorage;
        ArgStorage.push_back("-x");
        ArgStorage.push_back("c");
        ArgStorage.push_back("-std=c11");
        ArgStorage.push_back("-target");
        ArgStorage.push_back(Triple);
        for (const std::string& A : Options.ClangArgs)
        {
            ArgStorage.push_back(A);
        }

        std::vector<const char*> RawArgs;
        RawArgs.reserve(ArgStorage.size());
        for (const std::string& A : ArgStorage)
        {
            RawArgs.push_back(A.c_str());
        }

        struct ScopedCxIndex
        {
                CXIndex Value = nullptr;
                ~ScopedCxIndex()
                {
                    if (Value != nullptr)
                    {
                        clang_disposeIndex(Value);
                    }
                }
        };

        struct ScopedCxTranslationUnit
        {
                CXTranslationUnit Value = nullptr;
                ~ScopedCxTranslationUnit()
                {
                    if (Value != nullptr)
                    {
                        clang_disposeTranslationUnit(Value);
                    }
                }
        };

        struct ScopedCxDiagnostic
        {
                CXDiagnostic Value = nullptr;
                ~ScopedCxDiagnostic()
                {
                    if (Value != nullptr)
                    {
                        clang_disposeDiagnostic(Value);
                    }
                }
        };

        struct ScopedCxTargetInfo
        {
                CXTargetInfo Value = nullptr;
                ~ScopedCxTargetInfo()
                {
                    if (Value != nullptr)
                    {
                        clang_TargetInfo_dispose(Value);
                    }
                }
        };

        ScopedCxIndex Index{clang_createIndex(0, 0)};
        if (Index.Value == nullptr)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportParseFailed>({}, std::string(HeaderPath), "failed to initialize libclang index"));
        }

        ScopedCxTranslationUnit Tu;
        const std::string PathStr(HeaderPath);
        const CXErrorCode ParseErr = clang_parseTranslationUnit2(Index.Value, PathStr.c_str(), RawArgs.data(), static_cast<int>(RawArgs.size()), nullptr, 0, CXTranslationUnit_DetailedPreprocessingRecord | CXTranslationUnit_SkipFunctionBodies, &Tu.Value);
        if (ParseErr != CXError_Success || Tu.Value == nullptr)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportParseFailed>({}, PathStr, "libclang failed to parse header (error code " + std::to_string(static_cast<int>(ParseErr)) + ")"));
        }

        const unsigned NumDiags = clang_getNumDiagnostics(Tu.Value);
        for (unsigned I = 0U; I < NumDiags; ++I)
        {
            ScopedCxDiagnostic Diag{clang_getDiagnostic(Tu.Value, I)};
            const CXDiagnosticSeverity Sev = clang_getDiagnosticSeverity(Diag.Value);
            if (Sev == CXDiagnostic_Error || Sev == CXDiagnostic_Fatal)
            {
                const std::string Msg = takeCxString(clang_formatDiagnostic(Diag.Value, clang_defaultDiagnosticDisplayOptions()));
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportParseFailed>({}, PathStr, Msg));
            }
        }

        // Verify Clang's effective target triple, arch, OS, ABI environment, endianness, and pointer width match Ink TargetContext (catches indirect/config-file overrides!).
        if (ScopedCxTargetInfo TargetInfo{clang_getTranslationUnitTargetInfo(Tu.Value)}; TargetInfo.Value != nullptr)
        {
            const int PtrWidth = clang_TargetInfo_getPointerWidth(TargetInfo.Value);
            const auto ExpectedPtrWidth = static_cast<std::uint32_t>(Target.pointerWidth());
            if (PtrWidth > 0 && static_cast<std::uint32_t>(PtrWidth) != ExpectedPtrWidth)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidTargetSpec>({}, Triple, "effective Clang pointer width (" + std::to_string(PtrWidth) + ") conflicts with Ink target pointer width (" + std::to_string(ExpectedPtrWidth) + ")"));
            }
            const std::string EffectiveTriple = takeCxString(clang_TargetInfo_getTriple(TargetInfo.Value));
            if (!EffectiveTriple.empty())
            {
                driver::TargetSpecInput ClangTripleIn;
                ClangTripleIn.Triple = EffectiveTriple;
                auto ClangResolved = driver::TargetSpecResolver::resolve(ClangTripleIn);
                if (!ClangResolved)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidTargetSpec>({}, Triple, "effective Clang target triple '" + EffectiveTriple + "' is unsupported by Ink"));
                }
                const auto& Ct = ClangResolved->Target;
                if (Ct.arch() != Target.arch() || Ct.os() != Target.os() || Ct.byteOrder() != Target.byteOrder() || Ct.pointerWidth() != Target.pointerWidth() || (!Ct.abiEnvironment().empty() && !Target.abiEnvironment().empty() && Ct.abiEnvironment() != Target.abiEnvironment()))
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidTargetSpec>({}, Triple, "effective Clang target '" + EffectiveTriple + "' conflicts with resolved Ink target '" + Triple + "'"));
                }
            }
        }

        ImporterState State{Options, Target};

        auto CollectRecordFields = [&](CXCursor RecCursor, ImportedRecord& Rec)
        {
            Rec.RecordType = clang_getCursorType(RecCursor);
            Rec.ClangSize = clang_Type_getSizeOf(Rec.RecordType);
            Rec.ClangAlign = clang_Type_getAlignOf(Rec.RecordType);
            clang_visitChildren(RecCursor, [](CXCursor Child, CXCursor, CXClientData Client) -> CXChildVisitResult
                                {
                                    auto* RecPtr = static_cast<ImportedRecord*>(Client);
                                    const CXCursorKind CK = clang_getCursorKind(Child);
                                    if (CK == CXCursor_PackedAttr)
                                    {
                                        RecPtr->IsPacked = true;
                                    }
                                    else if (CK == CXCursor_AlignedAttr)
                                    {
                                        RecPtr->HasExplicitAlign = true;
                                    }
                                    else if (CK == CXCursor_FieldDecl)
                                    {
                                        ImportedField F;
                                        const std::string RawName = takeCxString(clang_getCursorSpelling(Child));
                                        F.Name = safeInkIdent(RawName.empty() ? ("_field_" + std::to_string(RecPtr->Fields.size())) : RawName);
                                        F.Type = clang_getCursorType(Child);
                                        F.IsBitField = (clang_Cursor_isBitField(Child) != 0);
                                        F.ClangOffsetBits = clang_Cursor_getOffsetOfField(Child);
                                        clang_visitChildren(Child, [](CXCursor Attr, CXCursor, CXClientData FClient) -> CXChildVisitResult
                                                            {
                                                                if (clang_getCursorKind(Attr) == CXCursor_AlignedAttr)
                                                                {
                                                                    static_cast<ImportedField*>(FClient)->HasExplicitAlign = true;
                                                                }
                                                                return CXChildVisit_Continue;
                                                            },
                                                            &F);
                                        if (F.IsBitField)
                                        {
                                            RecPtr->HasBitField = true;
                                        }
                                        RecPtr->Fields.push_back(std::move(F));
                                    }
                                    return CXChildVisit_Continue;
                                },
                                &Rec);
            if (Rec.HasExplicitAlign && !Rec.IsPacked && Rec.ClangAlign > 0)
            {
                const auto Al = static_cast<std::uint64_t>(Rec.ClangAlign);
                if ((Al & (Al - 1U)) == 0U && Al <= Target.maxAlignment())
                {
                    Rec.EmittedExplicitAlign = Al;
                }
            }
        };

        // Pass 1: collect all top-level records, enums, typedef aliases to anon structs/enums, functions, and globals.
        CXCursor Root = clang_getTranslationUnitCursor(Tu.Value);
        struct VisitTopCtx
        {
                ImporterState* State;
                decltype(CollectRecordFields)* CollectFields;
        };
        VisitTopCtx TopCtx{&State, &CollectRecordFields};

        clang_visitChildren(Root, [](CXCursor Cur, CXCursor, CXClientData Client) -> CXChildVisitResult
                            {
                                auto* VC = static_cast<VisitTopCtx*>(Client);
                                auto& S = *VC->State;
                                const CXCursorKind Kind = clang_getCursorKind(Cur);
                                if (Kind == CXCursor_StructDecl || Kind == CXCursor_UnionDecl)
                                {
                                    const CXType Ty = clang_getCursorType(Cur);
                                    const std::string Key = canonicalRecordKey(Ty);
                                    const std::string Spelling = takeCxString(clang_getCursorSpelling(Cur));
                                    auto& Rec = S.Records[Key];
                                    if (Rec.Key.empty())
                                    {
                                        Rec.Key = Key;
                                        Rec.IsUnion = (Kind == CXCursor_UnionDecl);
                                        Rec.InkName = safeInkIdent(Spelling.empty() ? ("AnonRecord_" + std::to_string(S.Records.size())) : Spelling);
                                        S.RecordOrder.push_back(Key);
                                    }
                                    if (!Spelling.empty() && matchesAny(S.Options.OpaqueTypes, Spelling))
                                    {
                                        Rec.ForcedOpaque = true;
                                    }
                                    if (clang_isCursorDefinition(Cur) != 0 && !Rec.HasDefinition)
                                    {
                                        Rec.HasDefinition = true;
                                        (*VC->CollectFields)(Cur, Rec);
                                    }
                                    if (!Spelling.empty() && !matchesAny(S.Options.BlocklistItems, Spelling))
                                    {
                                        if (S.Options.AllowlistTypes.empty() || matchesAny(S.Options.AllowlistTypes, Spelling))
                                        {
                                            if (clang_Location_isFromMainFile(clang_getCursorLocation(Cur)) != 0 || !S.Options.AllowlistTypes.empty())
                                            {
                                                S.SelectedRecords.insert(Key);
                                            }
                                        }
                                    }
                                }
                                else if (Kind == CXCursor_EnumDecl)
                                {
                                    const CXType Ty = clang_getCursorType(Cur);
                                    const std::string Key = canonicalRecordKey(Ty);
                                    const std::string Spelling = takeCxString(clang_getCursorSpelling(Cur));
                                    auto& En = S.Enums[Key];
                                    if (En.Key.empty())
                                    {
                                        En.Key = Key;
                                        En.InkName = safeInkIdent(Spelling.empty() ? ("AnonEnum_" + std::to_string(S.Enums.size())) : Spelling);
                                        En.IntegerType = clang_getEnumDeclIntegerType(Cur);
                                        En.SizeBytes = clang_Type_getSizeOf(Ty);
                                        En.AlignBytes = clang_Type_getAlignOf(Ty);
                                        S.EnumOrder.push_back(Key);
                                    }
                                    if (clang_isCursorDefinition(Cur) != 0 && En.Variants.empty())
                                    {
                                        clang_visitChildren(Cur, [](CXCursor Child, CXCursor, CXClientData EClient) -> CXChildVisitResult
                                                            {
                                                                if (clang_getCursorKind(Child) == CXCursor_EnumConstantDecl)
                                                                {
                                                                    auto* OutEn = static_cast<ImportedEnum*>(EClient);
                                                                    OutEn->Variants.push_back(ImportedEnumVariant{safeInkIdent(takeCxString(clang_getCursorSpelling(Child))), clang_getEnumConstantDeclValue(Child), clang_getEnumConstantDeclUnsignedValue(Child)});
                                                                }
                                                                return CXChildVisit_Continue;
                                                            },
                                                            &En);
                                    }
                                    if (!Spelling.empty() && !matchesAny(S.Options.BlocklistItems, Spelling))
                                    {
                                        if (S.Options.AllowlistTypes.empty() || matchesAny(S.Options.AllowlistTypes, Spelling))
                                        {
                                            if (clang_Location_isFromMainFile(clang_getCursorLocation(Cur)) != 0 || !S.Options.AllowlistTypes.empty())
                                            {
                                                S.SelectedEnums.insert(Key);
                                            }
                                        }
                                    }
                                }
                                else if (Kind == CXCursor_TypedefDecl)
                                {
                                    const std::string AliasName = takeCxString(clang_getCursorSpelling(Cur));
                                    const CXType Under = clang_getCanonicalType(clang_getTypedefDeclUnderlyingType(Cur));
                                    if (Under.kind == CXType_Record)
                                    {
                                        const std::string Key = canonicalRecordKey(Under);
                                        if (auto It = S.Records.find(Key); It != S.Records.end())
                                        {
                                            if (It->second.InkName.starts_with("AnonRecord_") && !AliasName.empty())
                                            {
                                                It->second.InkName = safeInkIdent(AliasName);
                                            }
                                            if (matchesAny(S.Options.OpaqueTypes, AliasName))
                                            {
                                                It->second.ForcedOpaque = true;
                                            }
                                            if (!AliasName.empty() && !matchesAny(S.Options.BlocklistItems, AliasName))
                                            {
                                                if (!S.Options.AllowlistTypes.empty() && matchesAny(S.Options.AllowlistTypes, AliasName))
                                                {
                                                    S.SelectedRecords.insert(Key);
                                                }
                                            }
                                        }
                                    }
                                    else if (Under.kind == CXType_Enum)
                                    {
                                        const std::string Key = canonicalRecordKey(Under);
                                        if (auto It = S.Enums.find(Key); It != S.Enums.end())
                                        {
                                            if (It->second.InkName.starts_with("AnonEnum_") && !AliasName.empty())
                                            {
                                                It->second.InkName = safeInkIdent(AliasName);
                                            }
                                            if (!AliasName.empty() && !matchesAny(S.Options.BlocklistItems, AliasName))
                                            {
                                                if (!S.Options.AllowlistTypes.empty() && matchesAny(S.Options.AllowlistTypes, AliasName))
                                                {
                                                    S.SelectedEnums.insert(Key);
                                                }
                                            }
                                        }
                                    }
                                }
                                else if (Kind == CXCursor_FunctionDecl)
                                {
                                    const std::string Name = takeCxString(clang_getCursorSpelling(Cur));
                                    const bool FromMain = (clang_Location_isFromMainFile(clang_getCursorLocation(Cur)) != 0);
                                    if (Name.empty() || matchesAny(S.Options.BlocklistItems, Name))
                                    {
                                        return CXChildVisit_Continue;
                                    }
                                    const bool Allowed = S.Options.AllowlistFunctions.empty() ? FromMain : matchesAny(S.Options.AllowlistFunctions, Name);
                                    if (!Allowed || !S.SeenFuncNames.insert(Name).second)
                                    {
                                        return CXChildVisit_Continue;
                                    }
                                    ImportedFunc Fn;
                                    Fn.RawName = Name;
                                    Fn.InkName = safeInkIdent(Name);
                                    const CXType FnTy = clang_getCursorType(Cur);
                                    Fn.ResultType = clang_getResultType(FnTy);
                                    Fn.IsVariadic = (clang_isFunctionTypeVariadic(FnTy) != 0);
                                    Fn.CallConv = clang_getFunctionTypeCallingConv(FnTy);
                                    clang_visitChildren(Cur, [](CXCursor Child, CXCursor, CXClientData Client) -> CXChildVisitResult
                                                        {
                                                            if (clang_getCursorKind(Child) == CXCursor_DLLImport)
                                                            {
                                                                static_cast<ImportedFunc*>(Client)->IsDllImport = true;
                                                            }
                                                            return CXChildVisit_Continue;
                                                        },
                                                        &Fn);
                                    const int NumArgs = clang_Cursor_getNumArguments(Cur);
                                    const int NumProtoArgs = clang_getNumArgTypes(FnTy);
                                    for (int I = 0; I < NumArgs; ++I)
                                    {
                                        const CXCursor ArgCur = clang_Cursor_getArgument(Cur, static_cast<unsigned>(I));
                                        const std::string ArgName = takeCxString(clang_getCursorSpelling(ArgCur));
                                        // Use adjusted parameter type from the function prototype so C array parameters decay properly to pointers.
                                        const CXType ParamTy = (I < NumProtoArgs) ? clang_getArgType(FnTy, static_cast<unsigned>(I)) : clang_getCursorType(ArgCur);
                                        Fn.Params.emplace_back(safeInkIdent(ArgName.empty() ? ("arg" + std::to_string(I)) : ArgName), ParamTy);
                                    }
                                    S.Functions.push_back(std::move(Fn));
                                }
                                else if (Kind == CXCursor_VarDecl)
                                {
                                    const std::string Name = takeCxString(clang_getCursorSpelling(Cur));
                                    const bool FromMain = (clang_Location_isFromMainFile(clang_getCursorLocation(Cur)) != 0);
                                    if (Name.empty() || matchesAny(S.Options.BlocklistItems, Name))
                                    {
                                        return CXChildVisit_Continue;
                                    }
                                    const bool Allowed = S.Options.AllowlistVars.empty() ? FromMain : matchesAny(S.Options.AllowlistVars, Name);
                                    if (!Allowed || !S.SeenVarNames.insert(Name).second)
                                    {
                                        return CXChildVisit_Continue;
                                    }
                                    ImportedVar V;
                                    V.RawName = Name;
                                    V.InkName = safeInkIdent(Name);
                                    V.VarType = clang_getCursorType(Cur);
                                    V.IsConst = (clang_isConstQualifiedType(V.VarType) != 0);
                                    clang_visitChildren(Cur, [](CXCursor Child, CXCursor, CXClientData Client) -> CXChildVisitResult
                                                        {
                                                            if (clang_getCursorKind(Child) == CXCursor_DLLImport)
                                                            {
                                                                static_cast<ImportedVar*>(Client)->IsDllImport = true;
                                                            }
                                                            return CXChildVisit_Continue;
                                                        },
                                                        &V);
                                    S.Variables.push_back(std::move(V));
                                }
                                return CXChildVisit_Continue;
                            },
                            &TopCtx);

        // Pass 2: validate all selected functions, globals, and complete records; reject non-representable by-value uses with INK-L0011!
        std::optional<core::Diagnostic> ImportError;
        std::vector<std::string> EmittedFuncs;
        for (const auto& Fn : State.Functions)
        {
            const std::string RetInk = State.mapBuiltinOrSimpleType(Fn.ResultType, false, Fn.RawName + " -> return", ImportError);
            if (ImportError.has_value())
            {
                return std::unexpected(std::move(*ImportError));
            }
            auto MappedAbi = mapCallingConvToAbi(Fn.CallConv, Target, Fn.RawName);
            if (!MappedAbi)
            {
                return std::unexpected(std::move(MappedAbi.error()));
            }
            std::ostringstream FLine;
            FLine << "#[abi(\"" << hir::describeAbi(*MappedAbi).DisplayName << "\")]\n";
            if (Fn.IsDllImport && Target.os() == target::TargetOS::Windows)
            {
                FLine << "// dllimport\n";
            }
            FLine << "#[linkImport(\"" << Fn.RawName << "\")]\n";
            FLine << "public func " << Fn.InkName << "(";
            for (std::size_t I = 0U; I < Fn.Params.size(); ++I)
            {
                if (I > 0U)
                {
                    FLine << ", ";
                }
                const std::string ParamInk = State.mapBuiltinOrSimpleType(Fn.Params[I].second, false, Fn.RawName + " -> param '" + Fn.Params[I].first + "'", ImportError);
                if (ImportError.has_value())
                {
                    return std::unexpected(std::move(*ImportError));
                }
                FLine << Fn.Params[I].first << ": " << ParamInk;
            }
            if (Fn.IsVariadic)
            {
                if (!Fn.Params.empty())
                {
                    FLine << ", ";
                }
                FLine << "...";
            }
            FLine << ") -> " << RetInk << ";\n";
            EmittedFuncs.push_back(FLine.str());
        }

        std::vector<std::string> EmittedVars;
        for (const auto& V : State.Variables)
        {
            const std::string TyInk = State.mapBuiltinOrSimpleType(V.VarType, false, "global '" + V.RawName + "'", ImportError);
            if (ImportError.has_value())
            {
                return std::unexpected(std::move(*ImportError));
            }
            std::ostringstream VLine;
            VLine << "#[abi(\"C\")]\n";
            VLine << "#[linkImport(\"" << V.RawName << "\")]\n";
            VLine << "public " << (V.IsConst ? "const " : "var ") << V.InkName << ": " << TyInk << ";\n";
            EmittedVars.push_back(VLine.str());
        }

        // Expand transitive record field dependencies (iterative fixed point).
        std::unordered_set<std::string> ExpandedRecords;
        std::unordered_map<std::string, std::vector<std::pair<std::string, std::string>>> MappedRecordFields;
        while (true)
        {
            std::vector<std::string> Pending;
            for (const std::string& Key : State.SelectedRecords)
            {
                if (!ExpandedRecords.contains(Key))
                {
                    Pending.push_back(Key);
                }
            }
            if (Pending.empty())
            {
                break;
            }
            for (const std::string& Key : Pending)
            {
                ExpandedRecords.insert(Key);
                const auto It = State.Records.find(Key);
                if (It == State.Records.end())
                {
                    continue;
                }
                const auto& Rec = It->second;
                if (Rec.ForcedOpaque || !Rec.HasDefinition || Rec.HasBitField)
                {
                    continue;
                }
                auto& MappedFields = MappedRecordFields[Key];
                for (const auto& F : Rec.Fields)
                {
                    const std::string FTy = State.mapBuiltinOrSimpleType(F.Type, false, Rec.InkName + "." + F.Name, ImportError);
                    if (ImportError.has_value())
                    {
                        return std::unexpected(std::move(*ImportError));
                    }
                    MappedFields.emplace_back(F.Name, FTy);
                }
            }
        }

        // Pass 3: Post-generation layout & TargetAbiClassifier round-trip verification before delivery.
        {
            RoundTripVerifier Verifier(State, Target);
            for (const std::string& Key : State.RecordOrder)
            {
                if (!State.SelectedRecords.contains(Key))
                {
                    continue;
                }
                const auto& Rec = State.Records[Key];
                if (Rec.ForcedOpaque || !Rec.HasDefinition || Rec.HasBitField)
                {
                    continue;
                }
                INK_TRY(Verifier.lowerType(Rec.RecordType, Rec.InkName));
            }
            for (const auto& V : State.Variables)
            {
                INK_TRY(Verifier.lowerType(V.VarType, "global '" + V.RawName + "'"));
            }
            const hir::TargetAbiClassifier Classifier(Verifier.Types, Verifier.Layouts);
            for (const auto& Fn : State.Functions)
            {
                INK_TRY_ASSIGN(const auto Abi, mapCallingConvToAbi(Fn.CallConv, Target, Fn.RawName));
                INK_TRY_ASSIGN(const auto RetTy, Verifier.lowerType(Fn.ResultType, Fn.RawName + " -> return"));
                std::vector<hir::SemFuncParam> LoweredParams;
                LoweredParams.reserve(Fn.Params.size());
                for (const auto& [PName, PTy] : Fn.Params)
                {
                    INK_TRY_ASSIGN(const auto LoweredP, Verifier.lowerType(PTy, Fn.RawName + " -> param '" + PName + "'"));
                    LoweredParams.push_back(hir::SemFuncParam{LoweredP});
                }
                hir::SemFuncSig Sig;
                Sig.Abi = Abi;
                Sig.ReturnType = RetTy;
                Sig.Params = Verifier.Arena.copySlice<hir::SemFuncParam>(LoweredParams);
                Sig.IsCVariadic = Fn.IsVariadic;
                if (!Classifier.classifyFunctionSignature(Sig, false).has_value())
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportUnsupported>({}, Fn.RawName, "target ABI classifier rejected imported function '" + Fn.RawName + "' on target '" + Triple + "'"));
                }
            }
        }

        // Emit final Ink declaration module!
        std::ostringstream Out;
        Out << "// Generated by ink-ffi import-header from " << HeaderPath << "\n";
        Out << "// Target: " << Triple << "\n\n";

        for (const std::string& Key : State.EnumOrder)
        {
            if (!State.SelectedEnums.contains(Key))
            {
                continue;
            }
            const auto& En = State.Enums[Key];
            const bool Unsigned = isUnsignedIntegerType(En.IntegerType);
            const std::string BaseTy = mapEnumBaseType(En.IntegerType, En.SizeBytes);
            Out << "#[repr(\"C\")]\n";
            Out << "public enum " << En.InkName << " : " << BaseTy << "\n{\n";
            for (const auto& Variant : En.Variants)
            {
                Out << "    case " << Variant.Name << " = ";
                if (Unsigned)
                {
                    Out << Variant.UnsignedValue;
                }
                else
                {
                    Out << Variant.SignedValue;
                }
                Out << ";\n";
            }
            Out << "}\n\n";
        }

        for (const std::string& Key : State.RecordOrder)
        {
            if (!State.SelectedRecords.contains(Key))
            {
                continue;
            }
            const auto& Rec = State.Records[Key];
            const bool EmitOpaque = Rec.ForcedOpaque || !Rec.HasDefinition || Rec.HasBitField;
            if (EmitOpaque)
            {
                Out << "// Opaque C record";
                if (Rec.HasBitField)
                {
                    Out << " (contains bitfields)";
                }
                else if (Rec.ForcedOpaque)
                {
                    Out << " (--opaque-type)";
                }
                Out << "\n#[repr(\"C\")]\n";
                Out << "public struct " << Rec.InkName << ";\n\n";
                continue;
            }
            Out << "#[repr(\"C\")]\n";
            if (Rec.IsPacked)
            {
                Out << "#[packed]\n";
            }
            else if (Rec.EmittedExplicitAlign > 0U)
            {
                Out << "#[align(" << Rec.EmittedExplicitAlign << ")]\n";
            }
            Out << "public " << (Rec.IsUnion ? "union " : "struct ") << Rec.InkName << "\n{\n";
            for (const auto& [FName, FTy] : MappedRecordFields[Key])
            {
                Out << "    public var " << FName << ": " << FTy << ";\n";
            }
            Out << "}\n\n";
        }

        for (const std::string& V : EmittedVars)
        {
            Out << V << "\n";
        }
        for (const std::string& F : EmittedFuncs)
        {
            Out << F << "\n";
        }

        return Out.str();
#endif
    }
} // namespace ink::toolchain::ffigen
