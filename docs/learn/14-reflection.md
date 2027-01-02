# 第 14 章：编译期与运行期反射

**学习目标**：
- 理解 Ink 反射的“零成本按需”设计：编译期全量免费反射（`typeInfo(T)`）与运行期显式开启反射（`#[reflect]`）。
- 熟练使用 `TypeKind` 和 `typeInfo(T)` 遍历任意类型的字段、方法、枚举变体、接口和自定义属性记录。
- 动手基于编译期反射写出零开销泛型序列化器/打印器。
- 掌握运行期反射原语 `runtimeTypeInfo(T)`、`runtimeTypeOf(obj)`、`runtimeSizeOf(obj)`、`runtimeAlignOf(obj)` 以及 5 种只读句柄。
- 学会使用 `RuntimeFieldInfo.getPtr[T]` / `getMutPtr[T]` 与 `findTag[T]()` 做类型安全的运行期自省，并了解动态类型构建的 `[OPEN]` 现状。

**前置知识**：[第 13 章：元编程：Quote、代码拼接、自定义属性与装饰器](13-metaprogramming-and-decorators.md)。

---

## 14.1 两种反射的分工：零成本原则

Ink 把反射清晰分为两层，确保“不用的功能不付一分钱体积与性能代价”：

| 维度 | 编译期反射 `typeInfo(T)` | 运行期反射 `#[reflect]` + `runtimeTypeInfo(T)` / `runtimeTypeOf(obj)` |
| --- | --- | --- |
| 是否需要注解 | **不需要**（任意类型全量可用） | 需要目标类型显式标注 **`#[reflect]`** |
| 二进制开销 | **零运行期开销**（纯编译期求值，不生成元数据表） | 仅为标了 `#[reflect]` 的运行期类型/实例生成只读静态元数据 |
| 典型用途 | 泛型特化、序列化（`std.encoding.json.toJson`）、`@derive*` 派生、静态布局校验 | 运行期插件系统、属性编辑器、RPC/路由表自省、动态对象检视 |
| 特殊提示 | — | `is`/`!is`、`dynCast`、`checkCast`、`runtimeSizeOf`、`runtimeAlignOf` **均不需要 `#[reflect]`！** |

两套反射共用同一个运行期枚举 **`TypeKind`**（[`reflect-type-kind`](../semantic/10-reflection.md#reflect-type-kind)），包含 `Int`、`UInt`、`Float`、`Bool`、`Char`、`Void`、`String`、`Struct`、`Class`、`Union`、`Enum`、`Interface`、`Array`、`Slice`、`MutSlice`、`Tuple`、`Ptr`、`ConstPtr`、`Ref`、`ConstRef`、`Func`、`Closure`、`Opaque`、`MetaType`、`Code` 等分类。

---

## 14.2 编译期反射：`typeInfo(T)`

[`typeInfo(T)`](../semantic/10-reflection.md#meta-reflect-comptime) 是 Prelude 中的编译期原语，接受任意 `type` 值，返回只读编译期结构体 `TypeInfo`：

- **基本信息**：`selfType: type`、`name: string`（规范类型名）、`kind: TypeKind`、`isComptimeOnly: bool`、`isUnmanaged: bool`、`isMovable: bool`、`isFinal: bool`、`isPacked: bool`、`hasInteriorMut: bool`（枚举与代码片段另含 `tagType`、`tagStorageType`、`codeKind`）。
- **布局信息**：`size: optional[usize]`、`align: optional[usize]`（`void`、裸接口、不透明类型与纯编译期类型无值）。
- **复合结构**：
  - 数组/切片/指针/引用：`elemType: optional[type]`、`arrayLen: optional[usize]`。
  - 元组：`tupleElems: slice[type]`。
  - 函数/闭包：`funcParams: slice[type]`、`funcRet: optional[type]`、`funcAbi: optional[string]`、`isFuncPtr: bool`、`isCVariadic: bool`。
- **类、接口、枚举与成员**（[`meta-reflect-members`](../semantic/10-reflection.md#meta-reflect-members)–[`reflect-interfaces`](../semantic/10-reflection.md#reflect-interfaces)）：
  - `baseType: optional[type]`、`directInterfaces: slice[type]`、`allInterfaces: slice[type]`（子接口在前拓扑序）。
  - `fields: slice[FieldInfo]`（实例字段，含基类继承字段；每项含 `name`、`fieldType`、`offset`、`isPublic`、`isConst`、`isMutable`、`attrs`）、`staticFields: slice[FieldInfo]`、`methods: slice[MethodInfo]`、`variants: slice[VariantInfo]`（含 `name`、`discriminant`、`attrs`）。
  - `attrs: slice[AttrInfo]`：可通过 **`attr.asRecord[MyAttr]()`** 返回 `*const MyAttr` 只读指针，直接读取已补全默认值的自定义属性参数！

### 实战：用编译期反射 + `$#(field)` 写出零开销通用结构体打印器

结合 `typeInfo(T)`、`comptime for` 和按声明身份访问的 `value.$#(f)`，短短十几行就能写出类似 `std.encoding.json.toJson` 的泛型结构遍历器，展开后完全等同于手写代码：

```ink
from std.fmt import StringBuilder;
from std.io import println;

attribute[target = MetaTarget.Field]
DisplayAlias(label: string);

public struct Hero {
    #[DisplayAlias("hero_name")]
    public var name: string;
    public var level: i32;
    public var active: bool;
}

comptime func fieldLabel(f: FieldInfo) -> string {
    for (i: usize in 0..f.attrs.len()) {
        if (const rec = f.attrs[i].asRecord[DisplayAlias](); rec != nullptr) {
            return rec->label;
        }
    }
    return f.name;
}

template[T: type] where (typeInfo(T).kind == TypeKind.Struct)
public func dumpStruct(value: &const T) -> string {
    var sb = StringBuilder();
    sb.pushStr(comptime(typeInfo(T).name));
    sb.pushStr(" { ");
    comptime for (i: usize in 0..typeInfo(T).fields.len()) {
        comptime const f = typeInfo(T).fields[i];
        comptime const label = fieldLabel(f);
        comptime if (i > 0) {
            sb.pushStr(", ");
        }
        sb.pushStr(label);
        sb.pushStr("=");
        // value.$#(f) 按精确声明身份读取第 i 个字段（无运行期开销！）
        sb.pushStr(value.$#(f).toString());
    }
    sb.pushStr(" }");
    return move(sb).intoString();
}

func main() -> i32 {
    const h = Hero("Aria", 42, true);
    println(dumpStruct(h)); // <pkg>.Hero { hero_name=Aria, level=42, active=true }
    return 0;
}
```

---

## 14.3 运行期反射：`#[reflect]` 与 5 种只读句柄

当类型无法在编译期确定（例如通过 `&Base` / `*Interface` 持有异构对象，或者做通用编辑器面板/序列化引擎）时，为目标类型标上 **`#[reflect]`** 即可开启运行期只读反射元数据（详见 [`reflect-runtime`](../semantic/10-reflection.md#reflect-runtime)–[`reflect-identity`](../semantic/10-reflection.md#reflect-identity)）。

### 四个运行期查询原语

| 原语 | 签名 | 是否需 `#[reflect]` | 说明 |
| --- | --- | :---: | --- |
| `runtimeTypeInfo(T)` | `-> RuntimeTypeInfo` | **是**（否则编译错误） | 按具体类型名获取静态只读句柄 |
| `runtimeTypeOf(obj)` | `-> optional[RuntimeTypeInfo]` | 否（未标时返回空） | 接收 `class` 值/引用/指针或接口视图，按**动态类型**查询 |
| `runtimeSizeOf(obj)` | `-> usize` | **否** | 返回多态对象实际动态类型的字节大小 |
| `runtimeAlignOf(obj)` | `-> usize` | **否** | 返回多态对象实际动态类型的对齐要求 |

### 5 种只读反射句柄（无堆分配，不可手动构造，支持同种 `==` 判等）

1. **`RuntimeTypeInfo`**：`name()`、`kind()`、`size()`、`align()`、`baseType()`、`directInterfaces()`、`allInterfaces()`、`fields()`、`methods()`（仅非泛型运行期方法）、`tagStorageIsSigned()`、`variants()`、`tags()`、`findField(name)`、`findMethod(name)`、`findMethod[I](name)`、`findTag[T]() -> *const T`。
2. **`RuntimeFieldInfo`**：`name()`、`offset()`、`size()`、`align()`、`fieldType()`、`isPublic()`、`isConst()`、`isMutable()`、`isPacked()`、`isRef()`、`tags()`、`findTag[T]()`，以及**字段指针访问**：
   - 类型安全访问：`getPtr[T](obj: *const u8) -> *const T`、`getMutPtr[T](obj: *u8) -> *T`（精确比对字段类型身份；类型不匹配、为引用字段、`#[packed]` 未对齐或向 `const` 字段请求可变指针时均安全返回 `nullptr`！）。
   - 原始字节访问：`rawPtrConst(obj: *const u8) -> *const u8`、`rawPtrMut(obj: *u8) -> *u8`（不做类型校验，对 `const` 字段 `rawPtrMut` 仍返回 `nullptr`）。
3. **`RuntimeMethodInfo`**：`sourceInterface()`、`name()`、`isPublic()`、`isStatic()`、`isVirtual()`、`paramCount()`、`tags()`、`findTag[T]()`。
4. **`RuntimeVariantInfo`**：`name()`、`isSigned()`、`signedVal()`、`unsignedVal()`、`tags()`、`findTag[T]()`。
5. **`RuntimeTagInfo`**：`name()`、`tagType()`、`rawData()`、`asPtr[T]() -> *const T`。

### 实战：运行期自省字段、修改数值与读取运行期 Tag

```ink
from std.io import printlnFmt;

public attribute[target = MetaTarget.Field, retention = AttrRetention.Runtime]
RangeHint(minVal: i32, maxVal: i32);

#[reflect]
public struct PlayerStats {
    #[RangeHint(0, 100)]
    public var hp: i32 = 80;
    public const id: u32 = 7;
}

func inspectAndHeal(obj: *PlayerStats) -> void {
    const info = runtimeTypeInfo(PlayerStats);
    printlnFmt("Type: {} (size={} bytes)", info.name(), info.size());

    const baseBytes = ptrCast[*u8](obj);
    for (f in info.fields()) {
        printlnFmt("  field '{}' offset={} const={}", f.name(), f.offset(), f.isConst());

        // 1. 读取运行期属性 Tag（无需 RangeHint 自身标 #[reflect] 即可按类型查！）
        if (const hint = f.findTag[RangeHint](); hint != nullptr) {
            printlnFmt("    RangeHint: [{} .. {}]", hint->minVal, hint->maxVal);
        }

        // 2. 类型安全地通过反射修改可写 i32 字段（对 const 字段或非 i32 字段安全返回 nullptr）
        if (const hpPtr = f.getMutPtr[i32](baseBytes); hpPtr != nullptr) {
            *hpPtr = 100;
        }
    }
}

func main() -> i32 {
    var p = PlayerStats();
    inspectAndHeal(&p);
    printlnFmt("After reflection heal: hp = {}", p.hp); // 100
    return 0;
}
```

> [!CAUTION]
> 调用 `RuntimeFieldInfo.getPtr[T](obj)` / `getMutPtr[T](obj)` 时，调用者必须保证传入的 `obj` 确实是指向该查询宿主存活实例（或含其基类前缀的派生实例）且满足对齐要求的基址；传入不相关对象地址或已销毁对象地址属于**运行期未定义行为（UB）**（详见 [`reflect-runtime-field`](../semantic/10-reflection.md#reflect-runtime-field)）。

---

## 14.4 关于运行期动态构造新类型（`[OPEN]` 现状说明）

需要注意的是，语义规范第 10 章的 **1–3 节（编译期反射、运行期只读反射、枚举与接口反射）均已定稿（`[DONE]`）**，而第 4 节[运行期动态构造新类型](../semantic/10-reflection.md#reflect-dynamic-type)（如运行期动态拼装新类、动态属性与动态方法绑定）目前处于 **`[OPEN]` 设计探讨阶段**。在当前 Ink 版本中，构造新类型应使用第 12–13 章的编译期元编程（`comptime` + `quote` + `@decorator`），运行期自省则使用本章介绍的只读反射句柄。

---

## 14.5 常见陷阱速查

| 误区 | 阶段与原因 | 正确做法 |
| --- | --- | --- |
| 对内置类型或未标 `#[reflect]` 的类型调用 `runtimeTypeInfo(i32)` | 语义编译错误：无运行期反射元数据 | 编译期请用 `typeInfo(i32)`；自定义类型请加 `#[reflect]` |
| 在继承链 `Derived : Mid : Base` 中仅给 `Derived` 和 `Base` 加 `#[reflect]`，期望 `baseType()` 跳过 `Mid` 返回 `Base` | 语义规则：`baseType()` 只查直接基类 `Mid`，无 `#[reflect]` 时返回空 | 为需要遍历的中间基类也标上 `#[reflect]` |
| 试图在编译期调用 `runtimeTypeInfo(T).name()` 查询类型名 | 语义编译错误：编译期只能传递/判等/物化运行期句柄，不执行查询 | 在编译期改用 `typeInfo(T)` |
| 忘记给运行期属性加 `retention = AttrRetention.Runtime` 却在运行期调用 `findTag[MyAttr]()` | **语义编译错误**：默认 `AttrRetention.Comptime` 生成的记录类型及其指针 `*const MyAttr` 属纯编译期类型，禁止出现在运行期调用中（同时 `tags()` 也不会包含该属性） | 在 `attribute[...]` 中显式写 `retention = AttrRetention.Runtime` |
| 用从 `Derived` 查得的 `RuntimeFieldInfo` 去访问独立 `Base` 实例 | 运行期 UB：宿主不匹配 | 从 `runtimeTypeInfo(Base)` 查询基类自己的 `RuntimeFieldInfo` |

---

## 14.6 动手练习

1. 使用编译期反射 `typeInfo(E)` 编写一个通用函数 `template[E: type] where (typeInfo(E).kind == TypeKind.Enum) func enumName(val: E) -> string`，把任意纯标量枚举值转为它的变体名字符串。
2. 定义一个带 `#[reflect]` 的基类 `Component` 和两个派生类 `Transform`、`Renderable`，写一个函数接收 `*const Component`，通过 `runtimeTypeOf(p)` 和 `runtimeSizeOf(p)` 打印动态类型名、对象字节大小与所有字段偏移。
3. 定义一个运行期属性 `attribute[target = [MetaTarget.Field, MetaTarget.MemberFunc], retention = AttrRetention.Runtime] DocSummary(text: string);`，挂载到结构体的字段和方法上，在运行期遍历 `fields()` 和 `methods()` 自动生成一份简要说明清单。

---

## 规范参考

- [类型种类 `reflect-type-kind`](../semantic/10-reflection.md#reflect-type-kind) 与 [规范命名 `reflect-type-name`](../semantic/10-reflection.md#reflect-type-name)
- [编译期反射 `meta-reflect-comptime`](../semantic/10-reflection.md#meta-reflect-comptime)、[成员反射 `meta-reflect-members`](../semantic/10-reflection.md#meta-reflect-members)、[属性记录 `meta-reflect-attribute`](../semantic/10-reflection.md#meta-reflect-attribute) 与 [签名反射 `meta-reflect-signature`](../semantic/10-reflection.md#meta-reflect-signature)
- [运行期反射 `reflect-runtime`](../semantic/10-reflection.md#reflect-runtime)、[查找 `reflect-runtime-lookup`](../semantic/10-reflection.md#reflect-runtime-lookup)、[字段访问 `reflect-runtime-field`](../semantic/10-reflection.md#reflect-runtime-field) 与 [句柄身份 `reflect-identity`](../semantic/10-reflection.md#reflect-identity)
- [枚举反射 `reflect-enum`](../semantic/10-reflection.md#reflect-enum)、[接口列表 `reflect-interfaces`](../semantic/10-reflection.md#reflect-interfaces) 与 [动态类型议题（`[OPEN]`）](../semantic/10-reflection.md#reflect-dynamic-type)

---

上一章：[第 13 章：元编程：Quote、代码拼接、自定义属性与装饰器](13-metaprogramming-and-decorators.md) ｜ 下一章：[第 15 章：内存布局、ABI 与 C/C++ 互操作（FFI）](15-layout-ffi-and-interop.md)
