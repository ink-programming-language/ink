public func verify() -> bool {
    const values: array[u32, 8] = [0, 0x7F, 0x80, 0x7FF, 0x800, 0xD7FF, 0xE000, 0x10FFFF];
    const widths: array[usize, 8] = [1, 1, 2, 2, 3, 3, 3, 4];
    const expected: array[u8, 19] = [0, 0x7F, 0xC2, 0x80, 0xDF, 0xBF, 0xE0, 0xA0, 0x80, 0xED, 0x9F, 0xBF, 0xEE, 0x80, 0x80, 0xF4, 0x8F, 0xBF, 0xBF];
    var offset: usize = 0;
    for (var i: usize = 0; i < 8; i += 1) {
        const scalar = char.fromU32(values[i]).value();
        const text = scalar.toString();
        const bytes = text.bytes();
        var iter = text.chars();
        if (bytes.len() != widths[i] || iter.__next__().value() != scalar) { return false; }
        for (var j: usize = 0; j < widths[i]; j += 1) {
            if (bytes[j] != expected[offset + j]) { return false; }
        }
        offset += widths[i];
    }
    return offset == 19;
}
comptime { if (!verify()) { compileError("UTF-8 scalar encoding"); } }
