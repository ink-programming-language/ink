#include "ink/toolchain/ffigen/clang_header_importer.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/native_path.h"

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

        fs::path toFsPath(std::string_view Text)
        {
            if (auto Parsed = core::pathFromUtf8(Text))
            {
                return std::move(*Parsed);
            }
            return fs::path(std::string(Text));
        }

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
                    const bool IsDotStar = (StarP + 1U < Pattern.size() && Pattern[StarP] == '.' && Pattern[StarP + 1U] == '*');
                    P = StarP + (IsDotStar ? 2U : 1U);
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

        bool matchesSinglePattern(std::string_view Pattern, std::string_view Text) noexcept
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

        bool matchesAny(std::span<const std::string> Patterns, std::string_view Text) noexcept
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

        bool isInkKeyword(std::string_view Name) noexcept
        {
            static constexpr std::string_view Keywords[] = {
                "as",
                "async",
                "await",
                "break",
                "case",
                "class",
                "comptime",
                "const",
                "continue",
                "default",
                "defer",
                "else",
                "enum",
                "extend",
                "false",
                "for",
                "func",
                "if",
                "import",
                "in",
                "interface",
                "is",
                "match",
                "move",
                "mut",
                "new",
                "null",
                "override",
                "private",
                "public",
                "return",
                "self",
                "static",
                "struct",
                "super",
                "switch",
                "this",
                "true",
                "type",
                "union",
                "unsafe",
                "var",
                "virtual",
                "void",
                "while",
            };
            for (const std::string_view Kw : Keywords)
            {
                if (Name == Kw)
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
                const unsigned char U = static_cast<unsigned char>(Ch);
                if ((U >= 'a' && U <= 'z') || (U >= 'A' && U <= 'Z') || (U >= '0' && U <= '9') || U == '_')
                {
                    Out.push_back(Ch);
                }
                else
                {
                    Out.push_back('_');
                }
            }
            if (Out.empty() || (Out[0] >= '0' && Out[0] <= '9'))
            {
                Out.insert(Out.begin(), '_');
            }
            if (isInkKeyword(Out))
            {
                Out.push_back('_');
            }
            return Out;
        }

#if defined(INK_ENABLE_CLANG_IMPORT) && INK_ENABLE_CLANG_IMPORT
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

        struct ImportedField
        {
                std::string Name;
                CXType Type;
                bool IsBitField = false;
                std::int64_t OffsetBits = -1;
        };

        struct ImportedRecord
        {
                std::string Key;
                std::string InkName;
                bool IsUnion = false;
                bool HasDefinition = false;
                bool ForcedOpaque = false;
                bool HasBitField = false;
                bool IsPacked = false;
                std::int64_t SizeBytes = -1;
                std::int64_t AlignBytes = -1;
                std::vector<ImportedField> Fields;
        };

        struct ImportedEnum
        {
                std::string Key;
                std::string InkName;
                CXType IntegerType;
                std::int64_t SizeBytes = -1;
                std::vector<std::pair<std::string, std::int64_t>> Variants;
        };

        struct ImportedFunc
        {
                std::string RawName;
                std::string InkName;
                CXType ResultType;
                std::vector<std::pair<std::string, CXType>> Params;
                bool IsVariadic = false;
                CXCallingConv CallConv = CXCallingConv_C;
        };

        struct ImportedVar
        {
                std::string RawName;
                std::string InkName;
                CXType VarType;
                bool IsConst = false;
        };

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
                std::unordered_map<std::string, std::string> OpaqueReasons;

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
                            const long long Sz = clang_Type_getSizeOf(Canon);
                            return (Sz == 8) ? "i64" : ((Sz == 2) ? "i16" : ((Sz == 1) ? "i8" : "i32"));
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
                    std::string Out = "funcptr(";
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

        std::string inkAbiName(CXCallingConv Cc)
        {
            switch (Cc)
            {
            case CXCallingConv_X86StdCall:
                return "stdcall";
            case CXCallingConv_X86FastCall:
                return "fastcall";
            case CXCallingConv_X86VectorCall:
                return "vectorcall";
            default:
                return "C";
            }
        }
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
        if (HeaderPath.empty() || !fs::exists(toFsPath(HeaderPath), ExistEc))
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

        CXIndex Index = clang_createIndex(0, 0);
        if (Index == nullptr)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportParseFailed>({}, std::string(HeaderPath), "failed to initialize libclang index"));
        }

        CXTranslationUnit Tu = nullptr;
        const std::string PathStr(HeaderPath);
        const CXErrorCode ParseErr = clang_parseTranslationUnit2(Index, PathStr.c_str(), RawArgs.data(), static_cast<int>(RawArgs.size()), nullptr, 0, CXTranslationUnit_DetailedPreprocessingRecord | CXTranslationUnit_SkipFunctionBodies, &Tu);
        if (ParseErr != CXError_Success || Tu == nullptr)
        {
            if (Tu != nullptr)
            {
                clang_disposeTranslationUnit(Tu);
            }
            clang_disposeIndex(Index);
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportParseFailed>({}, PathStr, "libclang failed to parse header (error code " + std::to_string(static_cast<int>(ParseErr)) + ")"));
        }

        const unsigned NumDiags = clang_getNumDiagnostics(Tu);
        for (unsigned I = 0U; I < NumDiags; ++I)
        {
            CXDiagnostic Diag = clang_getDiagnostic(Tu, I);
            const CXDiagnosticSeverity Sev = clang_getDiagnosticSeverity(Diag);
            if (Sev == CXDiagnostic_Error || Sev == CXDiagnostic_Fatal)
            {
                const std::string Msg = takeCxString(clang_formatDiagnostic(Diag, clang_defaultDiagnosticDisplayOptions()));
                clang_disposeDiagnostic(Diag);
                clang_disposeTranslationUnit(Tu);
                clang_disposeIndex(Index);
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolFfiImportParseFailed>({}, PathStr, Msg));
            }
            clang_disposeDiagnostic(Diag);
        }

        // Verify Clang's effective target ABI matches the Ink TargetContext (catches indirect/config-file overrides!).
        CXTargetInfo TargetInfo = clang_getTranslationUnitTargetInfo(Tu);
        if (TargetInfo != nullptr)
        {
            const int PtrWidth = clang_TargetInfo_getPointerWidth(TargetInfo);
            clang_TargetInfo_dispose(TargetInfo);
            const auto ExpectedPtrWidth = static_cast<std::uint32_t>(Target.pointerWidth());
            if (PtrWidth > 0 && static_cast<std::uint32_t>(PtrWidth) != ExpectedPtrWidth)
            {
                clang_disposeTranslationUnit(Tu);
                clang_disposeIndex(Index);
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidTargetSpec>({}, Triple, "effective Clang pointer width (" + std::to_string(PtrWidth) + ") conflicts with Ink target pointer width (" + std::to_string(ExpectedPtrWidth) + ")"));
            }
        }

        ImporterState State{Options, Target};

        auto CollectRecordFields = [&](CXCursor RecCursor, ImportedRecord& Rec)
        {
            struct FieldCtx
            {
                    ImportedRecord* Rec;
                    CXType ParentType;
            };
            FieldCtx FC{&Rec, clang_getCursorType(RecCursor)};
            clang_visitChildren(RecCursor, [](CXCursor Child, CXCursor, CXClientData Client) -> CXChildVisitResult
                                {
                                    auto* C = static_cast<FieldCtx*>(Client);
                                    if (clang_getCursorKind(Child) == CXCursor_PackedAttr)
                                    {
                                        C->Rec->IsPacked = true;
                                    }
                                    if (clang_getCursorKind(Child) == CXCursor_FieldDecl)
                                    {
                                        ImportedField F;
                                        const std::string RawName = takeCxString(clang_getCursorSpelling(Child));
                                        F.Name = safeInkIdent(RawName.empty() ? ("_field_" + std::to_string(C->Rec->Fields.size())) : RawName);
                                        F.Type = clang_getCursorType(Child);
                                        F.IsBitField = (clang_Cursor_isBitField(Child) != 0);
                                        if (F.IsBitField)
                                        {
                                            C->Rec->HasBitField = true;
                                        }
                                        else if (!RawName.empty())
                                        {
                                            F.OffsetBits = clang_Type_getOffsetOf(C->ParentType, RawName.c_str());
                                        }
                                        C->Rec->Fields.push_back(std::move(F));
                                    }
                                    return CXChildVisit_Continue;
                                },
                                &FC);
        };

        // Pass 1: collect all top-level records, enums, typedef aliases to anon structs/enums, functions, and globals.
        CXCursor Root = clang_getTranslationUnitCursor(Tu);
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
                                        Rec.SizeBytes = clang_Type_getSizeOf(Ty);
                                        Rec.AlignBytes = clang_Type_getAlignOf(Ty);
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
                                        S.EnumOrder.push_back(Key);
                                    }
                                    if (clang_isCursorDefinition(Cur) != 0 && En.Variants.empty())
                                    {
                                        clang_visitChildren(Cur, [](CXCursor Child, CXCursor, CXClientData EClient) -> CXChildVisitResult
                                                            {
                                                                if (clang_getCursorKind(Child) == CXCursor_EnumConstantDecl)
                                                                {
                                                                    auto* OutEn = static_cast<ImportedEnum*>(EClient);
                                                                    OutEn->Variants.emplace_back(safeInkIdent(takeCxString(clang_getCursorSpelling(Child))), clang_getEnumConstantDeclValue(Child));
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
                                    const int NumArgs = clang_Cursor_getNumArguments(Cur);
                                    for (int I = 0; I < NumArgs; ++I)
                                    {
                                        const CXCursor ArgCur = clang_Cursor_getArgument(Cur, static_cast<unsigned>(I));
                                        const std::string ArgName = takeCxString(clang_getCursorSpelling(ArgCur));
                                        Fn.Params.emplace_back(safeInkIdent(ArgName.empty() ? ("arg" + std::to_string(I)) : ArgName), clang_getCursorType(ArgCur));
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
                clang_disposeTranslationUnit(Tu);
                clang_disposeIndex(Index);
                return std::unexpected(std::move(*ImportError));
            }
            std::ostringstream FLine;
            const std::string Abi = inkAbiName(Fn.CallConv);
            FLine << "#[abi(\"" << Abi << "\")]\n";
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
                    clang_disposeTranslationUnit(Tu);
                    clang_disposeIndex(Index);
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
                clang_disposeTranslationUnit(Tu);
                clang_disposeIndex(Index);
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
                        clang_disposeTranslationUnit(Tu);
                        clang_disposeIndex(Index);
                        return std::unexpected(std::move(*ImportError));
                    }
                    MappedFields.emplace_back(F.Name, FTy);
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
            const std::string BaseTy = (En.SizeBytes == 8) ? "i64" : ((En.SizeBytes == 2) ? "i16" : ((En.SizeBytes == 1) ? "i8" : "i32"));
            Out << "#[repr(\"C\")]\n";
            Out << "public enum " << En.InkName << " : " << BaseTy << "\n{\n";
            for (const auto& [VName, Val] : En.Variants)
            {
                Out << "    case " << VName << " = " << Val << ";\n";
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

        clang_disposeTranslationUnit(Tu);
        clang_disposeIndex(Index);
        return Out.str();
#endif
    }
} // namespace ink::toolchain::ffigen
