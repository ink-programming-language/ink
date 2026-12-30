#include "ink/toolchain/demangle/symbol_demangler.h"

#include "ink/core/numeric/integer_bits.h"
#include "ink/core/numeric/numeric_literal.h"
#include "ink/core/support/byte_io.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/optional.h"
#include "ink/core/support/quoted_string.h"
#include "ink/core/support/sha256.h"
#include "ink/core/support/symbol_format.h"
#include "ink/core/support/unicode.h"

#include <climits>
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
        constexpr std::string_view AnonymousName = "<anon>";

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
                    INK_RETURN_IF(Reader.readByte() != core::symbol::TypeKeyVersion, std::nullopt);
                    auto Type = decodeTypeNode(0U);
                    INK_RETURN_IF(!Reader.atEnd(), std::nullopt);
                    return Type;
                }

                std::optional<std::string> decodeVersionedDeclKey(std::string& OutModulePath)
                {
                    INK_RETURN_IF(Reader.readByte() != core::symbol::TypeKeyVersion, std::nullopt);
                    INK_TRY_OPTIONAL_ASSIGN(auto Path, decodeDeclChain(OutModulePath, 0U));
                    INK_TRY_OPTIONAL_ASSIGN(const auto& Kind, Reader.readFramedString());
                    INK_RETURN_IF(Kind.empty(), std::nullopt);
                    INK_TRY_OPTIONAL_ASSIGN(const auto& Name, Reader.readFramedString());
                    INK_TRY_OPTIONAL_ASSIGN(const auto Position, decodePositions());
                    INK_TRY_OPTIONAL_ASSIGN(const auto Ordinal, Reader.readLeb32());
                    INK_RETURN_IF(!Reader.atEnd(), std::nullopt);
                    if (!Path.empty())
                    {
                        INK_RETURN_IF(!appendBounded(Path, "."), std::nullopt);
                    }
                    INK_RETURN_IF(!appendBounded(Path, Name.empty() ? AnonymousName : Name), std::nullopt);
                    if (Options.IncludeDeclDisambiguators)
                    {
                        INK_RETURN_IF(!appendBounded(Path, "#" + std::to_string(Position) + "." + std::to_string(Ordinal)), std::nullopt);
                    }
                    return Path;
                }

                std::optional<std::string> decodeVersionedInstanceKey()
                {
                    INK_RETURN_IF(Reader.readByte() != core::symbol::TypeKeyVersion, std::nullopt);
                    INK_TRY_OPTIONAL_ASSIGN(const auto FrameCount, readListCount());
                    std::string Out;
                    for (std::uint64_t I = 0; I < FrameCount; ++I)
                    {
                        INK_TRY_OPTIONAL_ASSIGN(const auto DeclBytes, Reader.readFramedBytes());
                        PayloadReader DeclReader(DeclBytes);
                        TypeKeyDecoder DeclDecoder(DeclReader, Options, BudgetBytes);
                        std::string ModulePath;
                        INK_RETURN_IF(!DeclDecoder.decodeVersionedDeclKey(ModulePath), std::nullopt);
                        INK_TRY_OPTIONAL_ASSIGN(const auto ArgCount, readListCount());
                        if (ArgCount > 0U)
                        {
                            INK_RETURN_IF(!appendBounded(Out, "["), std::nullopt);
                            for (std::uint64_t A = 0; A < ArgCount; ++A)
                            {
                                if (A > 0U)
                                {
                                    INK_RETURN_IF(!appendBounded(Out, ", "), std::nullopt);
                                }
                                INK_TRY_OPTIONAL_ASSIGN(const auto& ArgText, decodeGenericArg(0U));
                                INK_RETURN_IF(!appendBounded(Out, ArgText), std::nullopt);
                            }
                            INK_RETURN_IF(!appendBounded(Out, "]"), std::nullopt);
                        }
                        INK_RETURN_IF(!decodeForwardModes(), std::nullopt);
                    }
                    INK_RETURN_IF(!Reader.atEnd(), std::nullopt);
                    return Out;
                }

            private:
                // Only lists consume one encoded item per count. Array extents and back references use their own bounds.
                std::optional<std::uint64_t> readListCount() noexcept
                {
                    INK_TRY_OPTIONAL_ASSIGN(const auto Count, Reader.readLeb128());
                    INK_RETURN_IF(Count > SymbolDemangler::MaxRecursionDepth, std::nullopt);
                    return Count;
                }

                bool decodeForwardModes(std::uint64_t* OutCount = nullptr)
                {
                    const auto Count = readListCount();
                    INK_RETURN_IF(!Count, false);
                    for (std::uint64_t I = 0; I < *Count; ++I)
                    {
                        const auto Mode = Reader.readByte();
                        INK_RETURN_IF(!Mode || *Mode > std::to_underlying(ForwardModeTag::OwnedRvalue), false);
                    }
                    if (OutCount)
                    {
                        *OutCount = *Count;
                    }
                    return true;
                }

                std::optional<std::uint32_t> decodePositions(std::uint64_t* OutCount = nullptr)
                {
                    INK_TRY_OPTIONAL_ASSIGN(const auto Count, readListCount());
                    std::uint32_t Last = 0U;
                    for (std::uint64_t I = 0; I < Count; ++I)
                    {
                        // A position contains a module path, token ordinal and expansion output ordinal.
                        INK_RETURN_IF(!Reader.readFramedBytes(), std::nullopt);
                        INK_TRY_OPTIONAL_ASSIGN(Last, Reader.readLeb32());
                        INK_RETURN_IF(!Reader.readLeb32(), std::nullopt);
                    }
                    if (OutCount)
                    {
                        *OutCount = Count;
                    }
                    return Last;
                }

                bool appendBounded(std::string& Dst, std::string_view Piece) const noexcept
                {
                    INK_RETURN_IF(Dst.size() > SymbolDemangler::MaxOutputBytes || Piece.size() > SymbolDemangler::MaxOutputBytes - Dst.size(), false);
                    Dst.append(Piece);
                    return true;
                }

                std::optional<std::string> decodeTypeNode(std::size_t Depth, std::size_t* OutSlot = nullptr)
                {
                    INK_RETURN_IF(Depth >= SymbolDemangler::MaxRecursionDepth, std::nullopt);
                    INK_TRY_OPTIONAL_ASSIGN(const auto Byte, Reader.readByte());
                    const auto Tag = static_cast<TypeTag>(Byte);
                    if (Tag == TypeTag::BackReference)
                    {
                        INK_TRY_OPTIONAL_ASSIGN(const auto Ord, Reader.readLeb128());
                        INK_RETURN_IF(Ord >= SeenTypes.size(), std::nullopt);
                        const auto Slot = static_cast<std::size_t>(Ord);
                        const auto& Previous = SeenTypes[Slot];
                        INK_RETURN_IF(Previous.Text.empty(), std::nullopt);
                        if (OutSlot)
                        {
                            *OutSlot = Slot;
                        }
                        return Previous.Text;
                    }

                    const std::size_t SlotIndex = SeenTypes.size();
                    SeenTypes.emplace_back();

                    DecodedType Entry;
                    Entry.Tag = Tag;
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
                            INK_TRY_OPTIONAL_ASSIGN(const auto& Inner, decodeTypeNode(Depth + 1U));
                            Result = (Tag == TypeTag::ConstPointer ? "*const " : "*") + Inner;
                            break;
                        }
                    case TypeTag::Reference:
                    case TypeTag::ConstReference:
                        {
                            INK_TRY_OPTIONAL_ASSIGN(const auto& Inner, decodeTypeNode(Depth + 1U));
                            Result = (Tag == TypeTag::ConstReference ? "&const " : "&") + Inner;
                            break;
                        }
                    case TypeTag::Slice:
                    case TypeTag::MutSlice:
                        {
                            INK_TRY_OPTIONAL_ASSIGN(const auto& Inner, decodeTypeNode(Depth + 1U));
                            Result = std::string(Tag == TypeTag::Slice ? "slice[" : "mut_slice[") + Inner + "]";
                            break;
                        }
                    case TypeTag::Array:
                        {
                            std::size_t ElemSlot = 0U;
                            INK_TRY_OPTIONAL_ASSIGN(const auto& Inner, decodeTypeNode(Depth + 1U, &ElemSlot));
                            INK_TRY_OPTIONAL_ASSIGN(const auto Count, Reader.readLeb128());
                            Entry.ElementSlot = ElemSlot;
                            Entry.ArrayCount = Count;
                            Result = "array[" + Inner + ", " + std::to_string(Count) + "]";
                            break;
                        }
                    case TypeTag::Tuple:
                        {
                            INK_TRY_OPTIONAL_ASSIGN(const auto Count, readListCount());
                            Entry.TupleSlots.reserve(static_cast<std::size_t>(Count));
                            Result = "tuple[";
                            for (std::uint64_t I = 0; I < Count; ++I)
                            {
                                if (I > 0U)
                                {
                                    INK_RETURN_IF(!appendBounded(Result, ", "), std::nullopt);
                                }
                                std::size_t ElemSlot = 0U;
                                INK_TRY_OPTIONAL_ASSIGN(const auto& Elem, decodeTypeNode(Depth + 1U, &ElemSlot));
                                Entry.TupleSlots.push_back(ElemSlot);
                                INK_RETURN_IF(!appendBounded(Result, Elem), std::nullopt);
                            }
                            INK_RETURN_IF(!appendBounded(Result, "]"), std::nullopt);
                            break;
                        }
                    case TypeTag::CodeFragment:
                        {
                            INK_TRY_OPTIONAL_ASSIGN(const auto& KindName, Reader.readFramedString());
                            INK_RETURN_IF(!appendBounded(Result, "Code[") || !appendBounded(Result, KindName) || !appendBounded(Result, "]"), std::nullopt);
                            break;
                        }
                    case TypeTag::Func:
                    case TypeTag::FuncPtr:
                        {
                            INK_TRY_OPTIONAL_ASSIGN(const auto& Abi, Reader.readFramedString());
                            INK_TRY_OPTIONAL_ASSIGN(const auto ParamCount, readListCount());
                            if (!Abi.empty())
                            {
                                INK_RETURN_IF(!appendBounded(Result, "#[abi(\"") || !appendBounded(Result, Abi) || !appendBounded(Result, "\")] "), std::nullopt);
                            }
                            INK_RETURN_IF(!appendBounded(Result, Tag == TypeTag::FuncPtr ? "func_ptr(" : "func("), std::nullopt);
                            for (std::uint64_t I = 0; I < ParamCount; ++I)
                            {
                                if (I > 0U)
                                {
                                    INK_RETURN_IF(!appendBounded(Result, ", "), std::nullopt);
                                }
                                INK_TRY_OPTIONAL_ASSIGN(const auto& Param, decodeTypeNode(Depth + 1U));
                                INK_RETURN_IF(!appendBounded(Result, Param), std::nullopt);
                            }
                            INK_TRY_OPTIONAL_ASSIGN(const auto IsVar, Reader.readByte());
                            INK_RETURN_IF(IsVar > 1U, std::nullopt);
                            if (IsVar != 0U)
                            {
                                if (ParamCount > 0U)
                                {
                                    INK_RETURN_IF(!appendBounded(Result, ", "), std::nullopt);
                                }
                                INK_RETURN_IF(!appendBounded(Result, "..."), std::nullopt);
                            }
                            INK_RETURN_IF(!appendBounded(Result, ") -> "), std::nullopt);
                            INK_TRY_OPTIONAL_ASSIGN(const auto& Ret, decodeTypeNode(Depth + 1U));
                            INK_RETURN_IF(!appendBounded(Result, Ret), std::nullopt);
                            break;
                        }
                    case TypeTag::Nominal:
                        {
                            std::string DummyMod;
                            INK_TRY_OPTIONAL_ASSIGN(Result, decodeDeclChain(DummyMod, Depth + 1U, &Entry.NominalDeclTag));
                            break;
                        }
                    default:
                        {
                            const auto* Integer = core::symbol::findFixedInteger(Tag);
                            INK_RETURN_IF(!Integer, std::nullopt);
                            Result = Integer->Name;
                            break;
                        }
                    }

                    INK_RETURN_IF(Result.size() > SymbolDemangler::MaxOutputBytes || Result.size() > BudgetBytes, std::nullopt);
                    BudgetBytes -= Result.size();
                    if (OutSlot)
                    {
                        *OutSlot = SlotIndex;
                    }
                    Entry.Text = Result;
                    SeenTypes[SlotIndex] = std::move(Entry);
                    return Result;
                }

                std::optional<std::string> decodeDeclChain(std::string& OutModulePath, std::size_t Depth, DeclTag* OutLeafTag = nullptr)
                {
                    INK_RETURN_IF(Depth >= SymbolDemangler::MaxRecursionDepth, std::nullopt);
                    INK_TRY_OPTIONAL_ASSIGN(const auto& ModPath, Reader.readFramedString());
                    INK_TRY_OPTIONAL_ASSIGN(const auto LayerCount, readListCount());
                    OutModulePath = ModPath;

                    std::string Out;
                    if (Options.IncludeModulePath && !ModPath.empty())
                    {
                        INK_RETURN_IF(!appendBounded(Out, ModPath), std::nullopt);
                    }

                    DeclTag LeafTag = DeclTag::Struct;
                    for (std::uint64_t I = 0; I < LayerCount; ++I)
                    {
                        INK_TRY_OPTIONAL_ASSIGN(const auto KindTag, Reader.readByte());
                        INK_RETURN_IF(!core::symbol::isValidDeclTag(KindTag), std::nullopt);
                        LeafTag = static_cast<DeclTag>(KindTag);
                        INK_TRY_OPTIONAL_ASSIGN(const auto& Name, Reader.readFramedString());
                        std::uint64_t PosCount = 0U;
                        INK_TRY_OPTIONAL_ASSIGN(const auto LastTokenOrd, decodePositions(&PosCount));
                        INK_TRY_OPTIONAL_ASSIGN(const auto ArgCount, readListCount());
                        std::string ArgsText;
                        if (ArgCount > 0U)
                        {
                            INK_RETURN_IF(!appendBounded(ArgsText, "["), std::nullopt);
                            for (std::uint64_t A = 0; A < ArgCount; ++A)
                            {
                                if (A > 0U)
                                {
                                    INK_RETURN_IF(!appendBounded(ArgsText, ", "), std::nullopt);
                                }
                                INK_TRY_OPTIONAL_ASSIGN(const auto& Arg, decodeGenericArg(Depth + 1U));
                                INK_RETURN_IF(!appendBounded(ArgsText, Arg), std::nullopt);
                            }
                            INK_RETURN_IF(!appendBounded(ArgsText, "]"), std::nullopt);
                        }
                        std::uint64_t ForwardModeCount = 0U;
                        INK_RETURN_IF(!decodeForwardModes(&ForwardModeCount), std::nullopt);

                        if (KindTag == std::to_underlying(DeclTag::HostModule))
                        {
                            INK_RETURN_IF(I != 0U || Name.empty() || Name != ModPath || PosCount != 0U || ArgCount != 0U || ForwardModeCount != 0U, std::nullopt);
                            continue;
                        }
                        if (!Out.empty())
                        {
                            INK_RETURN_IF(!appendBounded(Out, "."), std::nullopt);
                        }
                        INK_RETURN_IF(!appendBounded(Out, Name.empty() ? AnonymousName : Name), std::nullopt);
                        if (Options.IncludeDeclDisambiguators && LastTokenOrd > 0U)
                        {
                            INK_RETURN_IF(!appendBounded(Out, "#" + std::to_string(LastTokenOrd)), std::nullopt);
                        }
                        INK_RETURN_IF(!ArgsText.empty() && !appendBounded(Out, ArgsText), std::nullopt);
                    }

                    if (OutLeafTag)
                    {
                        *OutLeafTag = LeafTag;
                    }
                    return Out;
                }

                std::optional<std::string> decodeConstValuePayload(std::size_t TypeSlot, std::size_t Depth)
                {
                    INK_RETURN_IF(Depth >= SymbolDemangler::MaxRecursionDepth || TypeSlot >= SeenTypes.size(), std::nullopt);
                    TypeTag Tag = SeenTypes[TypeSlot].Tag;
                    if (Tag == TypeTag::Nominal)
                    {
                        // In v3 type keys, enum values carry an explicit integer tag type before their discriminant payload.
                        // Struct const values omit field type descriptors on the wire and cannot be decoded without schema metadata.
                        INK_RETURN_IF(SeenTypes[TypeSlot].NominalDeclTag != DeclTag::Enum, std::nullopt);
                        std::size_t TagSlot = 0U;
                        INK_RETURN_IF(!decodeTypeNode(Depth + 1U, &TagSlot), std::nullopt);
                        Tag = SeenTypes[TagSlot].Tag;
                        INK_RETURN_IF(!core::symbol::findFixedInteger(Tag) && Tag != TypeTag::ISize && Tag != TypeTag::USize, std::nullopt);
                    }
                    if (Tag == TypeTag::Array)
                    {
                        const std::size_t ElemSlot = SeenTypes[TypeSlot].ElementSlot;
                        const std::uint64_t ExpectedCount = SeenTypes[TypeSlot].ArrayCount;
                        INK_TRY_OPTIONAL_ASSIGN(const auto Count, readListCount());
                        INK_RETURN_IF(Count != ExpectedCount, std::nullopt);
                        std::string Out = "[";
                        for (std::uint64_t I = 0; I < Count; ++I)
                        {
                            if (I > 0U)
                            {
                                INK_RETURN_IF(!appendBounded(Out, ", "), std::nullopt);
                            }
                            INK_TRY_OPTIONAL_ASSIGN(const auto& Elem, decodeConstValuePayload(ElemSlot, Depth + 1U));
                            INK_RETURN_IF(!appendBounded(Out, Elem), std::nullopt);
                        }
                        INK_RETURN_IF(!appendBounded(Out, "]"), std::nullopt);
                        return Out;
                    }
                    if (Tag == TypeTag::Tuple)
                    {
                        const std::vector<std::size_t> ElemSlots = SeenTypes[TypeSlot].TupleSlots;
                        INK_TRY_OPTIONAL_ASSIGN(const auto Count, readListCount());
                        INK_RETURN_IF(Count != ElemSlots.size(), std::nullopt);
                        std::string Out = "(";
                        for (std::size_t I = 0; I < ElemSlots.size(); ++I)
                        {
                            if (I > 0U)
                            {
                                INK_RETURN_IF(!appendBounded(Out, ", "), std::nullopt);
                            }
                            INK_TRY_OPTIONAL_ASSIGN(const auto& Elem, decodeConstValuePayload(ElemSlots[I], Depth + 1U));
                            INK_RETURN_IF(!appendBounded(Out, Elem), std::nullopt);
                        }
                        INK_RETURN_IF(!appendBounded(Out, ")"), std::nullopt);
                        return Out;
                    }
                    if (Tag == TypeTag::Bool)
                    {
                        INK_TRY_OPTIONAL_ASSIGN(const auto B, Reader.readByte());
                        INK_RETURN_IF(B > 1U, std::nullopt);
                        return B ? "true" : "false";
                    }
                    if (Tag == TypeTag::String)
                    {
                        INK_TRY_OPTIONAL_ASSIGN(const auto& Text, Reader.readFramedString());
                        return core::quotedString(Text);
                    }
                    INK_RETURN_IF(Tag == TypeTag::MetaType, decodeTypeNode(Depth + 1U));
                    std::size_t Width = 0;
                    bool IsSigned = false;
                    if (const auto* Integer = core::symbol::findFixedInteger(Tag))
                    {
                        Width = Integer->BitWidth / CHAR_BIT;
                        IsSigned = Integer->IsSigned;
                    }
                    else if (Tag == TypeTag::ISize || Tag == TypeTag::USize)
                    {
                        Width = Options.PointerByteWidth;
                        IsSigned = Tag == TypeTag::ISize;
                    }
                    else if (Tag == TypeTag::Char)
                    {
                        Width = sizeof(std::uint32_t);
                    }
                    else
                    {
                        return std::nullopt;
                    }
                    INK_TRY_OPTIONAL_ASSIGN(const auto Value, Reader.readLittleEndian(Width));
                    if (Tag == TypeTag::Char)
                    {
                        const auto CodePoint = static_cast<std::uint32_t>(Value);
                        INK_RETURN_IF(!core::isUnicodeScalarValue(CodePoint), std::nullopt);
                        return core::quotedCharacter(CodePoint);
                    }
                    INK_TRY_OPTIONAL_ASSIGN(const auto& Bits, core::IntegerBits::fromUnsigned(static_cast<std::uint32_t>(Width * CHAR_BIT), Value));
                    return Bits.toDecimalString(IsSigned);
                }

                std::optional<std::string> decodeGenericArg(std::size_t Depth, bool AllowPack = true)
                {
                    INK_RETURN_IF(Depth >= SymbolDemangler::MaxRecursionDepth, std::nullopt);
                    INK_TRY_OPTIONAL_ASSIGN(const auto Kind, Reader.readByte());
                    INK_RETURN_IF(Kind == std::to_underlying(GenericArgTag::Type), decodeTypeNode(Depth + 1U));
                    if (Kind == std::to_underlying(GenericArgTag::Value))
                    {
                        std::size_t TypeSlot = 0U;
                        INK_RETURN_IF(!decodeTypeNode(Depth + 1U, &TypeSlot), std::nullopt);
                        return decodeConstValuePayload(TypeSlot, Depth + 1U);
                    }
                    if (Kind == std::to_underlying(GenericArgTag::Pack))
                    {
                        INK_RETURN_IF(!AllowPack, std::nullopt);
                        INK_TRY_OPTIONAL_ASSIGN(const auto Count, readListCount());
                        std::string Pack = "(";
                        for (std::uint64_t I = 0; I < Count; ++I)
                        {
                            if (I > 0U)
                            {
                                Pack.append(", ");
                            }
                            INK_TRY_OPTIONAL_ASSIGN(const auto& Elem, decodeGenericArg(Depth + 1U, false));
                            INK_RETURN_IF(!appendBounded(Pack, Elem), std::nullopt);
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
                        std::size_t ElementSlot = 0U;
                        std::uint64_t ArrayCount = 0U;
                        std::vector<std::size_t> TupleSlots;
                        DeclTag NominalDeclTag = DeclTag::Struct;
                };

                std::vector<DecodedType> SeenTypes;
        };

        std::optional<std::string> synthTagText(std::uint8_t Byte)
        {
            INK_RETURN_IF(!core::symbol::isValidSynthTag(Byte), std::nullopt);
            const auto Tag = static_cast<SynthTag>(Byte);
            INK_RETURN_IF(Tag == SynthTag::None, std::string{});
            const std::string_view Name = core::symbol::synthTagName(Tag);
            INK_RETURN_IF(Name.empty(), std::nullopt);
            return "::" + std::string(Name);
        }

        bool decodeCanonicalPayload(DemangledSymbol& Out, std::span<const std::uint8_t> Payload, const DemangleFormatOptions& Options)
        {
            INK_RETURN_IF(Payload.size() > SymbolDemangler::MaxOutputBytes, false);
            std::size_t BudgetBytes = SymbolDemangler::MaxDecodedTypeBytes;
            PayloadReader Reader(Payload);
            auto ReadType = [&]() -> std::optional<std::string>
            {
                INK_TRY_OPTIONAL_ASSIGN(const auto Frame, Reader.readFramedBytes());
                PayloadReader Sub(Frame);
                return TypeKeyDecoder(Sub, Options, BudgetBytes).decodeVersionedTypeKey();
            };
            auto ReadDecl = [&]() -> std::optional<std::string>
            {
                INK_TRY_OPTIONAL_ASSIGN(const auto Frame, Reader.readFramedBytes());
                PayloadReader Sub(Frame);
                return TypeKeyDecoder(Sub, Options, BudgetBytes).decodeVersionedDeclKey(Out.CanonicalModulePath);
            };
            auto Append = [&](std::string_view Text)
            {
                INK_RETURN_IF(Text.size() > SymbolDemangler::MaxOutputBytes - Out.QualifiedName.size(), false);
                Out.QualifiedName.append(Text);
                return true;
            };
            auto ReadIdentity = [&]()
            {
                const auto Identity = core::symbol::Identity::read(Reader);
                INK_RETURN_IF(!Identity, false);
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
                    INK_RETURN_IF(!ReadIdentity(), false);
                    const auto Depth = Reader.readLeb32();
                    const auto Synth = Reader.readByte();
                    INK_RETURN_IF(!Depth || !Synth, false);
                    const auto Suffix = synthTagText(*Synth);
                    INK_RETURN_IF(!Suffix, false);
                    Out.WrapLayerDepth = *Depth;
                    Out.SynthSuffix = *Suffix;
                    break;
                }
            case DemangledEntityKind::GlobalVar:
                {
                    INK_RETURN_IF(!ReadIdentity(), false);
                    const auto HasOrdinal = Reader.readByte();
                    INK_RETURN_IF(!HasOrdinal || (*HasOrdinal != std::to_underlying(GlobalFieldFlag::WholeGlobal) && *HasOrdinal != std::to_underlying(GlobalFieldFlag::DirectField)), false);
                    if (*HasOrdinal == std::to_underlying(GlobalFieldFlag::DirectField))
                    {
                        const auto Field = Reader.readLeb32();
                        INK_RETURN_IF(!Field || *Field == UINT32_MAX || !Append(".field#") || !Append(std::to_string(*Field)), false);
                    }
                    break;
                }
            case DemangledEntityKind::ModuleInit:
                {
                    auto Path = Reader.readFramedString();
                    INK_RETURN_IF(!Path || Path->empty() || !Append(*Path), false);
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
                    INK_RETURN_IF(!Name || !Append(*Name), false);
                    break;
                }
            case DemangledEntityKind::InterfaceTable:
            case DemangledEntityKind::ClosureEntry:
            case DemangledEntityKind::InterfaceSlotAdapter:
            case DemangledEntityKind::InterfaceDefaultAdapter:
                {
                    const auto Impl = ReadType();
                    const auto Iface = ReadType();
                    INK_RETURN_IF(!Impl || !Iface || !Append(*Impl) || !Append(" as ") || !Append(*Iface), false);
                    if (Out.Kind == DemangledEntityKind::InterfaceDefaultAdapter)
                    {
                        const auto Origin = ReadType();
                        const auto Method = ReadDecl();
                        INK_RETURN_IF(!Origin || !Method || !Append(" from ") || !Append(*Origin) || !Append("::") || !Append(*Method), false);
                        break;
                    }
                    if (Out.Kind == DemangledEntityKind::InterfaceSlotAdapter)
                    {
                        const auto Slot = Reader.readLeb32();
                        INK_RETURN_IF(!Slot || !Append("#slot") || !Append(std::to_string(*Slot)), false);
                    }
                    break;
                }
            case DemangledEntityKind::FuncDispatchTable:
            case DemangledEntityKind::FuncInvokeThunk:
            case DemangledEntityKind::FuncTakeInvokeThunk:
            case DemangledEntityKind::FuncDestroyThunk:
                {
                    const auto Mode = Reader.readByte();
                    INK_RETURN_IF(!Mode || !core::symbol::isValidDispatchMode(*Mode) || (Out.Kind == DemangledEntityKind::FuncTakeInvokeThunk && *Mode != std::to_underlying(DispatchMode::Closure)), false);
                    if (*Mode == std::to_underlying(DispatchMode::Function))
                    {
                        INK_RETURN_IF(!ReadIdentity(), false);
                    }
                    else
                    {
                        const auto Type = ReadType();
                        INK_RETURN_IF(!Type || !Append(*Type), false);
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
            constexpr std::size_t HashPreviewLength = 16U;
            Out.append(Symbol.HashHex->substr(0U, HashPreviewLength));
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
        INK_RETURN_IF(Out.size() > MaxOutputBytes, {});
        return Out;
    }

    std::optional<DemangledSymbol> SymbolDemangler::parse(std::string_view MangledName, const SymbolLookup* Lookup, const DemangleFormatOptions& Options)
    {
        INK_RETURN_IF(Options.PointerByteWidth != 0U && Options.PointerByteWidth != sizeof(std::uint32_t) && Options.PointerByteWidth != sizeof(std::uint64_t), std::nullopt);
        std::string_view Work = MangledName;
        if (Options.StripLeadingUnderscore && Work.starts_with('_') && Work.substr(1U).starts_with(core::symbol::Prefix))
        {
            Work.remove_prefix(1U);
        }
        INK_RETURN_IF(!Work.starts_with(core::symbol::Prefix), std::nullopt);
        Work.remove_prefix(core::symbol::Prefix.size());

        const std::size_t FirstUnderscore = Work.find('_');
        INK_RETURN_IF(FirstUnderscore == std::string_view::npos || FirstUnderscore == 0U, std::nullopt);
        const std::string_view Tag = Work.substr(0U, FirstUnderscore);
        INK_TRY_OPTIONAL_ASSIGN(const auto Kind, core::symbol::parseKindTag(Tag));
        Work.remove_prefix(FirstUnderscore + 1U);

        DemangledSymbol Result;
        Result.Kind = Kind;
        Result.KindTag = std::string(Tag);

        if (Work.starts_with(core::symbol::HashPrefix))
        {
            Work.remove_prefix(core::symbol::HashPrefix.size());
            INK_RETURN_IF(Work.size() != core::Sha256HexLength || !core::fromLowerHex(Work).has_value(), std::nullopt);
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
        }
        else
        {
            const std::size_t SecondUnderscore = Work.find('_');
            INK_RETURN_IF(SecondUnderscore == std::string_view::npos || SecondUnderscore == 0U, std::nullopt);
            const std::string_view LenText = Work.substr(0U, SecondUnderscore);
            const auto DeclaredLen = core::parseUnsignedDecimal<std::size_t>(LenText);
            INK_RETURN_IF(!DeclaredLen || *DeclaredLen > core::symbol::InlineLimit || LenText.starts_with('0'), std::nullopt);
            const std::string_view HexPayload = Work.substr(SecondUnderscore + 1U);
            INK_RETURN_IF(HexPayload.size() != *DeclaredLen * core::HexDigitsPerByte, std::nullopt);
            INK_TRY_OPTIONAL_ASSIGN(const auto& Bytes, core::fromLowerHex(HexPayload));
            INK_RETURN_IF(!decodeCanonicalPayload(Result, Bytes, Options), std::nullopt);
        }
        Result.Formatted = format(Result, Options);
        INK_RETURN_IF(Result.Formatted.empty(), std::nullopt);
        return Result;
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
