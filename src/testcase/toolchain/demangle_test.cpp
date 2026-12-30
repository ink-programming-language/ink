#include "../sema/sema_test_helpers.h"
#include "ink/core/support/byte_io.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/types/symbol_mangler.h"
#include "ink/sema/types/type_key_encoder.h"
#include "ink/toolchain/demangle/symbol_demangler.h"
#include "ink/toolchain/inspect/hir_printer.h"

#include <gtest/gtest.h>

#include <utility>

namespace ink::toolchain::test
{
    using demangle::SymbolDemangler;
    using sema::SymbolMangler;
    using sema::test::SemaTestHarness;

    namespace
    {
        class Lookup final : public demangle::SymbolLookup
        {
            public:
                std::vector<std::uint8_t> Payload;

                std::optional<demangle::SymbolMetadata> lookupByHash(std::string_view, std::string_view) const override
                {
                    demangle::SymbolMetadata Meta;
                    Meta.CanonicalPayload = Payload;
                    return Meta;
                }
        };
    } // namespace

    // Round-trip real compiler output, including the leaf omitted from the declaration's host path.
    TEST(SymbolRoundTripTest, FunctionAndQualifiedName)
    {
        SemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("m", "func f() -> i32 { return 1; }");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Def = Harness.findDecl(*Mod, "f");
        ASSERT_TRUE(Def);
        const auto Mangled = Harness.Driver->mangler().mangleFunction(*Def, nullptr);
        const auto Parsed = SymbolDemangler::parse(Mangled);
        ASSERT_TRUE(Parsed);
        EXPECT_EQ(Parsed->Formatted, "func m.f");
        const auto Local = SymbolDemangler::parse(Mangled, nullptr, {.IncludeModulePath = false, .IncludeDeclDisambiguators = true});
        ASSERT_TRUE(Local);
        EXPECT_EQ(Local->QualifiedName, "f#0.0");
    }

    // Nested declaration keys consume every host, position, ordinal and generic frame.
    TEST(SymbolRoundTripTest, HostOverloadsAndGenericValues)
    {
        Lookup Symbols;
        auto& Payload = Symbols.Payload;
        for (const auto Ordinal : {0U, 1U})
        {
            std::vector<std::uint8_t> Decl = {3U, 1U, 'm', 1U, 1U, 1U, 'S', 0U, 0U, 0U};
            core::appendFramedString(Decl, "Method");
            core::appendFramedString(Decl, "f");
            Decl.push_back(0U);
            core::appendLeb128(Decl, Ordinal);
            std::vector<std::uint8_t> Instance = {3U, 1U};
            core::appendFramed(Instance, Decl);
            // Four arguments: signed byte, 32-bit usize, enum with i8 tag backreference, bool.
            Instance.insert(Instance.end(), {4U, 1U, 1U, 255U, 1U, 10U, 2U, 0U, 0U, 0U, 1U, 0x30U, 1U, 'm', 1U, 4U, 1U, 'E', 0U, 0U, 0U, 0U, 0U, 254U, 1U, 13U, 1U, 0U});
            Payload.clear();
            core::appendFramed(Payload, Decl);
            core::appendFramed(Payload, Instance);
            Payload.insert(Payload.end(), {0U, 0U});
            const auto Mangled = SymbolMangler::formatInkInternalSymbol("fn", Payload);
            const auto Parsed = SymbolDemangler::parse(Mangled, &Symbols, {.IncludeDeclDisambiguators = true, .PointerByteWidth = 4U});
            ASSERT_TRUE(Parsed);
            EXPECT_TRUE(Parsed->ResolvedFromMetadata);
            EXPECT_EQ(Parsed->QualifiedName, "m.S.f#0." + std::to_string(Ordinal) + "[-1, 2, -2, true]");
            const auto UnknownWidth = SymbolDemangler::parse(Mangled, &Symbols);
            ASSERT_TRUE(UnknownWidth);
            EXPECT_FALSE(UnknownWidth->ResolvedFromMetadata);
            EXPECT_TRUE(UnknownWidth->QualifiedName.empty());
        }
    }

    // Every wire entity has a unique tag and a payload shape understood by the decoder.
    TEST(SymbolRoundTripTest, AllEntityTags)
    {
        using core::symbol::EntityKind;
        const std::vector<std::uint8_t> Type = {3U, 3U};
        const std::vector<std::uint8_t> Decl = {3U, 1U, 'm', 0U, 8U, 'F', 'u', 'n', 'c', 't', 'i', 'o', 'n', 1U, 'f', 0U, 0U};
        for (const auto& Entry : core::symbol::Entities)
        {
            Lookup Symbols;
            auto& Bytes = Symbols.Payload;
            switch (Entry.Kind)
            {
            case EntityKind::Function:
            case EntityKind::GlobalVar:
                core::appendFramed(Bytes, Decl);
                Bytes.insert(Bytes.end(), {2U, 3U, 0U, 0U});
                if (Entry.Kind == EntityKind::Function)
                {
                    Bytes.push_back(0U);
                }
                break;
            case EntityKind::ModuleInit:
                core::appendFramedString(Bytes, "app");
                break;
            case EntityKind::InterfaceDefaultAdapter:
                core::appendFramed(Bytes, Type);
                core::appendFramed(Bytes, Type);
                core::appendFramed(Bytes, Type);
                core::appendFramed(Bytes, Decl);
                break;
            case EntityKind::InterfaceSlotAdapter:
            case EntityKind::InterfaceTable:
            case EntityKind::ClosureEntry:
                core::appendFramed(Bytes, Type);
                core::appendFramed(Bytes, Type);
                if (Entry.Kind == EntityKind::InterfaceSlotAdapter)
                {
                    Bytes.push_back(0U);
                }
                break;
            case EntityKind::FuncDispatchTable:
            case EntityKind::FuncInvokeThunk:
            case EntityKind::FuncTakeInvokeThunk:
            case EntityKind::FuncDestroyThunk:
                Bytes.push_back(2U);
                [[fallthrough]];
            default:
                core::appendFramed(Bytes, Type);
                break;
            }
            const auto Result = SymbolDemangler::parse(SymbolMangler::formatInkInternalSymbol(Entry.Tag, Bytes), &Symbols);
            ASSERT_TRUE(Result) << Entry.Tag;
            EXPECT_EQ(Result->Kind, Entry.Kind);
            EXPECT_TRUE(Result->Formatted.starts_with(Entry.Label));
            EXPECT_FALSE(Result->QualifiedName.empty());
        }
    }

    // Bound tuple arity inclusively while allowing larger array extents and references to earlier type slots.
    TEST(SymbolRoundTripTest, DistinguishesListCountsFromExtentsAndReferences)
    {
        using core::symbol::TypeTag;
        constexpr auto Limit = SymbolDemangler::MaxRecursionDepth;
        const auto ParseType = [](const std::vector<std::uint8_t>& Key)
        {
            Lookup Symbols;
            core::appendFramed(Symbols.Payload, Key);
            return SymbolDemangler::parse(SymbolMangler::formatInkInternalSymbol("td", Symbols.Payload), &Symbols);
        };
        for (const auto Count : {Limit, Limit + 1U})
        {
            std::vector<std::uint8_t> Key = {core::symbol::TypeKeyVersion, std::to_underlying(TypeTag::Tuple)};
            core::appendLeb128(Key, Count);
            Key.insert(Key.end(), Count, std::to_underlying(TypeTag::I32));
            const auto Parsed = ParseType(Key);
            ASSERT_TRUE(Parsed);
            ASSERT_TRUE(Parsed->IsHashed);
            EXPECT_EQ(Parsed->ResolvedFromMetadata, Count == Limit);
        }
        EXPECT_FALSE(ParseType({core::symbol::TypeKeyVersion, std::to_underlying(TypeTag::Tuple), 0x80U}));
        std::vector<std::uint8_t> Array = {core::symbol::TypeKeyVersion, std::to_underlying(TypeTag::Array), std::to_underlying(TypeTag::I32)};
        core::appendLeb128(Array, Limit + 1U);
        const auto ParsedArray = ParseType(Array);
        ASSERT_TRUE(ParsedArray);
        EXPECT_EQ(ParsedArray->QualifiedName, "array[i32, " + std::to_string(Limit + 1U) + "]");

        // The outer and inner tuples occupy slots 0 and 1. The last inner element occupies slot Limit + 1.
        std::vector<std::uint8_t> Nested = {core::symbol::TypeKeyVersion, std::to_underlying(TypeTag::Tuple), 2U, std::to_underlying(TypeTag::Tuple)};
        core::appendLeb128(Nested, Limit);
        Nested.insert(Nested.end(), Limit, std::to_underlying(TypeTag::I32));
        Nested.push_back(std::to_underlying(TypeTag::BackReference));
        core::appendLeb128(Nested, Limit + 1U);
        const auto ParsedNested = ParseType(Nested);
        ASSERT_TRUE(ParsedNested);
        EXPECT_TRUE(ParsedNested->QualifiedName.ends_with("], i32]"));
    }

    // Reject truncated frames, suffix bytes, non-canonical sizes, cyclic references and narrowing overflow.
    TEST(SymbolRoundTripTest, RejectsMalformedFrames)
    {
        for (const auto* Input : {"_INKv2_mi_3_0161ff", "_INKv2_mi_2_0261", "_INKv2_mi_3_810061", "_INKv2_mi_02_0161", "_INKv2_td_4_030303ff", "_INKv2_td_5_0403210000", "_INKv2_mi_10_ffffffffffffffffff02", "_INKv2_fn_31_1503016d000846756e6374696f6e016601016d010000020300808080801000", "_INKv2_fn_28_1603016d000846756e6374696f6e016601016d010000ff0203000000"})
        {
            EXPECT_FALSE(SymbolDemangler::parse(Input)) << Input;
        }
        Lookup Symbols;
        core::appendFramedString(Symbols.Payload, std::string(SymbolDemangler::MaxOutputBytes + 1U, 'a'));
        const auto Oversized = SymbolDemangler::parse(SymbolMangler::formatInkInternalSymbol("mi", Symbols.Payload), &Symbols);
        ASSERT_TRUE(Oversized);
        EXPECT_FALSE(Oversized->ResolvedFromMetadata);
        EXPECT_TRUE(Oversized->QualifiedName.empty());
    }

    // Reject tampered SHA-256 lookup payloads, guard SeenTypes memory amplification, preserve InterfaceDefaultAdapter types, and honor StripLeadingUnderscore.
    TEST(SymbolRoundTripTest, EnforcesHashIntegrityMemoryBudgetAdapterDisplayAndUnderscorePolicy)
    {
        // 1) SHA-256 tamper rejection on hashed metadata lookup.
        {
            std::vector<std::uint8_t> RealPayload;
            core::appendFramedString(RealPayload, std::string(40U, 'a'));
            const std::string Mangled = SymbolMangler::formatInkInternalSymbol("mi", RealPayload);

            Lookup TamperedLookup;
            core::appendFramedString(TamperedLookup.Payload, std::string(40U, 'b'));
            const auto Parsed = SymbolDemangler::parse(Mangled, &TamperedLookup);
            ASSERT_TRUE(Parsed);
            EXPECT_TRUE(Parsed->IsHashed);
            EXPECT_FALSE(Parsed->ResolvedFromMetadata);
            EXPECT_TRUE(Parsed->QualifiedName.empty());
        }

        // 2) StripLeadingUnderscore = false rejects leading underscore prefixes.
        {
            std::vector<std::uint8_t> ShortMod;
            core::appendFramedString(ShortMod, "app.sub");
            const std::string Inline = SymbolMangler::formatInkInternalSymbol("mi", ShortMod);
            EXPECT_TRUE(SymbolDemangler::parse("_" + Inline, nullptr, {.StripLeadingUnderscore = true}).has_value());
            EXPECT_FALSE(SymbolDemangler::parse("_" + Inline, nullptr, {.StripLeadingUnderscore = false}).has_value());
        }

        // 3) InterfaceDefaultAdapter retains Impl, Iface, Origin, and Method.
        {
            const std::vector<std::uint8_t> I32Type = {3U, 3U};
            const std::vector<std::uint8_t> I64Type = {3U, 4U};
            const std::vector<std::uint8_t> BoolType = {3U, 13U};
            const std::vector<std::uint8_t> Decl = {3U, 1U, 'm', 0U, 8U, 'F', 'u', 'n', 'c', 't', 'i', 'o', 'n', 1U, 'f', 0U, 0U};
            Lookup AdapterLookup;
            core::appendFramed(AdapterLookup.Payload, I32Type);
            core::appendFramed(AdapterLookup.Payload, I64Type);
            core::appendFramed(AdapterLookup.Payload, BoolType);
            core::appendFramed(AdapterLookup.Payload, Decl);
            const std::string Mangled = SymbolMangler::formatInkInternalSymbol("id", AdapterLookup.Payload);
            const auto Parsed = SymbolDemangler::parse(Mangled);
            ASSERT_TRUE(Parsed);
            EXPECT_FALSE(Parsed->IsHashed);
            EXPECT_EQ(Parsed->QualifiedName, "i32 as i64 from bool::m.f");
        }

        // 4) Amplification attack via repeated GenericArgTag::Value nodes with large doubled backreferenced types is blocked by MaxDecodedTypeBytes while smaller counts decode cleanly.
        {
            auto BuildBombPayload = [](std::uint64_t ArgCount) -> Lookup
            {
                std::vector<std::uint8_t> Decl = {3U, 1U, 'm', 0U, 8U, 'F', 'u', 'n', 'c', 't', 'i', 'o', 'n', 1U, 'f', 0U, 0U};
                std::vector<std::uint8_t> Instance = {3U, 1U};
                core::appendFramed(Instance, Decl);
                core::appendLeb128(Instance, ArgCount);
                // Arg 0: Value of Nominal E[11-element tuple doubling up to ~14.3 KiB] with tag i8 = 0; outer tuple stays ~28.7 KiB (< 64 KiB MaxOutputBytes).
                Instance.push_back(1U);
                Instance.push_back(0x30U);
                core::appendFramedString(Instance, "m");
                Instance.push_back(1U);
                Instance.push_back(4U);
                core::appendFramedString(Instance, "E");
                Instance.push_back(0U);
                Instance.push_back(1U);
                Instance.push_back(0U);
                Instance.push_back(0x28U);
                Instance.push_back(11U);
                Instance.push_back(0x28U);
                Instance.push_back(2U);
                Instance.push_back(0x03U);
                Instance.push_back(0x03U);
                std::uint64_t PrevSlot = 2U;
                std::uint64_t NextSlot = 5U;
                for (int Level = 0; Level < 10; ++Level)
                {
                    Instance.push_back(0x28U);
                    Instance.push_back(2U);
                    Instance.push_back(0x00U);
                    core::appendLeb128(Instance, PrevSlot);
                    Instance.push_back(0x00U);
                    core::appendLeb128(Instance, PrevSlot);
                    PrevSlot = NextSlot;
                    ++NextSlot;
                }
                const std::uint64_t BigSlot = PrevSlot;
                Instance.push_back(0U);
                Instance.push_back(0x01U);
                Instance.push_back(0U);
                // Args 1..ArgCount-1: Value of Nominal E[BackReference(BigSlot)] -> each allocates a fresh ~14.3 KiB SeenTypes entry while formatted output stays tiny.
                for (std::uint64_t A = 1U; A < ArgCount; ++A)
                {
                    Instance.push_back(1U);
                    Instance.push_back(0x30U);
                    core::appendFramedString(Instance, "m");
                    Instance.push_back(1U);
                    Instance.push_back(4U);
                    core::appendFramedString(Instance, "E");
                    Instance.push_back(0U);
                    Instance.push_back(1U);
                    Instance.push_back(0U);
                    Instance.push_back(0x00U);
                    core::appendLeb128(Instance, BigSlot);
                    Instance.push_back(0U);
                    Instance.push_back(0x01U);
                    Instance.push_back(0U);
                }
                Instance.push_back(0U);

                Lookup Result;
                core::appendFramed(Result.Payload, Decl);
                core::appendFramed(Result.Payload, Instance);
                Result.Payload.insert(Result.Payload.end(), {0U, 0U});
                return Result;
            };

            Lookup SmallLookup = BuildBombPayload(2U);
            const std::string SmallMangled = SymbolMangler::formatInkInternalSymbol("fn", SmallLookup.Payload);
            const auto SmallParsed = SymbolDemangler::parse(SmallMangled, &SmallLookup);
            ASSERT_TRUE(SmallParsed);
            EXPECT_TRUE(SmallParsed->ResolvedFromMetadata);
            EXPECT_EQ(SmallParsed->QualifiedName, "m.f[0, 0]");

            Lookup BombLookup = BuildBombPayload(80U);
            const std::string BombMangled = SymbolMangler::formatInkInternalSymbol("fn", BombLookup.Payload);
            const auto BombParsed = SymbolDemangler::parse(BombMangled, &BombLookup);
            ASSERT_TRUE(BombParsed);
            EXPECT_FALSE(BombParsed->ResolvedFromMetadata);
            EXPECT_TRUE(BombParsed->QualifiedName.empty());
        }
    }

    // Reference materialization must preserve the nested block, its initializer, its result and optional spans.
    TEST(HirSnapshotTest, StatementExpressionsRetainInitializers)
    {
        std::string First;
        for (const auto Digit : {'1', '2'})
        {
            SemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("m", std::string("public func f(a: i32) -> i32 { const r: &const i32 = a + ") + Digit + "; return r; }");
            ASSERT_TRUE(Mod);
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            const auto Def = Harness.findDecl(*Mod, "f");
            ASSERT_TRUE(Def);
            const auto* Body = Harness.Session->findLoweredBody(sema::BodyLookupKey{*Def});
            ASSERT_NE(Body, nullptr);
            const auto Text = inspect::HirTextPrinter::printFunctionBody(*Harness.Session, *Body);
            EXPECT_TRUE(Text.contains("stmt_expr(")) << Text;
            EXPECT_TRUE(Text.contains("result="));
            EXPECT_TRUE(Text.contains(std::string("const(") + Digit + " : i32)")) << Text;
            EXPECT_NE(First, Text);
            First = Text;
            const auto WithSpans = inspect::HirTextPrinter::printFunctionBody(*Harness.Session, *Body, {.IncludeSpans = true});
            EXPECT_NE(WithSpans, Text);
            EXPECT_TRUE(WithSpans.contains(") stmt_expr(")) << WithSpans;
        }
    }

    // Demangler displays compound types in Ink syntax, decodes LEB128 array counts without PointerByteWidth, and HirTextPrinter guards out-of-bounds constants and prints semantic metadata.
    TEST(SymbolRoundTripTest, InkCompoundSyntaxAndHirPrinterBoundsAndMetadata)
    {
        SemaTestHarness Harness;
        auto& Types = Harness.Session->typeTable();
        sema::TypeKeyEncoder Encoder(*Harness.Session);
        sema::SymbolMangler Mangler(*Harness.Session, Encoder);

        const hir::TypeId I32 = Types.builtinInt(32U, hir::Signedness::Signed);
        const hir::TypeId Bool = Types.builtinBool();
        const std::array<hir::TypeId, 2> TupleElems = {I32, Bool};

        const auto CheckType = [&](hir::TypeId Ty, std::string_view Expected)
        {
            const std::string Sym = Mangler.mangleTypeDesc(Ty);
            const auto Decoded = SymbolDemangler::parse(Sym);
            ASSERT_TRUE(Decoded.has_value()) << Sym;
            EXPECT_EQ(Decoded->QualifiedName, Expected);
        };

        CheckType(Types.internSlice(I32, hir::Qualifier::Const), "slice[i32]");
        CheckType(Types.internSlice(I32, hir::Qualifier::Mut), "mut_slice[i32]");
        CheckType(Types.internArray(I32, 42U), "array[i32, 42]");
        CheckType(Types.internTuple(TupleElems), "tuple[i32, bool]");

        const std::array<hir::SemFuncParam, 1> Params = {hir::SemFuncParam{I32}};
        hir::SemFuncSig CSig;
        CSig.Abi = hir::AbiKind::C;
        CSig.Spelling = frontend::ast::FuncTypeSpelling::Func;
        CSig.Params = Params;
        CSig.ReturnType = Types.builtinVoid();
        CheckType(Types.internFunc(CSig), "#[abi(\"C\")] func(i32) -> void");

        // Out-of-bounds ConstValId returns <invalid_const> safely instead of indexing out of bounds.
        EXPECT_EQ(inspect::HirTextPrinter::formatConstValue(*Harness.Session, hir::ConstValId{9999U}), "<invalid_const>");
    }

    // Verify ASCII-only line scanning with non-ASCII neighbors, char scalar validation/formatting, HostModule layer/name checks, and exact formatting of dispatch modes, DirectField, wrap depth, and synth tags.
    TEST(SymbolRoundTripTest, AsciiLineScanningWireValidationAndFullEntityDetails)
    {
        // 1) demangleLine isolates _INKv2_ symbols adjacent to non-ASCII UTF-8 bytes regardless of locale.
        std::vector<std::uint8_t> ModPayload;
        core::appendFramedString(ModPayload, "app.core");
        const std::string ModSym = SymbolMangler::formatInkInternalSymbol("mi", ModPayload);
        const std::string Line = std::string("\xE4\xB8\xAD\xE6\x96\x87") + ModSym + std::string("\xE6\x97\xA5\xE5\xBF\x97");
        EXPECT_EQ(SymbolDemangler::demangleLine(Line), std::string("\xE4\xB8\xAD\xE6\x96\x87module_init app.core\xE6\x97\xA5\xE5\xBF\x97"));

        // 2) char generic arg accepts valid Unicode scalars ('A', U+1F600) and rejects UTF-16 surrogates (0xD800) / out-of-range (> 0x10FFFF).
        auto BuildCharInstanceSym = [](std::uint32_t CodePoint)
        {
            const std::vector<std::uint8_t> Decl = {3U, 1U, 'm', 0U, 8U, 'F', 'u', 'n', 'c', 't', 'i', 'o', 'n', 1U, 'f', 0U, 0U};
            std::vector<std::uint8_t> Instance = {3U, 1U};
            core::appendFramed(Instance, Decl);
            Instance.insert(Instance.end(), {1U, 1U, 0x0EU});
            Instance.push_back(static_cast<std::uint8_t>(CodePoint & 0xFFU));
            Instance.push_back(static_cast<std::uint8_t>((CodePoint >> 8U) & 0xFFU));
            Instance.push_back(static_cast<std::uint8_t>((CodePoint >> 16U) & 0xFFU));
            Instance.push_back(static_cast<std::uint8_t>((CodePoint >> 24U) & 0xFFU));
            Instance.push_back(0U);
            std::vector<std::uint8_t> Payload;
            core::appendFramed(Payload, Decl);
            core::appendFramed(Payload, Instance);
            Payload.insert(Payload.end(), {0U, 0U});
            return Payload;
        };
        {
            Lookup Symbols;
            Symbols.Payload = BuildCharInstanceSym('A');
            const auto ValidAscii = SymbolDemangler::parse(SymbolMangler::formatInkInternalSymbol("fn", Symbols.Payload), &Symbols);
            ASSERT_TRUE(ValidAscii);
            EXPECT_EQ(ValidAscii->QualifiedName, "m.f['A']");

            Symbols.Payload = BuildCharInstanceSym(0x1F600U);
            const auto ValidEmoji = SymbolDemangler::parse(SymbolMangler::formatInkInternalSymbol("fn", Symbols.Payload), &Symbols);
            ASSERT_TRUE(ValidEmoji);
            EXPECT_EQ(ValidEmoji->QualifiedName, "m.f['\\u{1F600}']");

            Symbols.Payload = BuildCharInstanceSym(0xD800U);
            const auto Surrogate = SymbolDemangler::parse(SymbolMangler::formatInkInternalSymbol("fn", Symbols.Payload), &Symbols);
            ASSERT_TRUE(Surrogate);
            EXPECT_FALSE(Surrogate->ResolvedFromMetadata);
        }

        // 3) DeclTag::HostModule is accepted only at layer 0 matching ModPath, rejected at layer > 0 or mismatching ModPath.
        {
            const std::vector<std::uint8_t> ValidHost = {3U, 1U, 'm', 1U, 0x0CU, 1U, 'm', 0U, 0U, 0U, 8U, 'F', 'u', 'n', 'c', 't', 'i', 'o', 'n', 1U, 'f', 0U, 0U};
            const std::vector<std::uint8_t> BadHostName = {3U, 1U, 'm', 1U, 0x0CU, 1U, 'x', 0U, 0U, 0U, 8U, 'F', 'u', 'n', 'c', 't', 'i', 'o', 'n', 1U, 'f', 0U, 0U};
            const std::vector<std::uint8_t> BadHostLayer = {3U, 1U, 'm', 2U, 0x01U, 1U, 'S', 0U, 0U, 0U, 0x0CU, 1U, 'm', 0U, 0U, 0U, 8U, 'F', 'u', 'n', 'c', 't', 'i', 'o', 'n', 1U, 'f', 0U, 0U};
            auto WrapFn = [](const std::vector<std::uint8_t>& Decl)
            {
                std::vector<std::uint8_t> P;
                core::appendFramed(P, Decl);
                P.insert(P.end(), {2U, 3U, 0U, 2U, 1U}); // WrapLayerDepth=2, SynthTag=DefaultCtor
                return P;
            };
            Lookup Symbols;
            Symbols.Payload = WrapFn(ValidHost);
            const auto Good = SymbolDemangler::parse(SymbolMangler::formatInkInternalSymbol("fn", Symbols.Payload), &Symbols);
            ASSERT_TRUE(Good);
            EXPECT_EQ(Good->Formatted, "func m.f#wrap2::default_ctor");

            Symbols.Payload = WrapFn(BadHostName);
            const auto Bad1 = SymbolDemangler::parse(SymbolMangler::formatInkInternalSymbol("fn", Symbols.Payload), &Symbols);
            EXPECT_TRUE(!Bad1.has_value() || !Bad1->ResolvedFromMetadata);

            Symbols.Payload = WrapFn(BadHostLayer);
            const auto Bad2 = SymbolDemangler::parse(SymbolMangler::formatInkInternalSymbol("fn", Symbols.Payload), &Symbols);
            EXPECT_TRUE(!Bad2.has_value() || !Bad2->ResolvedFromMetadata);
        }

        // 4) DirectField global and DispatchMode::Function / FuncPtrAdapter exact outputs.
        {
            const std::vector<std::uint8_t> Decl = {3U, 1U, 'm', 0U, 8U, 'F', 'u', 'n', 'c', 't', 'i', 'o', 'n', 1U, 'f', 0U, 0U};
            const std::vector<std::uint8_t> Type = {3U, 3U};
            Lookup Symbols;
            core::appendFramed(Symbols.Payload, Decl);
            Symbols.Payload.insert(Symbols.Payload.end(), {2U, 3U, 0U, 1U, 3U}); // DirectField #3
            const auto FieldSym = SymbolDemangler::parse(SymbolMangler::formatInkInternalSymbol("gv", Symbols.Payload), &Symbols);
            ASSERT_TRUE(FieldSym);
            EXPECT_EQ(FieldSym->Formatted, "global m.f.field#3");

            Symbols.Payload.clear();
            Symbols.Payload.push_back(0U); // DispatchMode::Function
            core::appendFramed(Symbols.Payload, Decl);
            Symbols.Payload.insert(Symbols.Payload.end(), {2U, 3U, 0U});
            const auto FnDisp = SymbolDemangler::parse(SymbolMangler::formatInkInternalSymbol("fd", Symbols.Payload), &Symbols);
            ASSERT_TRUE(FnDisp);
            EXPECT_EQ(FnDisp->Formatted, "func_dispatch m.f");

            Symbols.Payload.clear();
            Symbols.Payload.push_back(1U); // DispatchMode::FuncPtrAdapter
            core::appendFramed(Symbols.Payload, Type);
            const auto PtrDisp = SymbolDemangler::parse(SymbolMangler::formatInkInternalSymbol("fi", Symbols.Payload), &Symbols);
            ASSERT_TRUE(PtrDisp);
            EXPECT_EQ(PtrDisp->Formatted, "func_invoke i32");
        }
    }

    // Demangler decodes array and tuple const generic arguments recursively and rejects nested generic argument packs.
    TEST(SymbolRoundTripTest, DecodesAggregateConstGenericArgsAndRejectsNestedPacks)
    {
        const std::vector<std::uint8_t> Decl = {3U, 1U, 'm', 0U, 8U, 'F', 'u', 'n', 'c', 't', 'i', 'o', 'n', 1U, 'f', 0U, 0U};

        auto WrapInstance = [&](const std::vector<std::uint8_t>& InstanceBody)
        {
            std::vector<std::uint8_t> Instance = {3U, 1U};
            core::appendFramed(Instance, Decl);
            Instance.insert(Instance.end(), InstanceBody.begin(), InstanceBody.end());
            std::vector<std::uint8_t> Payload;
            core::appendFramed(Payload, Decl);
            core::appendFramed(Payload, Instance);
            Payload.insert(Payload.end(), {0U, 0U});
            return Payload;
        };

        // 1) Array const generic arg: array[i32, 2] with values [10, 20].
        {
            std::vector<std::uint8_t> Body = {
                1U, // 1 arg
                static_cast<std::uint8_t>(core::symbol::GenericArgTag::Value),
                static_cast<std::uint8_t>(core::symbol::TypeTag::Array), // Array
                static_cast<std::uint8_t>(core::symbol::TypeTag::I32),   // Element: i32
                2U,                                                      // Type array count = 2
                2U,                                                      // Value element count = 2
                10U,
                0U,
                0U,
                0U,
                20U,
                0U,
                0U,
                0U,
                0U, // forward modes count = 0
            };
            Lookup Symbols;
            Symbols.Payload = WrapInstance(Body);
            const auto Decoded = SymbolDemangler::parse(SymbolMangler::formatInkInternalSymbol("fn", Symbols.Payload), &Symbols);
            ASSERT_TRUE(Decoded);
            EXPECT_TRUE(Decoded->ResolvedFromMetadata);
            EXPECT_EQ(Decoded->QualifiedName, "m.f[[10, 20]]");
        }

        // 2) Tuple const generic arg: tuple[i32, bool] with values (7, true).
        {
            std::vector<std::uint8_t> Body = {
                1U, // 1 arg
                static_cast<std::uint8_t>(core::symbol::GenericArgTag::Value),
                static_cast<std::uint8_t>(core::symbol::TypeTag::Tuple), // Tuple
                2U,                                                      // Type element count = 2
                static_cast<std::uint8_t>(core::symbol::TypeTag::I32),   // i32
                static_cast<std::uint8_t>(core::symbol::TypeTag::Bool),  // bool
                2U,                                                      // Value element count = 2
                7U,
                0U,
                0U,
                0U,
                1U, // true
                0U, // forward modes count = 0
            };
            Lookup Symbols;
            Symbols.Payload = WrapInstance(Body);
            const auto Decoded = SymbolDemangler::parse(SymbolMangler::formatInkInternalSymbol("fn", Symbols.Payload), &Symbols);
            ASSERT_TRUE(Decoded);
            EXPECT_TRUE(Decoded->ResolvedFromMetadata);
            EXPECT_EQ(Decoded->QualifiedName, "m.f[(7, true)]");
        }

        // 3) Nested GenericArgTag::Pack (tag 2 inside tag 2) is rejected.
        {
            std::vector<std::uint8_t> Body = {
                1U, // 1 arg
                2U, // GenericArgTag::Pack
                1U, // 1 element in outer pack
                2U, // Nested GenericArgTag::Pack (illegal)
                0U,
                0U,
            };
            Lookup Symbols;
            Symbols.Payload = WrapInstance(Body);
            const auto Decoded = SymbolDemangler::parse(SymbolMangler::formatInkInternalSymbol("fn", Symbols.Payload), &Symbols);
            ASSERT_TRUE(Decoded);
            EXPECT_FALSE(Decoded->ResolvedFromMetadata);
        }
    }
} // namespace ink::toolchain::test
