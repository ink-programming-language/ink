# 10. 反射与运行期类型系统 `[PARTIAL]`

本册规定编译期和运行期的反射查询。运行期构造新类型的相关问题仍待讨论。

| 主题 | 规则与待讨论的问题 |
| --- | --- |
| 编译期类型、字段和方法 | [`typeInfo(T)`](#meta-reflect-comptime)、[声明身份](#meta-reflect-decl-identity)、[成员清单](#meta-reflect-members)、[函数与方法签名](#meta-reflect-signature) |
| 声明展开期间的骨架 | [`declShape(T)`](08-comptime-and-metaprog.md#meta-expand-order)、[装饰器视图](08-comptime-and-metaprog.md#meta-decorator-views) |
| 属性记录 | [编译期借用](#meta-reflect-attribute)、[运行期 Tag 查询](#reflect-runtime-lookup) |
| 运行期类型与成员 | [类型与布局查询](#reflect-runtime)、[成员查找](#reflect-runtime-lookup)、[字段访问](#reflect-runtime-field)、[句柄身份](#reflect-identity) |
| 两个阶段共用的查询规则 | [类型种类](#reflect-type-kind)、[规范类型名](#reflect-type-name)、[枚举判别值](#reflect-enum)、[接口列表](#reflect-interfaces) |
| 动态类型 `[OPEN]` | [类型描述](#reflect-dynamic-type)、[构建与发布](#reflect-dynamic-build)、[字段](#reflect-dynamic-property)、[方法](#reflect-dynamic-method)、[属性](#reflect-dynamic-attribute)、[对象](#reflect-dynamic-object)、[注册与寿命](#reflect-dynamic-lifetime) |

---

## 1. 类型种类与编译期反射

### reflect-type-kind

**编译期和运行期共用的类型种类 `TypeKind`** `[DONE]`

`std.builtin.TypeKind` 是普通的运行期标量枚举。[`TypeInfo.kind`](#meta-reflect-comptime)、[`TypeDesc.kind`](09-layout-and-ffi.md#layout-type-desc) 和 [`RuntimeTypeInfo.kind()`](#reflect-runtime) 对同一类型使用相同的枚举值。不同类型可以具有相同种类，例如 `i32` 和 `i64` 都属于 `Int`。类型判等见 [`ffi-type-key`](09-layout-and-ffi.md#ffi-type-key)。

```ink-signature
public enum TypeKind {
    case Int, UInt, Float, Bool, Char, String;
    case Struct, Class, Union, Enum, Interface;
    case Array, Slice, MutSlice, Tuple;
    case Ptr, ConstPtr, Ref, ConstRef;
    case Func, Closure, Opaque, Void;
    case MetaType, Code;
}
```

| 类型 | 对应的 `TypeKind`，按左列顺序 |
| --- | --- |
| 有符号整数（含 `isize`）、无符号整数（含 `usize`）、浮点数、`bool`、`char`、`void` | `Int`、`UInt`、`Float`、`Bool`、`Char`、`Void` |
| [基础模块以 `struct` 声明的 `string`、`slice[T]`、`mut_slice[T]`](02-types-and-conversions.md#type-builtin-representation) | `String`、`Slice`、`MutSlice` |
| [FFI 不透明类型](09-layout-and-ffi.md#ffi-link-symbol) | `Opaque` |
| 其余 `struct`、`class`、`union`、`enum`、`interface` | `Struct`、`Class`、`Union`、`Enum`、`Interface` |
| `array[T, N]`、`tuple[Ts...]` | `Array`、`Tuple` |
| `*T`、`*const T`、`&T`、`&const T` | `Ptr`、`ConstPtr`、`Ref`、`ConstRef` |
| [函数类型](09-layout-and-ffi.md#ffi-abi)（含 `func` 和 `func_ptr`）、[匿名闭包](04-calls-and-lifecycle.md#closure-type-anon) | `Func`、`Closure` |
| `type`、`Code[Kind]` | `MetaType`、`Code` |

[内置类型](01-basic-concepts.md#basic-prelude-reserved)中的编译期枚举和 `TypeKind` 自身都属于 `Enum`。编译期反射与装饰器结构体、五种运行期反射句柄和两种[自定义属性记录](08-comptime-and-metaprog.md#attr-runtime-tag)都属于 `Struct`。[`optional[T]`](02-types-and-conversions.md#type-optional) 也按普通结构体归为 `Struct`。未定型数字没有公开的种类，通过 [`typeof`](08-comptime-and-metaprog.md#ct-typeof) 查询时按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 定型。

类型的[编译期限制](08-comptime-and-metaprog.md#ct-only-types)与结构种类分别判定。纯编译期复合类型也保留其结构种类。`TypeKind.MetaType` 和 `TypeKind.Code` 可以作为枚举值传到运行期，`type` 值和 `Code[Kind]` 片段仍受[物化限制](08-comptime-and-metaprog.md#ct-materialize)。

### reflect-type-name

**编译期与运行期共用的规范类型名** `[DONE]`

`TypeInfo.name` 和 `RuntimeTypeInfo.name()` 对同一类型返回相同的字符串。不同类型可以同名，判等见 [`ffi-type-key`](09-layout-and-ffi.md#ffi-type-key) 与 [`reflect-identity`](#reflect-identity)。先展开[透明别名](02-types-and-conversions.md#type-alias-using)，再按以下规则递归拼写。参数和分量列表均用逗号和一个空格分隔。

- [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved) 中列为“基础与核心类型”的名称省略模块前缀。[复合类型](02-types-and-conversions.md#type-builtin-compound)保留构造形式及引用、指针的只读修饰。指针或引用的 `*`、`&` 紧接目标类型或 `const`，`const` 与目标类型之间一个空格。
- [函数类型](09-layout-and-ffi.md#ffi-abi)写 `func(...) -> R` 或 `func_ptr(...) -> R`，括号紧跟关键字，括号内侧无空格，按形参类型顺序列出，C 变参在末尾另列 `...`。取消尾逗号，`->` 两侧各一个空格。非 Ink ABI 在 `func` 前加 `#[abi("名称")]` 和一个空格，取实际 ABI 名称。例如 `func_ptr(i32,) -> i32` 的名称为 `func_ptr(i32) -> i32`，C 变参例为 `#[abi("C")] func(i32, ...) -> void`。
- 其他具名类型从[定义模块路径](01-basic-concepts.md#basic-module-path)起，用 `.` 依次连接外层宿主和声明自身的展开名，如 `m.Outer[i32].Inner`。
- 匿名 `extend` 所在的路径段写代入实参后的规范目标类型。目标与扩展同模块时只省略目标最外层重复的定义模块前缀，目标内的实参仍按完整规则拼写，不再给这层重复追加扩展实参。模块 `m` 的 `extend Box` 中，方法 `make` 内声明的 `Local` 写 `m.Box.make.Local`。当目标分别为本模块的 `Box[i32]` 和另一模块的 `p.Box[i32]` 时，这两条路径分别为 `m.Box[i32].make.Local`、`m.p.Box[i32].make.Local`。
- 每层泛型实例在名称后用 `[...]` 列出[规范实参](07-generics.md#gen-packs-and-value-params)，包按序展开。类型实参使用规范类型名。值实参按下表递归拼写定型后的值。例如 `array[i32, 1 + 2]` 的名称为 `"array[i32, 3]"`。
- 匿名闭包在所属路径中写作 `<lambda#N>`，`N` 为[声明路径](09-layout-and-ffi.md#ffi-type-key)中该 `lambda` 关键字的原始 Token 序号。例如 `m.make.<lambda#23>`。序号不保证跨源码版本稳定。

| 值 | 拼写 |
| --- | --- |
| 整数、布尔值 | 沿用[标量文本格式](../std/formatting.md#文本格式化) |
| `char`、`string` | 分别用单引号、双引号包围。按标量依次输出，反斜杠和当前定界引号前加 `\`，`U+0000`–`U+001F`、`U+007F`–`U+009F` 用[转义](../Ink-Lexical-Rules.md#82-转义形式总表) `\xHH`（两位大写十六进制），其余原样输出 |
| `type` | 所表示类型的规范类型名 |
| 标量枚举 | 规范枚举类型名后用圆括号写出按[定型类型](02-types-and-conversions.md#type-enum-discriminant)格式化的整数判别值，如 `m.E(-1)` |
| 元组、数组 | 分别用 `(...)`、`[...]` 按下标列出元素，单元素元组在元素后加逗号，如 `(1,)` |
| 结构体 | 规范类型名后用 `{...}` 按[展开后的声明顺序](08-comptime-and-metaprog.md#meta-expand-order)列出实例字段值，如 `m.Point{1, 2}` |

例如，模块 `m` 声明 `template[T: type] #[reflect] public struct Box { public var v: T; }`。若 `I` 是 `i32` 的透明别名，`typeInfo(m.Box[I]).name` 与运行期的 `runtimeTypeInfo(m.Box[i32]).name()` 均为 `"m.Box[i32]"`。同模块声明 `template[S: string] struct Label {}` 后，`Label["a,b"]` 与 `Label["a\x2Cb"]` 的规范类型名均为 `m.Label["a,b"]`。

**名称长度**。编译期查询要生成含 `name` 的 `TypeInfo` 或为运行期生成反射元数据时，先核算完整拼写的 UTF-8 字节数。超过[目标字符串长度上限](09-layout-and-ffi.md#layout-pointer-abi)或已公开的实现名称预算，分别在需要名称的查询处或反射声明处报编译错误。恰好达到上限允许。不得先展开再检测，也不截断或以回引缩写代替。仅生成[类型键](09-layout-and-ffi.md#ffi-type-key)不要求名称可表示。

### meta-reflect-comptime

**编译期反射 `typeInfo(T)` 完整 API 与跨模块可见性** `[DONE]`

`typeInfo(T)` 返回完整的编译期结构元数据，包括普通声明中可按 [`isPublic`](08-comptime-and-metaprog.md#meta-decorator-views) 过滤的私有成员。动态成员访问和跨模块权限见 [`meta-quote-hygiene`](08-comptime-and-metaprog.md#meta-quote-hygiene)。下列 `std.builtin` API 省略内建方法体。用户声明仍须满足 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context)。

下文以 `T` 的取值描述 [`optional[T]`](../std/optional.md#可选值) 字段和查询的有值结果。这类字段不适用时无值，例如 `typeInfo(optional[type]).elemType.hasValue()` 为 `false`。

| `TypeInfo` 字段 | 取值 |
| --- | --- |
| `selfType`、`name` | 目标类型自身与[规范类型名](#reflect-type-name) |
| `kind`、`isComptimeOnly` | [类型种类](#reflect-type-kind)和[是否仅限编译期](08-comptime-and-metaprog.md#ct-only-types) |
| `size`、`align` | 目标 ABI 字节尺寸与对齐。`Opaque`、`Interface`、`IsComptimeOnly` 类型和 `void` 均无值 |
| `isUnmanaged`、`isMovable` | 分别按 [`isUnmanaged(T)`](03-memory-and-ownership.md#mem-unmanaged-def) 和 [`isMovable(T)`](03-memory-and-ownership.md#mem-raii-move) 判定 |
| `isFinal`、`isPacked` | 与 [`TypeDeclInfo`](08-comptime-and-metaprog.md#meta-decorator-views) 共用。前者表示 `class` 标注了 `#[final]`，其余类型为 `false`。后者表示 `struct` 或 `union` 标注了 `#[packed]` |
| `hasInteriorMut` | 按 [`place-const-value`](03-memory-and-ownership.md#place-const-value) 判定直接及递归的内部可变性 |
| `baseType` | `class` 的直接基类，没有直接基类时无值 |
| `elemType`、`arrayLen`、`tupleElems` | `array`、`slice`、`mut_slice`、`*T`、`*const T`、`&T` 和 `&const T` 的单层内层类型，`array[T, N]` 的长度 `N`，以及元组的分量类型列表 |
| `directInterfaces`、`allInterfaces` | [`reflect-interfaces`](#reflect-interfaces) |
| `fields`、`staticFields`、`methods` | [`meta-reflect-members`](#meta-reflect-members) |
| `tagType`、`tagStorageType`、`variants` | [`reflect-enum`](#reflect-enum)，`variants` 列出全部枚举变体 |
| `funcParams`、`funcRet`、`funcAbi`、`isFuncPtr`、`isCVariadic` | [`meta-reflect-signature`](#meta-reflect-signature) |
| `codeKind`、`attrs` | `Code[Kind]` 的语法槽位种类、类型主定义上的[属性清单](#meta-reflect-attribute) |

```ink-signature
public struct TypeInfo {
    public const selfType: type;
    public const kind: TypeKind;
    public const name: string;
    public const size: optional[usize];
    public const align: optional[usize];
    public const isComptimeOnly: bool;
    public const isUnmanaged: bool;
    public const isMovable: bool;
    public const isFinal: bool;
    public const isPacked: bool;
    public const hasInteriorMut: bool;
    public const baseType: optional[type];
    public const elemType: optional[type];
    public const arrayLen: optional[usize];
    public const directInterfaces: slice[type];
    public const allInterfaces: slice[type];
    public const fields: slice[FieldInfo];
    public const staticFields: slice[FieldInfo];
    public const methods: slice[MethodInfo];
    public const tupleElems: slice[type];
    public const tagType: optional[type];
    public const tagStorageType: optional[type];
    public const variants: slice[VariantInfo];
    public const funcParams: slice[type];
    public const funcRet: optional[type];
    public const funcAbi: optional[string];
    public const isFuncPtr: bool;
    public const isCVariadic: bool;
    public const codeKind: optional[CodeKind];
    public const attrs: slice[AttrInfo];
}

public struct VariantInfo {
    public const name: string;
    public const discriminant: DiscriminantValue;
    public const attrs: slice[AttrInfo];
}

public struct DiscriminantValue {
    public const isSigned: bool;
    public const signedVal: i64;
    public const unsignedVal: u64;
}
```

下例对比运行期枚举与纯编译期类型。后两项的 `isComptimeOnly` 均为 `true`，`size` 和 `align` 均无值。

| 查询示例 | `kind` | 结果 |
| --- | --- | --- |
| `typeInfo(TypeKind)` | `TypeKind.Enum` | `isComptimeOnly` 为 `false`，`tagStorageType` 按[枚举布局](09-layout-and-ffi.md#layout-enum-tag)为 `u8` |
| `typeInfo(MetaTarget)` | `TypeKind.Enum` | `variants.len()` 为 `29`，包括[通配目标](08-comptime-and-metaprog.md#attr-meta-enums)。`tagType` 为 `i64`，`tagStorageType` 无值 |
| `typeInfo(TypeAugment)` | `TypeKind.Struct` | `fields.len()` 为 `3`。[装饰器输出结构](08-comptime-and-metaprog.md#meta-decorator-views)的 `bases`、`members`、`topLevel` 三个字段的 `offset` 均无值 |

#### meta-reflect-decl-identity

**带声明身份的编译期反射记录**

下列六种 `std.builtin` 记录的值由编译器在[反射查询](#meta-reflect-comptime)、[`declShape`](08-comptime-and-metaprog.md#meta-expand-order) 或提供[装饰器视图](08-comptime-and-metaprog.md#meta-decorator-views)时产生。记录携带原声明身份，以及适用的宿主和实例身份。[`typeInfo(T).fields`](#meta-reflect-members) 不列出隐藏身份。

| 所表示的声明 | 查询结果 | 声明骨架 |
| --- | --- | --- |
| 字段 | `FieldInfo` | `FieldDeclInfo` |
| 方法 | `MethodInfo` | `FuncDeclInfo`，也可描述非成员函数 |
| 枚举变体 | `VariantInfo` | `VariantDeclInfo` |

- 禁止用户直接构造这些类型，不合成[逐字段构造器](04-calls-and-lifecycle.md#init-default-synth)。用位置或命名实参重填公开字段，即使与某条真实记录完全相同，也在检查构造表达式时报编译错误。通过别名、泛型代入、堆分配或原地构造使用同一判定。
- 可以查询、读取公开字段和复制已有记录。[`T(existing)` 的同型直接初始化](04-calls-and-lifecycle.md#init-syntax-scope)、传参、返回、嵌入其他值及跨包恢复均保留原身份。按身份和按名称访问的区别见 [`meta-quote-hygiene`](08-comptime-and-metaprog.md#meta-quote-hygiene)。
- 限制只针对表中类型。其他视图或[装饰器输出](08-comptime-and-metaprog.md#meta-decorator-views)包含此类记录时，成员沿用已有值。[`AttrInfo` 的隐藏用户数据](#meta-reflect-attribute)和[运行期反射句柄](#reflect-runtime)各按其自身规则处理。

```ink
struct S { var x: i32; }

func readX(s: &const S) -> i32 {
    comptime const f = typeInfo(S).fields[0];
    comptime const copy = FieldInfo(f);
    // 即使不使用构造结果，下行也在构造检查时报错
    // comptime const fake = FieldInfo(f.name, f.fieldType, f.ownerType, f.offset, f.isPublic, f.isConst, f.isStatic, f.isComptime, f.isMutable, f.hasDefault, f.attrs);
    return s.$#(copy);
}
```

#### meta-reflect-members

**字段与方法清单**

- `TypeInfo.fields` 只列实例字段。`struct` 和 `union` 按[展开后的声明顺序](08-comptime-and-metaprog.md#meta-expand-order)列出。`class` 从根基类到查询类型逐层列出全部实例字段，每层沿用该顺序。`enum` 的结果为空切片。
- `TypeInfo.staticFields` 按[展开后的声明顺序](08-comptime-and-metaprog.md#meta-expand-order)只列当前 `struct`、`class`、`union` 或 `enum` 的主定义直接声明的静态字段，含 `static comptime const`。查询基类的静态字段时，沿 [`baseType`](#meta-reflect-comptime) 逐层查询。
- `TypeInfo.methods` 列出主定义与继承链上的[方法条目](#meta-reflect-signature)。不列入隐式合成的默认 `__construct__`、`__copy__`、`__assign__`、`__move_assign__`、`__deinit__` 以及 [`extend` 方法](06-oop-and-interfaces.md#extend-methods)。显式声明的移动赋值方法仍有条目，使用限制见 [`mem-move-assign`](03-memory-and-ownership.md#mem-move-assign)。
- [编译期反射与装饰器结构体](01-basic-concepts.md#basic-prelude-reserved)按上述规则列出声明的字段和方法。
- [`slice`、`mut_slice`、`string`](02-types-and-conversions.md#type-builtin-representation) 的 `fields` 为空，`methods` 只列出主定义显式声明的 Ink 方法。例如 `typeInfo(slice[i32]).methods` 包含[主定义的 `len` 和 `asPtr`](../std/builtin.md#切片)，不含内置的 `fromRawParts` 或核心包扩展 [`getUnchecked`](../std/core.md#无检查借用)。这些类型的声明骨架查询见 [`declShape`](08-comptime-and-metaprog.md#meta-expand-order)。

例如，给定 `class B { public static const k: i32 = 1; var x: i32 = 0; }` 和 `class D : B { var y: i32 = 0; }`，`typeInfo(D).fields` 依次列出 `x`、`y`。虽然可以[通过 `D.k` 访问静态字段](06-oop-and-interfaces.md#class-inherit-vdispatch)，`typeInfo(D).staticFields` 仍为空，`k` 列在 `typeInfo(B).staticFields` 中。

对 `#[reflect] union U { var b: u8; var a: i32; }`，两个字段的[偏移](03-memory-and-ownership.md#mem-union-pod)均为零。`typeInfo(U).fields` 和 [`runtimeTypeInfo(U).fields()`](#reflect-runtime-lookup) 均先列出 `b`，再列出 `a`。

`TypeInfo.methods` 和 [`RuntimeTypeInfo.methods()`](#reflect-runtime-lookup) 共用以下排列规则。每个主定义内按[展开后的声明顺序](08-comptime-and-metaprog.md#meta-expand-order)遍历直接声明的方法，独立重载分别列项。

1. 查询 `class` 时，从根基类到查询类型逐层遍历主定义。类虚方法保留首次声明的位置，条目取查询类型的[有效声明](06-oop-and-interfaces.md#class-inherit-vdispatch)。各层显式声明的 [`__construct__` 和 `__init__`](04-calls-and-lifecycle.md#init-syntax-scope) 分别列项。其余类型在这一步只遍历自身的主定义。
2. 再按 [`TypeInfo.allInterfaces`](#reflect-interfaces) 的顺序遍历各接口的主定义。查询 `interface` 时纳入全部父接口方法，按 [`iface-disambig`](06-oop-and-interfaces.md#iface-disambig) 的声明身份首次出现的位置列项。查询 `struct`、`class`、`enum` 或 `union` 时只追加实际继承的接口默认方法。

每个条目的签名、标记、`attrs` 和运行期 Tag 均取自该条目表示的声明。共享实现的条目不汇集来源接口的属性。

`FieldInfo.ownerType` 为实际声明字段的类型，继承字段指向对应基类。`offset` 是实例字段的字节偏移，[`union` 的偏移](03-memory-and-ownership.md#mem-union-pod)按其存储规则确定。静态字段或宿主无目标 ABI 布局时无值。`isComptime` 对 `static comptime const` 字段为 `true`。`isMutable` 和 `RuntimeFieldInfo.isMutable()` 表示实例字段标有 [`#[mutable]`](03-memory-and-ownership.md#place-const-value)。

```ink-signature
public struct FieldInfo {
    public const name: string;
    public const fieldType: type;
    public const ownerType: type;
    public const offset: optional[usize];
    public const isPublic: bool;
    public const isConst: bool;
    public const isStatic: bool;
    public const isComptime: bool;
    public const isMutable: bool;
    public const hasDefault: bool;
    public const attrs: slice[AttrInfo];
}
```

#### meta-reflect-attribute

**属性实参与已求值记录的借用**

`attrs` 按挂载顺序列出全部已绑定的属性，包括[声明骨架](08-comptime-and-metaprog.md#meta-decorator-views)中尚未求值的项。各实例有独立的视图，实例化结果不回填定义点骨架。

- `AttrInfo.name` 与 `RuntimeTagInfo.name()` 均取解析后的声明短名，内置项用登记名。不给名称添加模块前缀、导入别名或具体模板实参。例如 `m.Mark` 改名为 `Alias` 后挂载 `#[Alias[i32](1)]`，两者都返回 `"Mark"`。`isEvaluated` 表示本次挂载是否已按 [`attr-model`](08-comptime-and-metaprog.md#attr-model) 完成编译期求值。
- 内置属性的 `attrType` 无值，`retention` 均为 `AttrRetention.Comptime`，包括 `#[reflect]`。
- 自定义属性的 `retention` 取自[属性声明](08-comptime-and-metaprog.md#attr-meta-enums)。`attrType` 为已确定的具体[记录类型](08-comptime-and-metaprog.md#attr-runtime-tag)，即使实参仍待求值也保留该类型。记录类型尚未确定时无值。

`rawArgs` 对自定义属性和 `isEvaluated = false` 的属性均为空切片。已求值的内置属性按形参顺序列出补齐默认值后的标准化实参文本，变长部分保留书写顺序，无参时为空切片。

| 实参 | 文本与示例 |
| --- | --- |
| 裸标识符 | 取规范名，如 `#[allow(unused)]` 得到 `["unused"]` |
| 字符串 | 取字符串内容。`#[abi("C")]` 得到 `["C"]`，`#[inline]` 与 `#[inline("hint")]` 均得到 `["hint"]`，`#[deprecated]` 得到 `[""]` |
| [链接符号名](08-comptime-and-metaprog.md#attr-model) | `#[linkImport]` 得到 `[]`，`#[linkImport("read")]` 得到 `["read"]` |
| 整数 | 取求值结果的十进制文本，无前导零，仅负数带负号。如 `#[init(priority = -10)]` 得到 `["-10"]` |
| 类型 | 取[透明别名](02-types-and-conversions.md#type-alias-using)展开后的内置整数类型名，如 `#[tag(usize)]` 得到 `["usize"]` |

例如，设目标支持 8 字节对齐。`template[N: usize] #[align(N)] struct S {}` 的定义点骨架中，`attrs[0].isEvaluated` 为 `false`，`rawArgs` 为空。`typeInfo(S[8]).attrs[0]` 的 `isEvaluated` 为 `true`，`rawArgs` 与 `#[align(1 << 3)]` 的结果相同，均为 `["8"]`。

```ink-signature
public struct AttrInfo {
    public const name: string;
    public const attrType: optional[type];
    public const retention: AttrRetention;
    public const isEvaluated: bool;
    public const rawArgs: slice[string];

    template[T: type]
    public comptime func asRecord(&const self) -> *const T;
}
```

除上述公开字段外，每个 `AttrInfo` 还携带一份可为空的用户数据。

- 反射得到的 `AttrInfo` 仅在自定义属性已求值时携带本次挂载的记录，记录已补齐默认值。内置属性和未求值的属性均无用户数据。
- 复制 `AttrInfo` 保留对同一份用户数据的引用。用五个公开字段调用[合成构造器](04-calls-and-lifecycle.md#init-default-synth)时，用户数据默认为空。即使 `isEvaluated` 为 `true`，也不会按 `attrType` 构造记录或查找其他挂载。

`AttrInfo.asRecord[T]()` 要求 `T` 是[合法指针目标](02-types-and-conversions.md#type-builtin-compound)。当前对象携带的记录类型与 `T` 精确相同时，返回指向该记录的只读指针。用户数据为空或类型不匹配时返回 `nullptr`。查询不触发求值，不转换、拷贝或移出记录，对记录及其字段没有额外的拷贝或移动要求。

记录由编译器随该份元数据持有。指针在访问该元数据的编译期求值期间有效，可在调用方解引用，临时 `AttrInfo` 销毁不影响记录。借用不延长字段所指对象的寿命。即使属性保留到运行期，记录及其子对象的编译期地址也不能物化。读取出的值仍按 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize) 检查，运行期查询见 [`reflect-runtime-lookup`](#reflect-runtime-lookup)。

```ink
attribute[target = MetaTarget.Struct] Table(name: string, version: i32 = 1);
#[Table("players")]
struct Player {}

comptime {
    const a = typeInfo(Player).attrs[0];
    const b = a;
    const c = AttrInfo(a.name, a.attrType, a.retention, a.isEvaluated, a.rawArgs);
    const p = b.asRecord[Table]() orelse compileError("missing Table");
    if (p->name != "players" || p->version != 1) { compileError("unexpected Table"); }
    if (c.asRecord[Table]() != nullptr) { compileError("unexpected record"); }
}
```

#### meta-reflect-signature

**函数与方法的签名反射**

`TypeInfo.funcParams` 和 `funcRet` 分别为 `Func` 或 `Closure` 的参数类型列表和返回类型。

对[异步声明](11-coroutines-and-async.md#async-declaration)和[生成器](11-coroutines-and-async.md#async-generators)，`TypeInfo.funcRet`、[`FuncDeclInfo.resolvedRetType`](08-comptime-and-metaprog.md#meta-decorator-views)、`FuncInfo.retType` 与 `MethodInfo.retType` 均按调用者看到的签名取值，沿用各字段的可用条件。例如，声明返回 `Task[i32]` 或 `AsyncGenerator[i32]` 时，各项有值的结果分别为 `Task[i32]` 或 `AsyncGenerator[i32]`。体内 `return` 和 `yield` 的期望类型不另作签名字段。

- `TypeInfo.funcAbi`、`FuncDeclInfo.abi`、`FuncInfo.abi` 和 `MethodInfo.abi` 记录非 Ink [`#[abi(...)]`](08-comptime-and-metaprog.md#attr-model) 名称（方法仅限静态方法）。采用 Ink ABI 时均无值，包括 `func_ptr` 的 `funcAbi`。非函数类型的 `funcAbi` 也无值。
- `TypeInfo.isFuncPtr` 对 `func_ptr` 和非 Ink ABI 的 `func` 为 `true`，其余为 `false`。该字段按[函数类型身份](09-layout-and-ffi.md#ffi-abi)判定，与能否物化无关。例如 `func_ptr(type) -> type` 和 `#[abi("C")] func() -> void` 为 `true`，`func() -> void`、`optional[func_ptr() -> void]` 和无捕获匿名闭包均为 `false`。
- `isCVariadic` 表示带 [C ABI 尾部 `...`](09-layout-and-ffi.md#ffi-c-variadic) 的函数，对 `TypeInfo` 只适用于 `Func`。

`TemplateParamInfo.isTypeParam` 对 `T: type` 为 `true`，对值参数为 `false`。`valueType` 仅对类型非依赖的值参数返回其声明类型，否则无值。`isPack` 标识参数包。

```ink-signature
public struct TemplateParamInfo {
    public const name: string;
    public const isTypeParam: bool;
    public const valueType: optional[type];
    public const isPack: bool;
    public const hasDefault: bool;
}

public struct ParamInfo {
    public const name: string;
    public const paramType: optional[type];
    public const isPack: bool;
    public const isForward: bool;
    public const hasDefault: bool;
}

public struct FuncInfo {
    public const name: string;
    public const selfParam: optional[ParamInfo];
    public const params: slice[ParamInfo];
    public const retType: type;
    public const isPublic: bool;
    public const isStatic: bool;
    public const isComptime: bool;
    public const isGeneric: bool;
    public const isAbstract: bool;
    public const isVirtual: bool;
    public const isOverride: bool;
    public const isFinal: bool;
    public const isNoreturn: bool;
    public const hasBody: bool;
    public const abi: optional[string];
    public const isCVariadic: bool;
    public const templateParams: slice[TemplateParamInfo];
    public const attrs: slice[AttrInfo];
}

public struct MethodInfo {
    public const sourceInterface: optional[type];
    public const name: string;
    public const selfParam: optional[ParamInfo];
    public const params: slice[ParamInfo];
    public const retType: optional[type];
    public const isPublic: bool;
    public const isStatic: bool;
    public const isComptime: bool;
    public const isGeneric: bool;
    public const isAbstract: bool;
    public const hasBody: bool;
    public const isVirtual: bool;
    public const isOverride: bool;
    public const isFinal: bool;
    public const isNoreturn: bool;
    public const abi: optional[string];
    public const templateParams: slice[TemplateParamInfo];
    public const attrs: slice[AttrInfo];
}
```

[`FuncDeclInfo`](08-comptime-and-metaprog.md#meta-decorator-views)、`FuncInfo`、`MethodInfo` 的 `params` 均不含接收者。`selfParam` 单列实例方法接收者，无接收者时无值。例如，[`__construct__` 和 `__init__`](04-calls-and-lifecycle.md#init-syntax-scope) 的 `FuncInfo` 与 `MethodInfo` 均有 `selfParam`，`isStatic` 为 `false`，`retType` 为 `void`。`__init__` 的 `params` 为空。

实例方法的 `name` 在声明骨架、编译期和运行期反射中均取方法标识符的展开名，忽略 `InstanceMethodName` 中的接口限定部分。`MethodInfo.sourceInterface` 对接口方法（含采纳的默认方法）取直接声明它的接口，对[显式接口实现](06-oop-and-interfaces.md#iface-class-ref-self)取限定的具体接口，其他方法无值。例如 `func A.f` 的名称为 `"f"`，来源为 `A`。

`FuncInfo` 与 `MethodInfo` 共用 `ParamInfo`。接收者类型可以是 `T`、`&T`、`&const T`、`&I` 或 `&const I`。`paramType` 保留声明中的 `&T` 或 `&const T`。对 [`forward`](04-calls-and-lifecycle.md#call-param-forward) 形参，记录代入后的非引用类型 `P`，不把调用点选定的物理传递模式写入类型。

- `FuncInfo` 在[静态校验](08-comptime-and-metaprog.md#meta-expand-order)时描述具体函数实例。`retType` 已解析，`params` 中每一项的 `paramType` 均有值。若有接收者，`selfParam` 中的 `paramType` 也有值。
- `MethodInfo` 描述已代入宿主实参的方法。查询宿主类型不会实例化方法自身的泛型模板。`paramType` 和 `retType` 仅在所表示的类型仍依赖未代入的方法模板实参或尚未确定的 `forward` 传递模式时无值，见 [`gen-member-instantiation`](07-generics.md#gen-member-instantiation)。

`FuncInfo.params` 和 `MethodInfo.params` 中长度已知的[形参包](07-generics.md#gen-packs-and-value-params)在原位置按包序展开，空包不占项，包后形参保留。展开项沿用原形参名和 `isForward`，`isPack` 为 `true`，`hasDefault` 为 `false`。长度尚未确定的包保留一个 `isPack = true`、`paramType` 无值的条目。普通形参的 `isPack` 为 `false`。[C 变参](09-layout-and-ffi.md#ffi-c-variadic)的裸 `...` 不占形参项。

例如 `template[Ts: type...] func f(args: Ts..., flag: bool = false) -> void {}` 在 `Ts` 为 `i32, bool` 时，`FuncInfo.params` 依次为 `args`、`args`、`flag`，类型分别为 `i32`、`bool`、`bool`。空包时只剩 `flag`。

对函数或方法，[`DeclInfo`、`FuncDeclInfo`](08-comptime-and-metaprog.md#meta-decorator-views)、`FuncInfo` 和 `MethodInfo` 的 `isComptime` 当且仅当所表示的声明显式标注 `comptime` 时为 `true`。实例能否在运行期调用见 [`ct-only-types`](08-comptime-and-metaprog.md#ct-only-types)。

例如，对 `template[T: type] struct Box { var v: T; func ping(&const self) -> void {} }`，`typeInfo(Box[type]).methods[0].isComptime` 与 `typeInfo(Box[i32]).methods[0].isComptime` 均为 `false`。前一个 `ping` 受宿主类型限制，只能在编译期调用。

`FuncDeclInfo`、`FuncInfo` 和 `MethodInfo` 用 `isAbstract` 标识接口抽象方法，用 `hasBody` 标识是否有函数体，`isOverride` 表示该声明是否标注 [`#[override]`](06-oop-and-interfaces.md#class-inherit-vdispatch)。条目选择见 [`meta-reflect-members`](#meta-reflect-members)。

| 情形 | `isAbstract` | `hasBody` |
| --- | --- | --- |
| 普通带体函数或方法、提供或继承了默认体的接口方法 | `false` | `true` |
| 接口抽象方法，含重新抽象的方法 | `true` | `false` |
| 顶层无体导入函数（仅 `FuncDeclInfo`、`FuncInfo`） | `false` | `false` |

- 结构展开期的 `FuncDeclInfo.isVirtual` 只看当前声明。接口方法、`class` 的 `__deinit__` 和标注 `#[virtual]` 的方法为 `true`，其余为 `false`。仅有 `#[override]` 时，需在语义检查后区分覆写基类虚方法与替换接口默认体。
- 语义检查后的 `FuncInfo.isVirtual`、`MethodInfo.isVirtual` 及运行期的 `RuntimeMethodInfo.isVirtual()` 按实际分派方式判断。接口上的方法、[类虚方法及其覆写](06-oop-and-interfaces.md#class-inherit-vdispatch)、[类虚析构](04-calls-and-lifecycle.md#drop-raii-aggregate)为 `true`。实现类型上的[非虚实现及采纳的默认方法](06-oop-and-interfaces.md#iface-class-ref-self)为 `false`。

---

## 2. 运行期反射

### reflect-runtime

**`#[reflect]` 运行期反射与只读查询 API** `[DONE]`

`#[reflect]` 的合法目标见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)。用于运行期属性时，反射对象是同名 Tag 记录类型。

泛型声明标注 `#[reflect]` 后，按实例自身的 [`IsComptimeOnly`](08-comptime-and-metaprog.md#ct-only-types) 判定是否生成元数据。每个运行期实例生成一份静态反射元数据。纯编译期实例合法，支持 [`typeInfo(T)`](#meta-reflect-comptime) 查询，不生成运行期反射元数据。纯编译期模板实参也可用于运行期实例，见 [`iface-class-ref-self`](06-oop-and-interfaces.md#iface-class-ref-self) 中的 `ITag[FieldInfo]`。

[类虚表和接口表](09-layout-and-ffi.md#layout-pointer-abi)的 `rtti_ptr` 在实现类型 `T` 标注了 `#[reflect]` 时指向 `T` 的反射元数据，否则为 `nullptr`。

未标注且未被用户物化引用的普通类型，以及[仅保留在编译期的属性](08-comptime-and-metaprog.md#attr-meta-enums)，没有自身的运行期字段、方法和 Tag 反射表。这不影响[多态操作](09-layout-and-ffi.md#layout-type-desc)。运行期 Tag 可由装饰器或编译期代码独立收集并物化到用户静态表，无需 `#[reflect]`。

**反射查询原语**的归属见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)。

- `runtimeTypeInfo(T) -> RuntimeTypeInfo` 要求具体类型或已实例化接口 `T` 标有 `#[reflect]` 且具有运行期反射元数据，否则报编译错误。它返回静态只读元数据句柄。编译期只允许传递、判等或物化该句柄，查询结构使用 `typeInfo(T)`。例如 `typeInfo(i32).kind` 为 `TypeKind.Int`，但 `runtimeTypeInfo(i32)` 仍报编译错误。
- `runtimeTypeOf(obj) -> optional[RuntimeTypeInfo]`、`runtimeSizeOf(obj) -> usize`、`runtimeAlignOf(obj) -> usize` 仅限运行期，接受多态 `class` 值、引用、指针或接口存在类型（含只读形态）。指针须[可解引用](03-memory-and-ownership.md#escape-ub-contract)，例如可用 [`runtimeTypeOf(checkCast[*Base](p))`](02-types-and-conversions.md#conv-checkcast) 显式检查 `p: *Base` 非空。
- 三项动态查询都以当前实现类型为准。`class` 取查询时的动态类型，构造和析构期间分别按 [`init-complete`](04-calls-and-lifecycle.md#init-complete) 和 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate) 判定。接口视图按 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism) 确定实现类型。
- 当前实现类型标有 `#[reflect]` 时，`runtimeTypeOf` 返回含该类型反射句柄的结果，否则无值。`runtimeSizeOf` 和 `runtimeAlignOf` 分别返回该类型的尺寸和对齐，无需 `#[reflect]`。多态对象回收前取得尺寸、对齐和数据地址的时机见 [`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete)。

例如，声明 `template[T: type] #[reflect] struct Box { const value: T; }` 后，`runtimeTypeInfo(Box[i32])` 返回句柄。`typeInfo(Box[type]).isComptimeOnly` 为 `true`，即使在编译期调用 `runtimeTypeInfo(Box[type])` 也报编译错误。

以下是 `std.builtin` 运行期内建 API 摘要，省略内建方法体。反射句柄为只读的运行期类型，无堆分配，只能通过上述原语与查询方法获取，禁止直接构造。

| 判定 | 规则 |
| --- | --- |
| `RuntimeTypeInfo.name()` | [`reflect-type-name`](#reflect-type-name) |
| 成员清单、同名查找、Tag 查询 | [`reflect-runtime-lookup`](#reflect-runtime-lookup) |
| 字段偏移、指针访问与可写性 | [`reflect-runtime-field`](#reflect-runtime-field) |
| 句柄判等、枚举判别值、接口列表 | [`reflect-identity`](#reflect-identity)、[`reflect-enum`](#reflect-enum)、[`reflect-interfaces`](#reflect-interfaces) |

```ink-signature
public struct RuntimeTypeInfo {
    public func name(&const self) -> string;
    public func kind(&const self) -> TypeKind;
    public func size(&const self) -> usize;
    public func align(&const self) -> usize;
    public func baseType(&const self) -> optional[RuntimeTypeInfo];
    public func directInterfaces(&const self) -> slice[RuntimeTypeInfo];
    public func allInterfaces(&const self) -> slice[RuntimeTypeInfo];
    public func fields(&const self) -> slice[RuntimeFieldInfo];
    public func methods(&const self) -> slice[RuntimeMethodInfo];
    public func tagStorageIsSigned(&const self) -> optional[bool];
    public func variants(&const self) -> slice[RuntimeVariantInfo];
    public func tags(&const self) -> slice[RuntimeTagInfo];

    public func findField(&const self, name: &const string) -> optional[RuntimeFieldInfo];
    public func findMethod(&const self, name: &const string) -> optional[RuntimeMethodInfo];
    template[I: type]
    public func findMethod(&const self, name: &const string) -> optional[RuntimeMethodInfo];
    template[T: type]
    public func findTag(&const self) -> *const T;
}

public struct RuntimeFieldInfo {
    public func name(&const self) -> string;
    public func offset(&const self) -> usize;
    public func size(&const self) -> usize;
    public func align(&const self) -> usize;
    public func fieldType(&const self) -> optional[RuntimeTypeInfo];
    public func isPublic(&const self) -> bool;
    public func isConst(&const self) -> bool;
    public func isMutable(&const self) -> bool;
    public func isPacked(&const self) -> bool;
    public func isRef(&const self) -> bool;
    public func tags(&const self) -> slice[RuntimeTagInfo];

    template[T: type]
    public func findTag(&const self) -> *const T;

    template[T: type]
    public func getPtr(&const self, obj: *const u8) -> *const T;
    template[T: type]
    public func getMutPtr(&const self, obj: *u8) -> *T;

    public func rawPtrConst(&const self, obj: *const u8) -> *const u8;
    public func rawPtrMut(&const self, obj: *u8) -> *u8;
}

public struct RuntimeMethodInfo {
    public func sourceInterface(&const self) -> optional[RuntimeTypeInfo];
    public func name(&const self) -> string;
    public func isPublic(&const self) -> bool;
    public func isStatic(&const self) -> bool;
    public func isVirtual(&const self) -> bool;
    public func paramCount(&const self) -> usize;
    public func tags(&const self) -> slice[RuntimeTagInfo];

    template[T: type]
    public func findTag(&const self) -> *const T;
}

public struct RuntimeVariantInfo {
    public func name(&const self) -> string;
    public func isSigned(&const self) -> bool;
    public func signedVal(&const self) -> i64;
    public func unsignedVal(&const self) -> u64;
    public func tags(&const self) -> slice[RuntimeTagInfo];

    template[T: type]
    public func findTag(&const self) -> *const T;
}

public struct RuntimeTagInfo {
    public func name(&const self) -> string;
    public func tagType(&const self) -> optional[RuntimeTypeInfo];
    public func rawData(&const self) -> *const u8;

    template[T: type]
    public func asPtr(&const self) -> *const T;
}
```

#### reflect-runtime-lookup

**类型、成员和 Tag 查询**

`RuntimeTypeInfo` 对接口的 `size()` 与 `align()` 均返回 `0`。`baseType()` 和 `RuntimeFieldInfo.fieldType()` 分别在直接基类和字段类型标有 `#[reflect]` 时返回相应句柄，否则无值。

例如，`Derived` 继承 `Mid`，`Mid` 继承 `Base`。只有 `Derived` 和 `Base` 标有 `#[reflect]`。`runtimeTypeInfo(Derived).baseType().hasValue()` 为 `false`，不会跳过 `Mid` 返回 `Base`。若 `p: *Base` 指向已构造的 `Derived` 对象，[`p is *Mid`](05-expressions-and-flow.md#op-type-test-is) 仍为 `true`。

| 查询 | 返回内容 | 查找时的选择 |
| --- | --- | --- |
| `RuntimeTypeInfo.fields()` | 字段范围和顺序与 [`TypeInfo.fields`](#meta-reflect-members) 相同，即使基类未标 `#[reflect]` 也保留其实例字段 | `findField(name)` 遇到派生类与跨模块基类私有字段同名时，优先返回最派生类字段 |
| `RuntimeTypeInfo.methods()` | 从[方法清单](#meta-reflect-members)中按原顺序只保留非泛型运行期方法 | `findMethod(name)` 返回首个同名方法。`findMethod[I](name)` 只在来源接口为 `I` 的条目中查找首个同名方法。遍历全部重载用 `methods()` |
| `RuntimeTypeInfo.tags()` | 挂载在类型上的 [Runtime Tag](08-comptime-and-metaprog.md#attr-runtime-tag) 清单 | `findTag[T]()` 按声明顺序选取首个匹配项。遍历重复挂载项用 `tags()` |

- `findField` 和 `findMethod` 仅在本次调用内只读借用 `name`，不复制或留存字符串，未命中时无值。`RuntimeMethodInfo.paramCount()` 取[该声明的形参项数](#meta-reflect-signature)。`isVirtual()` 见同一规则。
- `RuntimeMethodInfo.sourceInterface()` 在[来源接口](#meta-reflect-signature)存在且标有 `#[reflect]` 时返回其句柄，否则无值。限定查询的 `I` 须为具体接口，按 [`ffi-type-key`](09-layout-and-ffi.md#ffi-type-key) 匹配，无需标注 `#[reflect]`。
- `RuntimeTagInfo.tagType()` 在 Tag 记录类型标有 `#[reflect]` 时返回相应句柄，否则无值。`findTag[T]()` 和 `RuntimeTagInfo.asPtr[T]()` 均按 [`ffi-type-key`](09-layout-and-ffi.md#ffi-type-key) 精确比较记录类型与 `T`，无需记录类型标注 `#[reflect]`。匹配时返回静态只读指针，无匹配时返回 `nullptr`。
- `RuntimeTagInfo.name()` 见[属性短名](#meta-reflect-attribute)。`rawData()` 返回该次挂载[已物化的记录](08-comptime-and-metaprog.md#attr-runtime-tag)的非空只读首字节指针。空记录同样满足记录类型对齐，寿命与静态元数据相同。匹配时 `tag.rawData()` 等于 [`ptrData(tag.asPtr[T]())`](02-types-and-conversions.md#type-builtin-compound)。该地址指向目标布局下的对象，不能按序列化字节解码，也不能代替[挂载身份](#reflect-identity)。

例如，`Base` 先声明泛型方法 `f`，再声明无参虚方法 `f()`。标有 `#[reflect]` 的派生类 `Derived` 先新增重载 `f(i32)`，再覆写 `f()`。运行期过滤掉泛型方法后，`runtimeTypeInfo(Derived).findMethod("f").value()` 取得 `Derived` 覆写的 `f()` 的句柄，其 `paramCount()` 为 `0`。`typeInfo(Derived).methods` 中对应的虚方法条目也取 `Derived.f()`。

再如，`#[reflect] interface C : A, B {}` 的父接口各声明一个抽象方法 `f`，分别挂载运行期属性 `#[Mark(1)]` 和 `#[Mark(2)]`。令 `c = runtimeTypeInfo(C)`，则 `c.findMethod[A]("f")` 与 `c.findMethod[B]("f")` 分别命中带 `Mark(1)` 与 `Mark(2)` 的条目，`c.findMethod("f")` 命中前者。

#### reflect-runtime-field

**`RuntimeFieldInfo` 的字段地址与类型检查**

`offset()` 给出目标 ABI 下的字段字节偏移。`size()` 返回字段槽的完整字节数，包含字段类型自身的填充，不计宿主在槽外的填充。`align()` 返回字段在声明宿主内的有效对齐，按[宿主布局](09-layout-and-ffi.md#layout-struct-default)、[`#[packed]`](09-layout-and-ffi.md#layout-packed) 和 [`#[align(N)]`](09-layout-and-ffi.md#layout-align) 确定，不随实际地址改变。

`isPacked()` 对 `#[packed]` 宿主的实例字段为 `true`。`isRef()` 标识引用字段，包括 `&T`、`&const T`、`&Interface` 和 `&const Interface`。计算引用字段的尺寸与有效对齐时，以[引用槽的布局](09-layout-and-ffi.md#layout-pointer-abi)为基础。内部可变性见 [`meta-reflect-members`](#meta-reflect-members)。

例如，设目标支持 16 字节对齐，`i32` 的尺寸与对齐均为 4 字节。对 `#[packed]` 结构体中的 `i32` 字段，`align()` 返回 `1`。对普通结构体中的 `#[align(16)] var n: i32;`，`align()` 返回 `16`。两者的 `size()` 均为 `4`。

调用方须保证 `obj` 为[查询宿主](#reflect-identity)的存活实例基址，或为含该宿主基类前缀的兼容派生对象基址。读取须具备读取资格，可写访问还须有相应写权限。`union` 字段的取址和访问另须满足 [`mem-union-pod`](03-memory-and-ownership.md#mem-union-pod)。类型化的 `getPtr`、`getMutPtr` 还要求基址满足查询宿主的布局对齐。违反调用前提属于[运行期未定义行为](03-memory-and-ownership.md#escape-ub-contract)。下文的正常空结果只针对满足前提的调用。

`rawPtrConst` 和 `rawPtrMut` 只按合法字段路径定位字节，不要求宿主基址达到类型化访问的对齐。把返回地址用作另一宿主的基址时重新检查调用前提。例如从打包外层取得偏移 `1` 的 `Inner` 字节地址，若地址不满足 `Inner` 的对齐，即使 `Inner.n` 具有自然对齐的声明布局，也不能把该地址传给 `n` 的 `getMutPtr[i32]`。从 `Derived` 查询的继承字段也不能配合独立的 `Base` 实例使用。

`getPtr[T]` 和 `getMutPtr[T]` 均按 [`ffi-type-key`](09-layout-and-ffi.md#ffi-type-key) 精确比较字段类型与 `T`，即使 `fieldType()` 无值也可核对。若类型不同、`isRef()` 为 `true` 或该字段按 [`layout-packed`](09-layout-and-ffi.md#layout-packed) 判为未对齐，均返回 `nullptr`。例如 `#[packed]` 结构体中 `var tag: u8` 的 `isPacked()` 为 `true`，在合法宿主上 `getPtr[u8]` 仍返回字段地址。

| 方法 | 其余情况 |
| --- | --- |
| `getPtr[T](obj)` | 返回指向该字段的只读指针 |
| `getMutPtr[T](obj)` | `const` 字段返回 `nullptr`，`var` 字段（含 `#[mutable]`）返回可写指针 |

`rawPtrConst(obj)` 和 `rawPtrMut(obj)` 直接按偏移返回字节指针，不检查字段类型。前者返回只读指针。后者对 `const` 字段返回 `nullptr`，对 `var` 字段（含 `#[mutable]`）返回非空可写指针。

#### reflect-identity

**运行期反射句柄的身份**

两个同种句柄相等，当且仅当表中对应行的各项身份信息都相同。查询宿主是执行成员查询的 `RuntimeTypeInfo` 所表示的类型，可能与成员的声明类型不同。各项中的类型按 [`ffi-type-key`](09-layout-and-ffi.md#ffi-type-key) 精确判等。

| 句柄 | 身份信息 |
| --- | --- |
| `RuntimeTypeInfo` | 所表示的类型身份 |
| `RuntimeFieldInfo` | 查询宿主身份、实际声明字段的类型身份、字段名 |
| `RuntimeMethodInfo` | 查询宿主身份、[运行期方法条目](#meta-reflect-members)所表示的声明身份 |
| `RuntimeVariantInfo` | 枚举类型身份和[变体判别值](02-types-and-conversions.md#type-enum-discriminant) |
| `RuntimeTagInfo` | 挂载目标的句柄种类和完整身份、具体属性记录类型身份、在该目标上同类型属性按展开后声明顺序的挂载序号 |

前端将身份信息写入静态元数据。对于同种有效句柄，[`meta_ptr`](09-layout-and-ffi.md#layout-pointer-abi) 相同可直接判等，地址不同则比较完整记录身份，不能只比较模块内表下标或哈希。不同模块为同一条记录生成的句柄也须判等。

对于通过[成员登记检查](01-basic-concepts.md#basic-namespace-single)的运行期方法，方法声明由声明类型身份、方法名和 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 的重载维度区分。显式接口实现还计入[所限定接口的类型身份](#meta-reflect-signature)。

- 在同一宿主上，`findField`、`findMethod` 在有值时所含的句柄与对应列表中命中的条目相等。同名重载对应不同的方法条目。
- 若 `Base` 和 `Derived` 都标有 `#[reflect]`，`Derived` 继承了 `Base.x`，从两者分别查得的 `x` 句柄不相等。同一 `union` 的不同字段即使偏移相同也不相等。
- `tagType()` 无值时，属性记录类型仍有内部身份。同一目标重复挂载两次完全相同的可重复属性，两个 Tag 句柄也不相等。

---

## 3. 枚举与接口的反射

### reflect-enum

**枚举判别值与存储类型的反射** `[DONE]`

对 `TypeKind.Enum`，`TypeInfo.tagType` 返回 [`type-enum-discriminant`](02-types-and-conversions.md#type-enum-discriminant) 的定型类型，`TypeInfo.tagStorageType` 返回 [`layout-enum-tag`](09-layout-and-ffi.md#layout-enum-tag) 的存储类型。没有存储类型时后者无值。其他种类的两个字段均无值。

`RuntimeTypeInfo.tagStorageIsSigned()` 在有判别值存储类型时返回其是否有符号，否则无值。`size()` 始终给出枚举对象的字节数，包括没有判别值存储类型的[空枚举](09-layout-and-ffi.md#layout-enum-tag)。

`DiscriminantValue` 的字段和 `RuntimeVariantInfo` 的同名方法都描述变体的定型判别值。`isSigned` 取决于 `tagType` 的符号性。`signedVal` 和 `unsignedVal` 分别返回该值按 [`conv-cast`](02-types-and-conversions.md#conv-cast) 转换为 `i64` 和 `u64` 的结果，两者均可读取。例如判别值为 `-1` 时，`unsignedVal` 为 `u64.MAX`。

下表假设每个枚举都标有 `#[reflect]`。最后一列查询变体 `A`，空枚举没有可查询的变体。

| 声明 | `tagType` | `tagStorageType` | `tagStorageIsSigned()` | `isSigned()` |
| --- | --- | --- | --- | --- |
| `enum E { case A = 255; }` | `i64` | `u8` | `false` | `true` |
| `#[tag(usize)] enum U { case A; }` | `usize` | `usize` | `false` | `false` |
| `enum Empty {}` | `i64` | 无值 | 无值 | — |
| `#[tag(i16)] enum Reserved {}` | `i16` | `i16` | `true` | — |

`E.A` 的存储字节为 `0xFF`。`cast[i64](E.A)`、`signedVal()` 和 `unsignedVal()` 的数值均为 `255`。

### reflect-interfaces

**直接接口与全部接口** `[DONE]`

`TypeInfo` 的接口字段和 `RuntimeTypeInfo` 的同名方法共用以下规则，运行期另按 `#[reflect]` 过滤。先按 [`meta-expand-order`](08-comptime-and-metaprog.md#meta-expand-order) 展开主定义，再按 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism) 检查接口列表。

- `directInterfaces` 按[展开后的声明顺序](08-comptime-and-metaprog.md#meta-expand-order)列出当前类型直接实现的接口。对 `interface` 列出直接父接口。显式列出的接口即使已从基类继承也保留，只有间接路径的接口不列入。
- `allInterfaces` 还包括从各级基类继承的接口以及所有传递父接口。结果不含查询类型自身。

两表均按[规范类型身份](09-layout-and-ffi.md#ffi-type-key)去重，同一泛型接口的不同具体实例分别保留。直接接口保留首次出现的位置。全部接口按子接口在父接口之前的拓扑顺序排列，按以下方式确定并列项的顺序。

1. 先将当前类型的直接接口按顺序加入队列。若有基类，再沿基类链由近到远追加各级基类的直接接口。按入队顺序遍历队列，将每个接口的直接父接口依次追加到队尾。每个接口只入队一次。
2. 每次从尚未输出且所有子接口均已输出的接口中，选取最早入队的一项。只考虑队列内的继承关系。

运行期分别从排好序的两张表中保留标有 `#[reflect]` 的接口，按原顺序返回其句柄。未标注的接口或基类不截断遍历。查询返回静态只读切片，顺序与[分派用接口索引](09-layout-and-ffi.md#layout-type-desc)的存储顺序无关。

例如 `IB` 和 `IC` 都继承 `IA`，`ID` 按顺序继承 `IB`、`IC`。只有 `ID` 和 `IA` 标有 `#[reflect]`。`Base` 直接实现 `IB`，`Derived` 继承 `Base` 并直接实现 `IC`。另有 `class D : Base, IA {}` 和 `struct S : IA, IB {}`。下表用接口名表示类型或句柄。

| 查询对象 | `directInterfaces` | `allInterfaces` |
| --- | --- | --- |
| `typeInfo(ID)` | `[IB, IC]` | `[IB, IC, IA]` |
| `runtimeTypeInfo(ID)` | `[]` | `[IA]` |
| `typeInfo(Derived)` | `[IC]` | `[IC, IB, IA]` |
| `typeInfo(D)` | `[IA]` | `[IB, IA]` |
| `typeInfo(S)` | `[IA, IB]` | `[IB, IA]` |

---

## 4. 运行期构造新类型

以下问题均待讨论，`RuntimeClass`、`RuntimeProperty` 等新名称仅用于说明候选设计。

### reflect-dynamic-type

**动态类型与已有类型描述的关系** `[OPEN]`

- 编译器生成的类和运行期创建的类能否通过同一种 `RuntimeClass` 描述进行[反射查询](#reflect-runtime)？如何区分描述值布局所需的信息和按需生成的成员信息？
- 如何描述基础类型、复合类型和未标注 `#[reflect]` 的字段类型？运行期类型描述与[编译期 `type`](08-comptime-and-metaprog.md#ct-only-types) 的边界在哪里？

### reflect-dynamic-build

**类型构建与发布** `[OPEN]`

- 是否为 `class` 和 `struct` 分别提供 `ClassBuilder` 和 `StructBuilder`？添加成员、选择[基类](06-oop-and-interfaces.md#class-inherit-vdispatch)和[接口](06-oop-and-interfaces.md#iface-polymorphism)时，哪些检查在构建时完成，哪些推迟到发布时？
- 何时确定[字段布局](09-layout-and-ffi.md#layout-struct-default)、[虚表和接口表](09-layout-and-ffi.md#layout-pointer-abi)？构建失败如何报告，发布后还能修改哪些内容？

### reflect-dynamic-property

**字段描述与值操作** `[OPEN]`

- 是扩展 [`RuntimeFieldInfo`](#reflect-runtime-field)，还是单独提供 `RuntimeProperty`？哪些信息由字段类型共享？
- 如何描述字段的初始化、[拷贝构造与赋值](03-memory-and-ownership.md#mem-copy-protocol)、[移动](03-memory-and-ownership.md#mem-raii-move)和[析构](04-calls-and-lifecycle.md#drop-raii-aggregate)能力？
- 如何校验宿主实例与访问权限？请求的操作不可用时如何报告？

### reflect-dynamic-method

**方法绑定与动态调用** `[OPEN]`

- 如何根据[方法签名](#meta-reflect-signature)选择重载、绑定实现和处理虚方法覆写？
- 如何传递接收者、参数与返回值，谁负责管理这些值的寿命？

### reflect-dynamic-attribute

**运行期挂载属性** `[OPEN]`

哪些目标允许在运行期挂载属性？谁持有记录，如何处理不可拷贝的载荷？如果通过[运行期 Tag 查询](#reflect-runtime-lookup)访问动态挂载的记录，返回的指针在何时有效？

### reflect-dynamic-object

**动态对象的创建与销毁** `[OPEN]`

- 如何确定可调用的构造入口并提供每个实例的字段初值？如何处理不可拷贝或必须[就地构造](03-memory-and-ownership.md#mem-raii-move)的字段？
- 如何持有、借用和[销毁对象](03-memory-and-ownership.md#mem-new-delete)？通过静态已知的基类或接口访问时，如何确定[对象就绪](04-calls-and-lifecycle.md#init-complete)和[析构回退](04-calls-and-lifecycle.md#drop-raii-aggregate)时的动态类型？

### reflect-dynamic-lifetime

**类型注册、身份与寿命** `[OPEN]`

如何注册和查找动态类型，如何区分同名类型与不同版本？[句柄身份](#reflect-identity)如何确定？当实例、成员切片、属性指针或方法入口仍在使用时，如何处理类型回收？
