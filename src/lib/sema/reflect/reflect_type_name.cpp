#include "reflect_type_name.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/hash.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/unicode.h"
#include "ink/frontend/ast/ast_common.h"
#include "ink/frontend/tokenizer/token.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/well_known_items.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ink::sema
{
    namespace
    {
        struct TypeNameKey
        {
                hir::TypeId Type;
                bool OmitOuterModule = false;

                bool operator==(const TypeNameKey&) const noexcept = default;
        };

        struct TypeNameKeyHash
        {
                std::size_t operator()(const TypeNameKey& Key) const noexcept
                {
                    return core::hashCombine(Key.Type.Index, Key.OmitOuterModule ? 1U : 0U);
                }
        };

        struct ValueNameKey
        {
                const ComptimeValue* Val = nullptr;
                hir::TypeId LogicalType;

                bool operator==(const ValueNameKey&) const noexcept = default;
        };

        struct ValueNameKeyHash
        {
                std::size_t operator()(const ValueNameKey& Key) const noexcept
                {
                    return core::hashCombine(reinterpret_cast<std::uintptr_t>(Key.Val), Key.LogicalType.Index);
                }
        };

        std::string escapeReflectCharOrString(std::string_view Bytes, char Quote)
        {
            static constexpr char UpperHex[] = "0123456789ABCDEF";
            const auto AppendHexEsc = [](std::string& Out, std::uint32_t CodePoint)
            {
                Out.append("\\x");
                Out.push_back(UpperHex[(CodePoint >> 4U) & 0xFU]);
                Out.push_back(UpperHex[CodePoint & 0xFU]);
            };
            std::string Out;
            Out.reserve(Bytes.size() + 2U);
            Out.push_back(Quote);
            for (std::size_t Pos = 0U; Pos < Bytes.size();)
            {
                const unsigned char Lead = static_cast<unsigned char>(Bytes[Pos]);
                if (Lead < 0x80U)
                {
                    if (Lead == '\\')
                    {
                        Out.append("\\\\");
                    }
                    else if (Lead == static_cast<unsigned char>(Quote))
                    {
                        Out.push_back('\\');
                        Out.push_back(Quote);
                    }
                    else if (Lead <= 0x1FU || Lead == 0x7FU)
                    {
                        AppendHexEsc(Out, Lead);
                    }
                    else
                    {
                        Out.push_back(static_cast<char>(Lead));
                    }
                    ++Pos;
                    continue;
                }
                // Decode UTF-8 multi-byte scalar to escape C1 control characters U+0080..U+009F as \xHH.
                std::size_t SeqLen = 1U;
                std::uint32_t Cp = Lead;
                if ((Lead & 0xE0U) == 0xC0U && Pos + 1U < Bytes.size())
                {
                    SeqLen = 2U;
                    Cp = ((static_cast<std::uint32_t>(Lead & 0x1FU)) << 6U) | static_cast<std::uint32_t>(static_cast<unsigned char>(Bytes[Pos + 1U]) & 0x3FU);
                }
                else if ((Lead & 0xF0U) == 0xE0U && Pos + 2U < Bytes.size())
                {
                    SeqLen = 3U;
                    Cp = ((static_cast<std::uint32_t>(Lead & 0x0FU)) << 12U) | ((static_cast<std::uint32_t>(static_cast<unsigned char>(Bytes[Pos + 1U]) & 0x3FU)) << 6U) | static_cast<std::uint32_t>(static_cast<unsigned char>(Bytes[Pos + 2U]) & 0x3FU);
                }
                else if ((Lead & 0xF8U) == 0xF0U && Pos + 3U < Bytes.size())
                {
                    SeqLen = 4U;
                    Cp = ((static_cast<std::uint32_t>(Lead & 0x07U)) << 18U) | ((static_cast<std::uint32_t>(static_cast<unsigned char>(Bytes[Pos + 1U]) & 0x3FU)) << 12U) | ((static_cast<std::uint32_t>(static_cast<unsigned char>(Bytes[Pos + 2U]) & 0x3FU)) << 6U) | static_cast<std::uint32_t>(static_cast<unsigned char>(Bytes[Pos + 3U]) & 0x3FU);
                }
                if (Cp >= 0x80U && Cp <= 0x9FU)
                {
                    AppendHexEsc(Out, Cp);
                }
                else
                {
                    Out.append(Bytes.substr(Pos, SeqLen));
                }
                Pos += SeqLen;
            }
            Out.push_back(Quote);
            return Out;
        }

        std::string formatCharScalar(char32_t CodePoint)
        {
            std::string Utf8;
            core::appendUtf8(Utf8, CodePoint);
            return escapeReflectCharOrString(Utf8, '\'');
        }

        void flattenGenericArgs(std::span<const hir::GenericArg> Args, std::vector<hir::GenericArg>& Out)
        {
            for (const hir::GenericArg& Arg : Args)
            {
                if (Arg.isPack())
                {
                    flattenGenericArgs(Arg.packElements(), Out);
                }
                else
                {
                    Out.push_back(Arg);
                }
            }
        }

        bool isPreludeOmittedBuiltinNominal(const SemaSession& Session, hir::DefId Def) noexcept
        {
            const auto WK = Session.wellKnownItems().identify(Def);
            if (!WK.has_value())
            {
                return false;
            }
            switch (*WK)
            {
            case WellKnownItemKind::SliceType:
            case WellKnownItemKind::MutSliceType:
            case WellKnownItemKind::StringType:
                return true;
            default:
                return false;
            }
        }

        struct DeclChainLayer
        {
                const SemDeclHeader* Header = nullptr;
                const hir::MonomorphKey* Instance = nullptr;
                hir::TypeId ExtendTargetType;
                bool ExtendSameModule = false;
        };

        std::vector<DeclChainLayer> buildDeclChainLayers(const SemaSession& Session, hir::DefId LeafDef, const hir::MonomorphKey* LeafInstance)
        {
            std::vector<const SemDeclHeader*> Headers;
            std::unordered_set<std::uint64_t> Seen;
            for (hir::DefId Cur = LeafDef; Cur.valid();)
            {
                if (!Seen.insert(Cur.packed()).second)
                {
                    break;
                }
                const SemDeclHeader* H = Session.findLoadedDeclHeader(Cur);
                if (!H || H->Kind == SemDeclKind::Module)
                {
                    break;
                }
                Headers.push_back(H);
                if (!H->OwnerDef.valid())
                {
                    break;
                }
                const auto* Mod = Session.getModule(ModuleId{Cur.ModuleIndex});
                if (Mod && H->OwnerDef == Mod->moduleDef())
                {
                    break;
                }
                Cur = H->OwnerDef;
            }
            std::reverse(Headers.begin(), Headers.end());

            std::unordered_map<std::uint64_t, const hir::MonomorphKey*> InstByDef;
            for (const hir::MonomorphKey* K = LeafInstance; K != nullptr; K = K->ParentInstance)
            {
                InstByDef[K->TemplateDef.packed()] = K;
            }

            std::vector<DeclChainLayer> Layers;
            Layers.reserve(Headers.size());
            for (const SemDeclHeader* H : Headers)
            {
                DeclChainLayer Layer;
                Layer.Header = H;
                if (const auto It = InstByDef.find(H->Def.packed()); It != InstByDef.end())
                {
                    Layer.Instance = It->second;
                }
                if (H->Kind == SemDeclKind::Extend)
                {
                    if (Layer.Instance != nullptr)
                    {
                        if (const auto* Cont = Session.findExpandedContainer(H->Def, Layer.Instance); Cont != nullptr)
                        {
                            Layer.ExtendTargetType = Session.nameResolver().scope(Cont->ContainerScope).BoundSelfType;
                        }
                    }
                    if (!Layer.ExtendTargetType.valid())
                    {
                        if (const auto* Ext = Session.findValidatedExtend(H->Def); Ext != nullptr && Ext->ConcreteTargetType.valid())
                        {
                            Layer.ExtendTargetType = Ext->ConcreteTargetType;
                        }
                    }
                    if (Layer.ExtendTargetType.valid())
                    {
                        const auto& TargetInfo = Session.typeTable().get(Layer.ExtendTargetType);
                        Layer.ExtendSameModule = TargetInfo.NominalDef.valid() && TargetInfo.NominalDef.ModuleIndex == H->Def.ModuleIndex;
                    }
                }
                Layers.push_back(Layer);
            }
            return Layers;
        }

        constexpr std::string_view AbiPrefix = "#[abi(\"";
        constexpr std::string_view AbiSuffix = "\")] ";

        // Single-source formatter parameterized over CountingSink (DAG post-order length check) and StringSink (string emission).
        class ReflectTypeNameFormatter final
        {
            public:
                ReflectTypeNameFormatter(const SemaSession& Session, std::uint64_t Limit) noexcept
                    : Session(Session),
                      Limit(Limit)
                {
                }

                std::optional<std::uint64_t> measureType(hir::TypeId RootType, bool OmitOuterModule = false)
                {
                    struct Frame
                    {
                            bool IsValue = false;
                            TypeNameKey TKey;
                            ValueNameKey VKey;
                            bool Expanded = false;
                    };

                    std::vector<Frame> Stack;
                    Stack.push_back({false, TypeNameKey{RootType, OmitOuterModule}, {}, false});

                    while (!Stack.empty())
                    {
                        Frame Cur = Stack.back();
                        Stack.pop_back();

                        if (!Cur.IsValue)
                        {
                            if (TypeLenMemo.contains(Cur.TKey))
                            {
                                continue;
                            }
                            if (!Cur.Expanded)
                            {
                                Stack.push_back({false, Cur.TKey, {}, true});
                                pushTypeChildren(Cur.TKey, Stack);
                                continue;
                            }
                            CountingSink Sink(*this);
                            if (!formatType(Cur.TKey, Sink))
                            {
                                return std::nullopt;
                            }
                            TypeLenMemo[Cur.TKey] = Sink.Length;
                        }
                        else
                        {
                            if (ValLenMemo.contains(Cur.VKey))
                            {
                                continue;
                            }
                            if (!Cur.Expanded)
                            {
                                Stack.push_back({true, {}, Cur.VKey, true});
                                pushValueChildren(Cur.VKey, Stack);
                                continue;
                            }
                            CountingSink Sink(*this);
                            if (!formatValue(Cur.VKey, Sink))
                            {
                                return std::nullopt;
                            }
                            ValLenMemo[Cur.VKey] = Sink.Length;
                        }
                    }
                    const auto It = TypeLenMemo.find(TypeNameKey{RootType, OmitOuterModule});
                    return It != TypeLenMemo.end() ? std::optional<std::uint64_t>{It->second} : std::nullopt;
                }

                std::string emitType(hir::TypeId RootType, std::uint64_t MeasuredLen, bool OmitOuterModule = false) const
                {
                    std::string Out;
                    Out.reserve(static_cast<std::size_t>(MeasuredLen));
                    StringSink Sink(*this, Out);
                    static_cast<void>(formatType(TypeNameKey{RootType, OmitOuterModule}, Sink));
                    return Out;
                }

            private:
                struct CountingSink
                {
                        const ReflectTypeNameFormatter& Owner;
                        std::uint64_t Length = 0U;

                        explicit CountingSink(const ReflectTypeNameFormatter& Owner) noexcept
                            : Owner(Owner)
                        {
                        }

                        bool addLen(std::uint64_t Delta) noexcept
                        {
                            if (Delta > Owner.Limit || Length > Owner.Limit - Delta)
                            {
                                return false;
                            }
                            Length += Delta;
                            return true;
                        }

                        bool addRepeated(std::uint64_t Count, std::uint64_t Unit) noexcept
                        {
                            if (Count == 0U || Unit == 0U)
                            {
                                return true;
                            }
                            if (Unit > Owner.Limit / Count)
                            {
                                return false;
                            }
                            return addLen(Count * Unit);
                        }

                        bool writeText(std::string_view Text) noexcept
                        {
                            return addLen(Text.size());
                        }

                        bool writeChar(char) noexcept
                        {
                            return addLen(1U);
                        }

                        bool writeTypeRef(const TypeNameKey& Key) noexcept
                        {
                            const auto It = Owner.TypeLenMemo.find(Key);
                            return It != Owner.TypeLenMemo.end() && addLen(It->second);
                        }

                        bool writeValueRef(const ValueNameKey& Key) noexcept
                        {
                            const auto It = Owner.ValLenMemo.find(Key);
                            return It != Owner.ValLenMemo.end() && addLen(It->second);
                        }

                        bool writeRepeatedArrayValue(const ComptimeValue& RepeatElem, hir::TypeId ElemType, std::uint64_t Count) noexcept
                        {
                            if (Count > 1U && !addRepeated(Count - 1U, 2U))
                            {
                                return false;
                            }
                            const auto It = Owner.ValLenMemo.find(ValueNameKey{&RepeatElem, ElemType});
                            return It != Owner.ValLenMemo.end() && addRepeated(Count, It->second);
                        }
                };

                struct StringSink
                {
                        const ReflectTypeNameFormatter& Owner;
                        std::string& Out;

                        StringSink(const ReflectTypeNameFormatter& Owner, std::string& Out) noexcept
                            : Owner(Owner),
                              Out(Out)
                        {
                        }

                        bool writeText(std::string_view Text)
                        {
                            Out.append(Text);
                            return true;
                        }

                        bool writeChar(char Ch)
                        {
                            Out.push_back(Ch);
                            return true;
                        }

                        bool writeTypeRef(const TypeNameKey& Key)
                        {
                            return Owner.formatType(Key, *this);
                        }

                        bool writeValueRef(const ValueNameKey& Key)
                        {
                            return Owner.formatValue(Key, *this);
                        }

                        bool writeRepeatedArrayValue(const ComptimeValue& RepeatElem, hir::TypeId ElemType, std::uint64_t Count)
                        {
                            for (std::uint64_t I = 0U; I < Count; ++I)
                            {
                                if (I > 0U)
                                {
                                    Out.append(", ");
                                }
                                Owner.formatValue(ValueNameKey{&RepeatElem, ElemType}, *this);
                            }
                            return true;
                        }
                };

                template <typename FrameVec>
                void pushGenericArgChildren(std::span<const hir::GenericArg> Args, FrameVec& Stack) const
                {
                    std::vector<hir::GenericArg> Flat;
                    flattenGenericArgs(Args, Flat);
                    for (const hir::GenericArg& Arg : Flat)
                    {
                        if (Arg.isType())
                        {
                            Stack.push_back({false, TypeNameKey{Arg.typeArg(), false}, {}, false});
                        }
                        else if (Arg.isValue())
                        {
                            const ComptimeValue& CV = Session.constValPool().get(Arg.valueArg());
                            Stack.push_back({true, {}, ValueNameKey{&CV, Arg.valueType()}, false});
                        }
                    }
                }

                template <typename FrameVec>
                void pushTypeChildren(const TypeNameKey& Key, FrameVec& Stack) const
                {
                    if (!Key.Type.valid() || !Session.typeTable().contains(Key.Type))
                    {
                        return;
                    }
                    const hir::SemType& T = Session.typeTable().get(Key.Type);
                    switch (T.Kind)
                    {
                    case hir::SemTypeKind::Pointer:
                    case hir::SemTypeKind::Reference:
                    case hir::SemTypeKind::Slice:
                    case hir::SemTypeKind::Array:
                        Stack.push_back({false, TypeNameKey{T.ElementType, false}, {}, false});
                        break;
                    case hir::SemTypeKind::Tuple:
                        for (const hir::TypeId Elem : T.TupleElements)
                        {
                            Stack.push_back({false, TypeNameKey{Elem, false}, {}, false});
                        }
                        break;
                    case hir::SemTypeKind::Function:
                        if (T.FuncSig != nullptr)
                        {
                            for (const hir::SemFuncParam& P : T.FuncSig->Params)
                            {
                                Stack.push_back({false, TypeNameKey{P.Type, false}, {}, false});
                            }
                            Stack.push_back({false, TypeNameKey{T.FuncSig->ReturnType, false}, {}, false});
                        }
                        break;
                    case hir::SemTypeKind::Nominal:
                    case hir::SemTypeKind::NominalInstance:
                    case hir::SemTypeKind::Closure:
                        {
                            const auto Layers = buildDeclChainLayers(Session, T.NominalDef, T.InstanceKey);
                            for (const auto& Layer : Layers)
                            {
                                if (Layer.Header->Kind == SemDeclKind::Extend && Layer.ExtendTargetType.valid())
                                {
                                    Stack.push_back({false, TypeNameKey{Layer.ExtendTargetType, Layer.ExtendSameModule}, {}, false});
                                }
                                else if (Layer.Instance != nullptr)
                                {
                                    pushGenericArgChildren(Layer.Instance->CanonicalArgs, Stack);
                                }
                            }
                            break;
                        }
                    default:
                        break;
                    }
                }

                template <typename FrameVec>
                void pushValueChildren(const ValueNameKey& Key, FrameVec& Stack) const
                {
                    if (Key.Val == nullptr)
                    {
                        return;
                    }
                    const ComptimeValue& V = *Key.Val;
                    const hir::TypeId EffectiveTy = Key.LogicalType.valid() ? Key.LogicalType : V.Type;
                    const hir::SemType& T = Session.typeTable().get(EffectiveTy);
                    if (V.Kind == ComptimeValueKind::MetaType)
                    {
                        Stack.push_back({false, TypeNameKey{V.metaTypeValue(), false}, {}, false});
                        return;
                    }
                    if (T.Kind == hir::SemTypeKind::Nominal || T.Kind == hir::SemTypeKind::NominalInstance)
                    {
                        Stack.push_back({false, TypeNameKey{EffectiveTy, false}, {}, false});
                    }
                    if (V.Kind == ComptimeValueKind::Aggregate)
                    {
                        if (T.Kind == hir::SemTypeKind::Array && V.IsArrayRepeat && !V.Elements.empty())
                        {
                            Stack.push_back({true, {}, ValueNameKey{&V.Elements[0], T.ElementType}, false});
                        }
                        else if (T.Kind == hir::SemTypeKind::Array)
                        {
                            for (const ComptimeValue& Elem : V.Elements)
                            {
                                Stack.push_back({true, {}, ValueNameKey{&Elem, T.ElementType}, false});
                            }
                        }
                        else if (T.Kind == hir::SemTypeKind::Tuple)
                        {
                            for (std::size_t I = 0U; I < V.Elements.size(); ++I)
                            {
                                const hir::TypeId ETy = I < T.TupleElements.size() ? T.TupleElements[I] : V.Elements[I].Type;
                                Stack.push_back({true, {}, ValueNameKey{&V.Elements[I], ETy}, false});
                            }
                        }
                        else
                        {
                            const auto* Info = Session.layoutTable().findNominalInfo(EffectiveTy);
                            for (std::size_t I = 0U; I < V.Elements.size(); ++I)
                            {
                                const hir::TypeId FTy = (Info && I < Info->Fields.size()) ? Info->Fields[I].FieldType : V.Elements[I].Type;
                                Stack.push_back({true, {}, ValueNameKey{&V.Elements[I], FTy}, false});
                            }
                        }
                    }
                }

                template <typename SinkType>
                bool formatGenericArgs(std::span<const hir::GenericArg> Args, SinkType& Sink) const
                {
                    std::vector<hir::GenericArg> Flat;
                    flattenGenericArgs(Args, Flat);
                    if (!Sink.writeChar('['))
                    {
                        return false;
                    }
                    for (std::size_t I = 0U; I < Flat.size(); ++I)
                    {
                        if (I > 0U && !Sink.writeText(", "))
                        {
                            return false;
                        }
                        if (Flat[I].isType())
                        {
                            if (!Sink.writeTypeRef(TypeNameKey{Flat[I].typeArg(), false}))
                            {
                                return false;
                            }
                        }
                        else if (Flat[I].isValue())
                        {
                            const ComptimeValue& CV = Session.constValPool().get(Flat[I].valueArg());
                            if (!Sink.writeValueRef(ValueNameKey{&CV, Flat[I].valueType()}))
                            {
                                return false;
                            }
                        }
                    }
                    return Sink.writeChar(']');
                }

                template <typename SinkType>
                bool formatType(const TypeNameKey& Key, SinkType& Sink) const
                {
                    if (!Key.Type.valid() || !Session.typeTable().contains(Key.Type))
                    {
                        return Sink.writeText("<error>");
                    }
                    const hir::SemType& T = Session.typeTable().get(Key.Type);
                    const auto BuiltinText = hir::TypeTable::builtinName(T);
                    if (!BuiltinText.empty())
                    {
                        return Sink.writeText(BuiltinText);
                    }
                    switch (T.Kind)
                    {
                    case hir::SemTypeKind::CodeFragment:
                        return Sink.writeText(builtinConstructorName(BuiltinTypeConstructor::Code)) && Sink.writeText("[CodeKind.") && Sink.writeText(core::codeSlotKindName(T.CodeKind)) && Sink.writeChar(']');
                    case hir::SemTypeKind::Pointer:
                        return Sink.writeText(T.IsConstQual ? "*const " : "*") && Sink.writeTypeRef(TypeNameKey{T.ElementType, false});
                    case hir::SemTypeKind::Reference:
                        return Sink.writeText(T.IsConstQual ? "&const " : "&") && Sink.writeTypeRef(TypeNameKey{T.ElementType, false});
                    case hir::SemTypeKind::Slice:
                        return Sink.writeText(builtinConstructorName(T.IsConstQual ? BuiltinTypeConstructor::Slice : BuiltinTypeConstructor::MutSlice)) && Sink.writeChar('[') && Sink.writeTypeRef(TypeNameKey{T.ElementType, false}) && Sink.writeChar(']');
                    case hir::SemTypeKind::Array:
                        {
                            const std::string CountStr = std::to_string(T.ArrayCount);
                            return Sink.writeText(builtinConstructorName(BuiltinTypeConstructor::Array)) && Sink.writeChar('[') && Sink.writeTypeRef(TypeNameKey{T.ElementType, false}) && Sink.writeText(", ") && Sink.writeText(CountStr) && Sink.writeChar(']');
                        }
                    case hir::SemTypeKind::Tuple:
                        {
                            if (!Sink.writeText(builtinConstructorName(BuiltinTypeConstructor::Tuple)) || !Sink.writeChar('['))
                            {
                                return false;
                            }
                            for (std::size_t I = 0U; I < T.TupleElements.size(); ++I)
                            {
                                if (I > 0U && !Sink.writeText(", "))
                                {
                                    return false;
                                }
                                if (!Sink.writeTypeRef(TypeNameKey{T.TupleElements[I], false}))
                                {
                                    return false;
                                }
                            }
                            return Sink.writeChar(']');
                        }
                    case hir::SemTypeKind::Function:
                        {
                            if (T.FuncSig == nullptr)
                            {
                                return Sink.writeText("func() -> void");
                            }
                            const hir::SemFuncSig& Sig = *T.FuncSig;
                            if (Sig.Abi != hir::AbiKind::Ink)
                            {
                                if (!Sink.writeText(AbiPrefix) || !Sink.writeText(hir::describeAbi(Sig.Abi).DisplayName) || !Sink.writeText(AbiSuffix))
                                {
                                    return false;
                                }
                            }
                            if (!Sink.writeText(Sig.Spelling == core::FuncTypeSpelling::FuncPtr ? "func_ptr(" : "func("))
                            {
                                return false;
                            }
                            for (std::size_t I = 0U; I < Sig.Params.size(); ++I)
                            {
                                if (I > 0U && !Sink.writeText(", "))
                                {
                                    return false;
                                }
                                if (!Sink.writeTypeRef(TypeNameKey{Sig.Params[I].Type, false}))
                                {
                                    return false;
                                }
                            }
                            if (Sig.IsCVariadic)
                            {
                                if (!Sig.Params.empty() && !Sink.writeText(", "))
                                {
                                    return false;
                                }
                                if (!Sink.writeText("..."))
                                {
                                    return false;
                                }
                            }
                            return Sink.writeText(") -> ") && Sink.writeTypeRef(TypeNameKey{Sig.ReturnType, false});
                        }
                    case hir::SemTypeKind::Nominal:
                    case hir::SemTypeKind::NominalInstance:
                    case hir::SemTypeKind::Closure:
                        {
                            const auto Layers = buildDeclChainLayers(Session, T.NominalDef, T.InstanceKey);
                            const bool OmitMod = Key.OmitOuterModule || isPreludeOmittedBuiltinNominal(Session, T.NominalDef);
                            bool WroteAny = false;
                            if (!OmitMod && T.NominalDef.valid())
                            {
                                if (const ModuleInterface* Mod = Session.getModule(ModuleId{T.NominalDef.ModuleIndex}); Mod != nullptr && !Mod->canonicalPath().empty())
                                {
                                    if (!Sink.writeText(Mod->canonicalPath()))
                                    {
                                        return false;
                                    }
                                    WroteAny = true;
                                }
                            }
                            for (const auto& Layer : Layers)
                            {
                                if (WroteAny && !Sink.writeChar('.'))
                                {
                                    return false;
                                }
                                WroteAny = true;
                                if (Layer.Header->Kind == SemDeclKind::Extend && Layer.ExtendTargetType.valid())
                                {
                                    if (!Sink.writeTypeRef(TypeNameKey{Layer.ExtendTargetType, Layer.ExtendSameModule}))
                                    {
                                        return false;
                                    }
                                    continue;
                                }
                                if (Layer.Header->Kind == SemDeclKind::Closure)
                                {
                                    const std::uint32_t TokOrd = Layer.Header->Origin.KeywordTokenOrdinal != frontend::tokenizer::Token::InvalidPrePruneOrdinal ? Layer.Header->Origin.KeywordTokenOrdinal : Layer.Header->Def.LocalDefIndex;
                                    const std::string Seg = "<lambda#" + std::to_string(TokOrd) + ">";
                                    if (!Sink.writeText(Seg))
                                    {
                                        return false;
                                    }
                                    continue;
                                }
                                const std::string_view Name = Layer.Header->Name != core::NAME_None ? core::NamePool::instance().text(Layer.Header->Name) : std::string_view{"<anon>"};
                                if (!Sink.writeText(Name))
                                {
                                    return false;
                                }
                                if (Layer.Instance != nullptr && !formatGenericArgs(Layer.Instance->CanonicalArgs, Sink))
                                {
                                    return false;
                                }
                            }
                            return true;
                        }
                    default:
                        return Sink.writeText("<error>");
                    }
                }

                template <typename SinkType>
                bool formatValue(const ValueNameKey& Key, SinkType& Sink) const
                {
                    if (Key.Val == nullptr)
                    {
                        return true;
                    }
                    const ComptimeValue& V = *Key.Val;
                    const hir::TypeId EffectiveTy = Key.LogicalType.valid() ? Key.LogicalType : V.Type;
                    const hir::SemType& T = Session.typeTable().get(EffectiveTy);
                    switch (V.Kind)
                    {
                    case ComptimeValueKind::Bool:
                        return Sink.writeText(V.boolValue() ? "true" : "false");
                    case ComptimeValueKind::Char:
                        return Sink.writeText(formatCharScalar(V.charValue()));
                    case ComptimeValueKind::String:
                        return Sink.writeText(escapeReflectCharOrString(V.stringValue(), '"'));
                    case ComptimeValueKind::SignedInt:
                    case ComptimeValueKind::UnsignedInt:
                        {
                            const bool Signed = V.Kind == ComptimeValueKind::SignedInt;
                            const std::string NumStr = V.intValue().toDecimalString(Signed);
                            if (T.Kind == hir::SemTypeKind::Nominal || T.Kind == hir::SemTypeKind::NominalInstance)
                            {
                                return Sink.writeTypeRef(TypeNameKey{EffectiveTy, false}) && Sink.writeChar('(') && Sink.writeText(NumStr) && Sink.writeChar(')');
                            }
                            return Sink.writeText(NumStr);
                        }
                    case ComptimeValueKind::MetaType:
                        return Sink.writeTypeRef(TypeNameKey{V.metaTypeValue(), false});
                    case ComptimeValueKind::Aggregate:
                        {
                            if (T.Kind == hir::SemTypeKind::Array)
                            {
                                if (!Sink.writeChar('['))
                                {
                                    return false;
                                }
                                if (V.IsArrayRepeat && !V.Elements.empty())
                                {
                                    if (!Sink.writeRepeatedArrayValue(V.Elements[0], T.ElementType, T.ArrayCount))
                                    {
                                        return false;
                                    }
                                }
                                else
                                {
                                    for (std::size_t I = 0U; I < V.Elements.size(); ++I)
                                    {
                                        if (I > 0U && !Sink.writeText(", "))
                                        {
                                            return false;
                                        }
                                        if (!Sink.writeValueRef(ValueNameKey{&V.Elements[I], T.ElementType}))
                                        {
                                            return false;
                                        }
                                    }
                                }
                                return Sink.writeChar(']');
                            }
                            if (T.Kind == hir::SemTypeKind::Tuple)
                            {
                                if (!Sink.writeChar('('))
                                {
                                    return false;
                                }
                                for (std::size_t I = 0U; I < V.Elements.size(); ++I)
                                {
                                    if (I > 0U && !Sink.writeText(", "))
                                    {
                                        return false;
                                    }
                                    const hir::TypeId ETy = I < T.TupleElements.size() ? T.TupleElements[I] : V.Elements[I].Type;
                                    if (!Sink.writeValueRef(ValueNameKey{&V.Elements[I], ETy}))
                                    {
                                        return false;
                                    }
                                }
                                if (V.Elements.size() == 1U && !Sink.writeChar(','))
                                {
                                    return false;
                                }
                                return Sink.writeChar(')');
                            }
                            if (!Sink.writeTypeRef(TypeNameKey{EffectiveTy, false}) || !Sink.writeChar('{'))
                            {
                                return false;
                            }
                            const auto* Info = Session.layoutTable().findNominalInfo(EffectiveTy);
                            for (std::size_t I = 0U; I < V.Elements.size(); ++I)
                            {
                                if (I > 0U && !Sink.writeText(", "))
                                {
                                    return false;
                                }
                                const hir::TypeId FTy = (Info && I < Info->Fields.size()) ? Info->Fields[I].FieldType : V.Elements[I].Type;
                                if (!Sink.writeValueRef(ValueNameKey{&V.Elements[I], FTy}))
                                {
                                    return false;
                                }
                            }
                            return Sink.writeChar('}');
                        }
                    default:
                        return true;
                    }
                }

                const SemaSession& Session;
                std::uint64_t Limit = 0U;
                std::unordered_map<TypeNameKey, std::uint64_t, TypeNameKeyHash> TypeLenMemo;
                std::unordered_map<ValueNameKey, std::uint64_t, ValueNameKeyHash> ValLenMemo;
        };
    } // namespace

    std::optional<std::string> formatReflectTypeNameWithBudget(const SemaSession& Session, hir::TypeId RootType, std::uint64_t Limit, bool OmitOuterModule)
    {
        ReflectTypeNameFormatter Formatter(Session, Limit);
        const auto Measured = Formatter.measureType(RootType, OmitOuterModule);
        if (!Measured.has_value())
        {
            return std::nullopt;
        }
        return Formatter.emitType(RootType, *Measured, OmitOuterModule);
    }
} // namespace ink::sema
