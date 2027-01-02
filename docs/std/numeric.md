# 数值、字符与数学函数

## 数值与字符

`std.core` 为[内置标量](../semantic/02-types-and-conversions.md#type-builtin-scalar)提供以下扩展。常量均可在编译期读取，方法在编译期和运行期都可调用。

### 整数上下界

`MIN` 和 `MAX` 分别为该类型能表示的最小值和最大值。

```ink
extend i8 {
    public static comptime const MIN: i8 = -128;
    public static comptime const MAX: i8 = 127;
}

extend i16 {
    public static comptime const MIN: i16 = -32768;
    public static comptime const MAX: i16 = 32767;
}

extend i32 {
    public static comptime const MIN: i32 = -2147483648;
    public static comptime const MAX: i32 = 2147483647;
}

extend i64 {
    public static comptime const MIN: i64 = -9223372036854775808;
    public static comptime const MAX: i64 = 9223372036854775807;
}

extend isize {
    public static comptime const MIN: isize = -isize.MAX - 1;
    public static comptime const MAX: isize = cast[isize](usize.MAX >> 1);
}

extend u8 {
    public static comptime const MIN: u8 = 0;
    public static comptime const MAX: u8 = 255;
}

extend u16 {
    public static comptime const MIN: u16 = 0;
    public static comptime const MAX: u16 = 65535;
}

extend u32 {
    public static comptime const MIN: u32 = 0;
    public static comptime const MAX: u32 = 4294967295;
}

extend u64 {
    public static comptime const MIN: u64 = 0;
    public static comptime const MAX: u64 = 18446744073709551615;
}

extend usize {
    public static comptime const MIN: usize = 0;
    public static comptime const MAX: usize = ~cast[usize](0);
}
```

### 整数检查运算与位操作

`std.core` 同时为各整数类型提供位宽常量 `BITS`、溢出检查/饱和/回绕运算与位操作方法：

- 有符号整数（`i8`、`i16`、`i32`、`i64`、`isize`）：`BITS`、`abs`、`countOnes`、`leadingZeros`、`trailingZeros`、`swapBytes`、`rotateLeft`、`rotateRight`、`checkedAdd`、`checkedSub`、`checkedMul`、`checkedDiv`、`saturatingAdd`、`saturatingSub`、`wrappingAdd`、`wrappingSub`、`wrappingMul`。
- 无符号整数（`u8`、`u16`、`u32`、`u64`、`usize`）：`BITS`、`countOnes`、`leadingZeros`、`trailingZeros`、`swapBytes`、`rotateLeft`、`rotateRight`、`checkedAdd`、`checkedSub`、`checkedMul`、`checkedDiv`、`saturatingAdd`、`saturatingSub`、`wrappingAdd`、`wrappingSub`、`wrappingMul`、`isPowerOfTwo`、`checkedNextPowerOfTwo`、`nextPowerOfTwo`（溢出时触发容量溢出陷阱）。

### 浮点常量与位模式

`INF` 表示正无穷，`NAN` 表示非数，见[已定型浮点运算](../semantic/02-types-and-conversions.md#arith-float)。`toBits` 和 `fromBits` 分别将接收者和 `bits` 的位模式重新解释为返回类型，效果与 [`bitCast`](../semantic/02-types-and-conversions.md#conv-bitcast) 相同。

```ink
extend f32 {
    public static comptime const INF: f32 = cast[f32](1.0) / 0.0;
    public static comptime const NAN: f32 = cast[f32](0.0) / 0.0;

    public func toBits(&const self) -> u32 { /* ... */ }
    public static func fromBits(bits: u32) -> f32 { /* ... */ }
    // 常用分类与比较方法：isNan, isInfinite, isFinite, isNormal, isSubnormal,
    // isSignPositive, isSignNegative, abs, min, max, clamp, totalCmp
}

extend f64 {
    public static comptime const INF: f64 = cast[f64](1.0) / 0.0;
    public static comptime const NAN: f64 = cast[f64](0.0) / 0.0;

    public func toBits(&const self) -> u64 { /* ... */ }
    public static func fromBits(bits: u64) -> f64 { /* ... */ }
    // 常用分类与比较方法：isNan, isInfinite, isFinite, isNormal, isSubnormal,
    // isSignPositive, isSignNegative, abs, min, max, clamp, totalCmp
}
```

### 字符构造

```ink
extend char {
    // code 是有效的 Unicode 标量值时返回对应字符，否则返回无值。
    public static func fromU32(code: u32) -> optional[char] { /* ... */ }
    // 编码长度与 ASCII 分类辅助：lenUtf8, lenUtf16, isAscii, isAsciiAlphabetic,
    // isAsciiDigit, isAsciiHexDigit, isAsciiAlphanumeric, isAsciiWhitespace,
    // isAsciiControl, isAsciiUppercase, isAsciiLowercase, toAsciiLowercase, toAsciiUppercase
}
```

可接受的码点范围见 [`char` 的有效值](../semantic/09-layout-and-ffi.md#layout-ffi-validity)，返回类型见 [`optional`](optional.md#可选值)。

## 浮点取余

数学库为两种浮点类型提供 `fmod` 扩展。

```ink
extend f32 {
    public func fmod(&const self, divisor: f32) -> f32 { /* ... */ }
}

extend f64 {
    public func fmod(&const self, divisor: f64) -> f64 { /* ... */ }
}
```

设 `x` 为接收者，`y` 为 `divisor`。两者有限且 `y` 非零时，返回 `x - q × y`，其中 `q` 是精确数学商 `x / y` 向零截断所得的整数。余数与 `x` 同号，即使余数为零也保留该符号。

- 任一操作数为 `NaN`、`x` 为无穷或 `y` 为正零或负零时，返回 `NaN`。
- `x` 有限且 `y` 为无穷时，返回 `x`。

## 数学常量、初等函数与整数数学

`std.math` 提供常用编译期浮点常量、完整的 IEEE-754 初等数学扩展（`f32` 与 `f64` 方法以及常用 `f64` 顶层函数别名）与整数数学函数。

```ink
// 编译期数学常量
public comptime const PI: f64;
public comptime const TAU: f64;
public comptime const E: f64;
public comptime const FRAC_PI_2: f64;
public comptime const FRAC_PI_4: f64;
public comptime const FRAC_1_PI: f64;
public comptime const FRAC_2_PI: f64;
public comptime const SQRT_2: f64;
public comptime const FRAC_1_SQRT_2: f64;
public comptime const LN_2: f64;
public comptime const LN_10: f64;
public comptime const LOG2_E: f64;
public comptime const LOG10_E: f64;
public comptime const PHI: f64;
public comptime const PI_F32: f32;
public comptime const TAU_F32: f32;
public comptime const E_F32: f32;

// 浮点分类枚举
public enum FpCategory {
    case Nan = 0, Infinite = 1, Zero = 2, Subnormal = 3, Normal = 4;
}

// f32 与 f64 扩展方法（除 fmod 外）及对应 f64 顶层函数
// sqrt, cbrt, hypot, pow, exp, exp2, expm1, ln, log(base), log2, log10, log1p,
// sin, cos, sinCos, tan, asin, acos, atan, atan2, sinh, cosh, tanh, asinh, acosh, atanh,
// floor, ceil, round, roundEven, trunc, fract, mulAdd (顶层 fma), copysign, nextafter, remainder,
// erf, erfc, lgamma, tgamma, classify -> FpCategory, toRadians, toDegrees
public func log(x: f64, base: f64) -> f64 { /* ... */ }
public func lerp(a: f64, b: f64, t: f64) -> f64 { /* ... */ }
public func lerpF32(a: f32, b: f32, t: f32) -> f32 { /* ... */ }
public func approxEq(a: f64, b: f64, epsilon: f64 = 1e-9) -> bool { /* ... */ }
public func approxEqF32(a: f32, b: f32, epsilon: f32 = 1e-5) -> bool { /* ... */ }

// 整数数学函数
public func gcd(a: u64, b: u64) -> u64 { /* ... */ }
public func gcdI64(a: i64, b: i64) -> u64 { /* ... */ }
public func lcm(a: u64, b: u64) -> u64 { /* ... */ }
public func checkedLcm(a: u64, b: u64) -> optional[u64] { /* ... */ }
public func isqrt(n: u64) -> u64 { /* ... */ }
public func ilog2(n: u64) -> u32 { /* ... */ }
public func checkedIlog2(n: u64) -> optional[u32] { /* ... */ }
public func ilog10(n: u64) -> u32 { /* ... */ }
public func checkedIlog10(n: u64) -> optional[u32] { /* ... */ }
public func ipow(base: i64, exp: u32) -> i64 { /* ... */ }
public func checkedPow(base: i64, exp: u32) -> optional[i64] { /* ... */ }
public func upow(base: u64, exp: u32) -> u64 { /* ... */ }
public func checkedUPow(base: u64, exp: u32) -> optional[u64] { /* ... */ }
public func divCeil(a: u64, b: u64) -> u64 { /* ... */ }
public func divEuclid(a: i64, b: i64) -> i64 { /* ... */ }
public func remEuclid(a: i64, b: i64) -> i64 { /* ... */ }
```

`approxEq` 在任一参数为 `NaN` 或 `epsilon < 0.0` 时返回 `false`，相等值（含同号无穷，如 `+inf == +inf`）返回 `true`，其余按 `|a - b| <= epsilon` 判定。`gcdI64` 返回 `u64`，避免 `gcdI64(i64.MIN, 0)` 发生有符号溢出。
