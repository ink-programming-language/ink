#include "ink/sema/reflect/comptime_reflect_builder.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/numeric/integer_bits.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/unicode.h"
#include "ink/frontend/context.h"
#include "ink/frontend/tokenizer/tokenizer.h"
#include "ink/hir/layout.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/resolve/visibility_checker.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_context.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/session/well_known_items.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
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
                std::size_t operator()(const TypeNameKey& K) const noexcept
                {
                    return (static_cast<std::size_t>(K.Type.Index) << 1U) | (K.OmitOuterModule ? 1U : 0U);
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
                std::size_t operator()(const ValueNameKey& K) const noexcept
                {
                    return std::hash<const void*>{}(K.Val) ^ (static_cast<std::size_t>(K.LogicalType.Index) * 2654435761ULL);
                }
        };

        std::string escapeReflectCharOrString(std::string_view Utf8, char Quote)
        {
            static constexpr char Hex[] = "0123456789ABCDEF";
            std::string Out;
            Out.reserve(Utf8.size() + 2U);
            Out.push_back(Quote);
            std::size_t Pos = 0U;
            while (Pos < Utf8.size())
            {
                const unsigned char Lead = static_cast<unsigned char>(Utf8[Pos]);
                if (Lead < 0x80U)
                {
                    if (Lead == '\\' || Lead == static_cast<unsigned char>(Quote))
                    {
                        Out.push_back('\\');
                        Out.push_back(static_cast<char>(Lead));
                    }
                    else if (Lead <= 0x1FU || Lead == 0x7FU)
                    {
                        Out.append("\\x");
                        Out.push_back(Hex[(Lead >> 4U) & 0xFU]);
                        Out.push_back(Hex[Lead & 0xFU]);
                    }
                    else
                    {
                        Out.push_back(static_cast<char>(Lead));
                    }
                    ++Pos;
                    continue;
                }
                if (Lead == 0xC2U && Pos + 1U < Utf8.size())
                {
                    const unsigned char Next = static_cast<unsigned char>(Utf8[Pos + 1U]);
                    if (Next >= 0x80U && Next <= 0x9FU)
                    {
                        Out.append("\\x");
                        Out.push_back(Hex[(Next >> 4U) & 0xFU]);
                        Out.push_back(Hex[Next & 0xFU]);
                        Pos += 2U;
                        continue;
                    }
                }
                Out.push_back(static_cast<char>(Lead));
                ++Pos;
            }
            Out.push_back(Quote);
            return Out;
        }

        std::string formatCharScalar(char32_t CodePoint)
        {
            std::string Utf8;
            if (CodePoint <= 0x7FU)
            {
                Utf8.push_back(static_cast<char>(CodePoint));
            }
            else if (CodePoint <= 0x7FFU)
            {
                Utf8.push_back(static_cast<char>(0xC0U | ((CodePoint >> 6U) & 0x1FU)));
                Utf8.push_back(static_cast<char>(0x80U | (CodePoint & 0x3FU)));
            }
            else if (CodePoint <= 0xFFFFU)
            {
                Utf8.push_back(static_cast<char>(0xE0U | ((CodePoint >> 12U) & 0x0FU)));
                Utf8.push_back(static_cast<char>(0x80U | ((CodePoint >> 6U) & 0x3FU)));
                Utf8.push_back(static_cast<char>(0x80U | (CodePoint & 0x3FU)));
            }
            else
            {
                Utf8.push_back(static_cast<char>(0xF0U | ((CodePoint >> 18U) & 0x07U)));
                Utf8.push_back(static_cast<char>(0x80U | ((CodePoint >> 12U) & 0x3FU)));
                Utf8.push_back(static_cast<char>(0x80U | ((CodePoint >> 6U) & 0x3FU)));
                Utf8.push_back(static_cast<char>(0x80U | (CodePoint & 0x3FU)));
            }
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
            case WellKnownItemKind::OptionalType:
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
                const auto* Src = Session.getSourceModule(ModuleId{Cur.ModuleIndex});
                if (Src && H->OwnerDef == Src->moduleDef())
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

        // DAG-based reflect type name formatter that computes exact UTF-8 byte length on an explicit
        // post-order stack with checked headroom before allocating any final string buffer.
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
                            const auto Len = computeTypeLen(Cur.TKey);
                            if (!Len.has_value())
                            {
                                return std::nullopt;
                            }
                            TypeLenMemo[Cur.TKey] = *Len;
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
                            const auto Len = computeValueLen(Cur.VKey);
                            if (!Len.has_value())
                            {
                                return std::nullopt;
                            }
                            ValLenMemo[Cur.VKey] = *Len;
                        }
                    }
                    const auto It = TypeLenMemo.find(TypeNameKey{RootType, OmitOuterModule});
                    return It != TypeLenMemo.end() ? std::optional<std::uint64_t>{It->second} : std::nullopt;
                }

                std::string emitType(hir::TypeId RootType, std::uint64_t MeasuredLen, bool OmitOuterModule = false) const
                {
                    std::string Out;
                    Out.reserve(static_cast<std::size_t>(MeasuredLen));
                    writeType(RootType, OmitOuterModule, Out);
                    return Out;
                }

            private:
                bool addChecked(std::uint64_t& Acc, std::uint64_t Delta) const noexcept
                {
                    if (Delta > Limit || Acc > Limit - Delta)
                    {
                        return false;
                    }
                    Acc += Delta;
                    return true;
                }

                bool addMulChecked(std::uint64_t& Acc, std::uint64_t Count, std::uint64_t Unit) const noexcept
                {
                    if (Count == 0U || Unit == 0U)
                    {
                        return true;
                    }
                    if (Unit > Limit / Count)
                    {
                        return false;
                    }
                    return addChecked(Acc, Count * Unit);
                }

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

                std::optional<std::uint64_t> computeGenericArgsLen(std::span<const hir::GenericArg> Args) const
                {
                    std::vector<hir::GenericArg> Flat;
                    flattenGenericArgs(Args, Flat);
                    std::uint64_t Len = 2U; // "[" + "]"
                    for (std::size_t I = 0U; I < Flat.size(); ++I)
                    {
                        if (I > 0U && !addChecked(Len, 2U))
                        {
                            return std::nullopt;
                        }
                        if (Flat[I].isType())
                        {
                            const auto It = TypeLenMemo.find(TypeNameKey{Flat[I].typeArg(), false});
                            if (It == TypeLenMemo.end() || !addChecked(Len, It->second))
                            {
                                return std::nullopt;
                            }
                        }
                        else if (Flat[I].isValue())
                        {
                            const ComptimeValue& CV = Session.constValPool().get(Flat[I].valueArg());
                            const auto It = ValLenMemo.find(ValueNameKey{&CV, Flat[I].valueType()});
                            if (It == ValLenMemo.end() || !addChecked(Len, It->second))
                            {
                                return std::nullopt;
                            }
                        }
                    }
                    return Len;
                }

                std::optional<std::uint64_t> computeTypeLen(const TypeNameKey& Key) const
                {
                    if (!Key.Type.valid() || !Session.typeTable().contains(Key.Type))
                    {
                        return 7U; // "<error>"
                    }
                    const hir::SemType& T = Session.typeTable().get(Key.Type);
                    const auto BuiltinText = hir::TypeTable::builtinName(T);
                    if (!BuiltinText.empty())
                    {
                        return BuiltinText.size() <= Limit ? std::optional<std::uint64_t>{BuiltinText.size()} : std::nullopt;
                    }
                    std::uint64_t Len = 0U;
                    switch (T.Kind)
                    {
                    case hir::SemTypeKind::CodeFragment:
                        {
                            const std::string_view KName = frontend::ast::codeSlotKindName(T.CodeKind);
                            if (!addChecked(Len, 14U + KName.size() + 1U)) // "Code[CodeKind." + KName + "]"
                            {
                                return std::nullopt;
                            }
                            return Len;
                        }
                    case hir::SemTypeKind::Pointer:
                    case hir::SemTypeKind::Reference:
                        {
                            const std::uint64_t Prefix = T.IsConstQual ? 7U : 1U; // "*const " / "&const " vs "*" / "&"
                            const auto It = TypeLenMemo.find(TypeNameKey{T.ElementType, false});
                            if (It == TypeLenMemo.end() || !addChecked(Len, Prefix) || !addChecked(Len, It->second))
                            {
                                return std::nullopt;
                            }
                            return Len;
                        }
                    case hir::SemTypeKind::Slice:
                        {
                            const std::uint64_t Prefix = T.IsConstQual ? 6U : 10U; // "slice[" vs "mut_slice["
                            const auto It = TypeLenMemo.find(TypeNameKey{T.ElementType, false});
                            if (It == TypeLenMemo.end() || !addChecked(Len, Prefix) || !addChecked(Len, It->second) || !addChecked(Len, 1U))
                            {
                                return std::nullopt;
                            }
                            return Len;
                        }
                    case hir::SemTypeKind::Array:
                        {
                            const std::string CountStr = std::to_string(T.ArrayCount);
                            const auto It = TypeLenMemo.find(TypeNameKey{T.ElementType, false});
                            if (It == TypeLenMemo.end() || !addChecked(Len, 6U) || !addChecked(Len, It->second) || !addChecked(Len, 2U + CountStr.size() + 1U))
                            {
                                return std::nullopt;
                            }
                            return Len;
                        }
                    case hir::SemTypeKind::Tuple:
                        {
                            if (!addChecked(Len, 7U)) // "tuple[]"
                            {
                                return std::nullopt;
                            }
                            for (std::size_t I = 0U; I < T.TupleElements.size(); ++I)
                            {
                                if (I > 0U && !addChecked(Len, 2U))
                                {
                                    return std::nullopt;
                                }
                                const auto It = TypeLenMemo.find(TypeNameKey{T.TupleElements[I], false});
                                if (It == TypeLenMemo.end() || !addChecked(Len, It->second))
                                {
                                    return std::nullopt;
                                }
                            }
                            return Len;
                        }
                    case hir::SemTypeKind::Function:
                        {
                            if (T.FuncSig == nullptr)
                            {
                                return 13U;
                            }
                            const hir::SemFuncSig& Sig = *T.FuncSig;
                            if (Sig.Abi != hir::AbiKind::Ink)
                            {
                                const std::string_view AbiName = hir::describeAbi(Sig.Abi).DisplayName;
                                if (!addChecked(Len, 7U + AbiName.size() + 3U)) // "#[abi(\"" + Abi + "\")] "
                                {
                                    return std::nullopt;
                                }
                            }
                            const std::uint64_t KwLen = Sig.Spelling == frontend::ast::FuncTypeSpelling::FuncPtr ? 8U : 4U;
                            if (!addChecked(Len, KwLen + 1U)) // "func(" or "func_ptr("
                            {
                                return std::nullopt;
                            }
                            for (std::size_t I = 0U; I < Sig.Params.size(); ++I)
                            {
                                if (I > 0U && !addChecked(Len, 2U))
                                {
                                    return std::nullopt;
                                }
                                const auto It = TypeLenMemo.find(TypeNameKey{Sig.Params[I].Type, false});
                                if (It == TypeLenMemo.end() || !addChecked(Len, It->second))
                                {
                                    return std::nullopt;
                                }
                            }
                            if (Sig.IsCVariadic)
                            {
                                if (!Sig.Params.empty() && !addChecked(Len, 2U))
                                {
                                    return std::nullopt;
                                }
                                if (!addChecked(Len, 3U))
                                {
                                    return std::nullopt;
                                }
                            }
                            const auto RetIt = TypeLenMemo.find(TypeNameKey{Sig.ReturnType, false});
                            if (RetIt == TypeLenMemo.end() || !addChecked(Len, 5U) || !addChecked(Len, RetIt->second)) // ") -> "
                            {
                                return std::nullopt;
                            }
                            return Len;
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
                                    if (!addChecked(Len, Mod->canonicalPath().size()))
                                    {
                                        return std::nullopt;
                                    }
                                    WroteAny = true;
                                }
                            }
                            for (const auto& Layer : Layers)
                            {
                                if (WroteAny && !addChecked(Len, 1U))
                                {
                                    return std::nullopt;
                                }
                                WroteAny = true;
                                if (Layer.Header->Kind == SemDeclKind::Extend && Layer.ExtendTargetType.valid())
                                {
                                    const auto It = TypeLenMemo.find(TypeNameKey{Layer.ExtendTargetType, Layer.ExtendSameModule});
                                    if (It == TypeLenMemo.end() || !addChecked(Len, It->second))
                                    {
                                        return std::nullopt;
                                    }
                                    continue;
                                }
                                if (Layer.Header->Kind == SemDeclKind::Closure)
                                {
                                    const std::uint32_t TokOrd = Layer.Header->Origin.KeywordTokenOrdinal != frontend::tokenizer::Token::InvalidPrePruneOrdinal ? Layer.Header->Origin.KeywordTokenOrdinal : Layer.Header->Def.LocalDefIndex;
                                    const std::string Seg = "<lambda#" + std::to_string(TokOrd) + ">";
                                    if (!addChecked(Len, Seg.size()))
                                    {
                                        return std::nullopt;
                                    }
                                    continue;
                                }
                                const std::string_view Name = Layer.Header->Name != core::NAME_None ? core::NamePool::instance().text(Layer.Header->Name) : std::string_view{"<anon>"};
                                if (!addChecked(Len, Name.size()))
                                {
                                    return std::nullopt;
                                }
                                if (Layer.Instance != nullptr)
                                {
                                    const auto ArgsLen = computeGenericArgsLen(Layer.Instance->CanonicalArgs);
                                    if (!ArgsLen.has_value() || !addChecked(Len, *ArgsLen))
                                    {
                                        return std::nullopt;
                                    }
                                }
                            }
                            return Len;
                        }
                    default:
                        return 7U;
                    }
                }

                std::optional<std::uint64_t> computeValueLen(const ValueNameKey& Key) const
                {
                    if (Key.Val == nullptr)
                    {
                        return 0U;
                    }
                    const ComptimeValue& V = *Key.Val;
                    const hir::TypeId EffectiveTy = Key.LogicalType.valid() ? Key.LogicalType : V.Type;
                    const hir::SemType& T = Session.typeTable().get(EffectiveTy);
                    std::uint64_t Len = 0U;

                    switch (V.Kind)
                    {
                    case ComptimeValueKind::Bool:
                        return V.boolValue() ? 4U : 5U;
                    case ComptimeValueKind::Char:
                        {
                            const std::string S = formatCharScalar(V.charValue());
                            return S.size() <= Limit ? std::optional<std::uint64_t>{S.size()} : std::nullopt;
                        }
                    case ComptimeValueKind::String:
                        {
                            const std::string S = escapeReflectCharOrString(V.stringValue(), '"');
                            return S.size() <= Limit ? std::optional<std::uint64_t>{S.size()} : std::nullopt;
                        }
                    case ComptimeValueKind::SignedInt:
                    case ComptimeValueKind::UnsignedInt:
                        {
                            const bool Signed = V.Kind == ComptimeValueKind::SignedInt;
                            const std::string NumStr = V.intValue().toDecimalString(Signed);
                            if (T.Kind == hir::SemTypeKind::Nominal || T.Kind == hir::SemTypeKind::NominalInstance)
                            {
                                const auto It = TypeLenMemo.find(TypeNameKey{EffectiveTy, false});
                                if (It == TypeLenMemo.end() || !addChecked(Len, It->second) || !addChecked(Len, 2U + NumStr.size()))
                                {
                                    return std::nullopt;
                                }
                                return Len;
                            }
                            return NumStr.size() <= Limit ? std::optional<std::uint64_t>{NumStr.size()} : std::nullopt;
                        }
                    case ComptimeValueKind::MetaType:
                        {
                            const auto It = TypeLenMemo.find(TypeNameKey{V.metaTypeValue(), false});
                            return It != TypeLenMemo.end() ? std::optional<std::uint64_t>{It->second} : std::nullopt;
                        }
                    case ComptimeValueKind::Aggregate:
                        {
                            if (T.Kind == hir::SemTypeKind::Array)
                            {
                                if (!addChecked(Len, 2U)) // "[]"
                                {
                                    return std::nullopt;
                                }
                                if (T.ArrayCount > 1U && !addMulChecked(Len, T.ArrayCount - 1U, 2U))
                                {
                                    return std::nullopt;
                                }
                                if (V.IsArrayRepeat && !V.Elements.empty())
                                {
                                    const auto It = ValLenMemo.find(ValueNameKey{&V.Elements[0], T.ElementType});
                                    if (It == ValLenMemo.end() || !addMulChecked(Len, T.ArrayCount, It->second))
                                    {
                                        return std::nullopt;
                                    }
                                }
                                else
                                {
                                    for (const ComptimeValue& Elem : V.Elements)
                                    {
                                        const auto It = ValLenMemo.find(ValueNameKey{&Elem, T.ElementType});
                                        if (It == ValLenMemo.end() || !addChecked(Len, It->second))
                                        {
                                            return std::nullopt;
                                        }
                                    }
                                }
                                return Len;
                            }
                            if (T.Kind == hir::SemTypeKind::Tuple)
                            {
                                if (!addChecked(Len, 2U)) // "()"
                                {
                                    return std::nullopt;
                                }
                                for (std::size_t I = 0U; I < V.Elements.size(); ++I)
                                {
                                    if (I > 0U && !addChecked(Len, 2U))
                                    {
                                        return std::nullopt;
                                    }
                                    const hir::TypeId ETy = I < T.TupleElements.size() ? T.TupleElements[I] : V.Elements[I].Type;
                                    const auto It = ValLenMemo.find(ValueNameKey{&V.Elements[I], ETy});
                                    if (It == ValLenMemo.end() || !addChecked(Len, It->second))
                                    {
                                        return std::nullopt;
                                    }
                                }
                                if (V.Elements.size() == 1U && !addChecked(Len, 1U)) // trailing comma for 1-tuple
                                {
                                    return std::nullopt;
                                }
                                return Len;
                            }
                            // Struct value argument: TypeName{f0, f1}
                            const auto TIt = TypeLenMemo.find(TypeNameKey{EffectiveTy, false});
                            if (TIt == TypeLenMemo.end() || !addChecked(Len, TIt->second) || !addChecked(Len, 2U))
                            {
                                return std::nullopt;
                            }
                            const auto* Info = Session.layoutTable().findNominalInfo(EffectiveTy);
                            for (std::size_t I = 0U; I < V.Elements.size(); ++I)
                            {
                                if (I > 0U && !addChecked(Len, 2U))
                                {
                                    return std::nullopt;
                                }
                                const hir::TypeId FTy = (Info && I < Info->Fields.size()) ? Info->Fields[I].FieldType : V.Elements[I].Type;
                                const auto It = ValLenMemo.find(ValueNameKey{&V.Elements[I], FTy});
                                if (It == ValLenMemo.end() || !addChecked(Len, It->second))
                                {
                                    return std::nullopt;
                                }
                            }
                            return Len;
                        }
                    default:
                        return 0U;
                    }
                }

                void writeGenericArgs(std::span<const hir::GenericArg> Args, std::string& Out) const
                {
                    std::vector<hir::GenericArg> Flat;
                    flattenGenericArgs(Args, Flat);
                    Out.push_back('[');
                    for (std::size_t I = 0U; I < Flat.size(); ++I)
                    {
                        if (I > 0U)
                        {
                            Out.append(", ");
                        }
                        if (Flat[I].isType())
                        {
                            writeType(Flat[I].typeArg(), false, Out);
                        }
                        else if (Flat[I].isValue())
                        {
                            writeValue(Session.constValPool().get(Flat[I].valueArg()), Flat[I].valueType(), Out);
                        }
                    }
                    Out.push_back(']');
                }

                void writeType(hir::TypeId Type, bool OmitOuterModule, std::string& Out) const
                {
                    if (!Type.valid() || !Session.typeTable().contains(Type))
                    {
                        Out.append("<error>");
                        return;
                    }
                    const hir::SemType& T = Session.typeTable().get(Type);
                    const auto BuiltinText = hir::TypeTable::builtinName(T);
                    if (!BuiltinText.empty())
                    {
                        Out.append(BuiltinText);
                        return;
                    }
                    switch (T.Kind)
                    {
                    case hir::SemTypeKind::CodeFragment:
                        Out.append("Code[CodeKind.");
                        Out.append(frontend::ast::codeSlotKindName(T.CodeKind));
                        Out.push_back(']');
                        return;
                    case hir::SemTypeKind::Pointer:
                        Out.append(T.IsConstQual ? "*const " : "*");
                        writeType(T.ElementType, false, Out);
                        return;
                    case hir::SemTypeKind::Reference:
                        Out.append(T.IsConstQual ? "&const " : "&");
                        writeType(T.ElementType, false, Out);
                        return;
                    case hir::SemTypeKind::Slice:
                        Out.append(T.IsConstQual ? "slice[" : "mut_slice[");
                        writeType(T.ElementType, false, Out);
                        Out.push_back(']');
                        return;
                    case hir::SemTypeKind::Array:
                        Out.append("array[");
                        writeType(T.ElementType, false, Out);
                        Out.append(", ");
                        Out.append(std::to_string(T.ArrayCount));
                        Out.push_back(']');
                        return;
                    case hir::SemTypeKind::Tuple:
                        Out.append("tuple[");
                        for (std::size_t I = 0U; I < T.TupleElements.size(); ++I)
                        {
                            if (I > 0U)
                            {
                                Out.append(", ");
                            }
                            writeType(T.TupleElements[I], false, Out);
                        }
                        Out.push_back(']');
                        return;
                    case hir::SemTypeKind::Function:
                        if (T.FuncSig == nullptr)
                        {
                            Out.append("func() -> void");
                            return;
                        }
                        if (T.FuncSig->Abi != hir::AbiKind::Ink)
                        {
                            Out.append("#[abi(\"");
                            Out.append(hir::describeAbi(T.FuncSig->Abi).DisplayName);
                            Out.append("\")] ");
                        }
                        Out.append(T.FuncSig->Spelling == frontend::ast::FuncTypeSpelling::FuncPtr ? "func_ptr(" : "func(");
                        for (std::size_t I = 0U; I < T.FuncSig->Params.size(); ++I)
                        {
                            if (I > 0U)
                            {
                                Out.append(", ");
                            }
                            writeType(T.FuncSig->Params[I].Type, false, Out);
                        }
                        if (T.FuncSig->IsCVariadic)
                        {
                            if (!T.FuncSig->Params.empty())
                            {
                                Out.append(", ");
                            }
                            Out.append("...");
                        }
                        Out.append(") -> ");
                        writeType(T.FuncSig->ReturnType, false, Out);
                        return;
                    case hir::SemTypeKind::Nominal:
                    case hir::SemTypeKind::NominalInstance:
                    case hir::SemTypeKind::Closure:
                        {
                            const auto Layers = buildDeclChainLayers(Session, T.NominalDef, T.InstanceKey);
                            const bool OmitMod = OmitOuterModule || isPreludeOmittedBuiltinNominal(Session, T.NominalDef);
                            bool WroteAny = false;
                            if (!OmitMod && T.NominalDef.valid())
                            {
                                if (const ModuleInterface* Mod = Session.getModule(ModuleId{T.NominalDef.ModuleIndex}); Mod != nullptr && !Mod->canonicalPath().empty())
                                {
                                    Out.append(Mod->canonicalPath());
                                    WroteAny = true;
                                }
                            }
                            for (const auto& Layer : Layers)
                            {
                                if (WroteAny)
                                {
                                    Out.push_back('.');
                                }
                                WroteAny = true;
                                if (Layer.Header->Kind == SemDeclKind::Extend && Layer.ExtendTargetType.valid())
                                {
                                    writeType(Layer.ExtendTargetType, Layer.ExtendSameModule, Out);
                                    continue;
                                }
                                if (Layer.Header->Kind == SemDeclKind::Closure)
                                {
                                    const std::uint32_t TokOrd = Layer.Header->Origin.KeywordTokenOrdinal != frontend::tokenizer::Token::InvalidPrePruneOrdinal ? Layer.Header->Origin.KeywordTokenOrdinal : Layer.Header->Def.LocalDefIndex;
                                    Out.append("<lambda#");
                                    Out.append(std::to_string(TokOrd));
                                    Out.push_back('>');
                                    continue;
                                }
                                Out.append(Layer.Header->Name != core::NAME_None ? core::NamePool::instance().text(Layer.Header->Name) : std::string_view{"<anon>"});
                                if (Layer.Instance != nullptr)
                                {
                                    writeGenericArgs(Layer.Instance->CanonicalArgs, Out);
                                }
                            }
                            return;
                        }
                    default:
                        Out.append("<error>");
                        return;
                    }
                }

                void writeValue(const ComptimeValue& V, hir::TypeId LogicalType, std::string& Out) const
                {
                    const hir::TypeId EffectiveTy = LogicalType.valid() ? LogicalType : V.Type;
                    const hir::SemType& T = Session.typeTable().get(EffectiveTy);
                    switch (V.Kind)
                    {
                    case ComptimeValueKind::Bool:
                        Out.append(V.boolValue() ? "true" : "false");
                        return;
                    case ComptimeValueKind::Char:
                        Out.append(formatCharScalar(V.charValue()));
                        return;
                    case ComptimeValueKind::String:
                        Out.append(escapeReflectCharOrString(V.stringValue(), '"'));
                        return;
                    case ComptimeValueKind::SignedInt:
                    case ComptimeValueKind::UnsignedInt:
                        {
                            const bool Signed = V.Kind == ComptimeValueKind::SignedInt;
                            if (T.Kind == hir::SemTypeKind::Nominal || T.Kind == hir::SemTypeKind::NominalInstance)
                            {
                                writeType(EffectiveTy, false, Out);
                                Out.push_back('(');
                                Out.append(V.intValue().toDecimalString(Signed));
                                Out.push_back(')');
                            }
                            else
                            {
                                Out.append(V.intValue().toDecimalString(Signed));
                            }
                            return;
                        }
                    case ComptimeValueKind::MetaType:
                        writeType(V.metaTypeValue(), false, Out);
                        return;
                    case ComptimeValueKind::Aggregate:
                        {
                            if (T.Kind == hir::SemTypeKind::Array)
                            {
                                Out.push_back('[');
                                for (std::uint64_t I = 0U; I < T.ArrayCount; ++I)
                                {
                                    if (I > 0U)
                                    {
                                        Out.append(", ");
                                    }
                                    if (const ComptimeValue* Elem = V.projectedElement(I))
                                    {
                                        writeValue(*Elem, T.ElementType, Out);
                                    }
                                }
                                Out.push_back(']');
                                return;
                            }
                            if (T.Kind == hir::SemTypeKind::Tuple)
                            {
                                Out.push_back('(');
                                for (std::size_t I = 0U; I < V.Elements.size(); ++I)
                                {
                                    if (I > 0U)
                                    {
                                        Out.append(", ");
                                    }
                                    const hir::TypeId ETy = I < T.TupleElements.size() ? T.TupleElements[I] : V.Elements[I].Type;
                                    writeValue(V.Elements[I], ETy, Out);
                                }
                                if (V.Elements.size() == 1U)
                                {
                                    Out.push_back(',');
                                }
                                Out.push_back(')');
                                return;
                            }
                            writeType(EffectiveTy, false, Out);
                            Out.push_back('{');
                            const auto* Info = Session.layoutTable().findNominalInfo(EffectiveTy);
                            for (std::size_t I = 0U; I < V.Elements.size(); ++I)
                            {
                                if (I > 0U)
                                {
                                    Out.append(", ");
                                }
                                const hir::TypeId FTy = (Info && I < Info->Fields.size()) ? Info->Fields[I].FieldType : V.Elements[I].Type;
                                writeValue(V.Elements[I], FTy, Out);
                            }
                            Out.push_back('}');
                            return;
                        }
                    default:
                        return;
                    }
                }

                const SemaSession& Session;
                std::uint64_t Limit = 0U;
                std::unordered_map<TypeNameKey, std::uint64_t, TypeNameKeyHash> TypeLenMemo;
                std::unordered_map<ValueNameKey, std::uint64_t, ValueNameKeyHash> ValLenMemo;
        };

        bool isValidPointerTargetType(const SemaSession& Session, hir::TypeId Target) noexcept
        {
            INK_RETURN_IF(!Target.valid() || !Session.typeTable().contains(Target), false);
            const auto& Info = Session.typeTable().get(Target);
            return Info.Kind != hir::SemTypeKind::Error && Info.Kind != hir::SemTypeKind::Void && Info.Kind != hir::SemTypeKind::Reference && Info.Kind != hir::SemTypeKind::ComptimeInt && Info.Kind != hir::SemTypeKind::ComptimeFloat && Info.Kind != hir::SemTypeKind::UntypedNullptr;
        }
    } // namespace

    ReflectTypeKind classifyReflectTypeKind(const SemaSession& Session, hir::TypeId Type) noexcept
    {
        if (!Type.valid() || !Session.typeTable().contains(Type))
        {
            return ReflectTypeKind::Void;
        }
        const hir::SemType& T = Session.typeTable().get(Type);
        if (hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsOpaqueFfi))
        {
            return ReflectTypeKind::Opaque;
        }
        if (hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsInterface))
        {
            return ReflectTypeKind::Interface;
        }
        if (hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsClass))
        {
            return ReflectTypeKind::Class;
        }
        switch (T.Kind)
        {
        case hir::SemTypeKind::Int:
        case hir::SemTypeKind::ISize:
            return ReflectTypeKind::Int;
        case hir::SemTypeKind::UInt:
        case hir::SemTypeKind::USize:
            return ReflectTypeKind::UInt;
        case hir::SemTypeKind::Float32:
        case hir::SemTypeKind::Float64:
            return ReflectTypeKind::Float;
        case hir::SemTypeKind::Bool:
            return ReflectTypeKind::Bool;
        case hir::SemTypeKind::Char:
            return ReflectTypeKind::Char;
        case hir::SemTypeKind::String:
            return ReflectTypeKind::String;
        case hir::SemTypeKind::Array:
            return ReflectTypeKind::Array;
        case hir::SemTypeKind::Slice:
            return T.IsConstQual ? ReflectTypeKind::Slice : ReflectTypeKind::MutSlice;
        case hir::SemTypeKind::Tuple:
            return ReflectTypeKind::Tuple;
        case hir::SemTypeKind::Pointer:
            return T.IsConstQual ? ReflectTypeKind::ConstPtr : ReflectTypeKind::Ptr;
        case hir::SemTypeKind::Reference:
            return T.IsConstQual ? ReflectTypeKind::ConstRef : ReflectTypeKind::Ref;
        case hir::SemTypeKind::Function:
            return ReflectTypeKind::Func;
        case hir::SemTypeKind::Closure:
            return ReflectTypeKind::Closure;
        case hir::SemTypeKind::Void:
            return ReflectTypeKind::Void;
        case hir::SemTypeKind::MetaType:
            return ReflectTypeKind::MetaType;
        case hir::SemTypeKind::CodeFragment:
            return ReflectTypeKind::Code;
        case hir::SemTypeKind::Nominal:
        case hir::SemTypeKind::NominalInstance:
            if (const auto WK = Session.wellKnownItems().identify(T.NominalDef))
            {
                if (*WK == WellKnownItemKind::StringType)
                {
                    return ReflectTypeKind::String;
                }
                if (*WK == WellKnownItemKind::SliceType)
                {
                    return ReflectTypeKind::Slice;
                }
                if (*WK == WellKnownItemKind::MutSliceType)
                {
                    return ReflectTypeKind::MutSlice;
                }
            }
            if (const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(T.NominalDef))
            {
                if (Hdr->Kind == SemDeclKind::Union)
                {
                    return ReflectTypeKind::Union;
                }
                if (Hdr->Kind == SemDeclKind::Enum)
                {
                    return ReflectTypeKind::Enum;
                }
                if (Hdr->Kind == SemDeclKind::Class)
                {
                    return ReflectTypeKind::Class;
                }
                if (Hdr->Kind == SemDeclKind::Interface)
                {
                    return ReflectTypeKind::Interface;
                }
            }
            return ReflectTypeKind::Struct;
        default:
            return ReflectTypeKind::Void;
        }
    }

    std::expected<std::string, core::Diagnostic> formatReflectTypeName(const SemaSession& Session, hir::TypeId Type, core::SourceId DiagSource, core::SourceRange DiagSpan, std::optional<std::uint64_t> ExplicitLimitOverride)
    {
        const unsigned PtrBits = static_cast<unsigned>(Session.target().pointerWidth());
        const std::uint64_t TargetMax = (std::uint64_t{1U} << (PtrBits - 1U)) - 1U;
        const std::uint64_t Limit = ExplicitLimitOverride.has_value() ? std::min(*ExplicitLimitOverride, TargetMax) : TargetMax;

        ReflectTypeNameFormatter Formatter(Session, Limit);
        const auto Measured = Formatter.measureType(Type, false);
        if (!Measured.has_value())
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaReflectTypeNameTooLong>(DiagSpan, Limit).source(DiagSource).build());
        }
        return Formatter.emitType(Type, *Measured, false);
    }

    void computeReflectInterfaceLists(const SemaSession& Session, hir::TypeId QueryType, std::vector<hir::TypeId>& OutDirect, std::vector<hir::TypeId>& OutAll)
    {
        OutDirect.clear();
        OutAll.clear();
        INK_RETURN_IF(!QueryType.valid() || !Session.typeTable().contains(QueryType));
        const auto* Hier = Session.findNominalHierarchy(QueryType);
        INK_RETURN_IF(Hier == nullptr);

        // 1. Direct interfaces in expanded declaration order, deduplicated by canonical TypeId.
        std::unordered_set<hir::TypeId> SeenDirect;
        for (const hir::TypeId Iface : Hier->DirectInterfaces)
        {
            if (Iface != QueryType && SeenDirect.insert(Iface).second)
            {
                OutDirect.push_back(Iface);
            }
        }

        // 2. Build BFS queue: direct interfaces of QueryType, then direct interfaces of each base class (near-to-far),
        //    then expand each queued interface's direct parent interfaces in enqueue order.
        std::vector<hir::TypeId> Queue;
        std::unordered_set<hir::TypeId> Enqueued;
        auto Enqueue = [&](hir::TypeId Iface)
        {
            if (Iface.valid() && Iface != QueryType && Enqueued.insert(Iface).second)
            {
                Queue.push_back(Iface);
            }
        };

        for (const hir::TypeId Iface : OutDirect)
        {
            Enqueue(Iface);
        }
        for (hir::TypeId Base = Hier->DirectBaseClass; Base.valid();)
        {
            const auto* BaseHier = Session.findNominalHierarchy(Base);
            if (!BaseHier)
            {
                break;
            }
            for (const hir::TypeId BI : BaseHier->DirectInterfaces)
            {
                Enqueue(BI);
            }
            Base = BaseHier->DirectBaseClass;
        }
        for (std::size_t Idx = 0U; Idx < Queue.size(); ++Idx)
        {
            if (const auto* IHier = Session.findNominalHierarchy(Queue[Idx]))
            {
                for (const hir::TypeId Parent : IHier->DirectInterfaces)
                {
                    Enqueue(Parent);
                }
            }
        }

        // 3. Topological sort (sub-interfaces before parent interfaces), tie-breaking by earliest enqueue index.
        std::unordered_map<hir::TypeId, std::size_t> IndexOf;
        for (std::size_t I = 0U; I < Queue.size(); ++I)
        {
            IndexOf.emplace(Queue[I], I);
        }
        std::vector<std::vector<std::size_t>> Parents(Queue.size());
        std::vector<std::size_t> UnemittedSubCount(Queue.size(), 0U);
        for (std::size_t I = 0U; I < Queue.size(); ++I)
        {
            if (const auto* IHier = Session.findNominalHierarchy(Queue[I]))
            {
                std::unordered_set<std::size_t> SeenEdge;
                for (const hir::TypeId Parent : IHier->DirectInterfaces)
                {
                    if (const auto PIt = IndexOf.find(Parent); PIt != IndexOf.end() && PIt->second != I && SeenEdge.insert(PIt->second).second)
                    {
                        Parents[I].push_back(PIt->second);
                        ++UnemittedSubCount[PIt->second];
                    }
                }
            }
        }
        std::vector<bool> Emitted(Queue.size(), false);
        OutAll.reserve(Queue.size());
        for (std::size_t Step = 0U; Step < Queue.size(); ++Step)
        {
            std::size_t Pick = Queue.size();
            for (std::size_t I = 0U; I < Queue.size(); ++I)
            {
                if (!Emitted[I] && UnemittedSubCount[I] == 0U)
                {
                    Pick = I;
                    break;
                }
            }
            if (Pick == Queue.size())
            {
                // Fallback if a malformed cycle exists: pick earliest unemitted.
                for (std::size_t I = 0U; I < Queue.size(); ++I)
                {
                    if (!Emitted[I])
                    {
                        Pick = I;
                        break;
                    }
                }
            }
            Emitted[Pick] = true;
            OutAll.push_back(Queue[Pick]);
            for (const std::size_t ParentIdx : Parents[Pick])
            {
                if (UnemittedSubCount[ParentIdx] > 0U)
                {
                    --UnemittedSubCount[ParentIdx];
                }
            }
        }
    }

    std::vector<ReflectMethodEntry> collectOrderedReflectMethods(const SemaSession& Session, hir::TypeId NominalType)
    {
        std::vector<ReflectMethodEntry> Result;
        INK_RETURN_IF(!NominalType.valid() || !Session.typeTable().contains(NominalType), Result);
        const hir::SemType& T = Session.typeTable().get(NominalType);
        const hir::DefId NomDef = T.NominalDef;
        INK_RETURN_IF(!NomDef.valid(), Result);
        const bool IsClass = hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsClass);
        const bool IsInterface = hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsInterface);
        const auto* Hier = Session.findNominalHierarchy(NominalType);

        // Step 1: Primary definition chain (root-to-derived for classes, self-only for structs/unions/enums/interfaces).
        std::vector<hir::TypeId> ClassChain;
        if (IsClass)
        {
            for (hir::TypeId Cur = NominalType; Cur.valid();)
            {
                ClassChain.push_back(Cur);
                const auto* Info = Session.layoutTable().findNominalInfo(Cur);
                Cur = Info ? Info->DirectBaseType : hir::TypeId{};
            }
            std::reverse(ClassChain.begin(), ClassChain.end());
        }
        else
        {
            ClassChain.push_back(NominalType);
        }

        // Map virtual intro decl -> slot index, and collect all virtual slot defs to prevent duplicating overrides.
        std::unordered_map<std::uint64_t, std::size_t> VirtualIntroToSlot;
        std::unordered_set<std::uint64_t> AllVirtualMethodDefs;
        if (IsClass && Hier != nullptr)
        {
            for (std::size_t S = 0U; S < Hier->VirtualIntroDecls.size() && S < Hier->MethodSlots.size(); ++S)
            {
                VirtualIntroToSlot[Hier->VirtualIntroDecls[S].MethodDef.packed()] = S;
                AllVirtualMethodDefs.insert(Hier->VirtualIntroDecls[S].MethodDef.packed());
                AllVirtualMethodDefs.insert(Hier->MethodSlots[S].MethodDef.packed());
            }
            // Also mark intermediate overrides in base classes so they don't get emitted as separate entries.
            for (const hir::TypeId BaseLayer : ClassChain)
            {
                if (const auto* BaseHier = Session.findNominalHierarchy(BaseLayer))
                {
                    for (const auto& SlotM : BaseHier->MethodSlots)
                    {
                        AllVirtualMethodDefs.insert(SlotM.MethodDef.packed());
                    }
                }
            }
        }

        std::unordered_set<std::uint64_t> EmittedVirtualSlots;
        for (const hir::TypeId LayerType : ClassChain)
        {
            const auto& LayerT = Session.typeTable().get(LayerType);
            const ExpandedContainer* Cont = Session.findExpandedContainer(LayerT.NominalDef, LayerT.InstanceKey);
            if (Cont == nullptr && LayerT.Kind == hir::SemTypeKind::Slice)
            {
                Cont = Session.findExpandedContainer(LayerT.NominalDef, nullptr);
            }
            if (Cont == nullptr)
            {
                continue;
            }
            for (const hir::DefId MemberDef : Cont->OrderedDecls)
            {
                const SemDeclHeader* MHdr = Session.findLoadedDeclHeader(MemberDef);
                if (MHdr == nullptr || MHdr->IsSynthesized)
                {
                    continue;
                }
                const bool IsMethodKind = MHdr->Kind == SemDeclKind::Method || MHdr->Kind == SemDeclKind::Constructor || MHdr->Kind == SemDeclKind::InitHookMethod || MHdr->Kind == SemDeclKind::DeinitMethod || MHdr->Kind == SemDeclKind::ExplicitInterfaceImplMethod;
                if (!IsMethodKind)
                {
                    continue;
                }
                const SemFunctionDetail* FnDet = Session.findFunctionDetail(MemberDef, LayerT.InstanceKey);
                if (FnDet == nullptr && LayerT.InstanceKey != nullptr)
                {
                    FnDet = Session.findFunctionDetail(MemberDef, nullptr);
                }

                // Class virtual method handling: keep first-declaration slot position with effective override declaration.
                if (IsClass && Hier != nullptr)
                {
                    if (const auto VIt = VirtualIntroToSlot.find(MemberDef.packed()); VIt != VirtualIntroToSlot.end())
                    {
                        const std::size_t SlotIdx = VIt->second;
                        if (EmittedVirtualSlots.insert(SlotIdx).second)
                        {
                            const hir::ResolvedMethodRef Effective = Hier->MethodSlots[SlotIdx];
                            const auto* EffHdr = Session.findLoadedDeclHeader(Effective.MethodDef);
                            hir::TypeId DeclOwner = LayerType;
                            if (EffHdr != nullptr && EffHdr->OwnerDef.valid())
                            {
                                DeclOwner = Session.typeTable().findNominal(EffHdr->OwnerDef, Effective.InstanceKey).value_or(LayerType);
                            }
                            const auto* EffDet = Session.findFunctionDetail(Effective.MethodDef, Effective.InstanceKey);
                            ReflectMethodEntry Entry;
                            Entry.SelectedMethod = Effective;
                            Entry.DeclaringOwnerType = DeclOwner;
                            Entry.SourceInterface = (EffDet && EffDet->ExplicitInterfaceType.valid()) ? EffDet->ExplicitInterfaceType : hir::TypeId{};
                            Entry.IsAdoptedDefault = false;
                            Entry.IsEffectiveVirtual = true;
                            Result.push_back(Entry);
                        }
                        continue;
                    }
                    if (AllVirtualMethodDefs.contains(MemberDef.packed()) || (FnDet != nullptr && FnDet->IsOverride))
                    {
                        // Check if this is a class virtual override (as opposed to an interface default override).
                        bool IsClassVirtualOverride = AllVirtualMethodDefs.contains(MemberDef.packed());
                        if (IsClassVirtualOverride)
                        {
                            continue;
                        }
                    }
                }

                ReflectMethodEntry Entry;
                Entry.SelectedMethod = hir::ResolvedMethodRef{MemberDef, LayerT.InstanceKey};
                Entry.DeclaringOwnerType = LayerType;
                if (IsInterface)
                {
                    Entry.SourceInterface = LayerType;
                    Entry.IsEffectiveVirtual = true;
                }
                else
                {
                    Entry.SourceInterface = (FnDet && FnDet->ExplicitInterfaceType.valid()) ? FnDet->ExplicitInterfaceType : hir::TypeId{};
                    Entry.IsEffectiveVirtual = IsClass && (MHdr->Kind == SemDeclKind::DeinitMethod || (FnDet != nullptr && FnDet->IsVirtual));
                }
                Entry.IsAdoptedDefault = false;
                Result.push_back(Entry);
            }
        }

        // Step 2: Traverse AllInterfaces in reflect-interfaces order.
        std::vector<hir::TypeId> DirectIfaces;
        std::vector<hir::TypeId> AllIfaces;
        computeReflectInterfaceLists(Session, NominalType, DirectIfaces, AllIfaces);

        if (IsInterface)
        {
            std::unordered_set<std::uint64_t> SeenIfaceMethods;
            for (const auto& E : Result)
            {
                SeenIfaceMethods.insert(E.SelectedMethod.MethodDef.packed());
            }
            for (const hir::TypeId ParentIface : AllIfaces)
            {
                const auto& PT = Session.typeTable().get(ParentIface);
                const ExpandedContainer* PCont = Session.findExpandedContainer(PT.NominalDef, PT.InstanceKey);
                if (!PCont)
                {
                    continue;
                }
                for (const hir::DefId MDef : PCont->OrderedDecls)
                {
                    const SemDeclHeader* MHdr = Session.findLoadedDeclHeader(MDef);
                    if (!MHdr || MHdr->IsSynthesized || MHdr->Kind != SemDeclKind::Method)
                    {
                        continue;
                    }
                    if (!SeenIfaceMethods.insert(MDef.packed()).second)
                    {
                        continue;
                    }
                    ReflectMethodEntry Entry;
                    Entry.SelectedMethod = hir::ResolvedMethodRef{MDef, PT.InstanceKey};
                    Entry.DeclaringOwnerType = ParentIface;
                    Entry.SourceInterface = ParentIface;
                    Entry.IsAdoptedDefault = false;
                    Entry.IsEffectiveVirtual = true;
                    Result.push_back(Entry);
                }
            }
        }
        else if (Hier != nullptr)
        {
            // Concrete implementing types append only adopted interface default methods, deduplicated by InterfaceMethodIdentity.
            std::vector<InterfaceMethodIdentity> SeenAdopted;
            for (const hir::TypeId Iface : AllIfaces)
            {
                const auto BindIt = Hier->InterfaceBindings.find(Iface);
                if (BindIt == Hier->InterfaceBindings.end())
                {
                    continue;
                }
                for (const InterfaceSlotBinding& Slot : BindIt->second)
                {
                    if (!Slot.IsAdoptedDefault || !Slot.BoundImpl.valid())
                    {
                        continue;
                    }
                    if (std::ranges::contains(SeenAdopted, Slot.Requirement))
                    {
                        continue;
                    }
                    SeenAdopted.push_back(Slot.Requirement);
                    const hir::TypeId OriginIface = Slot.DefaultOriginInterface.valid() ? Slot.DefaultOriginInterface : Slot.Requirement.DeclaringInterface;
                    ReflectMethodEntry Entry;
                    Entry.SelectedMethod = Slot.BoundImpl;
                    Entry.DeclaringOwnerType = OriginIface;
                    Entry.SourceInterface = OriginIface;
                    Entry.IsAdoptedDefault = true;
                    Entry.IsEffectiveVirtual = false;
                    Result.push_back(Entry);
                }
            }
        }

        return Result;
    }

    std::string extractAttributeShortName(const SemaSession& Session, const AppliedAttribute& Attr)
    {
        if (Attr.BuiltinKind != BuiltinAttrKind::None)
        {
            if (const BuiltinAttrDescriptor* Desc = builtinAttribute(Attr.BuiltinKind))
            {
                return std::string(Desc->Name);
            }
        }
        if (Attr.AttrDefId.valid())
        {
            if (const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(Attr.AttrDefId); Hdr != nullptr && Hdr->Name != core::NAME_None)
            {
                return std::string(core::NamePool::instance().text(Hdr->Name));
            }
        }
        return {};
    }

    ComptimeReflectBuilder::ComptimeReflectBuilder(SemaSession& Session) noexcept
        : Session(Session)
    {
    }

    ComptimeValue ComptimeReflectBuilder::buildStringValue(std::string Text) const
    {
        return ComptimeValue::makeString(Session.typeTable().builtinString(), std::move(Text));
    }

    ComptimeValue ComptimeReflectBuilder::buildBoolValue(bool Value) const
    {
        return ComptimeValue::makeBool(Session.typeTable().builtinBool(), Value);
    }

    ComptimeValue ComptimeReflectBuilder::buildUSizeValue(std::uint64_t Value) const
    {
        const auto Bits = core::IntegerBits::fromUnsigned(static_cast<std::uint32_t>(Session.target().pointerWidth()), Value);
        return ComptimeValue::makeUnsignedInt(Session.typeTable().builtinSizeInt(hir::Signedness::Unsigned), *Bits);
    }

    ComptimeValue ComptimeReflectBuilder::buildEnumOrdinalValue(hir::TypeId EnumType, std::uint64_t Ordinal) const
    {
        const auto* Info = Session.layoutTable().findNominalInfo(EnumType);
        const hir::TypeId TagTy = (Info && Info->EnumTagType.valid()) ? Info->EnumTagType : Session.typeTable().builtinInt(64U, hir::Signedness::Signed);
        const auto& TagInfo = Session.typeTable().get(TagTy);
        const std::uint32_t Width = hir::integerBitWidth(TagInfo, Session.target());
        const bool Signed = hir::isSignedIntegerType(TagInfo);
        if (Signed)
        {
            return ComptimeValue::makeSignedInt(EnumType, *core::IntegerBits::fromSigned(Width, static_cast<std::int64_t>(Ordinal)));
        }
        return ComptimeValue::makeUnsignedInt(EnumType, *core::IntegerBits::fromUnsigned(Width, Ordinal));
    }

    ComptimeValue ComptimeReflectBuilder::buildSliceValue(hir::TypeId ElemType, std::vector<ComptimeValue> Elements) const
    {
        const hir::TypeId SliceTy = Session.typeTable().internSlice(ElemType, hir::Qualifier::Const);
        if (Elements.empty())
        {
            return ComptimeValue::makeSliceView(SliceTy, ConstPtrVal::makeNull(true), 0U);
        }
        const std::uint64_t Len = Elements.size();
        ComptimeReadonlySlot Slot;
        Slot.ElementType = ElemType;
        Slot.Elements = std::move(Elements);
        Slot.LogicalLength = Len;
        const std::uint32_t SlotId = Session.constValPool().internReadonlySlot(std::move(Slot));
        ConstPtrVal Ptr;
        Ptr.Origin = PtrOriginKind::ReadonlySequence;
        Ptr.AllocOrBlobId = SlotId;
        Ptr.IsReadonly = true;
        Ptr.IsNull = false;
        return ComptimeValue::makeSliceView(SliceTy, std::move(Ptr), Len);
    }

    hir::TypeId ComptimeReflectBuilder::resolveOptionalInstanceType(hir::TypeId InnerType) const
    {
        const auto OptDef = Session.wellKnownItems().tryGet(WellKnownItemKind::OptionalType);
        INK_RETURN_IF(!OptDef.has_value(), hir::TypeId{});
        const std::array<hir::GenericArg, 1U> Args = {hir::GenericArg::makeType(InnerType)};
        const hir::MonomorphKey* Key = Session.internMonomorphKey(hir::MonomorphKey{.ParentInstance = nullptr, .TemplateDef = *OptDef, .CanonicalArgs = Args});
        if (const auto Found = Session.typeTable().findNominal(*OptDef, Key))
        {
            return *Found;
        }
        return Session.typeTable().internNominalInstance(*OptDef, *Key, hir::TypeFlags::None);
    }

    ComptimeValue ComptimeReflectBuilder::buildOptionalValue(hir::TypeId InnerType, std::optional<ComptimeValue> Payload) const
    {
        const hir::TypeId OptTy = resolveOptionalInstanceType(InnerType);
        hir::TypeId StorageTy = Session.typeTable().builtinVoid();
        if (const auto* OptInfo = Session.layoutTable().findNominalInfo(OptTy); OptInfo != nullptr && !OptInfo->Fields.empty())
        {
            StorageTy = OptInfo->Fields[0].FieldType;
        }
        ComptimeValue UnionVal = Payload.has_value()
                                     ? ComptimeValue::makeUnion(StorageTy, 1U, std::move(*Payload))
                                     : ComptimeValue::makeUnion(StorageTy, 0U, ComptimeValue::makeUnsignedInt(Session.typeTable().builtinInt(8U, hir::Signedness::Unsigned), *core::IntegerBits::fromUnsigned(8U, 0U)));
        return ComptimeValue::makeAggregate(OptTy, {std::move(UnionVal), buildBoolValue(Payload.has_value())});
    }

    std::vector<std::string> ComptimeReflectBuilder::formatBuiltinAttrRawArgs(const AppliedAttribute& Attr) const
    {
        std::vector<std::string> Out;
        if (Attr.BuiltinKind == BuiltinAttrKind::None || !Attr.IsEvaluated)
        {
            return Out;
        }
        const BuiltinAttrDescriptor* Desc = builtinAttribute(Attr.BuiltinKind);
        if (!Desc)
        {
            return Out;
        }
        if (Desc->Shape == BuiltinArgShape::LintNames)
        {
            for (const LintIdentifier& Ident : Attr.RawLintIdentifiers)
            {
                Out.emplace_back(core::NamePool::instance().text(Ident.Name));
            }
            return Out;
        }
        if (!Attr.EvaluatedArgs.empty())
        {
            for (const hir::ConstValId Id : Attr.EvaluatedArgs)
            {
                const ComptimeValue& V = Session.constValPool().get(Id);
                switch (V.Kind)
                {
                case ComptimeValueKind::String:
                    Out.push_back(V.stringValue());
                    break;
                case ComptimeValueKind::SignedInt:
                    Out.push_back(V.intValue().toDecimalString(true));
                    break;
                case ComptimeValueKind::UnsignedInt:
                    Out.push_back(V.intValue().toDecimalString(false));
                    break;
                case ComptimeValueKind::MetaType:
                    Out.push_back(std::string(hir::TypeTable::builtinName(Session.typeTable().get(V.metaTypeValue()))));
                    break;
                case ComptimeValueKind::Bool:
                    Out.push_back(V.boolValue() ? "true" : "false");
                    break;
                default:
                    break;
                }
            }
            return Out;
        }
        // Apply normalized defaults for zero-arg builtin attributes with optional arguments (meta-reflect-attribute).
        if (Attr.BuiltinKind == BuiltinAttrKind::Inline)
        {
            Out.emplace_back("hint");
        }
        else if (Attr.BuiltinKind == BuiltinAttrKind::Deprecated)
        {
            Out.emplace_back("");
        }
        else if (Attr.BuiltinKind == BuiltinAttrKind::Init)
        {
            Out.emplace_back("0");
        }
        return Out;
    }

    ComptimeValue ComptimeReflectBuilder::buildAttrInfo(const AppliedAttribute& Attr) const
    {
        const auto AttrInfoDef = Session.wellKnownItems().require(WellKnownItemKind::AttrInfoStruct);
        const auto AttrRetDef = Session.wellKnownItems().require(WellKnownItemKind::AttrRetentionEnum);
        const hir::TypeId AttrInfoTy = Session.typeTable().findNominal(AttrInfoDef).value_or(Session.typeTable().internNominal(AttrInfoDef, hir::TypeFlags::None));
        const hir::TypeId AttrRetTy = Session.typeTable().findNominal(AttrRetDef).value_or(Session.typeTable().internNominal(AttrRetDef, hir::TypeFlags::None));
        const hir::TypeId MetaTy = Session.typeTable().builtinMetaType();
        const hir::TypeId StrTy = Session.typeTable().builtinString();

        std::optional<ComptimeValue> AttrTypeOpt;
        if (Attr.BuiltinKind == BuiltinAttrKind::None && Attr.AttrDefId.valid())
        {
            hir::DefId RecordDef = Attr.AttrDefId;
            if (const auto* AttrDef = Session.findAttributeDef(Attr.AttrDefId); AttrDef != nullptr && AttrDef->CompanionRecordStructDef.valid())
            {
                RecordDef = AttrDef->CompanionRecordStructDef;
            }
            if (const auto RecTy = Session.typeTable().findNominal(RecordDef, Attr.AttrInstanceKey))
            {
                AttrTypeOpt = ComptimeValue::makeMetaType(MetaTy, *RecTy);
            }
        }
        std::vector<ComptimeValue> RawArgVals;
        for (std::string& S : formatBuiltinAttrRawArgs(Attr))
        {
            RawArgVals.push_back(buildStringValue(std::move(S)));
        }
        ComptimeValue Val = ComptimeValue::makeAggregate(AttrInfoTy, {
                                                                         buildStringValue(extractAttributeShortName(Session, Attr)),
                                                                         buildOptionalValue(MetaTy, std::move(AttrTypeOpt)),
                                                                         buildEnumOrdinalValue(AttrRetTy, static_cast<std::uint64_t>(Attr.Retention)),
                                                                         buildBoolValue(Attr.IsEvaluated),
                                                                         buildSliceValue(StrTy, std::move(RawArgVals)),
                                                                     });
        Val.HiddenAttrRecordSlotId = Attr.ReadonlyRecordSlotId;
        return Val;
    }

    std::expected<ConstPtrVal, core::Diagnostic> ComptimeReflectBuilder::evalAttrAsRecord(const ComptimeValue& AttrInfoVal, hir::TypeId ExpectedRecordType, core::SourceId CallSource, core::SourceRange CallSpan) const
    {
        if (!isValidPointerTargetType(Session, ExpectedRecordType))
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaAttrAsRecordInvalidType>(CallSpan, formatTypeName(Session, ExpectedRecordType)).source(CallSource).build());
        }
        const std::uint32_t SlotId = AttrInfoVal.HiddenAttrRecordSlotId;
        if (SlotId == ComptimeValue::InvalidIndex || SlotId >= Session.constValPool().attrRecordSlotCount())
        {
            return ConstPtrVal::makeNull(true);
        }
        const ComptimeValue& Record = Session.constValPool().getAttrRecordSlot(SlotId);
        if (Record.Type != ExpectedRecordType)
        {
            return ConstPtrVal::makeNull(true);
        }
        ConstPtrVal Ptr;
        Ptr.Origin = PtrOriginKind::AttrRecordSlot;
        Ptr.AllocOrBlobId = SlotId;
        Ptr.IsReadonly = true;
        Ptr.IsNull = false;
        return Ptr;
    }

    ComptimeValue ComptimeReflectBuilder::buildTemplateParamInfo(const TemplateParamDesc& Param) const
    {
        const auto Def = Session.wellKnownItems().require(WellKnownItemKind::TemplateParamInfoStruct);
        const hir::TypeId Ty = Session.typeTable().findNominal(Def).value_or(Session.typeTable().internNominal(Def, hir::TypeFlags::None));
        const hir::TypeId MetaTy = Session.typeTable().builtinMetaType();
        std::optional<ComptimeValue> ValueTypeOpt;
        if (!Param.IsTypeParam && !Param.TypeIsDependent && Param.ResolvedValueParamType.valid())
        {
            ValueTypeOpt = ComptimeValue::makeMetaType(MetaTy, Param.ResolvedValueParamType);
        }
        return ComptimeValue::makeAggregate(Ty, {
                                                    buildStringValue(Param.Name != core::NAME_None ? std::string(core::NamePool::instance().text(Param.Name)) : std::string{}),
                                                    buildBoolValue(Param.IsTypeParam),
                                                    buildOptionalValue(MetaTy, std::move(ValueTypeOpt)),
                                                    buildBoolValue(Param.IsPack),
                                                    buildBoolValue(Param.HasDefault),
                                                });
    }

    ComptimeValue ComptimeReflectBuilder::buildParamInfo(const SemParamDetail& Param) const
    {
        const auto Def = Session.wellKnownItems().require(WellKnownItemKind::ParamInfoStruct);
        const hir::TypeId Ty = Session.typeTable().findNominal(Def).value_or(Session.typeTable().internNominal(Def, hir::TypeFlags::None));
        const hir::TypeId MetaTy = Session.typeTable().builtinMetaType();
        std::optional<ComptimeValue> ParamTyOpt;
        if (Param.Type.valid() && Param.Type != Session.typeTable().builtinError())
        {
            hir::TypeId Reported = Param.Type;
            if (Param.IsForward && Session.typeTable().get(Reported).Kind == hir::SemTypeKind::Reference)
            {
                Reported = Session.typeTable().get(Reported).ElementType;
            }
            ParamTyOpt = ComptimeValue::makeMetaType(MetaTy, Reported);
        }
        return ComptimeValue::makeAggregate(Ty, {
                                                    buildStringValue((!Param.IsAnonymous && Param.Name != core::NAME_None) ? std::string(core::NamePool::instance().text(Param.Name)) : std::string{}),
                                                    buildOptionalValue(MetaTy, std::move(ParamTyOpt)),
                                                    buildBoolValue(Param.IsPack),
                                                    buildBoolValue(Param.IsForward),
                                                    buildBoolValue(Param.DefaultAst != nullptr),
                                                });
    }

    ComptimeValue ComptimeReflectBuilder::buildFieldInfo(hir::DefId FieldDef, hir::TypeId QueryHostType, hir::TypeId DeclaringOwnerType, std::optional<std::uint64_t> FieldOffset) const
    {
        const auto Def = Session.wellKnownItems().require(WellKnownItemKind::FieldInfoStruct);
        const auto AttrDef = Session.wellKnownItems().require(WellKnownItemKind::AttrInfoStruct);
        const hir::TypeId FieldInfoTy = Session.typeTable().findNominal(Def).value_or(Session.typeTable().internNominal(Def, hir::TypeFlags::None));
        const hir::TypeId AttrInfoTy = Session.typeTable().findNominal(AttrDef).value_or(Session.typeTable().internNominal(AttrDef, hir::TypeFlags::None));
        const hir::TypeId MetaTy = Session.typeTable().builtinMetaType();
        const hir::TypeId USizeTy = Session.typeTable().builtinSizeInt(hir::Signedness::Unsigned);

        const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(FieldDef);
        const auto* OwnerInst = Session.typeTable().get(DeclaringOwnerType).InstanceKey;
        const SemVarDetail* VarDet = Session.findVarDetail(FieldDef, OwnerInst);
        if (!VarDet && OwnerInst != nullptr)
        {
            VarDet = Session.findVarDetail(FieldDef, nullptr);
        }
        const DeclAttrSummary* Attrs = nullptr;
        if (OwnerInst != nullptr)
        {
            if (const auto* InstAttrs = Session.findInstantiatedAttrs(FieldDef, OwnerInst))
            {
                Attrs = InstAttrs->DecodedAttrs;
            }
        }
        if (Attrs == nullptr)
        {
            Attrs = Session.findDecodedHeaderAttrs(FieldDef);
        }
        const bool IsStatic = Hdr != nullptr && (Hdr->IsStatic || Hdr->Kind == SemDeclKind::StaticField);
        const bool IsPublic = Hdr != nullptr && Hdr->Visibility == frontend::ast::VisibilityKind::Public;
        const bool IsConst = VarDet != nullptr && VarDet->Mutability == frontend::ast::MutabilityKind::Const;
        const bool IsComptime = Hdr != nullptr && Hdr->IsComptime;
        const bool IsMutable = Attrs != nullptr && Attrs->IsMutableField;
        const bool HasDefault = VarDet != nullptr && (VarDet->HasInitializer || VarDet->DefaultExprAst != nullptr);
        const hir::TypeId FieldTy = VarDet != nullptr && VarDet->Type.valid() ? VarDet->Type : Session.typeTable().builtinError();

        std::optional<ComptimeValue> OffsetOpt;
        if (!IsStatic && FieldOffset.has_value())
        {
            OffsetOpt = buildUSizeValue(*FieldOffset);
        }
        std::vector<ComptimeValue> AttrVals;
        if (Hdr != nullptr)
        {
            std::span<const AppliedAttribute> EffectiveAttrs = Hdr->AppliedAttrs;
            if (OwnerInst != nullptr)
            {
                if (const auto* InstAttrs = Session.findInstantiatedAttrs(FieldDef, OwnerInst); InstAttrs != nullptr && !InstAttrs->AppliedAttrs.empty())
                {
                    EffectiveAttrs = InstAttrs->AppliedAttrs;
                }
            }
            for (const AppliedAttribute& A : EffectiveAttrs)
            {
                AttrVals.push_back(buildAttrInfo(A));
            }
        }
        ComptimeValue Val = ComptimeValue::makeAggregate(FieldInfoTy, {
                                                                          buildStringValue(Hdr && Hdr->Name != core::NAME_None ? std::string(core::NamePool::instance().text(Hdr->Name)) : std::string{}),
                                                                          ComptimeValue::makeMetaType(MetaTy, FieldTy),
                                                                          ComptimeValue::makeMetaType(MetaTy, DeclaringOwnerType),
                                                                          buildOptionalValue(USizeTy, std::move(OffsetOpt)),
                                                                          buildBoolValue(IsPublic),
                                                                          buildBoolValue(IsConst),
                                                                          buildBoolValue(IsStatic),
                                                                          buildBoolValue(IsComptime),
                                                                          buildBoolValue(IsMutable),
                                                                          buildBoolValue(HasDefault),
                                                                          buildSliceValue(AttrInfoTy, std::move(AttrVals)),
                                                                      });
        Val.HiddenBoundMemberDef = FieldDef;
        Val.HiddenBoundOwnerType = QueryHostType;
        Val.HiddenBoundMemberInstance = OwnerInst;
        return Val;
    }

    ComptimeValue ComptimeReflectBuilder::buildMethodInfo(const ReflectMethodEntry& Entry, hir::TypeId QueryHostType) const
    {
        const auto Def = Session.wellKnownItems().require(WellKnownItemKind::MethodInfoStruct);
        const auto ParamDef = Session.wellKnownItems().require(WellKnownItemKind::ParamInfoStruct);
        const auto TParamDef = Session.wellKnownItems().require(WellKnownItemKind::TemplateParamInfoStruct);
        const auto AttrDef = Session.wellKnownItems().require(WellKnownItemKind::AttrInfoStruct);
        const hir::TypeId MethodInfoTy = Session.typeTable().findNominal(Def).value_or(Session.typeTable().internNominal(Def, hir::TypeFlags::None));
        const hir::TypeId ParamInfoTy = Session.typeTable().findNominal(ParamDef).value_or(Session.typeTable().internNominal(ParamDef, hir::TypeFlags::None));
        const hir::TypeId TParamInfoTy = Session.typeTable().findNominal(TParamDef).value_or(Session.typeTable().internNominal(TParamDef, hir::TypeFlags::None));
        const hir::TypeId AttrInfoTy = Session.typeTable().findNominal(AttrDef).value_or(Session.typeTable().internNominal(AttrDef, hir::TypeFlags::None));
        const hir::TypeId MetaTy = Session.typeTable().builtinMetaType();
        const hir::TypeId StrTy = Session.typeTable().builtinString();

        const hir::DefId MethodDef = Entry.SelectedMethod.MethodDef;
        const hir::MonomorphKey* InstKey = Entry.SelectedMethod.InstanceKey;
        const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(MethodDef);
        const SemFunctionDetail* FnDet = Session.findFunctionDetail(MethodDef, InstKey);
        if (!FnDet && InstKey != nullptr)
        {
            FnDet = Session.findFunctionDetail(MethodDef, nullptr);
        }
        const DeclAttrSummary* Attrs = nullptr;
        if (InstKey != nullptr)
        {
            if (const auto* InstAttrs = Session.findInstantiatedAttrs(MethodDef, InstKey))
            {
                Attrs = InstAttrs->DecodedAttrs;
            }
        }
        if (Attrs == nullptr)
        {
            Attrs = Session.findDecodedHeaderAttrs(MethodDef);
        }
        const auto* FnAst = Hdr && Hdr->AstDecl && Hdr->AstDecl->getKind() == frontend::ast::DeclKind::Func ? frontend::ast::cast<frontend::ast::FuncDecl>(Hdr->AstDecl) : nullptr;

        std::optional<ComptimeValue> SourceIfaceOpt;
        if (Entry.SourceInterface.valid())
        {
            SourceIfaceOpt = ComptimeValue::makeMetaType(MetaTy, Entry.SourceInterface);
        }

        std::optional<ComptimeValue> SelfParamOpt;
        if (FnDet != nullptr && FnDet->Signature.HasReceiver)
        {
            SemParamDetail SelfP;
            SelfP.Name = core::NamePool::instance().intern("self");
            SelfP.Type = FnDet->Signature.CanonicalSig.ReceiverType;
            SelfParamOpt = buildParamInfo(SelfP);
        }
        else if (FnAst != nullptr && FnAst->Receiver.has_value())
        {
            SemParamDetail SelfP;
            SelfP.Name = core::NamePool::instance().intern("self");
            const auto Mod = FnAst->Receiver->Modifier;
            SelfP.Type = Mod == frontend::ast::RefModifierKind::None ? Entry.DeclaringOwnerType : Session.typeTable().internReference(Entry.DeclaringOwnerType, Mod == frontend::ast::RefModifierKind::ConstRef ? hir::Qualifier::Const : hir::Qualifier::Mut);
            SelfParamOpt = buildParamInfo(SelfP);
        }

        std::vector<ComptimeValue> ParamVals;
        if (FnDet != nullptr)
        {
            for (const SemParamDetail& P : FnDet->Signature.Params)
            {
                ParamVals.push_back(buildParamInfo(P));
            }
        }
        else if (FnAst != nullptr)
        {
            for (const frontend::ast::Param& PNode : FnAst->Params.Params)
            {
                if (const auto* Normal = PNode.normal())
                {
                    SemParamDetail P;
                    P.IsAnonymous = Normal->Name.isDiscard();
                    P.Name = Normal->Name.isIdentifier() ? Normal->Name.identifier() : core::NAME_None;
                    P.IsPack = Normal->IsPack;
                    P.IsForward = Normal->IsForward;
                    P.DefaultAst = Normal->DefaultValue;
                    ParamVals.push_back(buildParamInfo(P));
                }
            }
        }

        std::optional<ComptimeValue> RetTypeOpt;
        if (FnDet != nullptr && FnDet->Signature.CanonicalSig.ReturnType.valid() && FnDet->Signature.CanonicalSig.ReturnType != Session.typeTable().builtinError())
        {
            RetTypeOpt = ComptimeValue::makeMetaType(MetaTy, FnDet->Signature.CanonicalSig.ReturnType);
        }

        const bool IsPublic = Hdr != nullptr && (Hdr->Visibility == frontend::ast::VisibilityKind::Public || Entry.IsAdoptedDefault || hir::hasTypeFlag(Session.typeTable().get(Entry.DeclaringOwnerType).Flags, hir::TypeFlags::IsInterface));
        const bool IsStatic = Hdr != nullptr && Hdr->IsStatic;
        const bool IsComptime = Hdr != nullptr && Hdr->IsComptime;
        const bool IsGeneric = Hdr != nullptr && Hdr->IsTemplate;
        const bool HasBody = FnDet != nullptr ? FnDet->HasBody : (FnAst != nullptr && FnAst->Body != nullptr);
        const bool IsAbstract = hir::hasTypeFlag(Session.typeTable().get(Entry.DeclaringOwnerType).Flags, hir::TypeFlags::IsInterface) && !HasBody;
        const bool IsOverride = (FnDet != nullptr && FnDet->IsOverride) || (Attrs != nullptr && Attrs->IsOverride);
        const bool IsFinal = Attrs != nullptr && Attrs->IsFinal;
        const bool IsNoreturn = (FnDet != nullptr && FnDet->IsNoReturn) || (Attrs != nullptr && Attrs->IsNoReturn);

        std::optional<ComptimeValue> AbiOpt;
        const hir::AbiKind EffectiveAbi = FnDet != nullptr ? FnDet->Signature.CanonicalSig.Abi : (Attrs && Attrs->HasExplicitAbi ? Attrs->ExplicitAbi : hir::AbiKind::Ink);
        if (EffectiveAbi != hir::AbiKind::Ink)
        {
            AbiOpt = buildStringValue(std::string(hir::describeAbi(EffectiveAbi).DisplayName));
        }

        std::vector<ComptimeValue> TParamVals;
        if (const TemplateSkeleton* Skel = Session.findTemplateSkeleton(MethodDef))
        {
            for (const TemplateParamDesc& TP : Skel->Params)
            {
                TParamVals.push_back(buildTemplateParamInfo(TP));
            }
        }

        std::vector<ComptimeValue> AttrVals;
        if (Hdr != nullptr)
        {
            std::span<const AppliedAttribute> EffectiveAttrs = Hdr->AppliedAttrs;
            if (InstKey != nullptr)
            {
                if (const auto* InstAttrs = Session.findInstantiatedAttrs(MethodDef, InstKey); InstAttrs != nullptr && !InstAttrs->AppliedAttrs.empty())
                {
                    EffectiveAttrs = InstAttrs->AppliedAttrs;
                }
            }
            for (const AppliedAttribute& A : EffectiveAttrs)
            {
                AttrVals.push_back(buildAttrInfo(A));
            }
        }

        ComptimeValue Val = ComptimeValue::makeAggregate(MethodInfoTy, {
                                                                           buildOptionalValue(MetaTy, std::move(SourceIfaceOpt)),
                                                                           buildStringValue(Hdr && Hdr->Name != core::NAME_None ? std::string(core::NamePool::instance().text(Hdr->Name)) : std::string{}),
                                                                           buildOptionalValue(ParamInfoTy, std::move(SelfParamOpt)),
                                                                           buildSliceValue(ParamInfoTy, std::move(ParamVals)),
                                                                           buildOptionalValue(MetaTy, std::move(RetTypeOpt)),
                                                                           buildBoolValue(IsPublic),
                                                                           buildBoolValue(IsStatic),
                                                                           buildBoolValue(IsComptime),
                                                                           buildBoolValue(IsGeneric),
                                                                           buildBoolValue(IsAbstract),
                                                                           buildBoolValue(HasBody),
                                                                           buildBoolValue(Entry.IsEffectiveVirtual),
                                                                           buildBoolValue(IsOverride),
                                                                           buildBoolValue(IsFinal),
                                                                           buildBoolValue(IsNoreturn),
                                                                           buildOptionalValue(StrTy, std::move(AbiOpt)),
                                                                           buildSliceValue(TParamInfoTy, std::move(TParamVals)),
                                                                           buildSliceValue(AttrInfoTy, std::move(AttrVals)),
                                                                       });
        Val.HiddenBoundMemberDef = MethodDef;
        Val.HiddenBoundOwnerType = QueryHostType;
        Val.HiddenBoundMemberInstance = InstKey;
        return Val;
    }

    ComptimeValue ComptimeReflectBuilder::buildVariantInfo(hir::DefId VariantDef, hir::TypeId EnumType) const
    {
        const auto VarDef = Session.wellKnownItems().require(WellKnownItemKind::VariantInfoStruct);
        const auto DiscDef = Session.wellKnownItems().require(WellKnownItemKind::DiscriminantValueStruct);
        const auto AttrDef = Session.wellKnownItems().require(WellKnownItemKind::AttrInfoStruct);
        const hir::TypeId VariantInfoTy = Session.typeTable().findNominal(VarDef).value_or(Session.typeTable().internNominal(VarDef, hir::TypeFlags::None));
        const hir::TypeId DiscTy = Session.typeTable().findNominal(DiscDef).value_or(Session.typeTable().internNominal(DiscDef, hir::TypeFlags::None));
        const hir::TypeId AttrInfoTy = Session.typeTable().findNominal(AttrDef).value_or(Session.typeTable().internNominal(AttrDef, hir::TypeFlags::None));
        const hir::TypeId I64Ty = Session.typeTable().builtinInt(64U, hir::Signedness::Signed);
        const hir::TypeId U64Ty = Session.typeTable().builtinInt(64U, hir::Signedness::Unsigned);

        const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(VariantDef);
        const SemEnumVariantDetail* VDet = Session.findEnumVariantDetail(VariantDef);
        const auto* NomInfo = Session.layoutTable().findNominalInfo(EnumType);
        const hir::TypeId TagTy = (NomInfo && NomInfo->EnumTagType.valid()) ? NomInfo->EnumTagType : I64Ty;
        const bool IsSigned = hir::isSignedIntegerType(Session.typeTable().get(TagTy));

        std::int64_t SignedVal = 0;
        std::uint64_t UnsignedVal = 0U;
        if (VDet != nullptr)
        {
            if (IsSigned)
            {
                SignedVal = VDet->Discriminant.tryGetInt64().value_or(0);
                UnsignedVal = static_cast<std::uint64_t>(SignedVal);
            }
            else
            {
                UnsignedVal = VDet->Discriminant.tryGetUInt64().value_or(0U);
                SignedVal = static_cast<std::int64_t>(UnsignedVal);
            }
        }
        ComptimeValue DiscVal = ComptimeValue::makeAggregate(DiscTy, {
                                                                         buildBoolValue(IsSigned),
                                                                         ComptimeValue::makeSignedInt(I64Ty, *core::IntegerBits::fromSigned(64U, SignedVal)),
                                                                         ComptimeValue::makeUnsignedInt(U64Ty, *core::IntegerBits::fromUnsigned(64U, UnsignedVal)),
                                                                     });

        std::vector<ComptimeValue> AttrVals;
        if (Hdr != nullptr)
        {
            std::span<const AppliedAttribute> EffectiveAttrs = Hdr->AppliedAttrs;
            if (const auto* EnumInst = Session.typeTable().get(EnumType).InstanceKey; EnumInst != nullptr)
            {
                if (const auto* InstAttrs = Session.findInstantiatedAttrs(VariantDef, EnumInst); InstAttrs != nullptr && !InstAttrs->AppliedAttrs.empty())
                {
                    EffectiveAttrs = InstAttrs->AppliedAttrs;
                }
            }
            for (const AppliedAttribute& A : EffectiveAttrs)
            {
                AttrVals.push_back(buildAttrInfo(A));
            }
        }
        ComptimeValue Val = ComptimeValue::makeAggregate(VariantInfoTy, {
                                                                            buildStringValue(Hdr && Hdr->Name != core::NAME_None ? std::string(core::NamePool::instance().text(Hdr->Name)) : std::string{}),
                                                                            std::move(DiscVal),
                                                                            buildSliceValue(AttrInfoTy, std::move(AttrVals)),
                                                                        });
        Val.HiddenBoundMemberDef = VariantDef;
        Val.HiddenBoundOwnerType = EnumType;
        Val.HiddenBoundMemberInstance = Session.typeTable().get(EnumType).InstanceKey;
        return Val;
    }

    ExpansionResult<ComptimeValue> ComptimeReflectBuilder::buildTypeInfo(hir::TypeId TargetType, core::SourceId QuerySource, core::SourceRange QuerySpan)
    {
        if (const ComptimeValue* Cached = Session.findReflectTypeInfo(TargetType))
        {
            return *Cached;
        }
        const QueryKey QKey = QueryKey::makeType(QueryKind::ReflectTypeInfo, TargetType);
        QueryGuard Guard(Session.queryEngine(), QKey, QuerySource, QuerySpan);
        if (Guard.enterResult() == QueryEnterResult::CacheHitCompleted)
        {
            if (const ComptimeValue* Cached = Session.findReflectTypeInfo(TargetType))
            {
                return *Cached;
            }
        }
        if (Guard.enterResult() == QueryEnterResult::CycleDetected)
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaDependencyCycle>(QuerySpan, "ReflectTypeInfo(" + formatTypeName(Session, TargetType) + ")").source(QuerySource).build());
        }

        auto CanonicalName = formatReflectTypeName(Session, TargetType, QuerySource, QuerySpan);
        if (!CanonicalName)
        {
            static_cast<void>(Guard.finish(QueryOutcome::Failure));
            return std::unexpected(std::move(CanonicalName.error()));
        }

        auto& Types = Session.typeTable();
        const auto& Items = Session.wellKnownItems();
        const hir::SemType& T = Types.get(TargetType);

        const auto TypeInfoDef = Items.require(WellKnownItemKind::TypeInfoStruct);
        const auto TypeKindDef = Items.require(WellKnownItemKind::TypeKindEnum);
        const auto CodeKindDef = Items.require(WellKnownItemKind::CodeKindEnum);
        const auto FieldInfoDef = Items.require(WellKnownItemKind::FieldInfoStruct);
        const auto MethodInfoDef = Items.require(WellKnownItemKind::MethodInfoStruct);
        const auto VariantInfoDef = Items.require(WellKnownItemKind::VariantInfoStruct);
        const auto AttrInfoDef = Items.require(WellKnownItemKind::AttrInfoStruct);

        const hir::TypeId TypeInfoTy = Types.findNominal(TypeInfoDef).value_or(Types.internNominal(TypeInfoDef, hir::TypeFlags::None));
        const hir::TypeId TypeKindTy = Types.findNominal(TypeKindDef).value_or(Types.internNominal(TypeKindDef, hir::TypeFlags::None));
        const hir::TypeId CodeKindTy = Types.findNominal(CodeKindDef).value_or(Types.internNominal(CodeKindDef, hir::TypeFlags::None));
        const hir::TypeId FieldInfoTy = Types.findNominal(FieldInfoDef).value_or(Types.internNominal(FieldInfoDef, hir::TypeFlags::None));
        const hir::TypeId MethodInfoTy = Types.findNominal(MethodInfoDef).value_or(Types.internNominal(MethodInfoDef, hir::TypeFlags::None));
        const hir::TypeId VariantInfoTy = Types.findNominal(VariantInfoDef).value_or(Types.internNominal(VariantInfoDef, hir::TypeFlags::None));
        const hir::TypeId AttrInfoTy = Types.findNominal(AttrInfoDef).value_or(Types.internNominal(AttrInfoDef, hir::TypeFlags::None));
        const hir::TypeId MetaTy = Types.builtinMetaType();
        const hir::TypeId USizeTy = Types.builtinSizeInt(hir::Signedness::Unsigned);
        const hir::TypeId StrTy = Types.builtinString();

        const ReflectTypeKind KindOrd = classifyReflectTypeKind(Session, TargetType);
        const bool IsComptimeOnly = hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsComptimeOnly);
        const bool IsUnmanaged = hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsUnmanaged);
        const bool IsMovable = T.Kind != hir::SemTypeKind::Void && T.Kind != hir::SemTypeKind::Reference && !hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsInterface | hir::TypeFlags::IsOpaqueFfi | hir::TypeFlags::IsNonMovable);
        const bool HasInteriorMut = hir::hasTypeFlag(T.Flags, hir::TypeFlags::HasInteriorMutability);

        const SemDeclHeader* NomHdr = T.NominalDef.valid() ? Session.findLoadedDeclHeader(T.NominalDef) : nullptr;
        const DeclAttrSummary* NomAttrs = nullptr;
        if (T.NominalDef.valid())
        {
            if (T.InstanceKey != nullptr)
            {
                if (const auto* InstAttrs = Session.findInstantiatedAttrs(T.NominalDef, T.InstanceKey))
                {
                    NomAttrs = InstAttrs->DecodedAttrs;
                }
            }
            if (NomAttrs == nullptr)
            {
                NomAttrs = Session.findDecodedHeaderAttrs(T.NominalDef);
            }
        }
        const bool IsFinal = hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsClass) && NomAttrs != nullptr && NomAttrs->IsFinal;
        const bool IsPacked = (KindOrd == ReflectTypeKind::Struct || KindOrd == ReflectTypeKind::Union) && NomAttrs != nullptr && NomAttrs->IsPacked;

        std::optional<ComptimeValue> SizeOpt;
        std::optional<ComptimeValue> AlignOpt;
        const hir::TypeLayout* Layout = Types.requiresTargetLayout(TargetType) ? Session.findComputedLayout(TargetType) : nullptr;
        if (Layout != nullptr)
        {
            SizeOpt = buildUSizeValue(Layout->ByteSize);
            AlignOpt = buildUSizeValue(Layout->ByteAlign);
        }

        const hir::NominalTypeInfo* NomInfo = Session.layoutTable().findNominalInfo(TargetType);
        std::optional<ComptimeValue> BaseTypeOpt;
        if (NomInfo != nullptr && NomInfo->DirectBaseType.valid())
        {
            BaseTypeOpt = ComptimeValue::makeMetaType(MetaTy, NomInfo->DirectBaseType);
        }

        std::optional<ComptimeValue> ElemTypeOpt;
        std::optional<ComptimeValue> ArrayLenOpt;
        if (T.Kind == hir::SemTypeKind::Array || T.Kind == hir::SemTypeKind::Slice || T.Kind == hir::SemTypeKind::Pointer || T.Kind == hir::SemTypeKind::Reference)
        {
            ElemTypeOpt = ComptimeValue::makeMetaType(MetaTy, T.ElementType);
            if (T.Kind == hir::SemTypeKind::Array)
            {
                ArrayLenOpt = buildUSizeValue(T.ArrayCount);
            }
        }

        std::vector<hir::TypeId> DirectIfaces;
        std::vector<hir::TypeId> AllIfaces;
        computeReflectInterfaceLists(Session, TargetType, DirectIfaces, AllIfaces);
        std::vector<ComptimeValue> DirectIfaceVals;
        for (const hir::TypeId I : DirectIfaces)
        {
            DirectIfaceVals.push_back(ComptimeValue::makeMetaType(MetaTy, I));
        }
        std::vector<ComptimeValue> AllIfaceVals;
        for (const hir::TypeId I : AllIfaces)
        {
            AllIfaceVals.push_back(ComptimeValue::makeMetaType(MetaTy, I));
        }

        // Instance fields (empty for enum, slice, mut_slice, string).
        std::vector<ComptimeValue> FieldVals;
        const bool IsBuiltinView = KindOrd == ReflectTypeKind::String || KindOrd == ReflectTypeKind::Slice || KindOrd == ReflectTypeKind::MutSlice;
        if (NomInfo != nullptr && KindOrd != ReflectTypeKind::Enum && !IsBuiltinView)
        {
            for (std::size_t I = 0U; I < NomInfo->Fields.size(); ++I)
            {
                const hir::FieldMeta& F = NomInfo->Fields[I];
                std::optional<std::uint64_t> Off;
                if (Layout != nullptr && I < Layout->Fields.size())
                {
                    Off = Layout->Fields[I].ByteOffset;
                }
                FieldVals.push_back(buildFieldInfo(F.FieldDef, TargetType, F.OwnerType, Off));
            }
        }

        // Static fields of the primary definition ONLY (not base classes).
        std::vector<ComptimeValue> StaticFieldVals;
        if (T.NominalDef.valid() && !IsBuiltinView)
        {
            if (const ExpandedContainer* Cont = Session.findExpandedContainer(T.NominalDef, T.InstanceKey))
            {
                for (const hir::DefId MDef : Cont->OrderedDecls)
                {
                    if (const SemDeclHeader* MHdr = Session.findLoadedDeclHeader(MDef); MHdr != nullptr && MHdr->Kind == SemDeclKind::StaticField)
                    {
                        StaticFieldVals.push_back(buildFieldInfo(MDef, TargetType, TargetType, std::nullopt));
                    }
                }
            }
        }

        // Ordered methods (shared collector).
        std::vector<ComptimeValue> MethodVals;
        if (T.NominalDef.valid())
        {
            for (const ReflectMethodEntry& Entry : collectOrderedReflectMethods(Session, TargetType))
            {
                MethodVals.push_back(buildMethodInfo(Entry, TargetType));
            }
        }

        // Tuple elements.
        std::vector<ComptimeValue> TupleElemVals;
        if (T.Kind == hir::SemTypeKind::Tuple)
        {
            for (const hir::TypeId E : T.TupleElements)
            {
                TupleElemVals.push_back(ComptimeValue::makeMetaType(MetaTy, E));
            }
        }

        // Enum tag & variants.
        std::optional<ComptimeValue> TagTypeOpt;
        std::optional<ComptimeValue> TagStorageOpt;
        std::vector<ComptimeValue> VariantVals;
        if (KindOrd == ReflectTypeKind::Enum && NomInfo != nullptr)
        {
            if (NomInfo->EnumTagType.valid())
            {
                TagTypeOpt = ComptimeValue::makeMetaType(MetaTy, NomInfo->EnumTagType);
            }
            if (Layout != nullptr && Layout->EnumStorageType.valid())
            {
                TagStorageOpt = ComptimeValue::makeMetaType(MetaTy, Layout->EnumStorageType);
            }
            if (const ExpandedContainer* Cont = Session.findExpandedContainer(T.NominalDef, T.InstanceKey))
            {
                for (const hir::DefId MDef : Cont->OrderedDecls)
                {
                    if (const SemDeclHeader* MHdr = Session.findLoadedDeclHeader(MDef); MHdr != nullptr && MHdr->Kind == SemDeclKind::EnumVariant)
                    {
                        VariantVals.push_back(buildVariantInfo(MDef, TargetType));
                    }
                }
            }
        }

        // Function / Closure signature fields.
        std::vector<ComptimeValue> FuncParamVals;
        std::optional<ComptimeValue> FuncRetOpt;
        std::optional<ComptimeValue> FuncAbiOpt;
        bool IsFuncPtr = false;
        bool IsCVariadic = false;
        if ((T.Kind == hir::SemTypeKind::Function || T.Kind == hir::SemTypeKind::Closure) && T.FuncSig != nullptr)
        {
            for (const hir::SemFuncParam& P : T.FuncSig->Params)
            {
                FuncParamVals.push_back(ComptimeValue::makeMetaType(MetaTy, P.Type));
            }
            FuncRetOpt = ComptimeValue::makeMetaType(MetaTy, T.FuncSig->ReturnType);
            if (T.FuncSig->Abi != hir::AbiKind::Ink)
            {
                FuncAbiOpt = buildStringValue(std::string(hir::describeAbi(T.FuncSig->Abi).DisplayName));
            }
            if (T.Kind == hir::SemTypeKind::Function)
            {
                IsFuncPtr = T.FuncSig->Spelling == frontend::ast::FuncTypeSpelling::FuncPtr || T.FuncSig->Abi != hir::AbiKind::Ink;
                IsCVariadic = T.FuncSig->IsCVariadic;
            }
        }

        // CodeKind.
        std::optional<ComptimeValue> CodeKindOpt;
        if (T.Kind == hir::SemTypeKind::CodeFragment)
        {
            CodeKindOpt = buildEnumOrdinalValue(CodeKindTy, static_cast<std::uint64_t>(T.CodeKind));
        }

        // Attributes on the primary nominal definition.
        std::vector<ComptimeValue> AttrVals;
        if (NomHdr != nullptr && !IsBuiltinView)
        {
            std::span<const AppliedAttribute> EffectiveAttrs = NomHdr->AppliedAttrs;
            if (T.InstanceKey != nullptr)
            {
                if (const auto* InstAttrs = Session.findInstantiatedAttrs(T.NominalDef, T.InstanceKey); InstAttrs != nullptr && !InstAttrs->AppliedAttrs.empty())
                {
                    EffectiveAttrs = InstAttrs->AppliedAttrs;
                }
            }
            for (const AppliedAttribute& A : EffectiveAttrs)
            {
                AttrVals.push_back(buildAttrInfo(A));
            }
        }

        ComptimeValue Result = ComptimeValue::makeAggregate(TypeInfoTy, {
                                                                            ComptimeValue::makeMetaType(MetaTy, TargetType),
                                                                            buildEnumOrdinalValue(TypeKindTy, static_cast<std::uint64_t>(KindOrd)),
                                                                            buildStringValue(std::move(*CanonicalName)),
                                                                            buildOptionalValue(USizeTy, std::move(SizeOpt)),
                                                                            buildOptionalValue(USizeTy, std::move(AlignOpt)),
                                                                            buildBoolValue(IsComptimeOnly),
                                                                            buildBoolValue(IsUnmanaged),
                                                                            buildBoolValue(IsMovable),
                                                                            buildBoolValue(IsFinal),
                                                                            buildBoolValue(IsPacked),
                                                                            buildBoolValue(HasInteriorMut),
                                                                            buildOptionalValue(MetaTy, std::move(BaseTypeOpt)),
                                                                            buildOptionalValue(MetaTy, std::move(ElemTypeOpt)),
                                                                            buildOptionalValue(USizeTy, std::move(ArrayLenOpt)),
                                                                            buildSliceValue(MetaTy, std::move(DirectIfaceVals)),
                                                                            buildSliceValue(MetaTy, std::move(AllIfaceVals)),
                                                                            buildSliceValue(FieldInfoTy, std::move(FieldVals)),
                                                                            buildSliceValue(FieldInfoTy, std::move(StaticFieldVals)),
                                                                            buildSliceValue(MethodInfoTy, std::move(MethodVals)),
                                                                            buildSliceValue(MetaTy, std::move(TupleElemVals)),
                                                                            buildOptionalValue(MetaTy, std::move(TagTypeOpt)),
                                                                            buildOptionalValue(MetaTy, std::move(TagStorageOpt)),
                                                                            buildSliceValue(VariantInfoTy, std::move(VariantVals)),
                                                                            buildSliceValue(MetaTy, std::move(FuncParamVals)),
                                                                            buildOptionalValue(MetaTy, std::move(FuncRetOpt)),
                                                                            buildOptionalValue(StrTy, std::move(FuncAbiOpt)),
                                                                            buildBoolValue(IsFuncPtr),
                                                                            buildBoolValue(IsCVariadic),
                                                                            buildOptionalValue(CodeKindTy, std::move(CodeKindOpt)),
                                                                            buildSliceValue(AttrInfoTy, std::move(AttrVals)),
                                                                        });

        Session.storeReflectTypeInfo(TargetType, Result);
        static_cast<void>(Guard.finish(QueryOutcome::SuccessShareable));
        return Result;
    }

    namespace
    {
        std::string sliceSourceText(SemaSession& Session, core::SourceId Src, core::SourceRange Span)
        {
            INK_RETURN_IF(!Src.valid() || !Span.isValid(), {});
            const auto Buf = Session.context().sourceManager().findSource(Src);
            INK_RETURN_IF(Buf == nullptr, {});
            return std::string(core::sourceTextInRange(Buf->text(), Span));
        }

        std::uint64_t metaTargetOrdinalForDecl(const SemaSession& Session, const SemDeclHeader& Hdr) noexcept
        {
            const ScopeKind ParentKind = Hdr.LexicalScope.valid() ? Session.nameResolver().scope(Hdr.LexicalScope).Kind : ScopeKind::ModuleRoot;
            const bool IsLocal = ParentKind == ScopeKind::LexicalBlock || ParentKind == ScopeKind::HeaderInit || ParentKind == ScopeKind::FuncParams;
            const bool IsMember = ParentKind == ScopeKind::NominalBody || ParentKind == ScopeKind::ExtendBody;
            const bool IsIfaceMember = ParentKind == ScopeKind::InterfaceBody;
            switch (Hdr.Kind)
            {
            case SemDeclKind::Struct:
                return IsLocal ? 18U : (IsMember ? 16U : 0U);
            case SemDeclKind::Class:
                return IsLocal ? 18U : (IsMember ? 16U : 1U);
            case SemDeclKind::Union:
                return IsLocal ? 18U : (IsMember ? 16U : 2U);
            case SemDeclKind::Enum:
                return IsLocal ? 18U : (IsMember ? 16U : 3U);
            case SemDeclKind::Interface:
                return IsLocal ? 18U : (IsMember ? 16U : 4U);
            case SemDeclKind::TypeAlias:
                return IsLocal ? 19U : (IsMember ? 17U : 5U);
            case SemDeclKind::Extend:
                return 6U;
            case SemDeclKind::Attribute:
                return 7U;
            case SemDeclKind::Decorator:
                return 8U;
            case SemDeclKind::GlobalVar:
                return 9U;
            case SemDeclKind::Function:
                return IsLocal ? 14U : 10U;
            case SemDeclKind::Field:
            case SemDeclKind::StaticField:
                return 11U;
            case SemDeclKind::Method:
            case SemDeclKind::Constructor:
            case SemDeclKind::InitHookMethod:
            case SemDeclKind::DeinitMethod:
            case SemDeclKind::ExplicitInterfaceImplMethod:
                return IsIfaceMember ? 13U : 12U;
            case SemDeclKind::EnumVariant:
                return 15U;
            default:
                return 0U;
            }
        }

        std::uint64_t declScopeOrdinalForScope(const SemaSession& Session, ScopeId Scope) noexcept
        {
            INK_RETURN_IF(!Scope.valid(), 0U);
            switch (Session.nameResolver().scope(Scope).Kind)
            {
            case ScopeKind::ModuleRoot:
            case ScopeKind::InstanceAuxiliary:
                return 0U; // TopLevel
            case ScopeKind::NominalBody:
            case ScopeKind::InterfaceBody:
            case ScopeKind::ExtendBody:
                return 1U; // Member
            default:
                return 2U; // Local
            }
        }
    } // namespace

    CodeFragmentId ComptimeReflectBuilder::makeSyntaxFragment(frontend::ast::CodeSlotKind Kind, std::string_view SourceText, HygieneId Hyg, ModuleId OriginMod, core::SourceId Src, core::SourceRange Span) const
    {
        const CodeFragmentId FragId = Session.reserveCodeFragment(std::nullopt);
        CodeFragmentRecord Rec;
        Rec.Id = FragId;
        Rec.SlotKind = Kind;
        Rec.SpecialKind = SpecialFragmentKind::Normal;
        Rec.PrimarySubstitutionOwner = Session.substitutionOwner(FragId);
        Rec.OriginModule = OriginMod;
        Rec.Source = Src;
        Rec.Span = Span;
        Rec.DefinitionHygiene = Hyg.valid() ? Hyg : Session.hygieneTable().rootHygieneForModule(OriginMod);
        if (!SourceText.empty())
        {
            core::SourceManager ScratchSrcMgr;
            core::DiagnosticEngine ScratchDiags;
            frontend::FrontendContext ScratchCtx(ScratchSrcMgr, ScratchDiags);
            if (auto TokBuf = frontend::tokenizer::tryTokenize(ScratchCtx, std::string(SourceText)); TokBuf && TokBuf->succeeded())
            {
                const auto& Toks = TokBuf->tokens();
                for (const frontend::tokenizer::Token& T : Toks)
                {
                    if (T.Kind == frontend::tokenizer::TokenKind::EndOfFile)
                    {
                        break;
                    }
                    frontend::ast::QuoteRawToken Raw;
                    Raw.Kind = T.Kind;
                    Raw.PrePruneOrdinal = T.PrePruneOrdinal;
                    const std::string_view RawSlice = TokBuf->raw(T);
                    if (T.Kind == frontend::tokenizer::TokenKind::Identifier)
                    {
                        const std::string_view Ident = TokBuf->identifierText(T);
                        Raw.Payload = core::NamePool::instance().intern(Ident);
                    }
                    else if (T.Kind == frontend::tokenizer::TokenKind::IntegerLiteral || T.Kind == frontend::tokenizer::TokenKind::FloatLiteral)
                    {
                        const std::string_view Copied = Session.syntheticAstContext().copyString(RawSlice);
                        Raw.Payload = frontend::ast::QuoteNumericPayload{T.numericBase(), Copied};
                    }
                    else if (T.Kind == frontend::tokenizer::TokenKind::StringLiteral)
                    {
                        const std::string_view Decoded = TokBuf->stringText(T);
                        const std::string_view Copied = Session.syntheticAstContext().copyString(Decoded);
                        Raw.Payload = frontend::ast::QuoteStringPayload{T.stringMode(), Copied};
                    }
                    else if (T.Kind == frontend::tokenizer::TokenKind::CharLiteral)
                    {
                        Raw.Payload = frontend::ast::QuoteCharPayload{T.charValue(), T.charIsRaw()};
                    }
                    Rec.Tokens.push_back(frontend::ast::QuoteToken::makeRaw(Span, Raw));
                }
            }
        }
        static_cast<void>(Session.finishCodeFragment(FragId, std::move(Rec)));
        return FragId;
    }

    CodeFragmentId ComptimeReflectBuilder::makeSpecialWrapFragment(SpecialFragmentKind SpecialKind, hir::DefId BoundWrapTargetDef, std::uint32_t WrapParamIndex, core::Name WrapParamName, bool WrapParamIsForward, HygieneId Hyg, ModuleId OriginMod, core::SourceId Src, core::SourceRange Span) const
    {
        const CodeFragmentId FragId = Session.reserveCodeFragment(std::nullopt);
        CodeFragmentRecord Rec;
        Rec.Id = FragId;
        Rec.SlotKind = frontend::ast::CodeSlotKind::Expr;
        Rec.SpecialKind = SpecialKind;
        Rec.BoundWrapTargetDef = BoundWrapTargetDef;
        Rec.WrapParamIndex = WrapParamIndex;
        Rec.WrapParamName = WrapParamName;
        Rec.WrapParamIsForward = WrapParamIsForward;
        Rec.PrimarySubstitutionOwner = Session.substitutionOwner(FragId);
        Rec.OriginModule = OriginMod;
        Rec.Source = Src;
        Rec.Span = Span;
        Rec.DefinitionHygiene = Hyg.valid() ? Hyg : Session.hygieneTable().rootHygieneForModule(OriginMod);
        static_cast<void>(Session.finishCodeFragment(FragId, std::move(Rec)));
        return FragId;
    }

    ComptimeValue ComptimeReflectBuilder::buildFieldDeclInfo(hir::DefId FieldDef, const hir::MonomorphKey* InstKey, StageViewId ViewId) const
    {
        auto& Types = Session.typeTable();
        const auto& Items = Session.wellKnownItems();
        const auto FieldDeclDef = Items.require(WellKnownItemKind::FieldDeclInfoStruct);
        const auto AttrDef = Items.require(WellKnownItemKind::AttrInfoStruct);
        const hir::TypeId FieldDeclTy = Types.findNominal(FieldDeclDef).value_or(Types.internNominal(FieldDeclDef, hir::TypeFlags::None));
        const hir::TypeId AttrInfoTy = Types.findNominal(AttrDef).value_or(Types.internNominal(AttrDef, hir::TypeFlags::None));
        const hir::TypeId MetaTy = Types.builtinMetaType();
        const hir::TypeId StrTy = Types.builtinString();
        const hir::TypeId TypeCodeTy = Types.builtinCodeFragment(frontend::ast::CodeSlotKind::Type);
        const hir::TypeId ExprCodeTy = Types.builtinCodeFragment(frontend::ast::CodeSlotKind::Expr);

        const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(FieldDef);
        const SemVarDetail* VarDet = Session.findVarDetail(FieldDef, InstKey);
        if (VarDet == nullptr)
        {
            VarDet = Session.findVarDetail(FieldDef, nullptr);
        }
        const DeclAttrSummary* DecAttrs = nullptr;
        if (InstKey != nullptr)
        {
            if (const auto* IA = Session.findInstantiatedAttrs(FieldDef, InstKey))
            {
                DecAttrs = IA->DecodedAttrs;
            }
        }
        if (DecAttrs == nullptr)
        {
            DecAttrs = Session.findDecodedHeaderAttrs(FieldDef);
        }

        const ModuleId Mod{FieldDef.ModuleIndex};
        const core::SourceId Src = Hdr ? Hdr->Origin.Source : core::SourceId{};
        const HygieneId Hyg = Hdr && Hdr->Hygiene.valid() ? Hdr->Hygiene : Session.hygieneTable().rootHygieneForModule(Mod);
        std::string TypeText;
        core::SourceRange TypeSpan = Hdr ? Hdr->Origin.Span : core::SourceRange{};
        if (VarDet != nullptr && VarDet->TypeSyntax != nullptr)
        {
            TypeSpan = VarDet->TypeSyntax->getSourceRange();
            TypeText = sliceSourceText(Session, Src, TypeSpan);
        }
        if (TypeText.empty() && VarDet != nullptr && VarDet->Type.valid())
        {
            TypeText = formatTypeName(Session, VarDet->Type);
        }
        const CodeFragmentId TypeFrag = makeSyntaxFragment(frontend::ast::CodeSlotKind::Type, TypeText, Hyg, Mod, Src, TypeSpan);

        std::optional<ComptimeValue> ResolvedTypeOpt;
        if (VarDet != nullptr && VarDet->Type.valid() && VarDet->Type != Types.builtinError())
        {
            ResolvedTypeOpt = ComptimeValue::makeMetaType(MetaTy, VarDet->Type);
        }

        std::optional<ComptimeValue> DefaultExprOpt;
        if (VarDet != nullptr && VarDet->DefaultExprAst != nullptr)
        {
            const std::string DefText = sliceSourceText(Session, Src, VarDet->DefaultExprAst->getSourceRange());
            const CodeFragmentId DefFrag = makeSyntaxFragment(frontend::ast::CodeSlotKind::Expr, DefText, Hyg, Mod, Src, VarDet->DefaultExprAst->getSourceRange());
            DefaultExprOpt = ComptimeValue::makeCodeFragment(ExprCodeTy, DefFrag.Index);
        }

        std::optional<ComptimeValue> OwnerNameOpt;
        std::optional<ComptimeValue> OwnerTypeOpt;
        if (Hdr != nullptr && Hdr->OwnerDef.valid())
        {
            if (const SemDeclHeader* OwnerHdr = Session.findLoadedDeclHeader(Hdr->OwnerDef); OwnerHdr && OwnerHdr->Kind != SemDeclKind::Module)
            {
                if (OwnerHdr->Name != core::NAME_None)
                {
                    OwnerNameOpt = buildStringValue(std::string(core::NamePool::instance().text(OwnerHdr->Name)));
                }
                if (const auto OwnerTy = Types.findNominal(Hdr->OwnerDef, InstKey); OwnerTy.has_value() && (!OwnerHdr->IsTemplate || InstKey != nullptr))
                {
                    OwnerTypeOpt = ComptimeValue::makeMetaType(MetaTy, *OwnerTy);
                }
            }
        }

        std::vector<ComptimeValue> AttrVals;
        if (Hdr != nullptr)
        {
            std::span<const AppliedAttribute> Effective = Hdr->AppliedAttrs;
            if (InstKey != nullptr)
            {
                if (const auto* IA = Session.findInstantiatedAttrs(FieldDef, InstKey); IA != nullptr && !IA->AppliedAttrs.empty())
                {
                    Effective = IA->AppliedAttrs;
                }
            }
            for (const AppliedAttribute& A : Effective)
            {
                AttrVals.push_back(buildAttrInfo(A));
            }
        }

        ComptimeValue Val = ComptimeValue::makeAggregate(FieldDeclTy, {
                                                                          buildStringValue(Hdr && Hdr->Name != core::NAME_None ? std::string(core::NamePool::instance().text(Hdr->Name)) : std::string{}),
                                                                          ComptimeValue::makeCodeFragment(TypeCodeTy, TypeFrag.Index),
                                                                          buildOptionalValue(MetaTy, std::move(ResolvedTypeOpt)),
                                                                          buildOptionalValue(ExprCodeTy, std::move(DefaultExprOpt)),
                                                                          buildBoolValue(Hdr != nullptr && Hdr->Visibility == frontend::ast::VisibilityKind::Public),
                                                                          buildBoolValue(VarDet != nullptr && VarDet->Mutability == frontend::ast::MutabilityKind::Const),
                                                                          buildBoolValue(Hdr != nullptr && (Hdr->IsStatic || Hdr->Kind == SemDeclKind::StaticField)),
                                                                          buildBoolValue(Hdr != nullptr && Hdr->IsComptime),
                                                                          buildBoolValue(DecAttrs != nullptr && DecAttrs->IsMutableField),
                                                                          buildOptionalValue(StrTy, std::move(OwnerNameOpt)),
                                                                          buildOptionalValue(MetaTy, std::move(OwnerTypeOpt)),
                                                                          buildSliceValue(AttrInfoTy, std::move(AttrVals)),
                                                                      });
        Val.HiddenBoundMemberDef = FieldDef;
        if (Hdr != nullptr && Hdr->OwnerDef.valid())
        {
            if (const auto OwnerTy = Types.findNominal(Hdr->OwnerDef, InstKey))
            {
                Val.HiddenBoundOwnerType = *OwnerTy;
            }
        }
        Val.HiddenBoundMemberInstance = InstKey;
        Val.HiddenStageViewIndex = ViewId.valid() ? ViewId.Index : ComptimeValue::InvalidIndex;
        return Val;
    }

    ComptimeValue ComptimeReflectBuilder::buildFuncDeclInfo(hir::DefId FuncDef, const hir::MonomorphKey* InstKey, StageViewId ViewId) const
    {
        auto& Types = Session.typeTable();
        const auto& Items = Session.wellKnownItems();
        const auto FuncDeclDef = Items.require(WellKnownItemKind::FuncDeclInfoStruct);
        const auto ParamDeclDef = Items.require(WellKnownItemKind::ParamDeclInfoStruct);
        const auto MetaTargetDef = Items.require(WellKnownItemKind::MetaTargetEnum);
        const auto DeclScopeDef = Items.require(WellKnownItemKind::DeclScopeEnum);
        const auto TParamDef = Items.require(WellKnownItemKind::TemplateParamInfoStruct);
        const auto AttrDef = Items.require(WellKnownItemKind::AttrInfoStruct);
        const hir::TypeId FuncDeclTy = Types.findNominal(FuncDeclDef).value_or(Types.internNominal(FuncDeclDef, hir::TypeFlags::None));
        const hir::TypeId ParamDeclTy = Types.findNominal(ParamDeclDef).value_or(Types.internNominal(ParamDeclDef, hir::TypeFlags::None));
        const hir::TypeId MetaTargetTy = Types.findNominal(MetaTargetDef).value_or(Types.internNominal(MetaTargetDef, hir::TypeFlags::None));
        const hir::TypeId DeclScopeTy = Types.findNominal(DeclScopeDef).value_or(Types.internNominal(DeclScopeDef, hir::TypeFlags::None));
        const hir::TypeId TParamTy = Types.findNominal(TParamDef).value_or(Types.internNominal(TParamDef, hir::TypeFlags::None));
        const hir::TypeId AttrInfoTy = Types.findNominal(AttrDef).value_or(Types.internNominal(AttrDef, hir::TypeFlags::None));
        const hir::TypeId MetaTy = Types.builtinMetaType();
        const hir::TypeId StrTy = Types.builtinString();
        const hir::TypeId ParamCodeTy = Types.builtinCodeFragment(frontend::ast::CodeSlotKind::Param);
        const hir::TypeId TypeCodeTy = Types.builtinCodeFragment(frontend::ast::CodeSlotKind::Type);
        const hir::TypeId ExprCodeTy = Types.builtinCodeFragment(frontend::ast::CodeSlotKind::Expr);

        const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(FuncDef);
        const SemFunctionDetail* FnDet = Session.findFunctionDetail(FuncDef, InstKey);
        if (FnDet == nullptr)
        {
            FnDet = Session.findFunctionDetail(FuncDef, nullptr);
        }
        const DeclAttrSummary* DecAttrs = nullptr;
        if (InstKey != nullptr)
        {
            if (const auto* IA = Session.findInstantiatedAttrs(FuncDef, InstKey))
            {
                DecAttrs = IA->DecodedAttrs;
            }
        }
        if (DecAttrs == nullptr)
        {
            DecAttrs = Session.findDecodedHeaderAttrs(FuncDef);
        }
        const auto* FnAst = Hdr && Hdr->AstDecl ? frontend::ast::dynCast<frontend::ast::FuncDecl>(Hdr->AstDecl) : nullptr;
        const ModuleId Mod{FuncDef.ModuleIndex};
        const core::SourceId Src = Hdr ? Hdr->Origin.Source : core::SourceId{};
        const HygieneId Hyg = Hdr && Hdr->Hygiene.valid() ? Hdr->Hygiene : Session.hygieneTable().rootHygieneForModule(Mod);

        std::optional<ComptimeValue> SelfParamOpt;
        if (FnAst != nullptr && FnAst->Receiver.has_value())
        {
            const std::string RecvText = FnAst->Receiver->Modifier == frontend::ast::RefModifierKind::Ref ? "&Self" : (FnAst->Receiver->Modifier == frontend::ast::RefModifierKind::ConstRef ? "&const Self" : "Self");
            const CodeFragmentId RecvTyFrag = makeSyntaxFragment(frontend::ast::CodeSlotKind::Type, RecvText, Hyg, Mod, Src, FnAst->Receiver->Span);
            std::optional<ComptimeValue> ResolvedRecv;
            if (FnDet != nullptr && FnDet->Signature.HasReceiver && FnDet->Signature.CanonicalSig.ReceiverType.valid())
            {
                ResolvedRecv = ComptimeValue::makeMetaType(MetaTy, FnDet->Signature.CanonicalSig.ReceiverType);
            }
            SelfParamOpt = ComptimeValue::makeAggregate(ParamDeclTy, {
                                                                         buildStringValue("self"),
                                                                         buildBoolValue(false),
                                                                         ComptimeValue::makeCodeFragment(TypeCodeTy, RecvTyFrag.Index),
                                                                         buildOptionalValue(MetaTy, std::move(ResolvedRecv)),
                                                                         buildOptionalValue(ExprCodeTy, std::nullopt),
                                                                         buildBoolValue(false),
                                                                         buildBoolValue(false),
                                                                     });
        }

        std::vector<ComptimeValue> ParamVals;
        std::string JoinedParamsText;
        if (FnAst != nullptr)
        {
            std::size_t NormalIdx = 0U;
            for (const auto& PItem : FnAst->Params.Params)
            {
                const auto* NP = PItem.normal();
                if (NP == nullptr)
                {
                    continue;
                }
                if (!JoinedParamsText.empty())
                {
                    JoinedParamsText.append(", ");
                }
                const std::string PFull = sliceSourceText(Session, Src, PItem.Span);
                JoinedParamsText.append(PFull);

                const bool IsAnon = NP->Name.isDiscard();
                const std::string PName = IsAnon ? std::string("_") : (NP->Name.isIdentifier() ? std::string(core::NamePool::instance().text(NP->Name.identifier())) : std::string{});
                std::string PTypeText = NP->Type ? sliceSourceText(Session, Src, NP->Type->getSourceRange()) : std::string{};
                std::optional<ComptimeValue> ResolvedPTy;
                if (FnDet != nullptr && NormalIdx < FnDet->Signature.Params.size() && FnDet->Signature.Params[NormalIdx].Type.valid() && FnDet->Signature.Params[NormalIdx].Type != Types.builtinError())
                {
                    ResolvedPTy = ComptimeValue::makeMetaType(MetaTy, FnDet->Signature.Params[NormalIdx].Type);
                    if (PTypeText.empty())
                    {
                        PTypeText = formatTypeName(Session, FnDet->Signature.Params[NormalIdx].Type);
                    }
                }
                const CodeFragmentId PTyFrag = makeSyntaxFragment(frontend::ast::CodeSlotKind::Type, PTypeText, Hyg, Mod, Src, NP->Type ? NP->Type->getSourceRange() : PItem.Span);
                std::optional<ComptimeValue> DefExprOpt;
                if (NP->DefaultValue != nullptr)
                {
                    const CodeFragmentId DefFrag = makeSyntaxFragment(frontend::ast::CodeSlotKind::Expr, sliceSourceText(Session, Src, NP->DefaultValue->getSourceRange()), Hyg, Mod, Src, NP->DefaultValue->getSourceRange());
                    DefExprOpt = ComptimeValue::makeCodeFragment(ExprCodeTy, DefFrag.Index);
                }
                ParamVals.push_back(ComptimeValue::makeAggregate(ParamDeclTy, {
                                                                                  buildStringValue(PName),
                                                                                  buildBoolValue(IsAnon),
                                                                                  ComptimeValue::makeCodeFragment(TypeCodeTy, PTyFrag.Index),
                                                                                  buildOptionalValue(MetaTy, std::move(ResolvedPTy)),
                                                                                  buildOptionalValue(ExprCodeTy, std::move(DefExprOpt)),
                                                                                  buildBoolValue(NP->IsPack),
                                                                                  buildBoolValue(NP->IsForward),
                                                                              }));
                ++NormalIdx;
            }
        }
        const CodeFragmentId ParamsFrag = makeSyntaxFragment(frontend::ast::CodeSlotKind::Param, JoinedParamsText, Hyg, Mod, Src, Hdr ? Hdr->Origin.Span : core::SourceRange{});

        std::string RetTypeText = (FnAst && FnAst->ReturnType) ? sliceSourceText(Session, Src, FnAst->ReturnType->getSourceRange()) : std::string("void");
        std::optional<ComptimeValue> ResolvedRetOpt;
        if (FnDet != nullptr && FnDet->Signature.CanonicalSig.ReturnType.valid() && FnDet->Signature.CanonicalSig.ReturnType != Types.builtinError())
        {
            ResolvedRetOpt = ComptimeValue::makeMetaType(MetaTy, FnDet->Signature.CanonicalSig.ReturnType);
            if (RetTypeText.empty())
            {
                RetTypeText = formatTypeName(Session, FnDet->Signature.CanonicalSig.ReturnType);
            }
        }
        const CodeFragmentId RetFrag = makeSyntaxFragment(frontend::ast::CodeSlotKind::Type, RetTypeText, Hyg, Mod, Src, (FnAst && FnAst->ReturnType) ? FnAst->ReturnType->getSourceRange() : (Hdr ? Hdr->Origin.Span : core::SourceRange{}));

        std::optional<ComptimeValue> AbiOpt;
        if (DecAttrs && DecAttrs->HasExplicitAbi)
        {
            AbiOpt = buildStringValue(std::string(hir::describeAbi(DecAttrs->ExplicitAbi).DisplayName));
        }

        std::optional<ComptimeValue> OwnerNameOpt;
        std::optional<ComptimeValue> OwnerTypeOpt;
        if (Hdr != nullptr && Hdr->OwnerDef.valid())
        {
            if (const SemDeclHeader* OwnerHdr = Session.findLoadedDeclHeader(Hdr->OwnerDef); OwnerHdr && OwnerHdr->Kind != SemDeclKind::Module)
            {
                if (OwnerHdr->Name != core::NAME_None)
                {
                    OwnerNameOpt = buildStringValue(std::string(core::NamePool::instance().text(OwnerHdr->Name)));
                }
                if (const auto OwnerTy = Types.findNominal(Hdr->OwnerDef, InstKey); OwnerTy.has_value() && (!OwnerHdr->IsTemplate || InstKey != nullptr))
                {
                    OwnerTypeOpt = ComptimeValue::makeMetaType(MetaTy, *OwnerTy);
                }
            }
        }

        std::vector<ComptimeValue> TParams;
        if (const TemplateSkeleton* Skel = Session.findTemplateSkeleton(FuncDef))
        {
            for (const TemplateParamDesc& TP : Skel->Params)
            {
                TParams.push_back(buildTemplateParamInfo(TP));
            }
        }

        std::vector<ComptimeValue> WhereFrags;
        if (FnAst && FnAst->modifiers().Template != nullptr && FnAst->modifiers().Template->Where != nullptr)
        {
            for (const auto& WItem : FnAst->modifiers().Template->Where->Items)
            {
                const std::string WText = sliceSourceText(Session, Src, WItem.Span);
                const CodeFragmentId WFrag = makeSyntaxFragment(frontend::ast::CodeSlotKind::Expr, WText, Hyg, Mod, Src, WItem.Span);
                WhereFrags.push_back(ComptimeValue::makeCodeFragment(ExprCodeTy, WFrag.Index));
            }
        }

        std::vector<ComptimeValue> AttrVals;
        if (Hdr != nullptr)
        {
            std::span<const AppliedAttribute> Effective = Hdr->AppliedAttrs;
            if (InstKey != nullptr)
            {
                if (const auto* IA = Session.findInstantiatedAttrs(FuncDef, InstKey); IA != nullptr && !IA->AppliedAttrs.empty())
                {
                    Effective = IA->AppliedAttrs;
                }
            }
            for (const AppliedAttribute& A : Effective)
            {
                AttrVals.push_back(buildAttrInfo(A));
            }
        }

        const bool HasBody = FnDet ? FnDet->HasBody : (FnAst != nullptr && (FnAst->Body != nullptr || (Hdr && Hdr->ReplacedWrapBody != nullptr)));
        const bool IsAbstract = FnDet ? FnDet->IsAbstract : (!HasBody && Hdr && Hdr->LexicalScope.valid() && Session.nameResolver().scope(Hdr->LexicalScope).Kind == ScopeKind::InterfaceBody);
        ComptimeValue Val = ComptimeValue::makeAggregate(FuncDeclTy, {
                                                                         buildEnumOrdinalValue(MetaTargetTy, Hdr ? metaTargetOrdinalForDecl(Session, *Hdr) : 10U),
                                                                         buildEnumOrdinalValue(DeclScopeTy, Hdr ? declScopeOrdinalForScope(Session, Hdr->LexicalScope) : 0U),
                                                                         buildStringValue(Hdr && Hdr->Name != core::NAME_None ? std::string(core::NamePool::instance().text(Hdr->Name)) : std::string{}),
                                                                         buildOptionalValue(ParamDeclTy, std::move(SelfParamOpt)),
                                                                         buildSliceValue(ParamDeclTy, std::move(ParamVals)),
                                                                         ComptimeValue::makeCodeFragment(ParamCodeTy, ParamsFrag.Index),
                                                                         ComptimeValue::makeCodeFragment(TypeCodeTy, RetFrag.Index),
                                                                         buildOptionalValue(MetaTy, std::move(ResolvedRetOpt)),
                                                                         buildBoolValue(Hdr != nullptr && Hdr->Visibility == frontend::ast::VisibilityKind::Public),
                                                                         buildBoolValue(Hdr != nullptr && Hdr->IsStatic),
                                                                         buildBoolValue(Hdr != nullptr && Hdr->IsComptime),
                                                                         buildBoolValue(Hdr != nullptr && Hdr->IsTemplate),
                                                                         buildBoolValue(IsAbstract),
                                                                         buildBoolValue(DecAttrs != nullptr && DecAttrs->IsVirtual),
                                                                         buildBoolValue(DecAttrs != nullptr && DecAttrs->IsOverride),
                                                                         buildBoolValue(DecAttrs != nullptr && DecAttrs->IsFinal),
                                                                         buildBoolValue(DecAttrs != nullptr && DecAttrs->IsNoReturn),
                                                                         buildBoolValue(HasBody),
                                                                         buildOptionalValue(StrTy, std::move(AbiOpt)),
                                                                         buildBoolValue(FnAst != nullptr && FnAst->Params.HasCVariadic),
                                                                         buildOptionalValue(StrTy, std::move(OwnerNameOpt)),
                                                                         buildOptionalValue(MetaTy, std::move(OwnerTypeOpt)),
                                                                         buildSliceValue(TParamTy, std::move(TParams)),
                                                                         buildSliceValue(ExprCodeTy, std::move(WhereFrags)),
                                                                         buildSliceValue(AttrInfoTy, std::move(AttrVals)),
                                                                     });
        Val.HiddenBoundMemberDef = FuncDef;
        if (Hdr != nullptr && Hdr->OwnerDef.valid())
        {
            if (const auto OwnerTy = Types.findNominal(Hdr->OwnerDef, InstKey))
            {
                Val.HiddenBoundOwnerType = *OwnerTy;
            }
        }
        Val.HiddenBoundMemberInstance = InstKey;
        Val.HiddenStageViewIndex = ViewId.valid() ? ViewId.Index : ComptimeValue::InvalidIndex;
        return Val;
    }

    ComptimeValue ComptimeReflectBuilder::buildVariantDeclInfo(hir::DefId VariantDef, const hir::MonomorphKey* InstKey, StageViewId ViewId) const
    {
        auto& Types = Session.typeTable();
        const auto& Items = Session.wellKnownItems();
        const auto VariantDeclDef = Items.require(WellKnownItemKind::VariantDeclInfoStruct);
        const auto AttrDef = Items.require(WellKnownItemKind::AttrInfoStruct);
        const hir::TypeId VariantDeclTy = Types.findNominal(VariantDeclDef).value_or(Types.internNominal(VariantDeclDef, hir::TypeFlags::None));
        const hir::TypeId AttrInfoTy = Types.findNominal(AttrDef).value_or(Types.internNominal(AttrDef, hir::TypeFlags::None));
        const hir::TypeId ExprCodeTy = Types.builtinCodeFragment(frontend::ast::CodeSlotKind::Expr);

        const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(VariantDef);
        const SemEnumVariantDetail* VDet = Session.findEnumVariantDetail(VariantDef, InstKey);
        if (VDet == nullptr)
        {
            VDet = Session.findEnumVariantDetail(VariantDef, nullptr);
        }
        const ModuleId Mod{VariantDef.ModuleIndex};
        const core::SourceId Src = Hdr ? Hdr->Origin.Source : core::SourceId{};
        const HygieneId Hyg = Hdr && Hdr->Hygiene.valid() ? Hdr->Hygiene : Session.hygieneTable().rootHygieneForModule(Mod);
        std::optional<ComptimeValue> DiscOpt;
        if (VDet != nullptr && VDet->DiscriminantExprAst != nullptr)
        {
            const CodeFragmentId DFrag = makeSyntaxFragment(frontend::ast::CodeSlotKind::Expr, sliceSourceText(Session, Src, VDet->DiscriminantExprAst->getSourceRange()), Hyg, Mod, Src, VDet->DiscriminantExprAst->getSourceRange());
            DiscOpt = ComptimeValue::makeCodeFragment(ExprCodeTy, DFrag.Index);
        }
        std::vector<ComptimeValue> AttrVals;
        if (Hdr != nullptr)
        {
            for (const AppliedAttribute& A : Hdr->AppliedAttrs)
            {
                AttrVals.push_back(buildAttrInfo(A));
            }
        }
        ComptimeValue Val = ComptimeValue::makeAggregate(VariantDeclTy, {
                                                                            buildStringValue(Hdr && Hdr->Name != core::NAME_None ? std::string(core::NamePool::instance().text(Hdr->Name)) : std::string{}),
                                                                            buildOptionalValue(ExprCodeTy, std::move(DiscOpt)),
                                                                            buildSliceValue(AttrInfoTy, std::move(AttrVals)),
                                                                        });
        Val.HiddenBoundMemberDef = VariantDef;
        Val.HiddenStageViewIndex = ViewId.valid() ? ViewId.Index : ComptimeValue::InvalidIndex;
        return Val;
    }

    ComptimeValue ComptimeReflectBuilder::buildVarDeclInfo(hir::DefId VarDef, const hir::MonomorphKey* InstKey, StageViewId ViewId) const
    {
        auto& Types = Session.typeTable();
        const auto& Items = Session.wellKnownItems();
        const auto VarDeclDef = Items.require(WellKnownItemKind::VarDeclInfoStruct);
        const auto AttrDef = Items.require(WellKnownItemKind::AttrInfoStruct);
        const hir::TypeId VarDeclTy = Types.findNominal(VarDeclDef).value_or(Types.internNominal(VarDeclDef, hir::TypeFlags::None));
        const hir::TypeId AttrInfoTy = Types.findNominal(AttrDef).value_or(Types.internNominal(AttrDef, hir::TypeFlags::None));
        const hir::TypeId MetaTy = Types.builtinMetaType();
        const hir::TypeId TypeCodeTy = Types.builtinCodeFragment(frontend::ast::CodeSlotKind::Type);
        const hir::TypeId ExprCodeTy = Types.builtinCodeFragment(frontend::ast::CodeSlotKind::Expr);

        const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(VarDef);
        const SemVarDetail* VarDet = Session.findVarDetail(VarDef, InstKey);
        if (VarDet == nullptr)
        {
            VarDet = Session.findVarDetail(VarDef, nullptr);
        }
        const ModuleId Mod{VarDef.ModuleIndex};
        const core::SourceId Src = Hdr ? Hdr->Origin.Source : core::SourceId{};
        const HygieneId Hyg = Hdr && Hdr->Hygiene.valid() ? Hdr->Hygiene : Session.hygieneTable().rootHygieneForModule(Mod);

        std::string TypeText = (VarDet && VarDet->TypeSyntax) ? sliceSourceText(Session, Src, VarDet->TypeSyntax->getSourceRange()) : std::string{};
        if (TypeText.empty() && VarDet && VarDet->Type.valid())
        {
            TypeText = formatTypeName(Session, VarDet->Type);
        }
        const CodeFragmentId TypeFrag = makeSyntaxFragment(frontend::ast::CodeSlotKind::Type, TypeText, Hyg, Mod, Src, (VarDet && VarDet->TypeSyntax) ? VarDet->TypeSyntax->getSourceRange() : (Hdr ? Hdr->Origin.Span : core::SourceRange{}));

        std::optional<ComptimeValue> ResolvedTyOpt;
        if (VarDet && VarDet->Type.valid() && VarDet->Type != Types.builtinError())
        {
            ResolvedTyOpt = ComptimeValue::makeMetaType(MetaTy, VarDet->Type);
        }
        std::optional<ComptimeValue> InitOpt;
        if (VarDet && VarDet->DefaultExprAst != nullptr)
        {
            const CodeFragmentId IFrag = makeSyntaxFragment(frontend::ast::CodeSlotKind::Expr, sliceSourceText(Session, Src, VarDet->DefaultExprAst->getSourceRange()), Hyg, Mod, Src, VarDet->DefaultExprAst->getSourceRange());
            InitOpt = ComptimeValue::makeCodeFragment(ExprCodeTy, IFrag.Index);
        }
        std::vector<ComptimeValue> AttrVals;
        if (Hdr != nullptr)
        {
            for (const AppliedAttribute& A : Hdr->AppliedAttrs)
            {
                AttrVals.push_back(buildAttrInfo(A));
            }
        }
        ComptimeValue Val = ComptimeValue::makeAggregate(VarDeclTy, {
                                                                        buildStringValue(Hdr && Hdr->Name != core::NAME_None ? std::string(core::NamePool::instance().text(Hdr->Name)) : std::string{}),
                                                                        ComptimeValue::makeCodeFragment(TypeCodeTy, TypeFrag.Index),
                                                                        buildOptionalValue(MetaTy, std::move(ResolvedTyOpt)),
                                                                        buildOptionalValue(ExprCodeTy, std::move(InitOpt)),
                                                                        buildBoolValue(Hdr != nullptr && Hdr->Visibility == frontend::ast::VisibilityKind::Public),
                                                                        buildBoolValue(VarDet != nullptr && VarDet->Mutability == frontend::ast::MutabilityKind::Const),
                                                                        buildBoolValue(Hdr != nullptr && Hdr->IsComptime),
                                                                        buildSliceValue(AttrInfoTy, std::move(AttrVals)),
                                                                    });
        Val.HiddenStageViewIndex = ViewId.valid() ? ViewId.Index : ComptimeValue::InvalidIndex;
        return Val;
    }

    ComptimeValue ComptimeReflectBuilder::buildFuncInfo(hir::DefId FuncDef, const hir::MonomorphKey* InstKey) const
    {
        auto& Types = Session.typeTable();
        const auto& Items = Session.wellKnownItems();
        const auto FuncInfoDef = Items.require(WellKnownItemKind::FuncInfoStruct);
        const auto ParamDef = Items.require(WellKnownItemKind::ParamInfoStruct);
        const auto TParamDef = Items.require(WellKnownItemKind::TemplateParamInfoStruct);
        const auto AttrDef = Items.require(WellKnownItemKind::AttrInfoStruct);
        const hir::TypeId FuncInfoTy = Types.findNominal(FuncInfoDef).value_or(Types.internNominal(FuncInfoDef, hir::TypeFlags::None));
        const hir::TypeId ParamInfoTy = Types.findNominal(ParamDef).value_or(Types.internNominal(ParamDef, hir::TypeFlags::None));
        const hir::TypeId TParamInfoTy = Types.findNominal(TParamDef).value_or(Types.internNominal(TParamDef, hir::TypeFlags::None));
        const hir::TypeId AttrInfoTy = Types.findNominal(AttrDef).value_or(Types.internNominal(AttrDef, hir::TypeFlags::None));
        const hir::TypeId MetaTy = Types.builtinMetaType();
        const hir::TypeId StrTy = Types.builtinString();

        const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(FuncDef);
        const SemFunctionDetail* FnDet = Session.findFunctionDetail(FuncDef, InstKey);
        if (FnDet == nullptr)
        {
            FnDet = Session.findFunctionDetail(FuncDef, nullptr);
        }
        const DeclAttrSummary* DecAttrs = nullptr;
        if (InstKey != nullptr)
        {
            if (const auto* IA = Session.findInstantiatedAttrs(FuncDef, InstKey))
            {
                DecAttrs = IA->DecodedAttrs;
            }
        }
        if (DecAttrs == nullptr)
        {
            DecAttrs = Session.findDecodedHeaderAttrs(FuncDef);
        }

        std::optional<ComptimeValue> SelfParamOpt;
        std::vector<ComptimeValue> ParamVals;
        hir::TypeId RetTy = Types.builtinVoid();
        if (FnDet != nullptr)
        {
            if (FnDet->Signature.HasReceiver && FnDet->Signature.CanonicalSig.ReceiverType.valid())
            {
                SemParamDetail SelfP;
                SelfP.Name = core::NamePool::instance().intern("self");
                SelfP.Type = FnDet->Signature.CanonicalSig.ReceiverType;
                SelfParamOpt = buildParamInfo(SelfP);
            }
            for (const SemParamDetail& P : FnDet->Signature.Params)
            {
                ParamVals.push_back(buildParamInfo(P));
            }
            if (FnDet->Signature.CanonicalSig.ReturnType.valid())
            {
                RetTy = FnDet->Signature.CanonicalSig.ReturnType;
            }
        }
        std::optional<ComptimeValue> AbiOpt;
        if (DecAttrs && DecAttrs->HasExplicitAbi)
        {
            AbiOpt = buildStringValue(std::string(hir::describeAbi(DecAttrs->ExplicitAbi).DisplayName));
        }
        std::vector<ComptimeValue> TParamVals;
        if (const TemplateSkeleton* Skel = Session.findTemplateSkeleton(FuncDef))
        {
            for (const TemplateParamDesc& TP : Skel->Params)
            {
                TParamVals.push_back(buildTemplateParamInfo(TP));
            }
        }
        std::vector<ComptimeValue> AttrVals;
        if (Hdr != nullptr)
        {
            std::span<const AppliedAttribute> Effective = Hdr->AppliedAttrs;
            if (InstKey != nullptr)
            {
                if (const auto* IA = Session.findInstantiatedAttrs(FuncDef, InstKey); IA != nullptr && !IA->AppliedAttrs.empty())
                {
                    Effective = IA->AppliedAttrs;
                }
            }
            for (const AppliedAttribute& A : Effective)
            {
                AttrVals.push_back(buildAttrInfo(A));
            }
        }
        return ComptimeValue::makeAggregate(FuncInfoTy, {
                                                            buildStringValue(Hdr && Hdr->Name != core::NAME_None ? std::string(core::NamePool::instance().text(Hdr->Name)) : std::string{}),
                                                            buildOptionalValue(ParamInfoTy, std::move(SelfParamOpt)),
                                                            buildSliceValue(ParamInfoTy, std::move(ParamVals)),
                                                            ComptimeValue::makeMetaType(MetaTy, RetTy),
                                                            buildBoolValue(Hdr != nullptr && Hdr->Visibility == frontend::ast::VisibilityKind::Public),
                                                            buildBoolValue(Hdr != nullptr && Hdr->IsStatic),
                                                            buildBoolValue(Hdr != nullptr && Hdr->IsComptime),
                                                            buildBoolValue(Hdr != nullptr && Hdr->IsTemplate),
                                                            buildBoolValue(FnDet != nullptr && FnDet->IsAbstract),
                                                            buildBoolValue(DecAttrs != nullptr && DecAttrs->IsVirtual),
                                                            buildBoolValue(DecAttrs != nullptr && DecAttrs->IsOverride),
                                                            buildBoolValue(DecAttrs != nullptr && DecAttrs->IsFinal),
                                                            buildBoolValue(DecAttrs != nullptr && DecAttrs->IsNoReturn),
                                                            buildBoolValue(FnDet != nullptr && FnDet->HasBody),
                                                            buildOptionalValue(StrTy, std::move(AbiOpt)),
                                                            buildBoolValue(FnDet != nullptr && FnDet->Signature.CanonicalSig.IsCVariadic),
                                                            buildSliceValue(TParamInfoTy, std::move(TParamVals)),
                                                            buildSliceValue(AttrInfoTy, std::move(AttrVals)),
                                                        });
    }

    ComptimeValue ComptimeReflectBuilder::buildTypeDeclInfoFromView(const StageViewRecord& View, std::optional<hir::TypeId> ResolvedType) const
    {
        auto& Types = Session.typeTable();
        const auto& Items = Session.wellKnownItems();
        const auto TypeDeclDef = Items.require(WellKnownItemKind::TypeDeclInfoStruct);
        const auto MetaTargetDef = Items.require(WellKnownItemKind::MetaTargetEnum);
        const auto DeclScopeDef = Items.require(WellKnownItemKind::DeclScopeEnum);
        const auto TParamDef = Items.require(WellKnownItemKind::TemplateParamInfoStruct);
        const auto FieldDeclDef = Items.require(WellKnownItemKind::FieldDeclInfoStruct);
        const auto FuncDeclDef = Items.require(WellKnownItemKind::FuncDeclInfoStruct);
        const auto VariantDeclDef = Items.require(WellKnownItemKind::VariantDeclInfoStruct);
        const auto AttrDef = Items.require(WellKnownItemKind::AttrInfoStruct);

        const hir::TypeId TypeDeclTy = Types.findNominal(TypeDeclDef).value_or(Types.internNominal(TypeDeclDef, hir::TypeFlags::None));
        const hir::TypeId MetaTargetTy = Types.findNominal(MetaTargetDef).value_or(Types.internNominal(MetaTargetDef, hir::TypeFlags::None));
        const hir::TypeId DeclScopeTy = Types.findNominal(DeclScopeDef).value_or(Types.internNominal(DeclScopeDef, hir::TypeFlags::None));
        const hir::TypeId TParamTy = Types.findNominal(TParamDef).value_or(Types.internNominal(TParamDef, hir::TypeFlags::None));
        const hir::TypeId FieldDeclTy = Types.findNominal(FieldDeclDef).value_or(Types.internNominal(FieldDeclDef, hir::TypeFlags::None));
        const hir::TypeId FuncDeclTy = Types.findNominal(FuncDeclDef).value_or(Types.internNominal(FuncDeclDef, hir::TypeFlags::None));
        const hir::TypeId VariantDeclTy = Types.findNominal(VariantDeclDef).value_or(Types.internNominal(VariantDeclDef, hir::TypeFlags::None));
        const hir::TypeId AttrInfoTy = Types.findNominal(AttrDef).value_or(Types.internNominal(AttrDef, hir::TypeFlags::None));
        const hir::TypeId MetaTy = Types.builtinMetaType();
        const hir::TypeId ExprCodeTy = Types.builtinCodeFragment(frontend::ast::CodeSlotKind::Expr);
        const hir::TypeId TypeCodeTy = Types.builtinCodeFragment(frontend::ast::CodeSlotKind::Type);
        const hir::TypeId BaseCodeTy = Types.builtinCodeFragment(frontend::ast::CodeSlotKind::Base);

        const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(View.TargetDecl);
        const ModuleId Mod{View.TargetDecl.ModuleIndex};
        const core::SourceId Src = Hdr ? Hdr->Origin.Source : core::SourceId{};
        const HygieneId Hyg = Hdr && Hdr->Hygiene.valid() ? Hdr->Hygiene : Session.hygieneTable().rootHygieneForModule(Mod);
        const DeclAttrSummary* DecAttrs = nullptr;
        if (View.InstanceKey != nullptr)
        {
            if (const auto* IA = Session.findInstantiatedAttrs(View.TargetDecl, View.InstanceKey))
            {
                DecAttrs = IA->DecodedAttrs;
            }
        }
        if (DecAttrs == nullptr)
        {
            DecAttrs = Session.findDecodedHeaderAttrs(View.TargetDecl);
        }

        std::vector<ComptimeValue> TParams;
        if (const TemplateSkeleton* Skel = Session.findTemplateSkeleton(View.TargetDecl))
        {
            for (const TemplateParamDesc& TP : Skel->Params)
            {
                TParams.push_back(buildTemplateParamInfo(TP));
            }
        }

        std::vector<ComptimeValue> WhereFrags;
        const frontend::ast::WhereClause* WhereAst = nullptr;
        std::optional<ComptimeValue> TargetTypeCodeOpt;
        if (Hdr && Hdr->AstDecl)
        {
            if (const auto* Comp = frontend::ast::dynCast<frontend::ast::CompositeTypeDecl>(Hdr->AstDecl))
            {
                WhereAst = Comp->modifiers().Template ? Comp->modifiers().Template->Where : nullptr;
            }
            else if (const auto* Iface = frontend::ast::dynCast<frontend::ast::InterfaceDecl>(Hdr->AstDecl))
            {
                WhereAst = Iface->modifiers().Template ? Iface->modifiers().Template->Where : nullptr;
            }
            else if (const auto* Ext = frontend::ast::dynCast<frontend::ast::ExtendDecl>(Hdr->AstDecl))
            {
                WhereAst = Ext->modifiers().Template ? Ext->modifiers().Template->Where : nullptr;
                if (Ext->TargetType != nullptr)
                {
                    const CodeFragmentId TFrag = makeSyntaxFragment(frontend::ast::CodeSlotKind::Type, sliceSourceText(Session, Src, Ext->TargetType->getSourceRange()), Hyg, Mod, Src, Ext->TargetType->getSourceRange());
                    TargetTypeCodeOpt = ComptimeValue::makeCodeFragment(TypeCodeTy, TFrag.Index);
                }
            }
        }
        if (WhereAst != nullptr)
        {
            for (const auto& WItem : WhereAst->Items)
            {
                const CodeFragmentId WFrag = makeSyntaxFragment(frontend::ast::CodeSlotKind::Expr, sliceSourceText(Session, Src, WItem.Span), Hyg, Mod, Src, WItem.Span);
                WhereFrags.push_back(ComptimeValue::makeCodeFragment(ExprCodeTy, WFrag.Index));
            }
        }

        std::vector<ComptimeValue> BaseFrags;
        for (const ExpandedBaseItem& B : View.SnapshotBases)
        {
            if (B.BaseAst != nullptr)
            {
                const std::string BText = sliceSourceText(Session, Src, B.BaseAst->Span);
                const CodeFragmentId BFrag = makeSyntaxFragment(frontend::ast::CodeSlotKind::Base, BText, B.Hygiene.valid() ? B.Hygiene : Hyg, Mod, Src, B.BaseAst->Span);
                BaseFrags.push_back(ComptimeValue::makeCodeFragment(BaseCodeTy, BFrag.Index));
            }
        }

        std::vector<ComptimeValue> FieldVals;
        FieldVals.reserve(View.SnapshotFields.size());
        for (const hir::DefId FDef : View.SnapshotFields)
        {
            FieldVals.push_back(buildFieldDeclInfo(FDef, View.InstanceKey, View.Id));
        }
        std::vector<ComptimeValue> MethodVals;
        MethodVals.reserve(View.SnapshotMethods.size());
        for (const hir::DefId MDef : View.SnapshotMethods)
        {
            MethodVals.push_back(buildFuncDeclInfo(MDef, View.InstanceKey, View.Id));
        }
        std::vector<ComptimeValue> VariantVals;
        VariantVals.reserve(View.SnapshotVariants.size());
        for (const hir::DefId VDef : View.SnapshotVariants)
        {
            VariantVals.push_back(buildVariantDeclInfo(VDef, View.InstanceKey, View.Id));
        }
        std::vector<ComptimeValue> AttrVals;
        const std::span<const AppliedAttribute> EffectiveAttrs = !View.SnapshotAttrs.empty() ? std::span<const AppliedAttribute>(View.SnapshotAttrs) : (Hdr ? Hdr->AppliedAttrs : std::span<const AppliedAttribute>{});
        for (const AppliedAttribute& A : EffectiveAttrs)
        {
            AttrVals.push_back(buildAttrInfo(A));
        }

        std::optional<ComptimeValue> ResolvedOpt;
        if (ResolvedType.has_value() && ResolvedType->valid())
        {
            ResolvedOpt = ComptimeValue::makeMetaType(MetaTy, *ResolvedType);
        }

        ComptimeValue Val = ComptimeValue::makeAggregate(TypeDeclTy, {
                                                                         buildEnumOrdinalValue(MetaTargetTy, Hdr ? metaTargetOrdinalForDecl(Session, *Hdr) : 0U),
                                                                         buildEnumOrdinalValue(DeclScopeTy, Hdr ? declScopeOrdinalForScope(Session, Hdr->LexicalScope) : 0U),
                                                                         buildStringValue(Hdr && Hdr->Name != core::NAME_None ? std::string(core::NamePool::instance().text(Hdr->Name)) : std::string{}),
                                                                         buildBoolValue(Hdr != nullptr && Hdr->Visibility == frontend::ast::VisibilityKind::Public),
                                                                         buildBoolValue(Hdr != nullptr && Hdr->IsTemplate),
                                                                         buildBoolValue(DecAttrs != nullptr && DecAttrs->IsFinal),
                                                                         buildBoolValue(DecAttrs != nullptr && DecAttrs->IsPacked),
                                                                         buildBoolValue(Hdr == nullptr || !Hdr->IsOpaqueFfi),
                                                                         buildSliceValue(TParamTy, std::move(TParams)),
                                                                         buildSliceValue(ExprCodeTy, std::move(WhereFrags)),
                                                                         buildOptionalValue(TypeCodeTy, std::move(TargetTypeCodeOpt)),
                                                                         buildSliceValue(BaseCodeTy, std::move(BaseFrags)),
                                                                         buildSliceValue(FieldDeclTy, std::move(FieldVals)),
                                                                         buildSliceValue(FuncDeclTy, std::move(MethodVals)),
                                                                         buildSliceValue(VariantDeclTy, std::move(VariantVals)),
                                                                         buildSliceValue(AttrInfoTy, std::move(AttrVals)),
                                                                         buildOptionalValue(MetaTy, std::move(ResolvedOpt)),
                                                                     });
        Val.HiddenStageViewIndex = View.Id.valid() ? View.Id.Index : ComptimeValue::InvalidIndex;
        return Val;
    }

    ExpansionResult<ComptimeValue> ComptimeReflectBuilder::buildDeclInfo(hir::DefId TargetDecl, const hir::MonomorphKey* InstKey, const StageViewRecord* TypeView, bool IncludePhase4Semantics, core::SourceId QuerySource, core::SourceRange QuerySpan)
    {
        auto& Types = Session.typeTable();
        const auto& Items = Session.wellKnownItems();
        const auto DeclInfoDef = Items.require(WellKnownItemKind::DeclInfoStruct);
        const auto MetaTargetDef = Items.require(WellKnownItemKind::MetaTargetEnum);
        const auto DeclScopeDef = Items.require(WellKnownItemKind::DeclScopeEnum);
        const auto AttrDef = Items.require(WellKnownItemKind::AttrInfoStruct);
        const auto TParamDef = Items.require(WellKnownItemKind::TemplateParamInfoStruct);
        const auto TypeDeclDef = Items.require(WellKnownItemKind::TypeDeclInfoStruct);
        const auto FuncDeclDef = Items.require(WellKnownItemKind::FuncDeclInfoStruct);
        const auto FieldDeclDef = Items.require(WellKnownItemKind::FieldDeclInfoStruct);
        const auto VarDeclDef = Items.require(WellKnownItemKind::VarDeclInfoStruct);
        const auto TypeInfoDef = Items.require(WellKnownItemKind::TypeInfoStruct);
        const auto FuncInfoDef = Items.require(WellKnownItemKind::FuncInfoStruct);
        const auto FieldInfoDef = Items.require(WellKnownItemKind::FieldInfoStruct);

        const hir::TypeId DeclInfoTy = Types.findNominal(DeclInfoDef).value_or(Types.internNominal(DeclInfoDef, hir::TypeFlags::None));
        const hir::TypeId MetaTargetTy = Types.findNominal(MetaTargetDef).value_or(Types.internNominal(MetaTargetDef, hir::TypeFlags::None));
        const hir::TypeId DeclScopeTy = Types.findNominal(DeclScopeDef).value_or(Types.internNominal(DeclScopeDef, hir::TypeFlags::None));
        const hir::TypeId AttrInfoTy = Types.findNominal(AttrDef).value_or(Types.internNominal(AttrDef, hir::TypeFlags::None));
        const hir::TypeId TParamTy = Types.findNominal(TParamDef).value_or(Types.internNominal(TParamDef, hir::TypeFlags::None));
        const hir::TypeId TypeDeclTy = Types.findNominal(TypeDeclDef).value_or(Types.internNominal(TypeDeclDef, hir::TypeFlags::None));
        const hir::TypeId FuncDeclTy = Types.findNominal(FuncDeclDef).value_or(Types.internNominal(FuncDeclDef, hir::TypeFlags::None));
        const hir::TypeId FieldDeclTy = Types.findNominal(FieldDeclDef).value_or(Types.internNominal(FieldDeclDef, hir::TypeFlags::None));
        const hir::TypeId VarDeclTy = Types.findNominal(VarDeclDef).value_or(Types.internNominal(VarDeclDef, hir::TypeFlags::None));
        const hir::TypeId TypeInfoTy = Types.findNominal(TypeInfoDef).value_or(Types.internNominal(TypeInfoDef, hir::TypeFlags::None));
        const hir::TypeId FuncInfoTy = Types.findNominal(FuncInfoDef).value_or(Types.internNominal(FuncInfoDef, hir::TypeFlags::None));
        const hir::TypeId FieldInfoTy = Types.findNominal(FieldInfoDef).value_or(Types.internNominal(FieldInfoDef, hir::TypeFlags::None));
        const hir::TypeId MetaTy = Types.builtinMetaType();

        const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(TargetDecl);
        const SemVarDetail* VarDet = Session.findVarDetail(TargetDecl, InstKey);
        if (VarDet == nullptr)
        {
            VarDet = Session.findVarDetail(TargetDecl, nullptr);
        }
        const bool IsTypeTarget = Hdr != nullptr && (Hdr->Kind == SemDeclKind::Struct || Hdr->Kind == SemDeclKind::Class || Hdr->Kind == SemDeclKind::Union || Hdr->Kind == SemDeclKind::Enum || Hdr->Kind == SemDeclKind::Interface || Hdr->Kind == SemDeclKind::Extend);
        const bool IsFuncTarget = Hdr != nullptr && (Hdr->Kind == SemDeclKind::Function || Hdr->Kind == SemDeclKind::Method || Hdr->Kind == SemDeclKind::Constructor || Hdr->Kind == SemDeclKind::InitHookMethod || Hdr->Kind == SemDeclKind::DeinitMethod || Hdr->Kind == SemDeclKind::ExplicitInterfaceImplMethod);
        const bool IsFieldTarget = Hdr != nullptr && (Hdr->Kind == SemDeclKind::Field || Hdr->Kind == SemDeclKind::StaticField);
        const bool IsVarTarget = Hdr != nullptr && Hdr->Kind == SemDeclKind::GlobalVar;

        std::vector<ComptimeValue> AttrVals;
        if (Hdr != nullptr)
        {
            for (const AppliedAttribute& A : Hdr->AppliedAttrs)
            {
                AttrVals.push_back(buildAttrInfo(A));
            }
        }
        std::vector<ComptimeValue> TParams;
        if (const TemplateSkeleton* Skel = Session.findTemplateSkeleton(TargetDecl))
        {
            for (const TemplateParamDesc& TP : Skel->Params)
            {
                TParams.push_back(buildTemplateParamInfo(TP));
            }
        }

        std::optional<ComptimeValue> TypeDeclOpt;
        std::optional<ComptimeValue> FuncDeclOpt;
        std::optional<ComptimeValue> FieldDeclOpt;
        std::optional<ComptimeValue> VarDeclOpt;
        std::optional<ComptimeValue> TargetTypeOpt;
        std::optional<ComptimeValue> TypeInfoOpt;
        std::optional<ComptimeValue> FuncInfoOpt;
        std::optional<ComptimeValue> FieldInfoOpt;
        std::optional<ComptimeValue> VarTypeOpt;

        if (IsTypeTarget)
        {
            std::optional<hir::TypeId> ResTy;
            if (Hdr->Kind == SemDeclKind::Extend)
            {
                if (const auto* Ext = Session.findValidatedExtend(TargetDecl); Ext && Ext->ConcreteTargetType.valid())
                {
                    ResTy = Ext->ConcreteTargetType;
                }
            }
            else if (!Hdr->IsTemplate || InstKey != nullptr)
            {
                ResTy = Types.findNominal(TargetDecl, InstKey);
            }
            if (TypeView != nullptr)
            {
                TypeDeclOpt = buildTypeDeclInfoFromView(*TypeView, ResTy);
            }
            else
            {
                StageViewRecord Fallback;
                Fallback.TargetDecl = TargetDecl;
                Fallback.InstanceKey = InstKey;
                if (const auto* Cont = Session.findExpandedContainer(TargetDecl, InstKey))
                {
                    Fallback.SnapshotBases = Cont->ExpandedBases;
                    for (const hir::DefId M : Cont->OrderedDecls)
                    {
                        const auto* MH = Session.findLoadedDeclHeader(M);
                        if (!MH || MH->IsWrapOriginalImpl)
                        {
                            continue;
                        }
                        if (MH->Kind == SemDeclKind::Field || MH->Kind == SemDeclKind::StaticField)
                        {
                            Fallback.SnapshotFields.push_back(M);
                        }
                        else if (MH->Kind == SemDeclKind::EnumVariant)
                        {
                            Fallback.SnapshotVariants.push_back(M);
                        }
                        else if (MH->Kind == SemDeclKind::Method || MH->Kind == SemDeclKind::Constructor || MH->Kind == SemDeclKind::InitHookMethod || MH->Kind == SemDeclKind::DeinitMethod || MH->Kind == SemDeclKind::ExplicitInterfaceImplMethod)
                        {
                            Fallback.SnapshotMethods.push_back(M);
                        }
                    }
                }
                TypeDeclOpt = buildTypeDeclInfoFromView(Fallback, ResTy);
            }
            if (IncludePhase4Semantics && ResTy.has_value() && ResTy->valid())
            {
                TargetTypeOpt = ComptimeValue::makeMetaType(MetaTy, *ResTy);
                if (Hdr->Kind != SemDeclKind::Extend)
                {
                    auto TI = buildTypeInfo(*ResTy, QuerySource, QuerySpan);
                    if (!TI)
                    {
                        return std::unexpected(std::move(TI.error()));
                    }
                    TypeInfoOpt = std::move(*TI);
                }
            }
        }
        else if (IsFuncTarget)
        {
            FuncDeclOpt = buildFuncDeclInfo(TargetDecl, InstKey);
            if (IncludePhase4Semantics)
            {
                FuncInfoOpt = buildFuncInfo(TargetDecl, InstKey);
            }
        }
        else if (IsFieldTarget)
        {
            FieldDeclOpt = buildFieldDeclInfo(TargetDecl, InstKey);
            if (IncludePhase4Semantics && Hdr->OwnerDef.valid())
            {
                if (const auto OwnerTy = Types.findNominal(Hdr->OwnerDef, InstKey))
                {
                    std::optional<std::uint64_t> Offset;
                    if (const auto* Layout = Session.findComputedLayout(*OwnerTy))
                    {
                        for (const auto& F : Layout->Fields)
                        {
                            if (F.FieldDef == TargetDecl)
                            {
                                Offset = F.ByteOffset;
                                break;
                            }
                        }
                    }
                    FieldInfoOpt = buildFieldInfo(TargetDecl, *OwnerTy, *OwnerTy, Offset);
                }
            }
        }
        else if (IsVarTarget)
        {
            VarDeclOpt = buildVarDeclInfo(TargetDecl, InstKey);
            if (IncludePhase4Semantics && VarDet && VarDet->Type.valid())
            {
                VarTypeOpt = ComptimeValue::makeMetaType(MetaTy, VarDet->Type);
            }
        }
        else if (IncludePhase4Semantics && Hdr != nullptr && Hdr->Kind == SemDeclKind::TypeAlias)
        {
            if (const auto* Alias = Session.findTypeAliasDetail(TargetDecl, InstKey); Alias && Alias->ResolvedTargetType.valid())
            {
                TargetTypeOpt = ComptimeValue::makeMetaType(MetaTy, Alias->ResolvedTargetType);
            }
        }

        return ComptimeValue::makeAggregate(DeclInfoTy, {
                                                            buildEnumOrdinalValue(MetaTargetTy, Hdr ? metaTargetOrdinalForDecl(Session, *Hdr) : 0U),
                                                            buildEnumOrdinalValue(DeclScopeTy, Hdr ? declScopeOrdinalForScope(Session, Hdr->LexicalScope) : 0U),
                                                            buildStringValue(Hdr && Hdr->Name != core::NAME_None ? std::string(core::NamePool::instance().text(Hdr->Name)) : std::string{}),
                                                            buildBoolValue(Hdr != nullptr && Hdr->Visibility == frontend::ast::VisibilityKind::Public),
                                                            buildBoolValue(Hdr != nullptr && Hdr->IsStatic),
                                                            buildBoolValue(Hdr != nullptr && Hdr->IsComptime),
                                                            buildBoolValue(Hdr != nullptr && Hdr->IsTemplate),
                                                            buildBoolValue((IsFieldTarget || IsVarTarget) && VarDet != nullptr && VarDet->Mutability == frontend::ast::MutabilityKind::Const),
                                                            buildSliceValue(AttrInfoTy, std::move(AttrVals)),
                                                            buildSliceValue(TParamTy, std::move(TParams)),
                                                            buildOptionalValue(TypeDeclTy, std::move(TypeDeclOpt)),
                                                            buildOptionalValue(FuncDeclTy, std::move(FuncDeclOpt)),
                                                            buildOptionalValue(FieldDeclTy, std::move(FieldDeclOpt)),
                                                            buildOptionalValue(VarDeclTy, std::move(VarDeclOpt)),
                                                            buildOptionalValue(MetaTy, std::move(TargetTypeOpt)),
                                                            buildOptionalValue(TypeInfoTy, std::move(TypeInfoOpt)),
                                                            buildOptionalValue(FuncInfoTy, std::move(FuncInfoOpt)),
                                                            buildOptionalValue(FieldInfoTy, std::move(FieldInfoOpt)),
                                                            buildOptionalValue(MetaTy, std::move(VarTypeOpt)),
                                                        });
    }

    ComptimeValue ComptimeReflectBuilder::buildWrapFuncInfo(hir::DefId WrapperDef, hir::DefId OriginalImplDef, const hir::MonomorphKey* InstKey, const frontend::ast::FuncDecl& WrapperAst) const
    {
        auto& Types = Session.typeTable();
        const auto& Items = Session.wellKnownItems();
        const auto WrapDef = Items.require(WellKnownItemKind::WrapFuncInfoStruct);
        const hir::TypeId WrapTy = Types.findNominal(WrapDef).value_or(Types.internNominal(WrapDef, hir::TypeFlags::None));
        const hir::TypeId ExprCodeTy = Types.builtinCodeFragment(frontend::ast::CodeSlotKind::Expr);

        const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(WrapperDef);
        const ModuleId Mod{WrapperDef.ModuleIndex};
        const core::SourceId Src = Hdr ? Hdr->Origin.Source : core::SourceId{};
        const core::SourceRange Span = Hdr ? Hdr->Origin.Span : WrapperAst.getSourceRange();
        const HygieneId Hyg = Hdr && Hdr->Hygiene.valid() ? Hdr->Hygiene : Session.hygieneTable().rootHygieneForModule(Mod);

        const CodeFragmentId OriginalFrag = makeSpecialWrapFragment(SpecialFragmentKind::WrapOriginal, OriginalImplDef, 0U, core::NAME_None, false, Hyg, Mod, Src, Span);
        const CodeFragmentId OriginalCallFrag = makeSpecialWrapFragment(SpecialFragmentKind::WrapOriginalCall, OriginalImplDef, 0U, core::NAME_None, false, Hyg, Mod, Src, Span);

        std::vector<ComptimeValue> ArgExprFrags;
        std::uint32_t ParamIdx = 0U;
        for (const auto& PItem : WrapperAst.Params.Params)
        {
            const auto* NP = PItem.normal();
            if (NP == nullptr)
            {
                continue;
            }
            if (NP->IsPack)
            {
                break; // wrap.argExprs contains fixed parameters strictly before any pack parameter.
            }
            const core::Name PName = NP->Name.isIdentifier() ? NP->Name.identifier() : core::NAME_None;
            const CodeFragmentId ArgFrag = makeSpecialWrapFragment(SpecialFragmentKind::WrapArgExpr, OriginalImplDef, ParamIdx, PName, NP->IsForward, Hyg, Mod, Src, PItem.Span);
            ArgExprFrags.push_back(ComptimeValue::makeCodeFragment(ExprCodeTy, ArgFrag.Index));
            ++ParamIdx;
        }

        return ComptimeValue::makeAggregate(WrapTy, {
                                                        buildFuncDeclInfo(WrapperDef, InstKey),
                                                        ComptimeValue::makeCodeFragment(ExprCodeTy, OriginalFrag.Index),
                                                        buildSliceValue(ExprCodeTy, std::move(ArgExprFrags)),
                                                        ComptimeValue::makeCodeFragment(ExprCodeTy, OriginalCallFrag.Index),
                                                    });
    }

    ExpansionResult<ComptimeValue> ComptimeReflectBuilder::buildDeclShape(hir::TypeId TargetType, core::SourceId QuerySource, core::SourceRange QuerySpan)
    {
        auto& Types = Session.typeTable();
        const auto& Items = Session.wellKnownItems();
        if (!TargetType.valid() || !Types.contains(TargetType))
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaDeclShapeInvalidType>(QuerySpan, formatTypeName(Session, TargetType)).source(QuerySource).build());
        }
        const hir::SemType& T = Types.get(TargetType);
        const bool IsUserNominal = (T.Kind == hir::SemTypeKind::Nominal || T.Kind == hir::SemTypeKind::NominalInstance) && T.NominalDef.valid() && !hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsOpaqueFfi);
        const auto WK = IsUserNominal ? Items.identify(T.NominalDef) : std::nullopt;
        const bool IsBuiltinRep = WK.has_value() && (*WK == WellKnownItemKind::SliceType || *WK == WellKnownItemKind::MutSliceType || *WK == WellKnownItemKind::StringType);
        const SemDeclHeader* Hdr = IsUserNominal ? Session.findLoadedDeclHeader(T.NominalDef) : nullptr;
        if (!IsUserNominal || IsBuiltinRep || Hdr == nullptr)
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaDeclShapeInvalidType>(QuerySpan, formatTypeName(Session, TargetType)).source(QuerySource).build());
        }

        // If a decorator is currently executing on this exact target, return its frozen active StageViewRecord snapshot
        // so outer decorators or final member tables never leak into earlier views.
        if (const StageViewRecord* ActiveView = Session.findActiveStageView(T.NominalDef, T.InstanceKey))
        {
            return buildTypeDeclInfoFromView(*ActiveView, TargetType);
        }

        StageViewRecord View;
        View.TargetDecl = T.NominalDef;
        View.InstanceKey = T.InstanceKey;
        View.IsFrozen = true;
        if (const ExpandedContainer* Cont = Session.findExpandedContainer(T.NominalDef, T.InstanceKey))
        {
            View.SnapshotBases = Cont->ExpandedBases;
            for (const hir::DefId MDef : Cont->OrderedDecls)
            {
                const SemDeclHeader* MHdr = Session.findLoadedDeclHeader(MDef);
                if (MHdr == nullptr || MHdr->IsWrapOriginalImpl)
                {
                    continue;
                }
                if (MHdr->Kind == SemDeclKind::Field || MHdr->Kind == SemDeclKind::StaticField)
                {
                    View.SnapshotFields.push_back(MDef);
                }
                else if (MHdr->Kind == SemDeclKind::EnumVariant)
                {
                    View.SnapshotVariants.push_back(MDef);
                }
                else if (MHdr->Kind == SemDeclKind::Method || MHdr->Kind == SemDeclKind::Constructor || MHdr->Kind == SemDeclKind::InitHookMethod || MHdr->Kind == SemDeclKind::DeinitMethod || MHdr->Kind == SemDeclKind::ExplicitInterfaceImplMethod)
                {
                    View.SnapshotMethods.push_back(MDef);
                }
            }
        }
        if (T.InstanceKey != nullptr)
        {
            if (const auto* IA = Session.findInstantiatedAttrs(T.NominalDef, T.InstanceKey); IA != nullptr && !IA->AppliedAttrs.empty())
            {
                View.SnapshotAttrs.assign(IA->AppliedAttrs.begin(), IA->AppliedAttrs.end());
            }
        }
        if (View.SnapshotAttrs.empty())
        {
            View.SnapshotAttrs.assign(Hdr->AppliedAttrs.begin(), Hdr->AppliedAttrs.end());
        }
        const StageViewId ViewId = Session.registerStageView(View);
        const StageViewRecord* Stored = Session.findStageView(ViewId);
        return buildTypeDeclInfoFromView(Stored != nullptr ? *Stored : View, TargetType);
    }
} // namespace ink::sema
