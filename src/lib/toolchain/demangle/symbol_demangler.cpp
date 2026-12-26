#include "ink/toolchain/demangle/symbol_demangler.h"

#include "ink/core/numeric/integer_bits.h"
#include "ink/core/numeric/numeric_literal.h"
#include "ink/core/support/byte_io.h"
#include "ink/core/support/quoted_string.h"
#include "ink/core/support/sha256.h"
#include "ink/core/support/symbol_format.h"
#include "ink/core/support/unicode.h"

#include <cstdint>
#include <limits>
#include <span>
#include <utility>

namespace ink::toolchain::demangle
{
    namespace
    {
        using core::symbol::DeclTag;
        using core::symbol::DispatchMode;
        using core::symbol::ForwardModeTag;
        using core::symbol::GenericArgTag;
        using core::symbol::GlobalFieldFlag;
        using core::symbol::SynthTag;
        using core::symbol::TypeTag;
        using PayloadReader = core::ByteReader;

        class TypeKeyDecoder final
        {
            public:
                TypeKeyDecoder(PayloadReader& Reader, const DemangleFormatOptions& Options, std::size_t& BudgetBytes)
                    : Reader(Reader),
                      Options(Options),
                      BudgetBytes(BudgetBytes)
                {
                }

                std::optional<std::string> decodeVersionedTypeKey()
                {
                    const auto Ver = Reader.readByte();
                    if (!Ver.has_value() || *Ver != core::symbol::TypeKeyVersion)
                    {
                        return std::nullopt;
                    }
                    auto Type = decodeTypeNode(0U);
                    return Reader.atEnd() ? Type : std::nullopt;
                }

                std::optional<std::string> decodeVersionedDeclKey(std::string& OutModulePath)
                {
                    const auto Ver = Reader.readByte();
                    if (!Ver.has_value() || *Ver != core::symbol::TypeKeyVersion)
                    {
                        return std::nullopt;
                    }
                    auto Path = decodeDeclChain(OutModulePath, 0U);
                    const auto Kind = Reader.readFramedString();
                    const auto Name = Reader.readFramedString();
                    const auto Position = decodePositions();
                    const auto Ordinal = Reader.readLeb32();
                    if (!Path || !Kind || Kind->empty() || !Name || !Position || !Ordinal || !Reader.atEnd())
                    {
                        return std::nullopt;
                    }
                    if (!Path->empty())
                    {
                        Path->push_back('.');
                    }
                    if (!appendBounded(*Path, Name->empty() ? "<anon>" : *Name))
                    {
                        return std::nullopt;
                    }
                    if (Options.IncludeDeclDisambiguators)
                    {
                        Path->append("#" + std::to_string(*Position) + "." + std::to_string(*Ordinal));
                    }
                    return Path;
                }

                std::optional<std::string> decodeVersionedInstanceKey()
                {
                    const auto Ver = Reader.readByte();
                    if (!Ver.has_value() || *Ver != core::symbol::TypeKeyVersion)
                    {
                        return std::nullopt;
                    }
                    const auto FrameCount = Reader.readLeb128();
                    if (!FrameCount.has_value() || *FrameCount > SymbolDemangler::MaxRecursionDepth)
                    {
                        return std::nullopt;
                    }
                    if (*FrameCount == 0U)
                    {
                        return Reader.atEnd() ? std::optional<std::string>("") : std::nullopt;
                    }
                    std::string Out;
                    for (std::uint64_t I = 0; I < *FrameCount; ++I)
                    {
                        const auto DeclBytes = Reader.readFramedBytes();
                        if (!DeclBytes.has_value())
                        {
                            return std::nullopt;
                        }
                        PayloadReader DeclReader(*DeclBytes);
                        TypeKeyDecoder DeclDecoder(DeclReader, Options, BudgetBytes);
                        std::string ModulePath;
                        if (!DeclDecoder.decodeVersionedDeclKey(ModulePath))
                        {
                            return std::nullopt;
                        }
                        const auto ArgCount = Reader.readLeb128();
                        if (!ArgCount.has_value() || *ArgCount > SymbolDemangler::MaxRecursionDepth)
                        {
                            return std::nullopt;
                        }
                        if (*ArgCount > 0U)
                        {
                            Out.push_back('[');
                            for (std::uint64_t A = 0; A < *ArgCount; ++A)
                            {
                                if (A > 0U)
                                {
                                    Out.append(", ");
                                }
                                const auto ArgText = decodeGenericArg(0U);
                                if (!ArgText.has_value())
                                {
                                    return std::nullopt;
                                }
                                if (!appendBounded(Out, *ArgText))
                                {
                                    return std::nullopt;
                                }
                            }
                            Out.push_back(']');
                        }
                        if (!decodeForwardModes())
                        {
                            return std::nullopt;
                        }
                    }
                    return Reader.atEnd() ? std::optional<std::string>(std::move(Out)) : std::nullopt;
                }

            private:
                bool decodeForwardModes(std::uint64_t* OutCount = nullptr)
                {
                    const auto Count = Reader.readLeb128();
                    if (!Count || *Count > SymbolDemangler::MaxRecursionDepth)
                    {
                        return false;
                    }
                    for (std::uint64_t I = 0; I < *Count; ++I)
                    {
                        const auto Mode = Reader.readByte();
                        if (!Mode || *Mode > std::to_underlying(ForwardModeTag::OwnedRvalue))
                        {
                            return false;
                        }
                    }
                    if (OutCount)
                    {
                        *OutCount = *Count;
                    }
                    return true;
                }

                std::optional<std::uint32_t> decodePositions(std::uint64_t* OutCount = nullptr)
                {
                    const auto Count = Reader.readLeb128();
                    if (!Count || *Count > SymbolDemangler::MaxRecursionDepth)
                    {
                        return std::nullopt;
                    }
                    std::uint32_t Last = 0U;
                    for (std::uint64_t I = 0; I < *Count; ++I)
                    {
                        const auto Module = Reader.readFramedBytes();
                        const auto Token = Reader.readLeb32();
                        const auto Output = Reader.readLeb32();
                        if (!Module || !Token || !Output)
                        {
                            return std::nullopt;
                        }
                        Last = *Token;
                    }
                    if (OutCount)
                    {
                        *OutCount = *Count;
                    }
                    return Last;
                }

                bool appendBounded(std::string& Dst, std::string_view Piece) const noexcept
                {
                    if (Dst.size() > SymbolDemangler::MaxOutputBytes || Piece.size() > SymbolDemangler::MaxOutputBytes - Dst.size())
                    {
                        return false;
                    }
                    Dst.append(Piece);
                    return true;
                }

                std::optional<std::string> decodeTypeNode(std::size_t Depth, TypeTag* OutTag = nullptr)
                {
                    if (Depth >= SymbolDemangler::MaxRecursionDepth)
                    {
                        return std::nullopt;
                    }
                    const auto Byte = Reader.readByte();
                    if (!Byte)
                    {
                        return std::nullopt;
                    }
                    const auto Tag = static_cast<TypeTag>(*Byte);
                    if (Tag == TypeTag::BackReference)
                    {
                        const auto Ord = Reader.readLeb128();
                        if (!Ord.has_value() || *Ord >= SeenTypes.size())
                        {
                            return std::nullopt;
                        }
                        const auto& Previous = SeenTypes[static_cast<std::size_t>(*Ord)];
                        if (Previous.Text.empty())
                        {
                            return std::nullopt;
                        }
                        if (OutTag)
                        {
                            *OutTag = Previous.Tag;
                        }
                        return Previous.Text;
                    }

                    const std::size_t SlotIndex = SeenTypes.size();
                    SeenTypes.emplace_back();

                    std::string Result;
                    switch (Tag)
                    {
                    case TypeTag::ISize:
                        Result = "isize";
                        break;
                    case TypeTag::USize:
                        Result = "usize";
                        break;
                    case TypeTag::Float32:
                        Result = "f32";
                        break;
                    case TypeTag::Float64:
                        Result = "f64";
                        break;
                    case TypeTag::Bool:
                        Result = "bool";
                        break;
                    case TypeTag::Char:
                        Result = "char";
                        break;
                    case TypeTag::Void:
                        Result = "void";
                        break;
                    case TypeTag::String:
                        Result = "string";
                        break;
                    case TypeTag::MetaType:
                        Result = "type";
                        break;
                    case TypeTag::Pointer:
                    case TypeTag::ConstPointer:
                        {
                            const auto Inner = decodeTypeNode(Depth + 1U);
                            if (!Inner.has_value())
                            {
                                return std::nullopt;
                            }
                            Result = (Tag == TypeTag::ConstPointer ? "*const " : "*") + *Inner;
                            break;
                        }
                    case TypeTag::Reference:
                    case TypeTag::ConstReference:
                        {
                            const auto Inner = decodeTypeNode(Depth + 1U);
                            if (!Inner.has_value())
                            {
                                return std::nullopt;
                            }
                            Result = (Tag == TypeTag::ConstReference ? "&const " : "&") + *Inner;
                            break;
                        }
                    case TypeTag::Slice:
                    case TypeTag::MutSlice:
                        {
                            const auto Inner = decodeTypeNode(Depth + 1U);
                            if (!Inner.has_value())
                            {
                                return std::nullopt;
                            }
                            Result = std::string(Tag == TypeTag::Slice ? "slice[" : "mut_slice[") + *Inner + "]";
                            break;
                        }
                    case TypeTag::Array:
                        {
                            const auto Inner = decodeTypeNode(Depth + 1U);
                            const auto Count = Reader.readLeb128();
                            if (!Inner.has_value() || !Count.has_value())
                            {
                                return std::nullopt;
                            }
                            Result = "array[" + *Inner + ", " + std::to_string(*Count) + "]";
                            break;
                        }
                    case TypeTag::Tuple:
                        {
                            const auto Count = Reader.readLeb128();
                            if (!Count.has_value() || *Count > SymbolDemangler::MaxRecursionDepth)
                            {
                                return std::nullopt;
                            }
                            Result = "tuple[";
                            for (std::uint64_t I = 0; I < *Count; ++I)
                            {
                                if (I > 0U)
                                {
                                    Result.append(", ");
                                }
                                const auto Elem = decodeTypeNode(Depth + 1U);
                                if (!Elem.has_value() || !appendBounded(Result, *Elem))
                                {
                                    return std::nullopt;
                                }
                            }
                            Result.push_back(']');
                            break;
                        }
                    case TypeTag::CodeFragment:
                        {
                            const auto KindName = Reader.readFramedString();
                            if (!KindName.has_value())
                            {
                                return std::nullopt;
                            }
                            Result = "Code[" + *KindName + "]";
                            break;
                        }
                    case TypeTag::Func:
                    case TypeTag::FuncPtr:
                        {
                            const auto Abi = Reader.readFramedString();
                            const auto ParamCount = Reader.readLeb128();
                            if (!Abi.has_value() || !ParamCount.has_value() || *ParamCount > SymbolDemangler::MaxRecursionDepth)
                            {
                                return std::nullopt;
                            }
                            if (!Abi->empty())
                            {
                                Result = "#[abi(\"" + *Abi + "\")] ";
                            }
                            Result.append(Tag == TypeTag::FuncPtr ? "func_ptr(" : "func(");
                            for (std::uint64_t I = 0; I < *ParamCount; ++I)
                            {
                                if (I > 0U)
                                {
                                    Result.append(", ");
                                }
                                const auto Param = decodeTypeNode(Depth + 1U);
                                if (!Param.has_value() || !appendBounded(Result, *Param))
                                {
                                    return std::nullopt;
                                }
                            }
                            const auto IsVar = Reader.readByte();
                            if (!IsVar || *IsVar > 1U)
                            {
                                return std::nullopt;
                            }
                            if (*IsVar != 0U)
                            {
                                if (*ParamCount > 0U)
                                {
                                    Result.append(", ");
                                }
                                Result.append("...");
                            }
                            Result.append(") -> ");
                            const auto Ret = decodeTypeNode(Depth + 1U);
                            if (!Ret.has_value() || !appendBounded(Result, *Ret))
                            {
                                return std::nullopt;
                            }
                            break;
                        }
                    case TypeTag::Nominal:
                        {
                            std::string DummyMod;
                            const auto Decl = decodeDeclChain(DummyMod, Depth + 1U);
                            if (!Decl.has_value())
                            {
                                return std::nullopt;
                            }
                            Result = *Decl;
                            break;
                        }
                    default:
                        {
                            const auto* Integer = core::symbol::findFixedInteger(Tag);
                            if (!Integer)
                            {
                                return std::nullopt;
                            }
                            Result = Integer->Name;
                            break;
                        }
                    }

                    if (Result.size() > SymbolDemangler::MaxOutputBytes || Result.size() > BudgetBytes)
                    {
                        return std::nullopt;
                    }
                    BudgetBytes -= Result.size();
                    if (OutTag)
                    {
                        *OutTag = Tag;
                    }
                    SeenTypes[SlotIndex] = {Tag, Result};
                    return Result;
                }

                std::optional<std::string> decodeDeclChain(std::string& OutModulePath, std::size_t Depth)
                {
                    if (Depth >= SymbolDemangler::MaxRecursionDepth)
                    {
                        return std::nullopt;
                    }
                    const auto ModPath = Reader.readFramedString();
                    const auto LayerCount = Reader.readLeb128();
                    if (!ModPath.has_value() || !LayerCount.has_value() || *LayerCount > SymbolDemangler::MaxRecursionDepth)
                    {
                        return std::nullopt;
                    }
                    OutModulePath = *ModPath;

                    std::string Out;
                    if (Options.IncludeModulePath && !ModPath->empty())
                    {
                        Out = *ModPath;
                    }

                    for (std::uint64_t I = 0; I < *LayerCount; ++I)
                    {
                        const auto KindTag = Reader.readByte();
                        const auto Name = Reader.readFramedString();
                        std::uint64_t PosCount = 0U;
                        const auto LastTokenOrd = decodePositions(&PosCount);
                        if (!KindTag || !core::symbol::isValidDeclTag(*KindTag) || !Name || !LastTokenOrd)
                        {
                            return std::nullopt;
                        }
                        const auto ArgCount = Reader.readLeb128();
                        if (!ArgCount.has_value() || *ArgCount > SymbolDemangler::MaxRecursionDepth)
                        {
                            return std::nullopt;
                        }
                        std::string ArgsText;
                        if (*ArgCount > 0U)
                        {
                            ArgsText.push_back('[');
                            for (std::uint64_t A = 0; A < *ArgCount; ++A)
                            {
                                if (A > 0U)
                                {
                                    ArgsText.append(", ");
                                }
                                const auto Arg = decodeGenericArg(Depth + 1U);
                                if (!Arg.has_value() || !appendBounded(ArgsText, *Arg))
                                {
                                    return std::nullopt;
                                }
                            }
                            ArgsText.push_back(']');
                        }
                        std::uint64_t ForwardModeCount = 0U;
                        if (!decodeForwardModes(&ForwardModeCount))
                        {
                            return std::nullopt;
                        }

                        if (*KindTag == std::to_underlying(DeclTag::HostModule))
                        {
                            if (I != 0U || Name->empty() || *Name != *ModPath || PosCount != 0U || *ArgCount != 0U || ForwardModeCount != 0U)
                            {
                                return std::nullopt;
                            }
                            continue;
                        }
                        if (!Out.empty())
                        {
                            Out.append(".");
                        }
                        if (Name->empty())
                        {
                            Out.append("<anon>");
                        }
                        else if (!appendBounded(Out, *Name))
                        {
                            return std::nullopt;
                        }
                        if (Options.IncludeDeclDisambiguators && *LastTokenOrd > 0U)
                        {
                            Out.append("#");
                            Out.append(std::to_string(*LastTokenOrd));
                        }
                        if (!ArgsText.empty() && !appendBounded(Out, ArgsText))
                        {
                            return std::nullopt;
                        }
                    }

                    return Out;
                }

                std::optional<std::string> decodeGenericArg(std::size_t Depth)
                {
                    if (Depth >= SymbolDemangler::MaxRecursionDepth)
                    {
                        return std::nullopt;
                    }
                    const auto Kind = Reader.readByte();
                    if (!Kind.has_value())
                    {
                        return std::nullopt;
                    }
                    if (*Kind == std::to_underlying(GenericArgTag::Type))
                    {
                        return decodeTypeNode(Depth + 1U);
                    }
                    if (*Kind == std::to_underlying(GenericArgTag::Value))
                    {
                        TypeTag Tag{};
                        if (!decodeTypeNode(Depth + 1U, &Tag))
                        {
                            return std::nullopt;
                        }
                        if (Tag == TypeTag::Nominal)
                        {
                            // Enum constants carry an explicit tag type before their integer payload.
                            if (!decodeTypeNode(Depth + 1U, &Tag) || Tag < TypeTag::I8 || Tag > TypeTag::USize)
                            {
                                return std::nullopt;
                            }
                        }
                        if (Tag == TypeTag::Bool)
                        {
                            const auto B = Reader.readByte();
                            if (!B || *B > 1U)
                            {
                                return std::nullopt;
                            }
                            return *B ? "true" : "false";
                        }
                        if (Tag == TypeTag::String)
                        {
                            const auto S = Reader.readFramedString();
                            return S ? std::optional(core::quotedString(*S)) : std::nullopt;
                        }
                        if (Tag == TypeTag::MetaType)
                        {
                            return decodeTypeNode(Depth + 1U);
                        }
                        std::size_t Width = 0;
                        bool IsSigned = false;
                        if (const auto* Integer = core::symbol::findFixedInteger(Tag))
                        {
                            Width = Integer->BitWidth / 8U;
                            IsSigned = Integer->IsSigned;
                        }
                        else if (Tag == TypeTag::ISize || Tag == TypeTag::USize)
                        {
                            Width = Options.PointerByteWidth;
                            IsSigned = Tag == TypeTag::ISize;
                        }
                        else if (Tag == TypeTag::Char)
                        {
                            Width = 4U;
                        }
                        else
                        {
                            return std::nullopt;
                        }
                        const auto Value = Reader.readLittleEndian(Width);
                        if (!Value)
                        {
                            return std::nullopt;
                        }
                        if (Tag == TypeTag::Char)
                        {
                            const auto CodePoint = static_cast<std::uint32_t>(*Value);
                            if (!core::isUnicodeScalarValue(CodePoint))
                            {
                                return std::nullopt;
                            }
                            if (CodePoint >= 0x20U && CodePoint <= 0x7EU && CodePoint != '\'' && CodePoint != '\\')
                            {
                                return std::string{'\'', static_cast<char>(CodePoint), '\''};
                            }
                            std::string Hex;
                            constexpr char Digits[] = "0123456789ABCDEF";
                            for (int Shift = 28; Shift >= 0; Shift -= 4)
                            {
                                const std::uint32_t Nib = (CodePoint >> Shift) & 0xFU;
                                if (!Hex.empty() || Nib != 0U || Shift == 0)
                                {
                                    Hex.push_back(Digits[Nib]);
                                }
                            }
                            return "'\\u{" + Hex + "}'";
                        }
                        const auto Bits = core::IntegerBits::fromUnsigned(static_cast<std::uint32_t>(Width * 8U), *Value);
                        return Bits ? std::optional(Bits->toDecimalString(IsSigned)) : std::nullopt;
                    }
                    if (*Kind == std::to_underlying(GenericArgTag::Pack))
                    {
                        const auto Count = Reader.readLeb128();
                        if (!Count.has_value() || *Count > SymbolDemangler::MaxRecursionDepth)
                        {
                            return std::nullopt;
                        }
                        std::string Pack = "(";
                        for (std::uint64_t I = 0; I < *Count; ++I)
                        {
                            if (I > 0U)
                            {
                                Pack.append(", ");
                            }
                            const auto Elem = decodeGenericArg(Depth + 1U);
                            if (!Elem.has_value() || !appendBounded(Pack, *Elem))
                            {
                                return std::nullopt;
                            }
                        }
                        Pack.push_back(')');
                        return Pack;
                    }
                    return std::nullopt;
                }

                PayloadReader& Reader;
                const DemangleFormatOptions& Options;
                std::size_t& BudgetBytes;
                struct DecodedType
                {
                        TypeTag Tag{};
                        std::string Text;
                };

                std::vector<DecodedType> SeenTypes;
        };

        std::optional<std::string> synthTagText(std::uint8_t Byte)
        {
            if (!core::symbol::isValidSynthTag(Byte))
            {
                return std::nullopt;
            }
            const auto Tag = static_cast<SynthTag>(Byte);
            if (Tag == SynthTag::None)
            {
                return std::string{};
            }
            const std::string_view Name = core::symbol::synthTagName(Tag);
            if (Name.empty())
            {
                return std::nullopt;
            }
            return "::" + std::string(Name);
        }

        bool decodeCanonicalPayload(DemangledSymbol& Out, std::span<const std::uint8_t> Payload, const DemangleFormatOptions& Options)
        {
            if (Payload.size() > SymbolDemangler::MaxOutputBytes)
            {
                return false;
            }
            std::size_t BudgetBytes = SymbolDemangler::MaxDecodedTypeBytes;
            PayloadReader Reader(Payload);
            auto ReadType = [&]() -> std::optional<std::string>
            {
                const auto Frame = Reader.readFramedBytes();
                if (!Frame)
                {
                    return std::nullopt;
                }
                PayloadReader Sub(*Frame);
                return TypeKeyDecoder(Sub, Options, BudgetBytes).decodeVersionedTypeKey();
            };
            auto ReadDecl = [&]() -> std::optional<std::string>
            {
                const auto Frame = Reader.readFramedBytes();
                if (!Frame)
                {
                    return std::nullopt;
                }
                PayloadReader Sub(*Frame);
                return TypeKeyDecoder(Sub, Options, BudgetBytes).decodeVersionedDeclKey(Out.CanonicalModulePath);
            };
            auto Append = [&](std::string_view Text)
            {
                if (Text.size() > SymbolDemangler::MaxOutputBytes - Out.QualifiedName.size())
                {
                    return false;
                }
                Out.QualifiedName.append(Text);
                return true;
            };
            auto ReadIdentity = [&]()
            {
                const auto Identity = core::symbol::Identity::read(Reader);
                if (!Identity)
                {
                    return false;
                }
                PayloadReader Declaration(Identity->Declaration);
                const auto Name = TypeKeyDecoder(Declaration, Options, BudgetBytes).decodeVersionedDeclKey(Out.CanonicalModulePath);
                PayloadReader Instance(Identity->Instance);
                const auto Args = TypeKeyDecoder(Instance, Options, BudgetBytes).decodeVersionedInstanceKey();
                return Name && Args && Append(*Name) && Append(*Args);
            };

            switch (Out.Kind)
            {
            case DemangledEntityKind::Function:
                {
                    if (!ReadIdentity())
                    {
                        return false;
                    }
                    const auto Depth = Reader.readLeb32();
                    const auto Synth = Reader.readByte();
                    if (!Depth || !Synth)
                    {
                        return false;
                    }
                    const auto Suffix = synthTagText(*Synth);
                    if (!Suffix)
                    {
                        return false;
                    }
                    Out.WrapLayerDepth = *Depth;
                    Out.SynthSuffix = *Suffix;
                    break;
                }
            case DemangledEntityKind::GlobalVar:
                {
                    if (!ReadIdentity())
                    {
                        return false;
                    }
                    const auto HasOrdinal = Reader.readByte();
                    if (!HasOrdinal || (*HasOrdinal != std::to_underlying(GlobalFieldFlag::WholeGlobal) && *HasOrdinal != std::to_underlying(GlobalFieldFlag::DirectField)))
                    {
                        return false;
                    }
                    if (*HasOrdinal == std::to_underlying(GlobalFieldFlag::DirectField))
                    {
                        const auto Field = Reader.readLeb32();
                        if (!Field || *Field == UINT32_MAX || !Append(".field#") || !Append(std::to_string(*Field)))
                        {
                            return false;
                        }
                    }
                    break;
                }
            case DemangledEntityKind::ModuleInit:
                {
                    auto Path = Reader.readFramedString();
                    if (!Path || Path->empty() || !Append(*Path))
                    {
                        return false;
                    }
                    Out.CanonicalModulePath = std::move(*Path);
                    break;
                }
            case DemangledEntityKind::ClassVTable:
            case DemangledEntityKind::InterfaceIndex:
            case DemangledEntityKind::TypeDesc:
            case DemangledEntityKind::RuntimeTypeMetadata:
            case DemangledEntityKind::DropInPlace:
            case DemangledEntityKind::DeleteThunk:
                {
                    const auto Name = ReadType();
                    if (!Name || !Append(*Name))
                    {
                        return false;
                    }
                    break;
                }
            case DemangledEntityKind::InterfaceTable:
            case DemangledEntityKind::ClosureEntry:
            case DemangledEntityKind::InterfaceSlotAdapter:
            case DemangledEntityKind::InterfaceDefaultAdapter:
                {
                    const auto Impl = ReadType();
                    const auto Iface = ReadType();
                    if (!Impl || !Iface || !Append(*Impl) || !Append(" as ") || !Append(*Iface))
                    {
                        return false;
                    }
                    if (Out.Kind == DemangledEntityKind::InterfaceDefaultAdapter)
                    {
                        const auto Origin = ReadType();
                        const auto Method = ReadDecl();
                        if (!Origin || !Method || !Append(" from ") || !Append(*Origin) || !Append("::") || !Append(*Method))
                        {
                            return false;
                        }
                        break;
                    }
                    if (Out.Kind == DemangledEntityKind::InterfaceSlotAdapter)
                    {
                        const auto Slot = Reader.readLeb32();
                        if (!Slot || !Append("#slot") || !Append(std::to_string(*Slot)))
                        {
                            return false;
                        }
                    }
                    break;
                }
            case DemangledEntityKind::FuncDispatchTable:
            case DemangledEntityKind::FuncInvokeThunk:
            case DemangledEntityKind::FuncTakeInvokeThunk:
            case DemangledEntityKind::FuncDestroyThunk:
                {
                    const auto Mode = Reader.readByte();
                    if (!Mode || !core::symbol::isValidDispatchMode(*Mode) || (Out.Kind == DemangledEntityKind::FuncTakeInvokeThunk && *Mode != std::to_underlying(DispatchMode::Closure)))
                    {
                        return false;
                    }
                    if (*Mode == std::to_underlying(DispatchMode::Function))
                    {
                        if (!ReadIdentity())
                        {
                            return false;
                        }
                    }
                    else
                    {
                        const auto Type = ReadType();
                        if (!Type || !Append(*Type))
                        {
                            return false;
                        }
                    }
                    break;
                }
            }
            return Reader.atEnd();
        }

        bool isSymbolChar(char Ch) noexcept
        {
            return (Ch >= 'a' && Ch <= 'z') || (Ch >= 'A' && Ch <= 'Z') || (Ch >= '0' && Ch <= '9') || Ch == '_';
        }
    } // namespace

    std::string SymbolDemangler::format(const DemangledSymbol& Symbol, const DemangleFormatOptions& Options)
    {
        std::string Out;
        if (Options.IncludeEntityPrefix)
        {
            Out.append(core::symbol::describe(Symbol.Kind).Label);
        }
        if (!Symbol.QualifiedName.empty())
        {
            Out.append(Symbol.QualifiedName);
        }
        else if (Symbol.HashHex.has_value())
        {
            Out.append("<hashed ");
            Out.append(Symbol.KindTag);
            Out.push_back(':');
            Out.append(Symbol.HashHex->substr(0U, 16U));
            Out.push_back('>');
        }
        if (Symbol.WrapLayerDepth > 0U)
        {
            Out.append("#wrap");
            Out.append(std::to_string(Symbol.WrapLayerDepth));
        }
        if (Options.IncludeSynthTag && !Symbol.SynthSuffix.empty())
        {
            Out.append(Symbol.SynthSuffix);
        }
        return Out.size() <= MaxOutputBytes ? Out : std::string{};
    }

    std::optional<DemangledSymbol> SymbolDemangler::parse(std::string_view MangledName, const SymbolLookup* Lookup, const DemangleFormatOptions& Options)
    {
        if (Options.PointerByteWidth != 0U && Options.PointerByteWidth != 4U && Options.PointerByteWidth != 8U)
        {
            return std::nullopt;
        }
        std::string_view Work = MangledName;
        if (Options.StripLeadingUnderscore && Work.starts_with('_') && Work.substr(1U).starts_with(core::symbol::Prefix))
        {
            Work.remove_prefix(1U);
        }
        if (!Work.starts_with(core::symbol::Prefix))
        {
            return std::nullopt;
        }
        Work.remove_prefix(core::symbol::Prefix.size());

        const std::size_t FirstUnderscore = Work.find('_');
        if (FirstUnderscore == std::string_view::npos || FirstUnderscore == 0U)
        {
            return std::nullopt;
        }
        const std::string_view Tag = Work.substr(0U, FirstUnderscore);
        const auto Kind = core::symbol::parseKindTag(Tag);
        if (!Kind.has_value())
        {
            return std::nullopt;
        }
        Work.remove_prefix(FirstUnderscore + 1U);

        DemangledSymbol Result;
        Result.Kind = *Kind;
        Result.KindTag = std::string(Tag);

        if (Work.starts_with("h_"))
        {
            Work.remove_prefix(2U);
            if (Work.size() != 64U || !core::fromLowerHex(Work).has_value())
            {
                return std::nullopt;
            }
            Result.IsHashed = true;
            Result.HashHex = std::string(Work);
            if (Lookup != nullptr)
            {
                if (auto Meta = Lookup->lookupByHash(Tag, Work); Meta.has_value())
                {
                    const auto ActualDigest = core::sha256(Meta->CanonicalPayload);
                    if (core::toLowerHex(ActualDigest) == Work)
                    {
                        DemangledSymbol Candidate = Result;
                        if (decodeCanonicalPayload(Candidate, Meta->CanonicalPayload, Options))
                        {
                            Candidate.ResolvedFromMetadata = true;
                            Candidate.Metadata = std::move(*Meta);
                            Result = std::move(Candidate);
                        }
                    }
                }
            }
            Result.Formatted = format(Result, Options);
            return Result.Formatted.empty() ? std::nullopt : std::optional(std::move(Result));
        }

        const std::size_t SecondUnderscore = Work.find('_');
        if (SecondUnderscore == std::string_view::npos || SecondUnderscore == 0U)
        {
            return std::nullopt;
        }
        const std::string_view LenText = Work.substr(0U, SecondUnderscore);
        const auto DeclaredLen = core::parseUnsignedDecimal<std::size_t>(LenText);
        if (!DeclaredLen || *DeclaredLen > core::symbol::InlineLimit || LenText.starts_with('0'))
        {
            return std::nullopt;
        }
        const std::string_view HexPayload = Work.substr(SecondUnderscore + 1U);
        if (HexPayload.size() != *DeclaredLen * 2U)
        {
            return std::nullopt;
        }
        const auto Bytes = core::fromLowerHex(HexPayload);
        if (!Bytes.has_value())
        {
            return std::nullopt;
        }
        if (!decodeCanonicalPayload(Result, *Bytes, Options))
        {
            return std::nullopt;
        }
        Result.Formatted = format(Result, Options);
        return Result.Formatted.empty() ? std::nullopt : std::optional(std::move(Result));
    }

    std::string SymbolDemangler::demangleLine(std::string_view Line, const SymbolLookup* Lookup, const DemangleFormatOptions& Options)
    {
        std::string Out;
        Out.reserve(Line.size());
        std::size_t I = 0;
        while (I < Line.size())
        {
            if (isSymbolChar(Line[I]))
            {
                std::size_t End = I + 1U;
                while (End < Line.size() && isSymbolChar(Line[End]))
                {
                    ++End;
                }
                const std::string_view Token = Line.substr(I, End - I);
                if (const auto Parsed = parse(Token, Lookup, Options); Parsed.has_value())
                {
                    Out.append(Parsed->Formatted);
                }
                else
                {
                    Out.append(Token);
                }
                I = End;
            }
            else
            {
                Out.push_back(Line[I]);
                ++I;
            }
        }
        return Out;
    }
} // namespace ink::toolchain::demangle
