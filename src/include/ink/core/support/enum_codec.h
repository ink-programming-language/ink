#ifndef INK_CORE_SUPPORT_ENUM_CODEC_H
#define INK_CORE_SUPPORT_ENUM_CODEC_H

#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

// Shorthand for a 1:1 enum-to-identifier entry where the spelling matches the C++ enumerator name.
#define INK_ENUM_ENTRY(EnumType, Member) \
    ::ink::core::EnumEntry<EnumType>     \
    {                                    \
        EnumType::Member, #Member        \
    }

namespace ink::core
{
    struct DefaultEnumTag
    {
    };

    struct CliEnumTag
    {
    };

    struct WireEnumTag
    {
    };

    template <typename Enum>
    requires std::is_enum_v<Enum>
    struct EnumEntry
    {
            Enum Value;
            std::string_view Name;
    };

    template <typename Enum, std::size_t Size>
    requires std::is_enum_v<Enum>
    struct EnumSpec
    {
            std::array<EnumEntry<Enum>, Size> Entries{};
            std::string_view Fallback{};
    };

    template <typename Enum, std::size_t Size>
    using EnumEntryArray = EnumEntry<Enum>[Size];

    template <typename Enum, std::size_t Size>
    consteval EnumSpec<Enum, Size> makeEnumSpec(const EnumEntryArray<Enum, Size>& Entries, std::string_view Fallback = {}) noexcept
    {
        return EnumSpec<Enum, Size>{std::to_array(Entries), Fallback};
    }

    template <typename Enum, std::size_t Size>
    consteval EnumSpec<Enum, Size> makeEnumSpec(const std::array<EnumEntry<Enum>, Size>& Entries, std::string_view Fallback = {}) noexcept
    {
        return EnumSpec<Enum, Size>{Entries, Fallback};
    }

    // Specialize EnumTraits<Enum, Tag> with `static constexpr auto Entries = ...;` (and optional `Fallback`),
    // or define `consteval auto inkEnumSpec(std::type_identity<Enum>, Tag)` in Enum's namespace,
    // to opt an enum into the unified core::enumName / core::parseEnum facade.
    // Multiple entries may share the same Enum value to register parse aliases; the first entry provides the canonical name.
    template <typename Enum, typename Tag = DefaultEnumTag>
    struct EnumTraits
    {
    };

    template <typename Enum, typename Tag = DefaultEnumTag>
    concept HasEnumTraits = std::is_enum_v<Enum> && requires { EnumTraits<Enum, Tag>::Entries; };

    template <typename Enum, typename Tag = DefaultEnumTag>
    concept HasEnumFallback = HasEnumTraits<Enum, Tag> && requires {
        { EnumTraits<Enum, Tag>::Fallback } -> std::convertible_to<std::string_view>;
    };

    template <typename Enum, typename Tag = DefaultEnumTag>
    concept HasAdlEnumSpec = std::is_enum_v<Enum> && requires {
        { inkEnumSpec(std::type_identity<Enum>{}, Tag{}) };
        { inkEnumSpec(std::type_identity<Enum>{}, Tag{}).Entries };
    };

    template <typename Enum, typename Tag = DefaultEnumTag>
    concept HasExplicitEnumMapping = HasEnumTraits<Enum, Tag> || HasAdlEnumSpec<Enum, Tag>;

    // Reflection is opt-in per enum so wire/language contract enums never silently couple to C++ identifier renames.
    template <typename Enum>
    requires std::is_enum_v<Enum>
    inline constexpr bool EnableEnumReflection = false;

    template <typename Enum>
    requires std::is_enum_v<Enum>
    struct EnumReflectionRange
    {
            static constexpr std::int64_t Min = 0;
            static constexpr std::int64_t Max = 127;
    };

    template <typename Range, typename Enum, typename ValueProj>
    requires std::ranges::contiguous_range<Range> && std::is_enum_v<Enum>
    constexpr const std::ranges::range_value_t<Range>* findEnumEntry(const Range& Table, Enum Value, ValueProj ValueMember) noexcept
    {
        for (const auto& Entry : Table)
        {
            if (std::invoke(ValueMember, Entry) == Value)
            {
                return &Entry;
            }
        }
        return nullptr;
    }

    template <typename Range, typename Enum>
    requires std::ranges::contiguous_range<Range> && std::is_enum_v<Enum>
    constexpr const std::ranges::range_value_t<Range>* findEnumEntry(const Range& Table, Enum Value) noexcept
    {
        using EntryType = std::ranges::range_value_t<Range>;
        return findEnumEntry(Table, Value, &EntryType::Value);
    }

    template <typename Range, typename Enum, typename ValueProj, typename NameProj>
    requires std::ranges::input_range<Range> && std::is_enum_v<Enum>
    constexpr std::optional<std::string_view> tryLookupEnumName(const Range& Table, Enum Value, ValueProj ValueMember, NameProj NameMember) noexcept
    {
        for (const auto& Entry : Table)
        {
            if (std::invoke(ValueMember, Entry) == Value)
            {
                return std::string_view(std::invoke(NameMember, Entry));
            }
        }
        return std::nullopt;
    }

    template <typename Range, typename Enum>
    requires std::ranges::input_range<Range> && std::is_enum_v<Enum>
    constexpr std::optional<std::string_view> tryLookupEnumName(const Range& Table, Enum Value) noexcept
    {
        using EntryType = std::ranges::range_value_t<Range>;
        return tryLookupEnumName(Table, Value, &EntryType::Value, &EntryType::Name);
    }

    template <typename Range, typename Enum, typename ValueProj, typename NameProj>
    requires std::ranges::input_range<Range> && std::is_enum_v<Enum>
    constexpr std::string_view lookupEnumName(const Range& Table, Enum Value, std::string_view Fallback, ValueProj ValueMember, NameProj NameMember) noexcept
    {
        const auto Found = tryLookupEnumName(Table, Value, ValueMember, NameMember);
        return Found.value_or(Fallback);
    }

    template <typename Range, typename Enum>
    requires std::ranges::input_range<Range> && std::is_enum_v<Enum>
    constexpr std::string_view lookupEnumName(const Range& Table, Enum Value, std::string_view Fallback = {}) noexcept
    {
        using EntryType = std::ranges::range_value_t<Range>;
        return lookupEnumName(Table, Value, Fallback, &EntryType::Value, &EntryType::Name);
    }

    template <typename Range, typename ValueProj, typename NameProj>
    requires std::ranges::input_range<Range>
    constexpr auto parseEnumFromTable(const Range& Table, std::string_view Text, ValueProj ValueMember, NameProj NameMember) noexcept
    {
        using EntryType = std::ranges::range_value_t<Range>;
        using EnumType = std::remove_cvref_t<std::invoke_result_t<ValueProj, const EntryType&>>;
        static_assert(std::is_enum_v<EnumType>, "ValueMember must project to an enum type");
        for (const auto& Entry : Table)
        {
            if (std::string_view(std::invoke(NameMember, Entry)) == Text)
            {
                return std::optional<EnumType>{std::invoke(ValueMember, Entry)};
            }
        }
        return std::optional<EnumType>{};
    }

    template <typename Range>
    requires std::ranges::input_range<Range>
    constexpr auto parseEnumFromTable(const Range& Table, std::string_view Text) noexcept
    {
        using EntryType = std::ranges::range_value_t<Range>;
        return parseEnumFromTable(Table, Text, &EntryType::Value, &EntryType::Name);
    }

    template <typename Range, typename NameProj>
    requires std::ranges::random_access_range<Range> && std::ranges::sized_range<Range>
    constexpr bool hasUniqueEnumNames(const Range& Table, NameProj NameMember) noexcept
    {
        const std::size_t Count = std::ranges::size(Table);
        for (std::size_t I = 0U; I < Count; ++I)
        {
            const std::string_view Left(std::invoke(NameMember, Table[I]));
            for (std::size_t J = I + 1U; J < Count; ++J)
            {
                if (Left == std::string_view(std::invoke(NameMember, Table[J])))
                {
                    return false;
                }
            }
        }
        return true;
    }

    template <typename Range>
    requires std::ranges::random_access_range<Range> && std::ranges::sized_range<Range>
    constexpr bool hasUniqueEnumNames(const Range& Table) noexcept
    {
        using EntryType = std::ranges::range_value_t<Range>;
        return hasUniqueEnumNames(Table, &EntryType::Name);
    }

    template <typename Range, typename ValueProj>
    requires std::ranges::random_access_range<Range> && std::ranges::sized_range<Range>
    constexpr bool hasUniqueEnumValues(const Range& Table, ValueProj ValueMember) noexcept
    {
        const std::size_t Count = std::ranges::size(Table);
        for (std::size_t I = 0U; I < Count; ++I)
        {
            const auto Left = std::invoke(ValueMember, Table[I]);
            for (std::size_t J = I + 1U; J < Count; ++J)
            {
                if (Left == std::invoke(ValueMember, Table[J]))
                {
                    return false;
                }
            }
        }
        return true;
    }

    template <typename Range>
    requires std::ranges::random_access_range<Range> && std::ranges::sized_range<Range>
    constexpr bool hasUniqueEnumValues(const Range& Table) noexcept
    {
        using EntryType = std::ranges::range_value_t<Range>;
        return hasUniqueEnumValues(Table, &EntryType::Value);
    }

    template <typename Enum, std::size_t Size>
    requires std::is_enum_v<Enum>
    struct SortedEnumNameTable
    {
            std::array<EnumEntry<Enum>, Size> Entries{};

            constexpr std::optional<Enum> parse(std::string_view Name) const noexcept
            {
                const auto It = std::ranges::lower_bound(Entries, Name, {}, &EnumEntry<Enum>::Name);
                return It != Entries.end() && It->Name == Name ? std::optional<Enum>{It->Value} : std::nullopt;
            }

            constexpr bool hasUniqueNames() const noexcept
            {
                return std::ranges::adjacent_find(Entries, {}, &EnumEntry<Enum>::Name) == Entries.end();
            }
    };

    template <typename Enum, std::size_t Size>
    consteval SortedEnumNameTable<Enum, Size> makeSortedEnumNameTable(const EnumEntryArray<Enum, Size>& Source) noexcept
    {
        SortedEnumNameTable<Enum, Size> Result{};
        for (std::size_t I = 0U; I < Size; ++I)
        {
            Result.Entries[I] = Source[I];
        }
        std::ranges::sort(Result.Entries, {}, &EnumEntry<Enum>::Name);
        return Result;
    }

    template <typename Enum, std::size_t Size>
    consteval SortedEnumNameTable<Enum, Size> makeSortedEnumNameTable(const std::array<EnumEntry<Enum>, Size>& Source) noexcept
    {
        SortedEnumNameTable<Enum, Size> Result{};
        Result.Entries = Source;
        std::ranges::sort(Result.Entries, {}, &EnumEntry<Enum>::Name);
        return Result;
    }

    template <typename Entry, std::size_t Size>
    using FixedEntryArray = Entry[Size];

    template <typename Entry, std::size_t Size, typename ValueProj, typename NameProj>
    consteval auto makeSortedEnumNameTable(const FixedEntryArray<Entry, Size>& Source, ValueProj ValueMember, NameProj NameMember) noexcept
    {
        using EnumType = std::remove_cvref_t<std::invoke_result_t<ValueProj, const Entry&>>;
        static_assert(std::is_enum_v<EnumType>, "ValueMember must project to an enum type");
        SortedEnumNameTable<EnumType, Size> Result{};
        for (std::size_t I = 0U; I < Size; ++I)
        {
            Result.Entries[I] = {std::invoke(ValueMember, Source[I]), std::string_view(std::invoke(NameMember, Source[I]))};
        }
        std::ranges::sort(Result.Entries, {}, &EnumEntry<EnumType>::Name);
        return Result;
    }

    template <typename Entry, std::size_t Size, typename ValueProj, typename NameProj>
    consteval auto makeSortedEnumNameTable(const std::array<Entry, Size>& Source, ValueProj ValueMember, NameProj NameMember) noexcept
    {
        using EnumType = std::remove_cvref_t<std::invoke_result_t<ValueProj, const Entry&>>;
        static_assert(std::is_enum_v<EnumType>, "ValueMember must project to an enum type");
        SortedEnumNameTable<EnumType, Size> Result{};
        for (std::size_t I = 0U; I < Size; ++I)
        {
            Result.Entries[I] = {std::invoke(ValueMember, Source[I]), std::string_view(std::invoke(NameMember, Source[I]))};
        }
        std::ranges::sort(Result.Entries, {}, &EnumEntry<EnumType>::Name);
        return Result;
    }

    template <typename Range, typename Enum, typename Callback, typename ValueProj, typename NameProj>
    requires std::ranges::input_range<Range> && std::is_enum_v<Enum>
    constexpr void forEachEnumFlagName(const Range& Table, Enum Flags, Callback&& OnName, ValueProj ValueMember, NameProj NameMember) noexcept(noexcept(std::invoke(OnName, std::string_view{})))
    {
        using Underlying = std::underlying_type_t<Enum>;
        const auto Bits = static_cast<Underlying>(Flags);
        for (const auto& Entry : Table)
        {
            const auto Mask = static_cast<Underlying>(std::invoke(ValueMember, Entry));
            if (Mask != Underlying{0} && (Bits & Mask) == Mask)
            {
                std::invoke(OnName, std::string_view(std::invoke(NameMember, Entry)));
            }
        }
    }

    template <typename Range, typename Enum, typename Callback>
    requires std::ranges::input_range<Range> && std::is_enum_v<Enum>
    constexpr void forEachEnumFlagName(const Range& Table, Enum Flags, Callback&& OnName) noexcept(noexcept(std::invoke(OnName, std::string_view{})))
    {
        using EntryType = std::ranges::range_value_t<Range>;
        forEachEnumFlagName(Table, Flags, std::forward<Callback>(OnName), &EntryType::Value, &EntryType::Name);
    }

    template <typename Range, typename Enum, typename ValueProj, typename NameProj>
    requires std::ranges::input_range<Range> && std::is_enum_v<Enum>
    std::vector<std::string_view> collectEnumFlagNames(const Range& Table, Enum Flags, ValueProj ValueMember, NameProj NameMember)
    {
        std::vector<std::string_view> Out;
        const auto Append = [&](std::string_view Name)
        {
            Out.push_back(Name);
        };
        forEachEnumFlagName(Table, Flags, Append, ValueMember, NameMember);
        return Out;
    }

    template <typename Range, typename Enum>
    requires std::ranges::input_range<Range> && std::is_enum_v<Enum>
    std::vector<std::string_view> collectEnumFlagNames(const Range& Table, Enum Flags)
    {
        using EntryType = std::ranges::range_value_t<Range>;
        return collectEnumFlagNames(Table, Flags, &EntryType::Value, &EntryType::Name);
    }

    namespace detail
    {
        constexpr bool isAsciiIdentStart(char Ch) noexcept
        {
            return (Ch >= 'A' && Ch <= 'Z') || (Ch >= 'a' && Ch <= 'z') || Ch == '_';
        }

        constexpr bool isAsciiIdentContinue(char Ch) noexcept
        {
            return isAsciiIdentStart(Ch) || (Ch >= '0' && Ch <= '9');
        }

        constexpr bool isValidCppIdentifier(std::string_view Text) noexcept
        {
            if (Text.empty() || !isAsciiIdentStart(Text.front()))
            {
                return false;
            }
            for (const char Ch : Text.substr(1U))
            {
                if (!isAsciiIdentContinue(Ch))
                {
                    return false;
                }
            }
            return true;
        }

        constexpr std::string_view trimSpaces(std::string_view Text) noexcept
        {
            while (!Text.empty() && Text.front() == ' ')
            {
                Text.remove_prefix(1U);
            }
            while (!Text.empty() && Text.back() == ' ')
            {
                Text.remove_suffix(1U);
            }
            return Text;
        }

        template <auto Value>
        constexpr std::string_view rawEnumValueSignature() noexcept
        {
#if defined(_MSC_VER) && !defined(__clang__)
            return __FUNCSIG__;
#elif defined(__clang__) || defined(__GNUC__)
            return __PRETTY_FUNCTION__;
#else
            return {};
#endif
        }

        constexpr std::string_view extractEnumeratorIdentifier(std::string_view Signature) noexcept
        {
#if defined(_MSC_VER) && !defined(__clang__)
            constexpr std::string_view Prefix = "rawEnumValueSignature<";
            const std::size_t Begin = Signature.find(Prefix);
            if (Begin == std::string_view::npos)
            {
                return {};
            }
            const std::size_t End = Signature.rfind(">(");
            if (End == std::string_view::npos || End <= Begin + Prefix.size())
            {
                return {};
            }
            std::string_view Token = trimSpaces(Signature.substr(Begin + Prefix.size(), End - (Begin + Prefix.size())));
#elif defined(__clang__) || defined(__GNUC__)
            constexpr std::string_view Prefix = "Value = ";
            const std::size_t Begin = Signature.find(Prefix);
            if (Begin == std::string_view::npos)
            {
                return {};
            }
            const std::size_t ValueStart = Begin + Prefix.size();
            const std::size_t End = Signature.find_first_of(";]", ValueStart);
            if (End == std::string_view::npos || End <= ValueStart)
            {
                return {};
            }
            std::string_view Token = trimSpaces(Signature.substr(ValueStart, End - ValueStart));
#else
            return {};
#endif
            if (const std::size_t Sep = Token.rfind("::"); Sep != std::string_view::npos)
            {
                Token = Token.substr(Sep + 2U);
            }
            else if (const std::size_t Space = Token.rfind(' '); Space != std::string_view::npos)
            {
                Token = Token.substr(Space + 1U);
            }
            return isValidCppIdentifier(Token) ? Token : std::string_view{};
        }

        template <auto Value>
        inline constexpr std::string_view ReflectedEnumValueName = extractEnumeratorIdentifier(rawEnumValueSignature<Value>());

        template <typename Enum>
        struct ReflectionBounds
        {
                using Underlying = std::underlying_type_t<Enum>;

                static consteval std::int64_t clampMin() noexcept
                {
                    constexpr auto Requested = EnumReflectionRange<Enum>::Min;
                    constexpr auto TypeMin = std::numeric_limits<Underlying>::min();
                    constexpr auto TypeMax = std::numeric_limits<Underlying>::max();
                    if (std::cmp_less(Requested, TypeMin))
                    {
                        return static_cast<std::int64_t>(TypeMin);
                    }
                    if (std::cmp_greater(Requested, TypeMax))
                    {
                        return static_cast<std::int64_t>(TypeMax);
                    }
                    return Requested;
                }

                static consteval std::int64_t clampMax() noexcept
                {
                    constexpr auto Requested = EnumReflectionRange<Enum>::Max;
                    constexpr auto TypeMin = std::numeric_limits<Underlying>::min();
                    constexpr auto TypeMax = std::numeric_limits<Underlying>::max();
                    if (std::cmp_less(Requested, TypeMin))
                    {
                        return static_cast<std::int64_t>(TypeMin);
                    }
                    if (std::cmp_greater(Requested, TypeMax))
                    {
                        return static_cast<std::int64_t>(TypeMax);
                    }
                    return Requested;
                }

                static constexpr std::int64_t Min = clampMin();
                static constexpr std::int64_t Max = clampMax();
                static constexpr std::size_t Span = Max >= Min ? static_cast<std::size_t>(Max - Min) + 1U : 0U;

                static consteval Enum valueAt(std::size_t Offset) noexcept
                {
                    return static_cast<Enum>(static_cast<Underlying>(Min + static_cast<std::int64_t>(Offset)));
                }
        };

        template <typename Enum, std::size_t... Indices>
        consteval auto buildRawReflectionTable(std::index_sequence<Indices...>) noexcept
        {
            if constexpr (sizeof...(Indices) == 0U)
            {
                return std::array<EnumEntry<Enum>, 0U>{};
            }
            else
            {
                return std::array<EnumEntry<Enum>, sizeof...(Indices)>{{
                    EnumEntry<Enum>{ReflectionBounds<Enum>::valueAt(Indices), ReflectedEnumValueName<ReflectionBounds<Enum>::valueAt(Indices)>}...,
                }};
            }
        }

        template <typename Enum>
        inline constexpr auto RawReflectionTable = buildRawReflectionTable<Enum>(std::make_index_sequence<ReflectionBounds<Enum>::Span>{});

        template <typename Enum>
        consteval std::size_t countReflectedEnumerators() noexcept
        {
            std::size_t Count = 0U;
            for (const auto& Entry : RawReflectionTable<Enum>)
            {
                if (!Entry.Name.empty())
                {
                    ++Count;
                }
            }
            return Count;
        }

        template <typename Enum>
        consteval auto compactReflectionTable() noexcept
        {
            std::array<EnumEntry<Enum>, countReflectedEnumerators<Enum>()> Compact{};
            std::size_t Out = 0U;
            for (const auto& Entry : RawReflectionTable<Enum>)
            {
                if (!Entry.Name.empty())
                {
                    Compact[Out++] = Entry;
                }
            }
            return Compact;
        }

        template <typename Enum>
        inline constexpr auto CompactReflectionTable = compactReflectionTable<Enum>();

        inline constexpr std::size_t SortedParseThreshold = 16U;

        template <typename Enum, typename Tag>
        requires HasExplicitEnumMapping<Enum, Tag>
        struct TraitsCache
        {
                static consteval auto buildEntries() noexcept
                {
                    if constexpr (HasEnumTraits<Enum, Tag>)
                    {
                        constexpr std::size_t Count = std::ranges::size(EnumTraits<Enum, Tag>::Entries);
                        std::array<EnumEntry<Enum>, Count> Copy{};
                        for (std::size_t I = 0U; I < Count; ++I)
                        {
                            Copy[I] = EnumTraits<Enum, Tag>::Entries[I];
                        }
                        return Copy;
                    }
                    else
                    {
                        return inkEnumSpec(std::type_identity<Enum>{}, Tag{}).Entries;
                    }
                }

                static consteval std::string_view buildFallback() noexcept
                {
                    if constexpr (HasEnumTraits<Enum, Tag>)
                    {
                        if constexpr (HasEnumFallback<Enum, Tag>)
                        {
                            return std::string_view(EnumTraits<Enum, Tag>::Fallback);
                        }
                        else
                        {
                            return {};
                        }
                    }
                    else
                    {
                        return std::string_view(inkEnumSpec(std::type_identity<Enum>{}, Tag{}).Fallback);
                    }
                }

                static constexpr auto EntriesArray = buildEntries();
                static constexpr std::string_view Fallback = buildFallback();
                static constexpr auto SortedByName = makeSortedEnumNameTable(EntriesArray);
                static_assert(SortedByName.hasUniqueNames(), "Enum mapping entries must not contain duplicate names");
        };

        template <typename Enum>
        requires std::is_enum_v<Enum>
        struct ReflectionCache
        {
                static constexpr auto SortedByName = makeSortedEnumNameTable(CompactReflectionTable<Enum>);
                static_assert(SortedByName.hasUniqueNames(), "Reflected enumerator names must be unique");
        };
    } // namespace detail

    template <typename Enum>
    requires std::is_enum_v<Enum>
    constexpr std::span<const EnumEntry<Enum>> reflectedEnumEntries() noexcept
    {
        return detail::CompactReflectionTable<Enum>;
    }

    template <typename Enum>
    requires std::is_enum_v<Enum>
    constexpr std::optional<std::string_view> tryReflectEnumName(Enum Value) noexcept
    {
        using Bounds = detail::ReflectionBounds<Enum>;
        const auto Numeric = static_cast<std::underlying_type_t<Enum>>(Value);
        if constexpr (Bounds::Span > 0U)
        {
            if (!std::cmp_less(Numeric, Bounds::Min) && !std::cmp_greater(Numeric, Bounds::Max))
            {
                const auto Offset = static_cast<std::size_t>(static_cast<std::int64_t>(Numeric) - Bounds::Min);
                const std::string_view Name = detail::RawReflectionTable<Enum>[Offset].Name;
                if (!Name.empty())
                {
                    return Name;
                }
            }
        }
        return std::nullopt;
    }

    template <typename Enum>
    requires std::is_enum_v<Enum>
    constexpr std::string_view reflectEnumName(Enum Value, std::string_view Fallback = {}) noexcept
    {
        return tryReflectEnumName(Value).value_or(Fallback);
    }

    template <typename Enum>
    requires std::is_enum_v<Enum>
    constexpr std::optional<Enum> reflectParseEnum(std::string_view Text) noexcept
    {
        if constexpr (detail::CompactReflectionTable<Enum>.size() >= detail::SortedParseThreshold)
        {
            return detail::ReflectionCache<Enum>::SortedByName.parse(Text);
        }
        else
        {
            return parseEnumFromTable(detail::CompactReflectionTable<Enum>, Text);
        }
    }

    template <typename Enum, typename Tag = DefaultEnumTag>
    requires HasExplicitEnumMapping<Enum, Tag> || (std::same_as<Tag, DefaultEnumTag> && EnableEnumReflection<Enum>)
    constexpr std::span<const EnumEntry<Enum>> enumEntries() noexcept
    {
        if constexpr (HasExplicitEnumMapping<Enum, Tag>)
        {
            return detail::TraitsCache<Enum, Tag>::EntriesArray;
        }
        else
        {
            return reflectedEnumEntries<Enum>();
        }
    }

    template <typename Tag = DefaultEnumTag, typename Enum>
    requires HasExplicitEnumMapping<Enum, Tag> || (std::same_as<Tag, DefaultEnumTag> && EnableEnumReflection<Enum>)
    constexpr std::optional<std::string_view> tryEnumName(Enum Value) noexcept
    {
        if constexpr (HasExplicitEnumMapping<Enum, Tag>)
        {
            return tryLookupEnumName(detail::TraitsCache<Enum, Tag>::EntriesArray, Value);
        }
        else
        {
            return tryReflectEnumName(Value);
        }
    }

    template <typename Tag = DefaultEnumTag, typename Enum>
    requires HasExplicitEnumMapping<Enum, Tag> || (std::same_as<Tag, DefaultEnumTag> && EnableEnumReflection<Enum>)
    constexpr std::string_view enumName(Enum Value, std::string_view Fallback) noexcept
    {
        return tryEnumName<Tag>(Value).value_or(Fallback);
    }

    template <typename Tag = DefaultEnumTag, typename Enum>
    requires HasExplicitEnumMapping<Enum, Tag> || (std::same_as<Tag, DefaultEnumTag> && EnableEnumReflection<Enum>)
    constexpr std::string_view enumName(Enum Value) noexcept
    {
        if constexpr (HasExplicitEnumMapping<Enum, Tag>)
        {
            return tryEnumName<Tag>(Value).value_or(detail::TraitsCache<Enum, Tag>::Fallback);
        }
        else
        {
            return tryEnumName<Tag>(Value).value_or(std::string_view{});
        }
    }

    template <typename Enum, typename Tag = DefaultEnumTag>
    requires HasExplicitEnumMapping<Enum, Tag> || (std::same_as<Tag, DefaultEnumTag> && EnableEnumReflection<Enum>)
    constexpr std::optional<Enum> parseEnum(std::string_view Text) noexcept
    {
        if constexpr (HasExplicitEnumMapping<Enum, Tag>)
        {
            using Cache = detail::TraitsCache<Enum, Tag>;
            if constexpr (Cache::EntriesArray.size() >= detail::SortedParseThreshold)
            {
                return Cache::SortedByName.parse(Text);
            }
            else
            {
                return parseEnumFromTable(Cache::EntriesArray, Text);
            }
        }
        else
        {
            return reflectParseEnum<Enum>(Text);
        }
    }
} // namespace ink::core

#endif
