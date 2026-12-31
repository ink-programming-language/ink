#!/usr/bin/env python3
"""Validate the .inkmeta format registry and generate C++ registry definitions.

Requires Python 3.10 or newer.
"""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import sys


def validate_registry(data: dict) -> list[str]:
    errors: list[str] = []

    major = data.get("format_major")
    minor = data.get("format_minor")
    if not isinstance(major, int) or isinstance(major, bool) or major != 1:
        errors.append("format_major must be integer 1")
    if not isinstance(minor, int) or isinstance(minor, bool) or minor < 13 or minor > 65535:
        errors.append("format_minor must be a bound integer >= 13 and <= 65535")

    hist_entries = data.get("historical_features")
    ext_entries = data.get("extension_features")
    if not isinstance(hist_entries, list) or not isinstance(ext_entries, list):
        errors.append("historical_features and extension_features must be lists")
        return errors

    hist_bits: set[int] = set()
    used_names: set[str] = set()
    for entry in hist_entries:
        if not isinstance(entry, dict):
            errors.append("historical feature entry must be an object")
            continue
        bit = entry.get("bit")
        name = entry.get("name")
        if not isinstance(bit, int) or isinstance(bit, bool) or bit < 0 or bit > 63:
            errors.append(f"historical feature '{name}' has out-of-range bit {bit!r}")
            continue
        if bit in hist_bits:
            errors.append(f"duplicate historical feature bit {bit}")
        hist_bits.add(bit)
        if not isinstance(name, str) or not name or name in used_names:
            errors.append(f"invalid or duplicate feature name {name!r}")
        else:
            used_names.add(name)

    expected_hist = set(range(13))
    if hist_bits != expected_hist:
        errors.append(f"historical_features must cover bits 0..12 exactly, got {sorted(hist_bits)}")

    ext_bits: set[int] = set()
    ext_group_names: set[str] = set()
    for entry in ext_entries:
        if not isinstance(entry, dict):
            errors.append("extension feature entry must be an object")
            continue
        bit = entry.get("bit")
        name = entry.get("name")
        if not isinstance(name, str) or not name:
            errors.append("extension feature entry missing valid name")
            continue
        if name in used_names:
            errors.append(f"duplicate feature name '{name}'")
        used_names.add(name)
        ext_group_names.add(name)

        if bit is None or bit == "—":
            errors.append(f"extension group '{name}' has unbound bit")
            continue
        if not isinstance(bit, int) or isinstance(bit, bool):
            errors.append(f"extension group '{name}' has non-integer bit {bit!r}")
            continue
        if bit < 0 or bit > 63:
            errors.append(f"extension group '{name}' has out-of-range bit {bit}")
            continue
        if bit in hist_bits:
            errors.append(f"extension group '{name}' illegally reuses historical bit {bit}")
            continue
        if bit in ext_bits:
            errors.append(f"extension group '{name}' duplicates extension bit {bit}")
            continue
        ext_bits.add(bit)

    if not ext_group_names:
        errors.append("extension_features must be a non-empty list")

    field_groups = data.get("persistent_field_groups")
    if not isinstance(field_groups, list) or not field_groups:
        errors.append("persistent_field_groups must be a non-empty list")
    else:
        seen_fields: set[str] = set()
        referenced_groups: set[str] = set()
        for entry in field_groups:
            if not isinstance(entry, dict):
                errors.append("persistent_field_groups entry must be an object")
                continue
            field = entry.get("field")
            group = entry.get("group")
            if not isinstance(field, str) or not field:
                errors.append("persistent_field_groups entry missing field")
                continue
            if field in seen_fields:
                errors.append(f"duplicate persistent field '{field}'")
            seen_fields.add(field)
            if not isinstance(group, str) or group not in ext_group_names:
                errors.append(f"persistent field '{field}' is not assigned to a registered extension group ({group!r})")
            else:
                referenced_groups.add(group)
        for unused_group in sorted(ext_group_names - referenced_groups):
            errors.append(f"extension group '{unused_group}' has no assigned persistent_field_groups entry")

    sections = data.get("sections")
    record_kinds = data.get("record_kinds")
    if not isinstance(sections, list) or not isinstance(record_kinds, list):
        errors.append("sections and record_kinds must be lists")
        return errors

    sec_ids: set[int] = set()
    sec_names: dict[str, dict] = {}
    sec_record_counts: dict[str, int] = {}
    for sec in sections:
        if not isinstance(sec, dict):
            errors.append("section entry must be an object")
            continue
        sid = sec.get("id")
        sname = sec.get("name")
        if not isinstance(sid, int) or isinstance(sid, bool) or sid <= 0 or sid > 65535:
            errors.append(f"section '{sname}' has invalid id {sid!r}")
            continue
        if sid in sec_ids:
            errors.append(f"duplicate section id {sid}")
        sec_ids.add(sid)
        if not isinstance(sname, str) or not sname or sname in sec_names:
            errors.append(f"invalid or duplicate section name {sname!r}")
            continue
        if "records" in sec:
            errors.append(f"section '{sname}' must not duplicate record membership; declare ownership only on record_kinds[*].section")
        sec_names[sname] = sec
        sec_record_counts[sname] = 0

    rec_ids: set[int] = set()
    rec_names: set[str] = set()
    for rec in record_kinds:
        if not isinstance(rec, dict):
            errors.append("record_kinds entry must be an object")
            continue
        rid = rec.get("id")
        rname = rec.get("name")
        rsec = rec.get("section")
        rfeat = rec.get("required_feature")
        if rfeat is not None and (not isinstance(rfeat, str) or rfeat not in used_names):
            errors.append(f"record '{rname}' references unknown required_feature {rfeat!r}")
        if not isinstance(rid, int) or isinstance(rid, bool) or rid <= 0 or rid > 65535:
            errors.append(f"record '{rname}' has invalid id {rid!r}")
            continue
        if rid in rec_ids:
            errors.append(f"duplicate record kind id {rid}")
        rec_ids.add(rid)
        if not isinstance(rname, str) or not rname or rname in rec_names:
            errors.append(f"invalid or duplicate record kind name {rname!r}")
            continue
        rec_names.add(rname)
        if rsec not in sec_names:
            errors.append(f"record '{rname}' references unknown section {rsec!r}")
        else:
            sec_record_counts[rsec] += 1

    for sname, count in sorted(sec_record_counts.items()):
        if count == 0:
            errors.append(f"section '{sname}' has no assigned record_kinds")

    return errors


def render_cpp_header(data: dict) -> str:
    minor = data["format_minor"]
    sections = sorted(data["sections"], key=lambda s: s["id"])
    max_sec_id = max(s["id"] for s in sections)
    records = sorted(data["record_kinds"], key=lambda r: r["id"])
    hist_mask = 0
    feature_bits: dict[str, int] = {}
    for item in data["historical_features"]:
        hist_mask |= 1 << item["bit"]
        feature_bits[item["name"]] = item["bit"]
    ext_mask = 0
    for item in data["extension_features"]:
        ext_mask |= 1 << item["bit"]
        feature_bits[item["name"]] = item["bit"]

    lines: list[str] = [
        "// Generated from cmake/inkmeta_format_registry.json by cmake/generate_inkmeta_format.py.",
        "// Do not edit by hand.",
        "#ifndef INK_INKMETA_FORMAT_GENERATED_H",
        "#define INK_INKMETA_FORMAT_GENERATED_H",
        "",
        "#include <array>",
        "#include <cstddef>",
        "#include <cstdint>",
        "#include <string_view>",
        "",
        "namespace ink::inkmeta",
        "{",
        f"    inline constexpr std::uint16_t SupportedFormatMajor = {data['format_major']}U;",
        f"    inline constexpr std::uint16_t ReleasedFormatMinor = {minor}U;",
        f"    inline constexpr std::uint64_t AssignedMask = 0x{hist_mask:016X}ULL;",
        f"    inline constexpr std::uint64_t ExtensionMask = 0x{ext_mask:016X}ULL;",
        "",
        "    constexpr std::uint16_t currentFormatMinor() noexcept",
        "    {",
        "        return ReleasedFormatMinor;",
        "    }",
        "",
        "    constexpr std::uint64_t currentRequiredMask() noexcept",
        "    {",
        "        return AssignedMask | ExtensionMask;",
        "    }",
        "",
        "    enum class ExtensionFeatureBit : std::uint8_t",
        "    {",
    ]
    for item in data["extension_features"]:
        lines.append(f"        {item['name']} = {item['bit']}U,")
    lines.extend([
        "    };",
        "",
        "    constexpr std::uint64_t extensionFeatureMask(ExtensionFeatureBit Bit) noexcept",
        "    {",
        "        return std::uint64_t{1U} << static_cast<std::uint8_t>(Bit);",
        "    }",
        "",
        "    struct ExtensionFeatureEntry",
        "    {",
        "            std::string_view Name;",
        "            ExtensionFeatureBit Bit;",
        "            std::uint64_t Mask;",
        "    };",
        "",
        f"    inline constexpr std::array<ExtensionFeatureEntry, {len(data['extension_features'])}> AllExtensionFeatures = {{{{",
    ])
    for item in data["extension_features"]:
        name = item["name"]
        lines.append(f'        {{"{name}", ExtensionFeatureBit::{name}, extensionFeatureMask(ExtensionFeatureBit::{name})}},')
    lines.extend([
        "    }};",
        "",
        "    enum class MetaSectionKind : std::uint16_t",
        "    {",
        "        None = 0,",
    ])
    for sec in sections:
        lines.append(f"        {sec['name']} = {sec['id']},")
    lines.extend([
        "    };",
        "",
        f"    inline constexpr std::size_t StandardSectionSlotCount = {max_sec_id + 1}U;",
        "",
        "    constexpr bool isKnownSection(MetaSectionKind Kind) noexcept",
        "    {",
        "        switch (Kind)",
        "        {",
    ])
    for sec in sections:
        lines.append(f"        case MetaSectionKind::{sec['name']}:")
    lines.extend([
        "            return true;",
        "        default:",
        "            return false;",
        "        }",
        "    }",
        "",
        "    constexpr bool isStandardSectionRequired(MetaSectionKind Kind) noexcept",
        "    {",
        "        switch (Kind)",
        "        {",
    ])
    for sec in sections:
        if sec["required"]:
            lines.append(f"        case MetaSectionKind::{sec['name']}:")
    lines.extend([
        "            return true;",
        "        default:",
        "            return false;",
        "        }",
        "    }",
        "",
        "    constexpr std::string_view sectionName(MetaSectionKind Kind) noexcept",
        "    {",
        "        switch (Kind)",
        "        {",
    ])
    for sec in sections:
        lines.append(f'        case MetaSectionKind::{sec["name"]}:')
        lines.append(f'            return "{sec["name"]}";')
    lines.extend([
        "        default:",
        '            return "Unknown";',
        "        }",
        "    }",
        "",
        "    enum class MetaRecordKind : std::uint16_t",
        "    {",
        "        Invalid = 0,",
    ])
    for rec in records:
        lines.append(f"        {rec['name']} = {rec['id']},")
    lines.extend([
        "    };",
        "",
        "    constexpr MetaSectionKind sectionForRecordKind(MetaRecordKind Kind) noexcept",
        "    {",
        "        switch (Kind)",
        "        {",
    ])
    for rec in records:
        lines.append(f"        case MetaRecordKind::{rec['name']}:")
        lines.append(f"            return MetaSectionKind::{rec['section']};")
    lines.extend([
        "        default:",
        "            return MetaSectionKind::None;",
        "        }",
        "    }",
        "",
        "    constexpr bool isRecordKindAllowedInSection(MetaSectionKind Section, MetaRecordKind Kind) noexcept",
        "    {",
        "        return isKnownSection(Section) && sectionForRecordKind(Kind) == Section;",
        "    }",
        "",
        "    constexpr std::uint64_t requiredFeatureMaskForRecordKind(MetaRecordKind Kind) noexcept",
        "    {",
        "        switch (Kind)",
        "        {",
    ])
    for rec in records:
        rfeat = rec.get("required_feature")
        if rfeat is not None:
            lines.append(f"        case MetaRecordKind::{rec['name']}:")
            lines.append(f"            return std::uint64_t{{1U}} << {feature_bits[rfeat]}U;")
    lines.extend([
        "        default:",
        "            return 0ULL;",
        "        }",
        "    }",
        "",
        "    constexpr std::string_view recordKindName(MetaRecordKind Kind) noexcept",
        "    {",
        "        switch (Kind)",
        "        {",
    ])
    for rec in records:
        lines.append(f'        case MetaRecordKind::{rec["name"]}:')
        lines.append(f'            return "{rec["name"]}";')
    lines.extend([
        "        default:",
        '            return "Invalid";',
        "        }",
        "    }",
        "} // namespace ink::inkmeta",
        "",
        "#endif",
        "",
    ])
    return "\n".join(lines)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--registry", type=Path, required=True)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--check-only", action="store_true")
    args = parser.parse_args()

    try:
        data = json.loads(args.registry.read_text(encoding="utf-8-sig"))
    except (OSError, json.JSONDecodeError) as exc:
        print(f"ERROR: failed to read registry '{args.registry}': {exc}", file=sys.stderr)
        return 1

    errors = validate_registry(data)
    if errors:
        for err in errors:
            print(f"ERROR: {err}", file=sys.stderr)
        return 1

    if args.check_only:
        return 0

    if args.output is None:
        print("ERROR: --output is required unless --check-only is set", file=sys.stderr)
        return 1

    content = render_cpp_header(data)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    if not args.output.is_file() or args.output.read_text(encoding="utf-8") != content:
        args.output.write_text(content, encoding="utf-8", newline="\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
