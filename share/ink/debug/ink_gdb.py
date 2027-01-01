"""GDB pretty-printers for Ink runtime ABI types.

Load inside GDB with:
    source <ink-sysroot>/share/ink/debug/ink_gdb.py

Layout contract (matches runtime/string.c, codegen/runtime_layouts.h, codegen/debug_info_emitter.cpp, and src/std/*):
- string:            { data: *const u8, taggedLen: usize } (MSB=1 static, MSB=0 heap)
- slice / mut_slice: { data: *T, count: usize }
- std.builtin.optional: { storage: OptionalStorage { empty: u8, item: T }, engaged: bool }
- ink_interface_ref: { data: *u8, itable: *const void }
- ink_func_value:    { storage: [N x u8], vtable_ptr: *const void }
- std.collections.List: { storage: BufferPrefix[T] { buf: { data, count }, count } }
- std.collections.Map:  { entries: BufferPrefix[optional[MapEntry[K, V]]], [index: HashIndex], liveCount: usize }
- std.collections.Set:  { entries: BufferPrefix[optional[T]], [index: HashIndex], liveCount: usize }
- std.task.Task / std.iter.{Generator, AsyncGenerator}: { frame, dispatch }
"""

import re
import struct
import gdb

MAX_PREVIEW_BYTES = 256
MAX_DISPLAY_ELEMENTS = 256
REFLECT_TYPE_KIND_CLASS = 7


def _pointer_size():
    return gdb.lookup_type("void").pointer().sizeof


def _pointer_bits():
    return _pointer_size() * 8


def _endian_prefix():
    try:
        out = gdb.execute("show endian", to_string=True).lower()
        if "big endian" in out:
            return ">"
    except gdb.error:
        pass
    return "<"


def _read_u32(inferior, addr):
    raw = bytes(inferior.read_memory(addr, 4))
    return struct.unpack(_endian_prefix() + "I", raw)[0]


def _read_u64(inferior, addr):
    raw = bytes(inferior.read_memory(addr, 8))
    return struct.unpack(_endian_prefix() + "Q", raw)[0]


def _read_ptr(inferior, addr):
    psz = _pointer_size()
    raw = bytes(inferior.read_memory(addr, psz))
    fmt = "Q" if psz == 8 else "I"
    return struct.unpack(_endian_prefix() + fmt, raw)[0]


def _symbol_name_for_addr(addr):
    if addr == 0:
        return None
    try:
        out = gdb.execute(f"info symbol 0x{addr:x}", to_string=True).strip()
        if out and not out.startswith("No symbol matches"):
            return out.split(" in section ", 1)[0].strip()
    except gdb.error:
        pass
    return None


def _read_type_desc_identity(inferior, desc_addr):
    """Read (hash64, key_bytes) from TypeDesc = { Kind: i32, Base: ptr, Hash: i64, Key: { ptr, usize } }."""
    psz = _pointer_size()
    # Align Base to psz, Hash to min(8, psz) or 8; on 64-bit: Kind@0, Base@8, Hash@16, Key.ptr@24, Key.len@32
    # On 32-bit: Kind@0, Base@4, Hash@8, Key.ptr@16, Key.len@20
    hash_off = 16 if psz == 8 else 8
    key_off = hash_off + 8
    h64 = _read_u64(inferior, desc_addr + hash_off)
    kptr = _read_ptr(inferior, desc_addr + key_off)
    klen = _read_ptr(inferior, desc_addr + key_off + psz)
    if klen > 4096:
        return None
    kbytes = bytes(inferior.read_memory(kptr, klen)) if klen > 0 and kptr != 0 else b""
    return (h64, kbytes)


def _find_iface_desc_in_index(inferior, index_addr, target_itable):
    if index_addr == 0:
        return 0
    psz = _pointer_size()
    count = _read_ptr(inferior, index_addr)
    entries = _read_ptr(inferior, index_addr + psz)
    if count == 0 or count > 4096 or entries == 0:
        return 0
    for idx in range(count):
        base = entries + idx * (2 * psz)
        iface_desc = _read_ptr(inferior, base)
        itable_ptr = _read_ptr(inferior, base + psz)
        if itable_ptr == target_itable:
            return iface_desc
    return 0


def _index_implements_iface(inferior, index_addr, target_iface_desc):
    if index_addr == 0 or target_iface_desc == 0:
        return False
    target_id = _read_type_desc_identity(inferior, target_iface_desc)
    if target_id is None:
        return False
    psz = _pointer_size()
    count = _read_ptr(inferior, index_addr)
    entries = _read_ptr(inferior, index_addr + psz)
    if count == 0 or count > 4096 or entries == 0:
        return False
    for idx in range(count):
        base = entries + idx * (2 * psz)
        cand_desc = _read_ptr(inferior, base)
        if cand_desc == target_iface_desc:
            return True
        if cand_desc != 0 and _read_type_desc_identity(inferior, cand_desc) == target_id:
            return True
    return False


class InkStringPrinter:
    """Pretty-printer for Ink `string` ({data, taggedLen})."""

    def __init__(self, val):
        self.val = val

    def to_string(self):
        fields = self.val.type.fields()
        if len(fields) < 2:
            return "<invalid ink string>"
        data_ptr = self.val[fields[0]]
        tagged = int(self.val[fields[1]])
        ptr_bits = _pointer_bits()
        static_mask = 1 << (ptr_bits - 1)
        inline_mask = 1 << (ptr_bits - 2)
        len_mask = inline_mask - 1
        if (tagged & inline_mask) != 0:
            byte_len = (tagged >> (ptr_bits - 8)) & 0x3F
            tag = "[inline]"
            if byte_len == 0:
                return f'{tag} "" (len=0)'
            if self.val.address is None:
                raw_int = (int(data_ptr) & ((1 << ptr_bits) - 1)) | ((tagged & ((1 << ptr_bits) - 1)) << ptr_bits)
                raw = raw_int.to_bytes((ptr_bits // 8) * 2, "little")[:byte_len]
                text = raw.decode("utf-8", errors="replace")
                return f'{tag} "{text}" (len={byte_len})'
            addr = int(self.val.address)
        else:
            is_static = (tagged & static_mask) != 0
            byte_len = tagged & len_mask
            tag = "[static]" if is_static else "[heap]"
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
    """Pretty-printer for Ink `std.builtin.optional[T]`."""

    def __init__(self, val):
        self.val = val

    def to_string(self):
        fields = self.val.type.fields()
        if len(fields) < 2:
            return "<invalid ink optional>"
        engaged = int(self.val[fields[1]])
        if engaged == 0:
            return "none"
        storage = self.val[fields[0]]
        storage_fields = {f.name for f in storage.type.fields()}
        if "item" in storage_fields:
            return f"some({storage['item']})"
        return f"some({storage})"


class InkInterfacePrinter:
    """Pretty-printer for Ink `*Interface` / `&Interface` fat pointers (`ink_interface_ref`).

    Follows docs/architecture/codegen/emit.md#有效表查找: verifies live vptr for classes
    and marks invalidated views unavailable rather than showing stale cached types.
    """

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
        psz = _pointer_size()
        try:
            inferior = gdb.selected_inferior()
            static_desc = _read_ptr(inferior, table_addr)
            if static_desc == 0:
                return f"data=0x{data_addr:x} <interface view unavailable: null descriptor>"
            kind = _read_u32(inferior, static_desc)
            if kind == REFLECT_TYPE_KIND_CLASS:
                live_vptr = _read_ptr(inferior, data_addr)
                if live_vptr == 0:
                    return f"data=0x{data_addr:x} <interface view unavailable: null vptr>"
                live_desc = _read_ptr(inferior, live_vptr)
                if live_desc == 0:
                    return f"data=0x{data_addr:x} <interface view unavailable: invalid vptr>"
                if live_desc != static_desc:
                    static_index = _read_ptr(inferior, table_addr + 2 * psz)
                    target_iface_desc = _find_iface_desc_in_index(inferior, static_index, table_addr)
                    live_index = _read_ptr(inferior, live_vptr + 2 * psz)
                    if target_iface_desc == 0 or not _index_implements_iface(inferior, live_index, target_iface_desc):
                        return f"data=0x{data_addr:x} <interface view unavailable: invalidated>"
                live_label = _symbol_name_for_addr(live_desc) or f"typeDesc@0x{live_desc:x}"
                return f"data=0x{data_addr:x}, impl={live_label}"
            # Non-class implementing type: verify object readability and report static TypeDesc.
            inferior.read_memory(data_addr, 1)
            static_label = _symbol_name_for_addr(static_desc) or f"typeDesc@0x{static_desc:x}"
            return f"data=0x{data_addr:x}, impl={static_label}"
        except gdb.MemoryError:
            return f"data=0x{data_addr:x} <interface view unavailable: unreadable>"


class InkFuncPrinter:
    """Pretty-printer for Ink two-slot `func` (`ink_func_value`)."""

    def __init__(self, val):
        self.val = val

    def to_string(self):
        fields = self.val.type.fields()
        if len(fields) < 2:
            return "<invalid ink func>"
        vtable_addr = int(self.val[fields[-1]])
        if vtable_addr == 0:
            return "null func"
        psz = _pointer_size()
        try:
            inferior = gdb.selected_inferior()
            invoker_addr = _read_ptr(inferior, vtable_addr)
            destroy_addr = _read_ptr(inferior, vtable_addr + psz)
            invoker_label = _symbol_name_for_addr(invoker_addr) or f"0x{invoker_addr:x}"
            storage_val = self.val[fields[0]]
            storage_bytes = bytes(inferior.read_memory(int(storage_val.address), storage_val.type.sizeof)) if storage_val.address else b""
            if destroy_addr != 0:
                storage_kind = "owned/captured"
            elif any(b != 0 for b in storage_bytes):
                storage_kind = "inline-capture"
            else:
                storage_kind = "zero-capture"
            return f"func({invoker_label}, storage={storage_kind})"
        except gdb.MemoryError:
            return f"func(vtable=0x{vtable_addr:x})"


class InkCollectionPrinter:
    """Pretty-printer for std.collections List / Map / Set with element expansion."""

    def __init__(self, val):
        self.val = val

    def _field_names(self):
        return {f.name for f in self.val.type.fields()}

    def _is_map_entry(self, item):
        names = {f.name for f in item.type.fields()}
        return "key" in names and "val" in names

    def to_string(self):
        names = self._field_names()
        if "storage" in names:
            prefix = self.val["storage"]
            return f"len={int(prefix['count'])}, cap={int(prefix['buf']['count'])}"
        if "entries" in names and "liveCount" in names:
            entries = self.val["entries"]
            return f"len={int(self.val['liveCount'])}, cap={int(entries['buf']['count'])}"
        return str(self.val.type)

    def children(self):
        names = self._field_names()
        if "storage" in names:
            prefix = self.val["storage"]
            data_ptr = prefix["buf"]["data"]
            count = min(int(prefix["count"]), MAX_DISPLAY_ELEMENTS)
            if int(data_ptr) == 0:
                return
            for idx in range(count):
                yield f"[{idx}]", (data_ptr + idx).dereference()
            return
        if "entries" in names and "liveCount" in names:
            entries = self.val["entries"]
            data_ptr = entries["buf"]["data"]
            slot_count = int(entries["count"])
            if int(data_ptr) == 0:
                return
            shown = 0
            for idx in range(slot_count):
                if shown >= MAX_DISPLAY_ELEMENTS:
                    break
                opt = (data_ptr + idx).dereference()
                if int(opt["engaged"]) == 0:
                    continue
                item = opt["storage"]["item"]
                if self._is_map_entry(item):
                    yield f"[{shown}].key", item["key"]
                    yield f"[{shown}].val", item["val"]
                else:
                    yield f"[{shown}]", item
                shown += 1

    def display_hint(self):
        names = self._field_names()
        if "storage" in names or "entries" in names:
            return "array"
        return None


class InkCoroutinePrinter:
    """Pretty-printer for std.task.Task / std.iter.Generator / std.iter.AsyncGenerator."""

    def __init__(self, val):
        self.val = val

    def to_string(self):
        fields = self.val.type.fields()
        if len(fields) < 2:
            return "<invalid ink coroutine>"
        frame_addr = int(self.val[fields[0]])
        dispatch_addr = int(self.val[fields[1]])
        if frame_addr == 0:
            return "empty/consumed"
        return f"frame=0x{frame_addr:x}, dispatch=0x{dispatch_addr:x}"


def _lookup_ink_printer(val):
    type_name = str(val.type.strip_typedefs())
    if re.match(r"^(std::builtin::)?string$", type_name):
        return InkStringPrinter(val)
    if re.match(r"^(mut_)?slice(\[.*\]|<.*>|#\d+)?$", type_name):
        return InkSlicePrinter(val)
    if re.match(r"^(std::builtin::)?optional(\[.*\]|<.*>|#\d+)?$", type_name):
        return InkOptionalPrinter(val)
    if re.match(r"^ink_interface_ref$", type_name):
        return InkInterfacePrinter(val)
    if re.match(r"^ink_func_value$", type_name):
        return InkFuncPrinter(val)
    if re.match(r"^(std::collections::)?(List|Map|Set)(\[.*\]|<.*>|#\d+)?$", type_name):
        return InkCollectionPrinter(val)
    if re.match(r"^(std::(task|iter)::)?(Task|Generator|AsyncGenerator)(\[.*\]|<.*>|#\d+)?$", type_name):
        return InkCoroutinePrinter(val)
    return None


def register_ink_printers(objfile=None):
    target = objfile if objfile is not None else gdb
    target.pretty_printers.append(_lookup_ink_printer)


register_ink_printers()
