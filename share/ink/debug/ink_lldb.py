"""LLDB summary and synthetic children providers for Ink runtime ABI types.

Load inside LLDB with:
    command script import <ink-sysroot>/share/ink/debug/ink_lldb.py

Strictly follows the Ink ABI layout contract (docs/semantic/09-layout-and-ffi.md,
src/lib/runtime/string.c, src/lib/codegen/runtime_layouts.h,
src/lib/codegen/debug_info_emitter.cpp, src/std/*):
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

import lldb

MAX_PREVIEW_BYTES = 256
MAX_SYNTHETIC_CHILDREN = 256
REFLECT_TYPE_KIND_CLASS = 7


def _pointer_byte_size(valobj):
    target = valobj.GetTarget()
    if target and target.IsValid():
        return target.GetAddressByteSize()
    return 8


def _pointer_bit_width(valobj):
    return _pointer_byte_size(valobj) * 8


def _read_utf8_preview(process, addr, length):
    if addr == 0 or length == 0:
        return ""
    to_read = min(length, MAX_PREVIEW_BYTES)
    err = lldb.SBError()
    raw = process.ReadMemory(addr, to_read, err)
    if err.Fail() or raw is None:
        return "<unreadable>"
    text = raw.decode("utf-8", errors="replace")
    suffix = "..." if length > MAX_PREVIEW_BYTES else ""
    escaped = text.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n").replace("\r", "\\r").replace("\t", "\\t")
    return f'"{escaped}"{suffix}'


def _resolve_symbol_label(target, addr, fallback_prefix):
    sym_addr = target.ResolveLoadAddress(addr) if target and target.IsValid() else None
    sym = sym_addr.GetSymbol() if sym_addr and sym_addr.IsValid() else None
    if sym and sym.IsValid() and sym.GetDisplayName():
        return sym.GetDisplayName()
    return f"{fallback_prefix}@0x{addr:x}"


def _read_type_desc_identity(process, ptr_size, desc_addr):
    err = lldb.SBError()
    hash_off = 16 if ptr_size == 8 else 8
    key_off = hash_off + 8
    h64 = process.ReadUnsignedFromMemory(desc_addr + hash_off, 8, err)
    if err.Fail():
        return None
    kptr = process.ReadPointerFromMemory(desc_addr + key_off, err)
    if err.Fail():
        return None
    klen = process.ReadUnsignedFromMemory(desc_addr + key_off + ptr_size, ptr_size, err)
    if err.Fail() or klen > 4096:
        return None
    kbytes = b""
    if klen > 0 and kptr != 0:
        raw = process.ReadMemory(kptr, klen, err)
        if err.Fail() or raw is None:
            return None
        kbytes = bytes(raw)
    return (h64, kbytes)


def _find_iface_desc_in_index(process, ptr_size, index_addr, target_itable):
    if index_addr == 0:
        return 0
    err = lldb.SBError()
    count = process.ReadUnsignedFromMemory(index_addr, ptr_size, err)
    if err.Fail() or count == 0 or count > 4096:
        return 0
    entries = process.ReadPointerFromMemory(index_addr + ptr_size, err)
    if err.Fail() or entries == 0:
        return 0
    for idx in range(count):
        base = entries + idx * (2 * ptr_size)
        iface_desc = process.ReadPointerFromMemory(base, err)
        if err.Fail():
            return 0
        itable_ptr = process.ReadPointerFromMemory(base + ptr_size, err)
        if err.Fail():
            return 0
        if itable_ptr == target_itable:
            return iface_desc
    return 0


def _index_implements_iface(process, ptr_size, index_addr, target_iface_desc):
    if index_addr == 0 or target_iface_desc == 0:
        return False
    target_id = _read_type_desc_identity(process, ptr_size, target_iface_desc)
    if target_id is None:
        return False
    err = lldb.SBError()
    count = process.ReadUnsignedFromMemory(index_addr, ptr_size, err)
    if err.Fail() or count == 0 or count > 4096:
        return False
    entries = process.ReadPointerFromMemory(index_addr + ptr_size, err)
    if err.Fail() or entries == 0:
        return False
    for idx in range(count):
        base = entries + idx * (2 * ptr_size)
        cand_desc = process.ReadPointerFromMemory(base, err)
        if err.Fail():
            return False
        if cand_desc == target_iface_desc:
            return True
        if cand_desc != 0 and _read_type_desc_identity(process, ptr_size, cand_desc) == target_id:
            return True
    return False


def ink_string_summary(valobj, _internal_dict):
    """Summary provider for Ink `string` ({data, taggedLen})."""
    data_child = valobj.GetChildAtIndex(0)
    len_child = valobj.GetChildAtIndex(1)
    if not data_child.IsValid() or not len_child.IsValid():
        return "<invalid ink string>"

    addr = data_child.GetValueAsUnsigned(0)
    tagged = len_child.GetValueAsUnsigned(0)
    ptr_bits = _pointer_bit_width(valobj)
    static_mask = 1 << (ptr_bits - 1)
    inline_mask = 1 << (ptr_bits - 2)
    len_mask = inline_mask - 1
    if (tagged & inline_mask) != 0:
        byte_len = (tagged >> (ptr_bits - 8)) & 0x3F
        tag = "[inline]"
        if byte_len == 0:
            return f'{tag} "" (len=0)'
        load_addr = valobj.GetLoadAddress()
        if load_addr != lldb.LLDB_INVALID_ADDRESS:
            preview = _read_utf8_preview(valobj.GetProcess(), load_addr, byte_len)
            return f"{tag} {preview} (len={byte_len})"
        raw_int = (addr & ((1 << ptr_bits) - 1)) | ((tagged & ((1 << ptr_bits) - 1)) << ptr_bits)
        raw = raw_int.to_bytes((ptr_bits // 8) * 2, "little")[:byte_len]
        text = raw.decode("utf-8", errors="replace")
        return f'{tag} "{text}" (len={byte_len})'

    is_static = (tagged & static_mask) != 0
    byte_len = tagged & len_mask
    tag = "[static]" if is_static else "[heap]"

    if byte_len == 0:
        return f'{tag} "" (len=0)'
    preview = _read_utf8_preview(valobj.GetProcess(), addr, byte_len)
    return f"{tag} {preview} (len={byte_len})"


class InkSliceSyntheticProvider:
    """Synthetic children provider for Ink `slice[T]` and `mut_slice[T]`."""

    def __init__(self, valobj, _internal_dict):
        self.valobj = valobj
        self.data_ptr = None
        self.elem_type = None
        self.elem_size = 0
        self.count = 0
        self.update()

    def update(self):
        data_child = self.valobj.GetChildAtIndex(0)
        count_child = self.valobj.GetChildAtIndex(1)
        if not data_child.IsValid() or not count_child.IsValid():
            self.count = 0
            return False
        self.data_ptr = data_child
        self.count = count_child.GetValueAsUnsigned(0)
        ptr_type = data_child.GetType()
        if ptr_type.IsPointerType():
            self.elem_type = ptr_type.GetPointeeType()
            self.elem_size = self.elem_type.GetByteSize()
        else:
            self.elem_type = None
            self.elem_size = 0
        return False

    def num_children(self):
        return min(self.count, MAX_SYNTHETIC_CHILDREN)

    def get_child_index(self, name):
        try:
            return int(name.lstrip("[").rstrip("]"))
        except ValueError:
            return -1

    def get_child_at_index(self, index):
        if index < 0 or index >= self.num_children() or self.elem_type is None or self.elem_size == 0:
            return None
        base_addr = self.data_ptr.GetValueAsUnsigned(0)
        if base_addr == 0:
            return None
        offset = index * self.elem_size
        return self.valobj.CreateValueFromAddress(f"[{index}]", base_addr + offset, self.elem_type)


def ink_slice_summary(valobj, _internal_dict):
    non_synth = valobj.GetNonSyntheticValue()
    count_child = non_synth.GetChildAtIndex(1)
    if not count_child.IsValid():
        return "<invalid ink slice>"
    count = count_child.GetValueAsUnsigned(0)
    if count > MAX_SYNTHETIC_CHILDREN:
        return f"len={count} (showing first {MAX_SYNTHETIC_CHILDREN})"
    return f"len={count}"


def ink_optional_summary(valobj, _internal_dict):
    """Summary provider for Ink `std.builtin.optional[T]` ({storage: OptionalStorage, engaged})."""
    storage = valobj.GetChildMemberWithName("storage")
    engaged = valobj.GetChildMemberWithName("engaged")
    if not engaged.IsValid():
        storage = valobj.GetChildAtIndex(0)
        engaged = valobj.GetChildAtIndex(1)
    if not engaged.IsValid():
        return "<invalid ink optional>"
    if engaged.GetValueAsUnsigned(0) == 0:
        return "none"
    item = storage.GetChildMemberWithName("item")
    target = item if item and item.IsValid() else storage
    summary = target.GetSummary()
    val = target.GetValue()
    return f"some({summary if summary else val})"


def ink_interface_summary(valobj, _internal_dict):
    """Summary provider for Ink `*Interface` / `&Interface` fat pointers (`ink_interface_ref`).

    Mirrors docs/architecture/codegen/emit.md#有效表查找: reads TypeDesc.Kind; for classes,
    verifies live vptr and checks IfaceIndex for validity instead of displaying stale cached types.
    """
    data_child = valobj.GetChildAtIndex(0)
    table_child = valobj.GetChildAtIndex(1)
    if not data_child.IsValid() or not table_child.IsValid():
        return "<invalid interface view>"

    data_addr = data_child.GetValueAsUnsigned(0)
    table_addr = table_child.GetValueAsUnsigned(0)
    if data_addr == 0:
        return "nullptr"
    if table_addr == 0:
        return f"data=0x{data_addr:x} <interface view unavailable: null table>"

    process = valobj.GetProcess()
    target = valobj.GetTarget()
    ptr_size = _pointer_byte_size(valobj)
    err = lldb.SBError()
    static_desc = process.ReadPointerFromMemory(table_addr, err)
    if err.Fail() or static_desc == 0:
        return f"data=0x{data_addr:x} <interface view unavailable>"

    kind = process.ReadUnsignedFromMemory(static_desc, 4, err)
    if err.Fail():
        return f"data=0x{data_addr:x} <interface view unavailable: unreadable descriptor>"

    if kind == REFLECT_TYPE_KIND_CLASS:
        live_vptr = process.ReadPointerFromMemory(data_addr, err)
        if err.Fail() or live_vptr == 0:
            return f"data=0x{data_addr:x} <interface view unavailable: unreadable vptr>"
        live_desc = process.ReadPointerFromMemory(live_vptr, err)
        if err.Fail() or live_desc == 0:
            return f"data=0x{data_addr:x} <interface view unavailable: invalid vptr>"
        if live_desc != static_desc:
            static_index = process.ReadPointerFromMemory(table_addr + 2 * ptr_size, err)
            if err.Fail():
                return f"data=0x{data_addr:x} <interface view unavailable>"
            target_iface_desc = _find_iface_desc_in_index(process, ptr_size, static_index, table_addr)
            live_index = process.ReadPointerFromMemory(live_vptr + 2 * ptr_size, err)
            if err.Fail() or target_iface_desc == 0 or not _index_implements_iface(process, ptr_size, live_index, target_iface_desc):
                return f"data=0x{data_addr:x} <interface view unavailable: invalidated>"
        live_label = _resolve_symbol_label(target, live_desc, "typeDesc")
        return f"data=0x{data_addr:x}, impl={live_label}"

    probe_err = lldb.SBError()
    process.ReadMemory(data_addr, 1, probe_err)
    if probe_err.Fail():
        return f"data=0x{data_addr:x} <interface view unavailable: unreadable object>"

    static_label = _resolve_symbol_label(target, static_desc, "typeDesc")
    return f"data=0x{data_addr:x}, impl={static_label}"


def ink_func_summary(valobj, _internal_dict):
    """Summary provider for Ink two-slot ABI `func` (`ink_func_value`: {storage, vtable_ptr})."""
    num = valobj.GetNumChildren()
    if num < 2:
        return "<invalid ink func>"
    storage_child = valobj.GetChildAtIndex(0)
    vtable_child = valobj.GetChildAtIndex(num - 1)
    vtable_addr = vtable_child.GetValueAsUnsigned(0)
    if vtable_addr == 0:
        return "null func"
    process = valobj.GetProcess()
    target = valobj.GetTarget()
    ptr_size = _pointer_byte_size(valobj)
    err = lldb.SBError()
    invoker_addr = process.ReadPointerFromMemory(vtable_addr, err)
    if err.Fail() or invoker_addr == 0:
        return f"func(vtable=0x{vtable_addr:x})"
    destroy_addr = process.ReadPointerFromMemory(vtable_addr + ptr_size, err)
    name = _resolve_symbol_label(target, invoker_addr, "fn")
    if not err.Fail() and destroy_addr != 0:
        storage_kind = "owned/captured"
    else:
        data_err = lldb.SBError()
        raw = storage_child.GetData().ReadRawData(data_err, 0, storage_child.GetByteSize()) if storage_child.IsValid() else None
        if raw is not None and any(b != 0 for b in raw):
            storage_kind = "inline-capture"
        else:
            storage_kind = "zero-capture"
    return f"func({name}, storage={storage_kind})"


class InkCollectionSyntheticProvider:
    """Synthetic children provider for std.collections List / Map / Set."""

    def __init__(self, valobj, _internal_dict):
        self.valobj = valobj
        self.children_cache = []
        self.update()

    def update(self):
        self.children_cache = []
        storage = self.valobj.GetChildMemberWithName("storage")
        if storage and storage.IsValid():
            buf = storage.GetChildMemberWithName("buf")
            count_child = storage.GetChildMemberWithName("count")
            if buf and buf.IsValid() and count_child and count_child.IsValid():
                data_ptr = buf.GetChildAtIndex(0)
                count = min(count_child.GetValueAsUnsigned(0), MAX_SYNTHETIC_CHILDREN)
                ptr_type = data_ptr.GetType() if data_ptr.IsValid() else None
                base_addr = data_ptr.GetValueAsUnsigned(0) if data_ptr.IsValid() else 0
                if ptr_type and ptr_type.IsPointerType() and base_addr != 0:
                    elem_type = ptr_type.GetPointeeType()
                    elem_size = elem_type.GetByteSize()
                    if elem_size > 0:
                        for idx in range(count):
                            self.children_cache.append(
                                self.valobj.CreateValueFromAddress(f"[{idx}]", base_addr + idx * elem_size, elem_type)
                            )
            return False

        entries = self.valobj.GetChildMemberWithName("entries")
        if entries and entries.IsValid():
            buf = entries.GetChildMemberWithName("buf")
            slot_count_child = entries.GetChildMemberWithName("count")
            if buf and buf.IsValid() and slot_count_child and slot_count_child.IsValid():
                data_ptr = buf.GetChildAtIndex(0)
                slot_count = slot_count_child.GetValueAsUnsigned(0)
                ptr_type = data_ptr.GetType() if data_ptr.IsValid() else None
                base_addr = data_ptr.GetValueAsUnsigned(0) if data_ptr.IsValid() else 0
                if ptr_type and ptr_type.IsPointerType() and base_addr != 0:
                    opt_type = ptr_type.GetPointeeType()
                    opt_size = opt_type.GetByteSize()
                    if opt_size > 0:
                        shown = 0
                        for idx in range(slot_count):
                            if shown >= MAX_SYNTHETIC_CHILDREN:
                                break
                            opt_val = self.valobj.CreateValueFromAddress(f"_slot_{idx}", base_addr + idx * opt_size, opt_type)
                            engaged = opt_val.GetChildMemberWithName("engaged")
                            if not engaged or not engaged.IsValid() or engaged.GetValueAsUnsigned(0) == 0:
                                continue
                            opt_storage = opt_val.GetChildMemberWithName("storage")
                            item = opt_storage.GetChildMemberWithName("item") if opt_storage and opt_storage.IsValid() else None
                            if item and item.IsValid():
                                self.children_cache.append(
                                    self.valobj.CreateValueFromAddress(f"[{shown}]", item.GetLoadAddress(), item.GetType())
                                )
                                shown += 1
        return False

    def num_children(self):
        return len(self.children_cache)

    def get_child_index(self, name):
        try:
            return int(name.lstrip("[").rstrip("]"))
        except ValueError:
            return -1

    def get_child_at_index(self, index):
        if 0 <= index < len(self.children_cache):
            return self.children_cache[index]
        return None


def ink_collection_summary(valobj, _internal_dict):
    """Summary provider for std.collections List / Map / Set."""
    non_synth = valobj.GetNonSyntheticValue()
    prefix = non_synth.GetChildMemberWithName("storage")
    if prefix and prefix.IsValid():
        count_child = prefix.GetChildMemberWithName("count")
        buf_child = prefix.GetChildMemberWithName("buf")
        cap_child = buf_child.GetChildMemberWithName("count") if buf_child and buf_child.IsValid() else None
        if count_child and count_child.IsValid():
            length = count_child.GetValueAsUnsigned(0)
            if cap_child and cap_child.IsValid():
                return f"len={length}, cap={cap_child.GetValueAsUnsigned(0)}"
            return f"len={length}"
    entries = non_synth.GetChildMemberWithName("entries")
    live = non_synth.GetChildMemberWithName("liveCount")
    if entries and entries.IsValid() and live and live.IsValid():
        buf_child = entries.GetChildMemberWithName("buf")
        cap_child = buf_child.GetChildMemberWithName("count") if buf_child and buf_child.IsValid() else None
        length = live.GetValueAsUnsigned(0)
        if cap_child and cap_child.IsValid():
            return f"len={length}, cap={cap_child.GetValueAsUnsigned(0)}"
        return f"len={length}"
    return f"children={non_synth.GetNumChildren()}"


def ink_coroutine_summary(valobj, _internal_dict):
    """Summary provider for std.task.Task / std.iter.Generator / std.iter.AsyncGenerator."""
    frame = valobj.GetChildMemberWithName("frame") or valobj.GetChildAtIndex(0)
    dispatch = valobj.GetChildMemberWithName("dispatch") or valobj.GetChildAtIndex(1)
    frame_addr = frame.GetValueAsUnsigned(0) if frame and frame.IsValid() else 0
    dispatch_addr = dispatch.GetValueAsUnsigned(0) if dispatch and dispatch.IsValid() else 0
    if frame_addr == 0:
        return "empty/consumed"
    return f"frame=0x{frame_addr:x}, dispatch=0x{dispatch_addr:x}"


def __lldb_init_module(debugger, _internal_dict):
    category = "ink"
    debugger.HandleCommand(f"type summary add -w {category} -F ink_lldb.ink_string_summary -x '^(std::builtin::)?string$'")
    debugger.HandleCommand(f"type summary add -w {category} -F ink_lldb.ink_slice_summary -x '^(mut_)?slice(\\[.*\\]|<.*>|#\\d+)?$'")
    debugger.HandleCommand(f"type synthetic add -w {category} -l ink_lldb.InkSliceSyntheticProvider -x '^(mut_)?slice(\\[.*\\]|<.*>|#\\d+)?$'")
    debugger.HandleCommand(f"type summary add -w {category} -F ink_lldb.ink_optional_summary -x '^(std::builtin::)?optional(\\[.*\\]|<.*>|#\\d+)?$'")
    debugger.HandleCommand(f"type summary add -w {category} -F ink_lldb.ink_interface_summary -x '^ink_interface_ref$'")
    debugger.HandleCommand(f"type summary add -w {category} -F ink_lldb.ink_func_summary -x '^ink_func_value$'")
    debugger.HandleCommand(f"type summary add -w {category} -F ink_lldb.ink_collection_summary -x '^(std::collections::)?(List|Map|Set)(\\[.*\\]|<.*>|#\\d+)?$'")
    debugger.HandleCommand(f"type synthetic add -w {category} -l ink_lldb.InkCollectionSyntheticProvider -x '^(std::collections::)?(List|Map|Set)(\\[.*\\]|<.*>|#\\d+)?$'")
    debugger.HandleCommand(f"type summary add -w {category} -F ink_lldb.ink_coroutine_summary -x '^(std::(task|iter)::)?(Task|Generator|AsyncGenerator)(\\[.*\\]|<.*>|#\\d+)?$'")
    debugger.HandleCommand(f"type category enable {category}")
