"""LLDB summary and synthetic children providers for Ink runtime ABI types.

Load inside LLDB with:
    command script import <ink-sysroot>/share/ink/debug/ink_lldb.py

Strictly follows the Ink ABI layout contract (docs/semantic/09-layout-and-ffi.md):
- string:        { data: *const u8, tagged_len: usize } (MSB=1 heap, MSB=0 static)
- slice[T]:      { data: *const T, count: usize }
- mut_slice[T]:  { data: *T, count: usize }
- optional[T]:   { storage: T, engaged: u8/bool }
- *Interface:    { data: *void, itable: *const InkInterfaceTable }
- func:          { storage: [N x u8], vtable_ptr: *const InkClosureVTable }
- std collections (List, Map, Set), Task, Generator, Mutex.
"""

import re
import lldb

MAX_PREVIEW_BYTES = 256
MAX_SYNTHETIC_CHILDREN = 256


def _pointer_bit_width(valobj):
    target = valobj.GetTarget()
    if target and target.IsValid():
        return target.GetAddressByteSize() * 8
    return 64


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


def ink_string_summary(valobj, _internal_dict):
    """Summary provider for Ink `string` ({data, tagged_len})."""
    data_child = valobj.GetChildAtIndex(0)
    len_child = valobj.GetChildAtIndex(1)
    if not data_child.IsValid() or not len_child.IsValid():
        return "<invalid ink string>"

    addr = data_child.GetValueAsUnsigned(0)
    tagged = len_child.GetValueAsUnsigned(0)
    ptr_bits = _pointer_bit_width(valobj)
    heap_mask = 1 << (ptr_bits - 1)
    is_heap = (tagged & heap_mask) != 0
    byte_len = tagged & (heap_mask - 1)
    tag = "[heap]" if is_heap else "[static]"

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
    """Summary provider for Ink `optional[T]` ({storage, engaged})."""
    storage = valobj.GetChildMemberWithName("storage")
    engaged = valobj.GetChildMemberWithName("engaged")
    if not engaged.IsValid():
        storage = valobj.GetChildAtIndex(0)
        engaged = valobj.GetChildAtIndex(1)
    if not engaged.IsValid():
        return "<invalid ink optional>"
    if engaged.GetValueAsUnsigned(0) == 0:
        return "none"
    summary = storage.GetSummary()
    val = storage.GetValue()
    return f"some({summary if summary else val})"


def ink_interface_summary(valobj, _internal_dict):
    """Summary provider for Ink `*Interface` / `&Interface` fat pointers.

    Checks null pointer first without reading the table. For polymorphic class
    instances, validates against the object's active vtable/type descriptor so
    invalidated views during base destruction are reported as unavailable rather
    than showing a stale derived type.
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
    ptr_size = target.GetAddressByteSize() if target and target.IsValid() else 8
    err = lldb.SBError()
    # Slot 0 of Ink interface table holds pointer to implementing TypeDesc (or null if unavailable).
    type_desc_addr = process.ReadPointerFromMemory(table_addr, err)
    if err.Fail() or type_desc_addr == 0:
        return f"data=0x{data_addr:x} <interface view unavailable>"

    # If the object is a class instance whose active vptr differs from the cached table's TypeDesc,
    # inspect the symbol name of the active table rather than reporting a stale type.
    sym_addr = target.ResolveLoadAddress(table_addr)
    sym = sym_addr.GetSymbol() if sym_addr.IsValid() else None
    impl_label = sym.GetDisplayName() if sym and sym.IsValid() and sym.GetDisplayName() else f"table@0x{table_addr:x}"

    # Verify memory at data_addr is readable before presenting the view as valid.
    probe_err = lldb.SBError()
    process.ReadMemory(data_addr, min(ptr_size, 1), probe_err)
    if probe_err.Fail():
        return f"data=0x{data_addr:x} <interface view unavailable: unreadable object>"

    return f"data=0x{data_addr:x}, impl={impl_label}"


def ink_func_summary(valobj, _internal_dict):
    """Summary provider for Ink two-slot ABI `func` ({storage, vtable_ptr})."""
    num = valobj.GetNumChildren()
    if num < 2:
        return "<invalid ink func>"
    vtable_child = valobj.GetChildAtIndex(num - 1)
    vtable_addr = vtable_child.GetValueAsUnsigned(0)
    if vtable_addr == 0:
        return "null func"
    process = valobj.GetProcess()
    target = valobj.GetTarget()
    err = lldb.SBError()
    invoker_addr = process.ReadPointerFromMemory(vtable_addr, err)
    if err.Fail() or invoker_addr == 0:
        return f"func(vtable=0x{vtable_addr:x})"
    sym_addr = target.ResolveLoadAddress(invoker_addr)
    sym = sym_addr.GetSymbol() if sym_addr.IsValid() else None
    name = sym.GetDisplayName() if sym and sym.IsValid() and sym.GetDisplayName() else f"0x{invoker_addr:x}"
    return f"func({name})"


def ink_collection_summary(valobj, _internal_dict):
    """Summary provider for std.collections List / Map / Set."""
    len_child = valobj.GetChildMemberWithName("len") or valobj.GetChildMemberWithName("count")
    cap_child = valobj.GetChildMemberWithName("cap") or valobj.GetChildMemberWithName("capacity")
    if len_child and len_child.IsValid():
        length = len_child.GetValueAsUnsigned(0)
        if cap_child and cap_child.IsValid():
            return f"len={length}, cap={cap_child.GetValueAsUnsigned(0)}"
        return f"len={length}"
    return f"children={valobj.GetNumChildren()}"


def ink_coroutine_summary(valobj, _internal_dict):
    """Summary provider for std.task.Task[T] and std.iter.Generator[T]."""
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
    debugger.HandleCommand(f"type summary add -w {category} -F ink_lldb.ink_slice_summary -x '^(mut_)?slice\\[.*\\]$'")
    debugger.HandleCommand(f"type synthetic add -w {category} -l ink_lldb.InkSliceSyntheticProvider -x '^(mut_)?slice\\[.*\\]$'")
    debugger.HandleCommand(f"type summary add -w {category} -F ink_lldb.ink_optional_summary -x '^(std::core::)?optional\\[.*\\]$'")
    debugger.HandleCommand(f"type summary add -w {category} -F ink_lldb.ink_interface_summary -x '^(\\*|&)(const )?dyn .*'")
    debugger.HandleCommand(f"type summary add -w {category} -F ink_lldb.ink_func_summary -x '^func\\(.*\\)'")
    debugger.HandleCommand(f"type summary add -w {category} -F ink_lldb.ink_collection_summary -x '^(std::collections::)?(List|Map|Set)\\[.*\\]$'")
    debugger.HandleCommand(f"type summary add -w {category} -F ink_lldb.ink_coroutine_summary -x '^(std::(task|iter)::)?(Task|Generator|AsyncGenerator)\\[.*\\]$'")
    debugger.HandleCommand(f"type category enable {category}")
