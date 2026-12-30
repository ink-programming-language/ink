#include "ink/core/support/enum_codec.h"
#include "ink/core/syntax/syntax_kinds.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string_view>
#include <vector>

namespace ink::core::test
{
    namespace
    {
        enum class Color : std::uint8_t
        {
            Red = 0,
            Green = 1,
            Blue = 2,
        };

        struct ColorDescriptor
        {
                Color Kind;
                std::string_view Label;
                std::uint32_t Rgb;
        };

        constexpr ColorDescriptor ColorDescriptors[] = {
            {Color::Red, "red", 0xFF0000U},
            {Color::Green, "green", 0x00FF00U},
            {Color::Blue, "blue", 0x0000FFU},
        };

        enum class FormatStyle : std::uint8_t
        {
            Compact,
            Expanded,
            Empty,
        };

        constexpr EnumEntry<FormatStyle> FormatStyleDefaultEntries[] = {
            {FormatStyle::Compact, "compact"},
            {FormatStyle::Compact, "Compact"},
            {FormatStyle::Compact, "c"},
            {FormatStyle::Expanded, "expanded"},
            {FormatStyle::Expanded, "Expanded"},
            {FormatStyle::Empty, ""},
        };

        constexpr EnumEntry<FormatStyle> FormatStyleWireEntries[] = {
            INK_ENUM_ENTRY(FormatStyle, Compact),
            INK_ENUM_ENTRY(FormatStyle, Expanded),
            INK_ENUM_ENTRY(FormatStyle, Empty),
        };

        consteval auto inkEnumSpec(std::type_identity<FormatStyle>, DefaultEnumTag) noexcept
        {
            return makeEnumSpec(FormatStyleDefaultEntries, "fallback");
        }

        consteval auto inkEnumSpec(std::type_identity<FormatStyle>, WireEnumTag) noexcept
        {
            return makeEnumSpec(FormatStyleWireEntries, "Compact");
        }

        enum class LargeEnum : std::uint8_t
        {
            Item00,
            Item01,
            Item02,
            Item03,
            Item04,
            Item05,
            Item06,
            Item07,
            Item08,
            Item09,
            Item10,
            Item11,
            Item12,
            Item13,
            Item14,
            Item15,
            Item16,
            Item17,
        };

        constexpr EnumEntry<LargeEnum> LargeEnumEntries[] = {
            {LargeEnum::Item17, "zeta"},
            {LargeEnum::Item00, "alpha"},
            {LargeEnum::Item01, "beta"},
            {LargeEnum::Item02, "gamma"},
            {LargeEnum::Item03, "delta"},
            {LargeEnum::Item04, "epsilon"},
            {LargeEnum::Item05, "eta"},
            {LargeEnum::Item06, "theta"},
            {LargeEnum::Item07, "iota"},
            {LargeEnum::Item08, "kappa"},
            {LargeEnum::Item09, "lambda"},
            {LargeEnum::Item10, "mu"},
            {LargeEnum::Item11, "nu"},
            {LargeEnum::Item12, "xi"},
            {LargeEnum::Item13, "omicron"},
            {LargeEnum::Item14, "pi"},
            {LargeEnum::Item15, "rho"},
            {LargeEnum::Item16, "sigma"},
        };

        consteval auto inkEnumSpec(std::type_identity<LargeEnum>, DefaultEnumTag) noexcept
        {
            return makeEnumSpec(LargeEnumEntries, "missing");
        }

        enum class AccessFlags : std::uint8_t
        {
            None = 0U,
            Read = 1U << 0U,
            Write = 1U << 1U,
            Exec = 1U << 2U,
            ReadWrite = Read | Write,
        };

        constexpr AccessFlags operator|(AccessFlags Left, AccessFlags Right) noexcept
        {
            return static_cast<AccessFlags>(static_cast<std::uint8_t>(Left) | static_cast<std::uint8_t>(Right));
        }

        constexpr EnumEntry<AccessFlags> AccessFlagEntries[] = {
            {AccessFlags::None, "None"},
            {AccessFlags::Read, "Read"},
            {AccessFlags::Write, "Write"},
            {AccessFlags::Exec, "Exec"},
        };

        enum class ReflectedSparse : std::uint8_t
        {
            Alpha = 1,
            Beta = 4,
            Gamma = 9,
        };

        enum class SignedRangeEnum : std::int8_t
        {
            NegativeTwo = -2,
            Zero = 0,
            PositiveThree = 3,
        };

        enum class OptInReflected : std::uint8_t
        {
            First,
            Second,
            Third,
        };

        enum class UnregisteredEnum : std::uint8_t
        {
            Only,
        };

        struct OuterHolder
        {
                enum class NestedKind : std::uint8_t
                {
                    Leaf,
                    Branch,
                };
        };

        template <typename Enum>
        concept SupportsFacadeEnumName = requires(Enum Value) { enumName(Value); };
    } // namespace
} // namespace ink::core::test

namespace ink::core
{
    template <>
    struct EnumReflectionRange<test::SignedRangeEnum>
    {
            static constexpr std::int64_t Min = -200;
            static constexpr std::int64_t Max = 200;
    };

    template <>
    inline constexpr bool EnableEnumReflection<test::OptInReflected> = true;

    template <>
    struct EnumTraits<test::Color, CliEnumTag>
    {
            static constexpr EnumEntry<test::Color> Entries[] = {
                {test::Color::Red, "red"},
                {test::Color::Green, "green"},
                {test::Color::Blue, "blue"},
            };
            static constexpr std::string_view Fallback = "none";
    };
} // namespace ink::core

namespace ink::core::test
{
    static_assert(!SupportsFacadeEnumName<UnregisteredEnum>, "Reflection must remain opt-in for the unified facade");
    static_assert(SupportsFacadeEnumName<OptInReflected>);
    static_assert(SupportsFacadeEnumName<FormatStyle>);
    static_assert(enumName(FormatStyle::Compact) == "compact");
    static_assert(parseEnum<FormatStyle>("Compact") == FormatStyle::Compact);
    static_assert(parseEnum<FormatStyle>("c") == FormatStyle::Compact);
    static_assert(enumName<WireEnumTag>(FormatStyle::Compact) == "Compact");
    static_assert(parseEnum<FormatStyle, WireEnumTag>("Expanded") == FormatStyle::Expanded);
    static_assert(enumName<CliEnumTag>(Color::Blue) == "blue");
    static_assert(parseEnum<Color, CliEnumTag>("green") == Color::Green);
    static_assert(parseEnum<LargeEnum>("alpha") == LargeEnum::Item00);
    static_assert(parseEnum<LargeEnum>("zeta") == LargeEnum::Item17);
    static_assert(!parseEnum<LargeEnum>("omega").has_value());
    static_assert(reflectEnumName(ReflectedSparse::Beta) == "Beta");
    static_assert(reflectParseEnum<ReflectedSparse>("Gamma") == ReflectedSparse::Gamma);
    static_assert(enumName(OptInReflected::Second) == "Second");
    static_assert(parseEnum<OptInReflected>("Third") == OptInReflected::Third);

    // Table lookup helpers support custom descriptor structs via member projections for both forward and reverse queries.
    TEST(EnumCodecTest, SupportsCustomDescriptorProjections)
    {
        const auto* Entry = findEnumEntry(ColorDescriptors, Color::Green, &ColorDescriptor::Kind);
        ASSERT_NE(Entry, nullptr);
        EXPECT_EQ(Entry->Label, "green");
        EXPECT_EQ(Entry->Rgb, 0x00FF00U);
        EXPECT_EQ(findEnumEntry(ColorDescriptors, static_cast<Color>(99), &ColorDescriptor::Kind), nullptr);

        EXPECT_EQ(lookupEnumName(ColorDescriptors, Color::Red, "unknown", &ColorDescriptor::Kind, &ColorDescriptor::Label), "red");
        EXPECT_EQ(lookupEnumName(ColorDescriptors, static_cast<Color>(42), "unknown", &ColorDescriptor::Kind, &ColorDescriptor::Label), "unknown");
        EXPECT_EQ(parseEnumFromTable(ColorDescriptors, "blue", &ColorDescriptor::Kind, &ColorDescriptor::Label), Color::Blue);
        EXPECT_EQ(parseEnumFromTable(ColorDescriptors, "yellow", &ColorDescriptor::Kind, &ColorDescriptor::Label), std::nullopt);
    }

    // Multiple entries for the same enumerator yield the first entry as canonical name while accepting all aliases on parse.
    TEST(EnumCodecTest, HandlesAliasesEmptyNamesAndMultipleTags)
    {
        EXPECT_EQ(enumName(FormatStyle::Compact), "compact");
        EXPECT_EQ(enumName(FormatStyle::Expanded), "expanded");
        EXPECT_EQ(enumName(static_cast<FormatStyle>(99)), "fallback");
        EXPECT_EQ(enumName(static_cast<FormatStyle>(99), "override"), "override");

        const auto EmptyName = tryEnumName(FormatStyle::Empty);
        ASSERT_TRUE(EmptyName.has_value());
        EXPECT_EQ(*EmptyName, "");
        EXPECT_EQ(tryEnumName(static_cast<FormatStyle>(99)), std::nullopt);

        EXPECT_EQ(parseEnum<FormatStyle>("compact"), FormatStyle::Compact);
        EXPECT_EQ(parseEnum<FormatStyle>("Compact"), FormatStyle::Compact);
        EXPECT_EQ(parseEnum<FormatStyle>("c"), FormatStyle::Compact);
        EXPECT_EQ(parseEnum<FormatStyle>("Expanded"), FormatStyle::Expanded);
        EXPECT_EQ(parseEnum<FormatStyle>(""), FormatStyle::Empty);
        EXPECT_EQ(parseEnum<FormatStyle>("unknown"), std::nullopt);

        EXPECT_EQ(enumName<WireEnumTag>(FormatStyle::Compact), "Compact");
        EXPECT_EQ(enumName<WireEnumTag>(static_cast<FormatStyle>(99)), "Compact");
        EXPECT_EQ((parseEnum<FormatStyle, WireEnumTag>("Compact")), FormatStyle::Compact);
        EXPECT_EQ((parseEnum<FormatStyle, WireEnumTag>("compact")), std::nullopt);
        EXPECT_EQ((enumEntries<FormatStyle, WireEnumTag>().size()), 3U);

        EXPECT_EQ(enumName<CliEnumTag>(Color::Red), "red");
        EXPECT_EQ(enumName<CliEnumTag>(static_cast<Color>(7)), "none");
        EXPECT_EQ((parseEnum<Color, CliEnumTag>("blue")), Color::Blue);
    }

    // Uniqueness checks and sorted name tables validate duplicates and perform binary search across large tables.
    TEST(EnumCodecTest, ValidatesUniquenessAndBinarySearchesLargeTables)
    {
        constexpr EnumEntry<Color> DuplicateNames[] = {
            {Color::Red, "same"},
            {Color::Green, "same"},
        };
        constexpr EnumEntry<Color> AliasValues[] = {
            {Color::Red, "red"},
            {Color::Red, "RED"},
        };

        EXPECT_FALSE(hasUniqueEnumNames(DuplicateNames));
        EXPECT_TRUE(hasUniqueEnumValues(DuplicateNames));
        EXPECT_TRUE(hasUniqueEnumNames(AliasValues));
        EXPECT_FALSE(hasUniqueEnumValues(AliasValues));

        constexpr auto SortedLarge = makeSortedEnumNameTable(LargeEnumEntries);
        EXPECT_TRUE(SortedLarge.hasUniqueNames());
        EXPECT_EQ(SortedLarge.parse("alpha"), LargeEnum::Item00);
        EXPECT_EQ(SortedLarge.parse("lambda"), LargeEnum::Item09);
        EXPECT_EQ(SortedLarge.parse("zeta"), LargeEnum::Item17);
        EXPECT_EQ(SortedLarge.parse("missing"), std::nullopt);

        EXPECT_EQ(parseEnum<LargeEnum>("alpha"), LargeEnum::Item00);
        EXPECT_EQ(parseEnum<LargeEnum>("sigma"), LargeEnum::Item16);
        EXPECT_EQ(parseEnum<LargeEnum>("zeta"), LargeEnum::Item17);
        EXPECT_EQ(parseEnum<LargeEnum>(""), std::nullopt);
        EXPECT_EQ(enumName(LargeEnum::Item17), "zeta");
        EXPECT_EQ(enumName(static_cast<LargeEnum>(99)), "missing");
    }

    // Bitmask flag helpers skip zero masks and collect set flags in table declaration order.
    TEST(EnumCodecTest, CollectsAndParsesBitmaskFlags)
    {
        EXPECT_TRUE(collectEnumFlagNames(AccessFlagEntries, AccessFlags::None).empty());
        const std::vector<std::string_view> Expected = {"Read", "Exec"};
        EXPECT_EQ(collectEnumFlagNames(AccessFlagEntries, AccessFlags::Read | AccessFlags::Exec), Expected);
        const std::vector<std::string_view> ExpectedRw = {"Read", "Write"};
        EXPECT_EQ(collectEnumFlagNames(AccessFlagEntries, AccessFlags::ReadWrite), ExpectedRw);
        EXPECT_EQ(parseEnumFromTable(AccessFlagEntries, "Write"), AccessFlags::Write);
    }

    // Compile-time reflection handles sparse values, nested and function-local enums, signed ranges clamped to underlying bounds, and opt-in facade routing.
    TEST(EnumCodecTest, ReflectsSparseNestedLocalAndSignedEnumsSafely)
    {
        const auto SparseEntries = reflectedEnumEntries<ReflectedSparse>();
        ASSERT_EQ(SparseEntries.size(), 3U);
        EXPECT_EQ(SparseEntries[0].Value, ReflectedSparse::Alpha);
        EXPECT_EQ(SparseEntries[0].Name, "Alpha");
        EXPECT_EQ(SparseEntries[1].Value, ReflectedSparse::Beta);
        EXPECT_EQ(SparseEntries[1].Name, "Beta");
        EXPECT_EQ(SparseEntries[2].Value, ReflectedSparse::Gamma);
        EXPECT_EQ(SparseEntries[2].Name, "Gamma");

        EXPECT_EQ(tryReflectEnumName(ReflectedSparse::Alpha), std::optional<std::string_view>{"Alpha"});
        EXPECT_EQ(tryReflectEnumName(static_cast<ReflectedSparse>(0)), std::nullopt);
        EXPECT_EQ(tryReflectEnumName(static_cast<ReflectedSparse>(2)), std::nullopt);
        EXPECT_EQ(tryReflectEnumName(static_cast<ReflectedSparse>(250)), std::nullopt);
        EXPECT_EQ(reflectEnumName(static_cast<ReflectedSparse>(250), "invalid"), "invalid");
        EXPECT_EQ(reflectParseEnum<ReflectedSparse>("Beta"), ReflectedSparse::Beta);
        EXPECT_EQ(reflectParseEnum<ReflectedSparse>("Missing"), std::nullopt);

        EXPECT_EQ(reflectEnumName(OuterHolder::NestedKind::Leaf), "Leaf");
        EXPECT_EQ(reflectParseEnum<OuterHolder::NestedKind>("Branch"), OuterHolder::NestedKind::Branch);

        enum class FunctionLocalEnum : std::uint8_t
        {
            LocalOne,
            LocalTwo,
        };
        EXPECT_EQ(reflectEnumName(FunctionLocalEnum::LocalOne), "LocalOne");
        EXPECT_EQ(reflectParseEnum<FunctionLocalEnum>("LocalTwo"), FunctionLocalEnum::LocalTwo);
        EXPECT_EQ(tryReflectEnumName(static_cast<FunctionLocalEnum>(7)), std::nullopt);

        EXPECT_EQ(reflectEnumName(SignedRangeEnum::NegativeTwo), "NegativeTwo");
        EXPECT_EQ(reflectEnumName(SignedRangeEnum::Zero), "Zero");
        EXPECT_EQ(reflectEnumName(SignedRangeEnum::PositiveThree), "PositiveThree");
        EXPECT_EQ(reflectParseEnum<SignedRangeEnum>("NegativeTwo"), SignedRangeEnum::NegativeTwo);
        EXPECT_EQ(tryReflectEnumName(static_cast<SignedRangeEnum>(-1)), std::nullopt);
        EXPECT_EQ(tryReflectEnumName(static_cast<SignedRangeEnum>(-128)), std::nullopt);

        EXPECT_EQ(enumName(OptInReflected::First), "First");
        EXPECT_EQ(enumName(static_cast<OptInReflected>(99), "none"), "none");
        EXPECT_EQ(parseEnum<OptInReflected>("Third"), OptInReflected::Third);
        EXPECT_EQ(enumEntries<OptInReflected>().size(), 3U);
    }

    // Core BuildMode and CodeSlotKind integrate with the unified enumName and parseEnum facade across tags.
    TEST(EnumCodecTest, IntegratesWithCoreSyntaxEnums)
    {
        EXPECT_EQ(enumName(BuildMode::Debug), "Debug");
        EXPECT_EQ(enumName(BuildMode::Release), "Release");
        EXPECT_EQ(enumName<CliEnumTag>(BuildMode::Debug), "debug");
        EXPECT_EQ(enumName<CliEnumTag>(BuildMode::Release), "release");
        EXPECT_EQ((parseEnum<BuildMode, CliEnumTag>("debug")), BuildMode::Debug);
        EXPECT_EQ((parseEnum<BuildMode, CliEnumTag>("release")), BuildMode::Release);
        EXPECT_EQ((parseEnum<BuildMode, CliEnumTag>("Debug")), std::nullopt);

        for (const auto& Entry : enumEntries<CodeSlotKind>())
        {
            EXPECT_EQ(enumName(Entry.Value), Entry.Name);
            EXPECT_EQ(parseEnum<CodeSlotKind>(Entry.Name), Entry.Value);
        }
    }
} // namespace ink::core::test
