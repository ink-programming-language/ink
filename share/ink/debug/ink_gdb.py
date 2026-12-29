"""GDB pretty-printers for Ink runtime ABI types.

Load inside GDB with:
    source <ink-sysroot>/share/ink/debug/ink_gdb.py
"""

import re
import gdb

MAX_PREVIEW_BYTES = 256
MAX_DISPLAY_ELEMENTS = 256


def _pointer_bits():
    return gdb.lookup_type("void").pointer().sizeof * 8


class InkStringPrinter:
    """Pretty-printer for Ink `string` ({data, tagged_len})."""

    def __init__(self, val):
        self.val = val

    def to_string(self):
        fields = self.val.type.fields()
        if len(fields) < 2:
            return "<invalid ink string>"
        data_ptr = self.val[fields[0]]
        tagged = int(self.val[fields[1]])
        ptr_bits = _pointer_bits()
        heap_mask = 1 << (ptr_bits - 1)
        is_heap = (tagged & heap_mask) != 0
        byte_len = tagged & (heap_mask - 1)
        tag = "[heap]" if is_heap else "[static]"
        if byte_len == 0:
            return f'{tag} "" (len=0)'
        addr = int(data_ptr)
        if addr == 0:
            return f"{tag} <null> (len={byte_len})"
        try:
            inferior = gdb.selected_inferior()
            raw = bytes(inferior.read_memory(addr, min(byte_len, MAX_PREVIEW_BYTES)))
            text = raw.decode("utf-8", errors="replace")
            suffix = "..." if byte_len > MAX_PREVIEW_BYTES else ""
            return f'{tag} "{text}"{suffix} (len={byte_len})'
        except gdb.MemoryError:
            return f"{tag} <unreadable@0x{addr:x}> (len={byte_len})"


class InkSlicePrinter:
    """Pretty-printer for Ink `slice[T]` / `mut_slice[T]`."""

    def __init__(self, val):
        self.val = val

    def to_string(self):
        fields = self.val.type.fields()
        if len(fields) < 2:
            return "<invalid ink slice>"
        count = int(self.val[fields[1]])
        return f"slice(len={count})"

    def children(self):
        fields = self.val.type.fields()
        if len(fields) < 2:
            return
        data_ptr = self.val[fields[0]]
        count = min(int(self.val[fields[1]]), MAX_DISPLAY_ELEMENTS)
        if int(data_ptr) == 0:
            return
        for idx in range(count):
            yield f"[{idx}]", (data_ptr + idx).dereference()

    def display_hint(self):
        return "array"


class InkOptionalPrinter:
    """Pretty-printer for Ink `optional[T]`."""

    def __init__(self, val):
        self.val = val

    def to_string(self):
        fields = self.val.type.fields()
        if len(fields) < 2:
            return "<invalid ink optional>"
        engaged = int(self.val[fields[1]])
        if engaged == 0:
            return "none"
        return f"some({self.val[fields[0]]})"


class InkInterfacePrinter:
    """Pretty-printer for Ink `*Interface` / `&Interface` fat pointers."""

    def __init__(self, val):
        self.val = val

    def to_string(self):
        fields = self.val.type.fields()
        if len(fields) < 2:
            return "<invalid interface view>"
        data_addr = int(self.val[fields[0]])
        table_addr = int(self.val[fields[1]])
        if data_addr == 0:
            return "nullptr"
        if table_addr == 0:
            return f"data=0x{data_addr:x} <interface view unavailable: null table>"
        try:
            inferior = gdb.selected_inferior()
            inferior.read_memory(data_addr, 1)
            inferior.read_memory(table_addr, 1)
        except gdb.MemoryError:
            return f"data=0x{data_addr:x} <interface view unavailable: unreadable>"
        return f"data=0x{data_addr:x}, itable=0x{table_addr:x}"


class InkFuncPrinter:
    """Pretty-printer for Ink two-slot `func`."""

    def __init__(self, val):
        self.val = val

    def to_string(self):
        fields = self.val.type.fields()
        if len(fields) < 2:
            return "<invalid ink func>"
        vtable_addr = int(self.val[fields[-1]])
        if vtable_addr == 0:
            return "null func"
        return f"func(vtable=0x{vtable_addr:x})"


class InkCollectionPrinter:
    """Pretty-printer for std.collections List / Map / Set."""

    def __init__(self, val):
        self.val = val

    def to_string(self):
        names = {f.name for f in self.val.type.fields()}
        if "len" in names and "cap" in names:
            return f"len={int(self.val['len'])}, cap={int(self.val['cap'])}"
        if "count" in names:
            return f"count={int(self.val['count'])}"
        return str(self.val.type)


def _lookup_ink_printer(val):
    type_name = str(val.type.strip_typedefs())
    if re.match(r"^(std::builtin::)?string$", type_name):
        return InkStringPrinter(val)
    if re.match(r"^(mut_)?slice\[.*\]$", type_name):
        return InkSlicePrinter(val)
    if re.match(r"^(std::core::)?optional\[.*\]$", type_name):
        return InkOptionalPrinter(val)
    if re.match(r"^(\*|&)(const )?dyn ", type_name):
        return InkInterfacePrinter(val)
    if re.match(r"^func\(.*\)", type_name):
        return InkFuncPrinter(val)
    if re.match(r"^(std::collections::)?(List|Map|Set)\[.*\]$", type_name):
        return InkCollectionPrinter(val)
    return None


def register_ink_printers(objfile=None):
    target = objfile if objfile is not None else gdb
    target.pretty_printers.append(_lookup_ink_printer)


register_ink_printers()
