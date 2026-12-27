"""Compare Ink and reference Clang's freestanding LLVM IR and object files.

Run with --codegen-tests path/to/ink_codegen_tests --clang path/to/clang.
By default all targets are required. For unavailable LLVM backends, only the
declarations produced by the classifier and ABI lowering are checked. Pass
--target repeatedly to select a subset. Use --require-emission to reject
classifier-only results for any selected target. No target sysroot is needed.
"""

import argparse
import os
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
from pathlib import Path

TARGETS = (
    "i686-pc-windows-msvc",
    "i686-unknown-linux-gnu",
    "i686-unknown-linux-musl",
    "x86_64-pc-windows-msvc",
    "x86_64-unknown-linux-gnu",
    "x86_64-unknown-linux-musl",
    "x86_64-apple-macosx11.0",
    "aarch64-pc-windows-msvc",
    "aarch64-unknown-linux-gnu",
    "aarch64-unknown-linux-musl",
    "arm64-apple-macosx11.0",
)
SCALARS = {
    "bool": "_Bool",
    "u8": "unsigned char",
    "i8": "signed char",
    "u16": "unsigned short",
    "i32": "int",
    "i64": "long long",
    "f32": "float",
    "f64": "double",
}
RECORDS = {
    "Pair": ("i32", "i32"),
    "Mixed": ("f64", "i64"),
    "Large": ("i64",) * 3,
    "Words": ("i32",) * 5,
    "H2": ("f32",) * 2,
    "H3": ("f32",) * 3,
    "H4": ("f32",) * 4,
    "Triple": ("f64",) * 3,
}
PROBES = (
    "bool", "u8", "i8", "u16", *RECORDS, "TypeAligned", "FieldAligned", "FieldHfa",
    "FloatUnion",
)
VECTOR_RECORDS = ("Pair", "H2", "H3", "H4", "FloatUnion")


def write_c_probe(directory: Path) -> None:
    c_source = []
    for name, fields in RECORDS.items():
        c_fields = " ".join(
            f"{SCALARS[kind]} x{i};" for i, kind in enumerate(fields)
        )
        c_source.append(f"typedef struct {{ {c_fields} }} {name};")
    c_source.extend((
        "typedef struct __attribute__((aligned(16))) { int a; } TypeAligned;",
        "typedef struct { _Alignas(16) int a; } FieldAligned;",
        "typedef struct { _Alignas(16) float a; float b, c, d; } FieldHfa;",
        "typedef union { double a, b; } FloatUnion;",
    ))
    for name in PROBES:
        c_type = SCALARS.get(name, name)
        symbol = f"abi_{name}"
        c_source.append(f"{c_type} {symbol}({c_type} x) {{ return x; }}")
    c_source.append("extern Mixed host_probe(Mixed);")
    c_source.append("Mixed abi_relay(Mixed x) { return host_probe(x); }")
    c_source.append("#if defined(_WIN32) && (defined(__i386__) || defined(__x86_64__))")
    for name in VECTOR_RECORDS:
        c_source.append(
            f"{name} __attribute__((vectorcall)) abi_vector_{name}({name} x)"
            " { return x; }"
        )
    c_source.append("#endif")
    (directory / "probe.c").write_text("\n".join(c_source), encoding="utf-8")


def compare_signatures(executable: str, root: Path) -> dict[str, tuple[int, bool]]:
    # The Stage 2 fixture binds the small builtin catalog and emits the package
    # from Ink source. Keep the test-only bindings out of the installed driver.
    output = root / "ink.xml"
    test = "CrossTargetReferenceSignatures"
    subprocess.run(
        [
            executable, f"--gtest_filter=AggregateAbiTest.{test}",
            f"--gtest_output=xml:{output}",
        ],
        env={**os.environ, "INK_TEST_ABI_OBJECTS": str(root)},
        check=True,
    )
    case = ET.parse(output).find(f".//testcase[@name='{test}']")
    if case is None or case.find("skipped") is not None:
        raise ValueError(f"missing or skipped ABI test {test}")
    actual = {}
    compared = set()
    for entry in case.findall("properties/property"):
        kind, _, target = entry.attrib["name"].partition("_")
        if kind == "objects" and entry.attrib["value"] == "clang,O0,O2":
            compared.add(target)
        if kind not in ("ink", "classifier"):
            continue
        if target not in TARGETS or target in actual:
            raise ValueError(f"unexpected ABI result for {target}")
        actual[target] = (int(entry.attrib["value"]), kind == "classifier")
    for target, (_, declaration) in actual.items():
        if not declaration and target not in compared:
            raise ValueError(f"missing object comparison for {target}")
    return actual


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--codegen-tests", required=True)
    parser.add_argument("--clang", required=True)
    parser.add_argument("--target", action="append", choices=TARGETS)
    parser.add_argument("--require-emission", action="store_true")
    args = parser.parse_args()
    subprocess.run([args.clang, "--version"], check=True)
    with tempfile.TemporaryDirectory(prefix="ink-abi-") as temp:
        root = Path(temp)
        write_c_probe(root)
        targets = args.target or TARGETS
        for target in targets:
            common = [
                args.clang, "--driver-mode=gcc", "-target", target, "-std=c11",
                "-ffreestanding", "-O0", str(root / "probe.c"),
            ]
            subprocess.run(
                [*common, "-c", "-o", str(root / f"{target}.o")], check=True
            )
            subprocess.run(
                [*common, "-S", "-emit-llvm", "-o", str(root / f"{target}.ll")],
                check=True,
            )
        packages = compare_signatures(args.codegen_tests, root)
        for target in targets:
            if target not in packages:
                raise ValueError(f"missing Ink backend for {target}")
            count, declaration = packages[target]
            if declaration and args.require_emission:
                raise ValueError(f"emission required for {target}, got classifier only")
            expected = len(PROBES) + 1
            if target in ("i686-pc-windows-msvc", "x86_64-pc-windows-msvc"):
                expected += len(VECTOR_RECORDS)
            if count != expected:
                raise ValueError(
                    f"{target} compared {count} signatures, expected {expected}"
                )
            mode = "classifier-only" if declaration else "emitted"
            print(f"{target} {mode} matched {count} LLVM ABI signatures")
            if not declaration:
                print(
                    f"{target} objects O0,O2 architecture, format, symbols "
                    "and relocation matched"
                )
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (KeyError, ValueError, OSError, subprocess.CalledProcessError) as error:
        sys.exit(str(error))
