# 第 13 章：元编程：Quote、代码拼接、自定义属性与装饰器

**学习目标**：
- 立刻上手标准库派生装饰器 `std.derive`（`@deriveEq`、`@deriveHash`、`@deriveDebug`、`@deriveClone`、`@deriveDefault`）。
- 理解 `quote[CodeKind] { ... }` 的 9 种代码片段类型，掌握 `$(x)`、`$(xs)...`、`${ ... }`、`$#(...)` 与多阶段转义 `$$(...)`。
- 彻底理解词法卫生（`DefinitionSite` vs `CallSite`）与 5 阶段声明展开顺序（含 `declShape(T)`）。
- 学会声明自定义 `attribute[...]`（编译期元数据 vs 运行期 Tag 记录结构体）。
- 掌握全部 5 类 `decorator[...]` 角色（`Member`、`Augment`、`TopLevel`、`Wrap` 与静态校验装饰器），亲手写出实用的代码生成装饰器！

**前置知识**：[第 12 章：条件编译与编译期计算（Comptime）](12-comptime-and-conditional-compilation.md)。

---

## 13.1 零样板代码：先用 `std.derive` 体验元编程的威力

在自己写宏之前，先看看 Ink 元编程在日常代码里有多优雅。引入 `std.derive`（并在 `ink.toml` 添加 `"std.derive" = { sysroot = true }`，详见 [`std.derive`](../std/net_rand_encoding.md#编译期派生装饰器stdderive)），只需几个 `@derive*` 装饰器即可在编译期自动生成相等比较、哈希、调试打印、深拷贝和默认构造：

```ink
from std.derive import deriveClone, deriveDebug, deriveDefault, deriveEq, deriveHash;
from std.io import printlnFmt;

@deriveEq
@deriveHash
@deriveDebug
@deriveClone
@deriveDefault
public struct User {
    public var id: u64;
    public var name: string;
}

func main() -> i32 {
    const empty = User.defaultValue();
    const u1 = User(1, "Ada");
    const u2 = u1.clone();
    printlnFmt("empty = {:?}, u1 == u2: {}", empty, u1 == u2);
    return 0;
}
```

> [!IMPORTANT]
> **切记声明前缀的严格语法顺序**（见[主语言文法](../Ink-grammar-Rules.bnf)）：
> ```ink
> template[...] where (...)   // 1. 模板头（最前）
> @decorator1 @decorator2     // 2. 装饰器（在属性之前！）
> #[attr1, attr2]             // 3. 属性
> public static comptime ...  // 4. 可见性与修饰符
> ```
> 把 `#[noncopyable]` 写在 `@deriveDebug` 前面会直接报**语法错误**！

---

## 13.2 `quote`、代码拼接 `$(...)` 与动态标识符 `$#(...)`

Ink 的代码生成不是 C 语言脆弱的文本替换，而是**类型化、词法卫生、保留 AST 结构的编译期 `Code[CodeKind]` 片段**（详见 [`meta-quote-hygiene`](../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene) 与 [`meta-quote-splice`](../semantic/08-comptime-and-metaprog.md#meta-quote-splice)）。

### 1. 9 种 `CodeKind` 片段种类

使用 `quote[CodeKind.X] { ... }` 构造指定语法种类的代码片段（有明确期望类型 `Code[Kind]` 时可简写 `quote { ... }`）：

| `CodeKind` | 对应语法 | 典型用途 |
| --- | --- | --- |
| `Expr` | 单个表达式 | 表达式拼接、实参、`where` 条件 |
| `Stmt` | 0 或多条语句 | `Wrap` 包装体、函数体语句平铺 |
| `Decl` | 顶层声明（不含 `import`） | `TopLevel` 装饰器生成辅助函数/`extend` |
| `TypeMember` | 复合类型或 `extend` 成员 | `Member` / `Augment` 生成字段与方法 |
| `InterfaceMember` | 接口成员 | 接口装饰器生成接口方法 |
| `Param` | 形参列表 | 转发原函数形参 `$(fn.paramsCode)` |
| `TemplateParam` | 模板形参列表 | 复用泛型参数列表 |
| `Type` | 类型语法 | 类型注解、泛型实参 |
| `Base` | 基类/接口项列表 | `TypeAugment.bases` 自动增补接口（如 `Debug`、`Hashable`） |

### 2. 四种核心拼接语法

1. **`$(x)`（单项拼接）**：插入单个 `Code[Kind]` 片段、编译期 `type` 值或可物化常量值（注意：`string` 值总是作为字符串字面量嵌入，绝不当作标识符！）。
2. **`$(xs)...`（序列展开）**：把 `slice` / `array` / 参数包中的多个 `Code[Kind]` 或 `type` 依次展开（**严格按载荷类型检查**：单项写 `...` 或序列漏写 `...` 都报错，即使长度为 0 或 1）。
3. **`$#(expr)`（动态标识符）**：
   - 传入合法 NFC 标识符 `string`（如 `$#("get_" + fieldName)`）→ 生成调用点可见（`CallSite`）的声明名、字段名或变量名。
   - 在成员访问位置（`self.$#(fieldInfo)`）直接传入**反射记录**（如 `FieldInfo`、`FieldDeclInfo`）→ **按精确声明身份访问**，即使目标字段在同模块内被卫生隔离也能准确命中！
4. **多阶段转义 `$$(...)` / `$$#(...)`**：当一个 `quote` 内部还要生成带 `comptime for` 或内层 `quote` 的代码时，每经过一层 `quote` 剥离一个 `$`——例如在装饰器里写 `self.$$#(f)`，外层 `quote` 把它保留成 `self.$#(f)` 交给生成的泛型或编译期循环再求值！

```ink
interface IA {}
interface IB {}

comptime const both: Code[CodeKind.Base] = quote[CodeKind.Base] { IA, IB };
comptime const parts: array[Code[CodeKind.Base], 2] = [
    quote[CodeKind.Base] { IA },
    quote[CodeKind.Base] { IB },
];

struct S1 : $(both) {}        // 插入单个 Base 片段（含 IA, IB）
struct S2 : $(parts)... {}    // 展开 Base 片段序列
```

### 3. 词法卫生（Hygiene）：为什么宏不会误撞用户变量？

Ink 对 `quote` 中生成的标识符采用严格的卫生规则（[`meta-quote-hygiene`](../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene)）：
- **`quote` 中的裸标识符默认按定义点（`DefinitionSite`）解析**：
  - 装饰器内部写的临时局部变量 `var acc = 0;` 绝不会意外覆盖或捕获调用方的同名局部 `acc`，反之调用方也看不到宏内部的私有辅助变量。
  - 装饰器体中引用的辅助函数会自动回到**定义 `quote` 的源模块**查找（跨模块调用需确保目标辅助函数是 `public`）。
- **哪些生成声明对调用方可见（`CallSite`）？**
  - 用 `$#(...)` 动态命名的声明、显式 `public` 声明（含生成的 `extend`）、接口方法、枚举变体、协议方法（`__eq__` 等）。
- **权限按展开目标模块计算**：例如 `@std.derive.deriveEq` 作用在你的模块 `app.User` 上时，生成的 `__eq__` 代码具有 `app` 模块的访问权限，因此可以合法读取 `User` 的 `private` 字段！

---

## 13.3 5 阶段展开顺序与 `declShape(T)`

在同一作用域中，编译器按清晰、确定的 5 个阶段完成展开（[`meta-expand-order`](../semantic/08-comptime-and-metaprog.md#meta-expand-order)）：

1. **语法解析** → 2. **静态名字预登记**（排除未选中的 `#[test]`） → 3. **结构展开不动点**（展开 `comptime if`/`for`、拼接与代码生成型装饰器） → 4. **语义检查与布局计算** → 5. **静态校验**（运行无 `role` 的校验型装饰器与声明级 `comptime { ... }`，此时可读取完整 `size`/`align`/`offset`）。

三个必须知道的规律：
- **装饰器堆叠顺序是“由内向外（自底向上）”**：对 `@outer @inner struct S {}`，先执行 `@inner`，它新增的成员与基接口对 `@outer` 立即可见；对 `@retry @log func f()`，`@log` 先包装原 `f`，`@retry` 再包装 `@log` 的结果。
- **成员先于宿主装饰器展开**：结构体内部由 `comptime if` 或字段装饰器生成的成员，会先展开完毕再交给外层结构体装饰器观察。
- **阶段 3 查询骨架用 `declShape(T)`，阶段 5 查询布局用 `typeInfo(T)`**：在结构展开期想查看另一个尚未完成布局计算的类型，使用 `declShape(T) -> TypeDeclInfo`；在展开期直接调 `typeInfo(Self)` 会因环依赖报错。

---

## 13.4 自定义属性（`attribute[...]`）

属性用于为声明附加结构化元数据，分为两类保留级别（[`attr-meta-enums`](../semantic/08-comptime-and-metaprog.md#attr-meta-enums)、[`attr-runtime-tag`](../semantic/08-comptime-and-metaprog.md#attr-runtime-tag)）：
- **`retention = AttrRetention.Comptime`（默认）**：仅在编译期可供反射和装饰器读取，零运行期开销，形参可使用 `type`/`Code` 等纯编译期类型。
- **`retention = AttrRetention.Runtime`**：同时生成同名运行期只读结构体（形参成为 `public const` 字段），若宿主类型标有 `#[reflect]`，可在运行期通过 `findTag[MyAttr]()` 读取（见第 14 章）。

```ink
// 1. 编译期属性：为字段指定 JSON 序列化别名
public attribute[target = MetaTarget.Field]
JsonName(alias: string);

// 2. 运行期属性：可重复挂载，保留到运行期元数据
// （无需给 Route 自身标 #[reflect] 即可被 findTag[Route]() 查到；仅当需经 tag.tagType() 自省 Route 自身字段时才加 #[reflect]）
public attribute[target = [MetaTarget.Struct, MetaTarget.MemberFunc], retention = AttrRetention.Runtime, repeatable = true]
Route(method: string, path: string = "/");

#[reflect, Route("GET", "/users"), Route("POST", "/users")]
public struct UserHandler {
    #[JsonName("user_id")]
    public var id: u64;
}
```

---

## 13.5 自定义装饰器（`decorator[...]`）实战

装饰器是编译期函数，在声明前用 `@name(...)` 挂载。它的**第一个形参自动接收被装饰目标的视图**，调用处 `@name(arg1, ...)` 的实参从**第二个形参**开始绑定（详见 [`meta-decorator-slots`](../semantic/08-comptime-and-metaprog.md#meta-decorator-slots) 与 [`meta-decorator-views`](../semantic/08-comptime-and-metaprog.md#meta-decorator-views)）。

| `role` 选项 | 返回类型 | 第一形参 | 作用 |
| --- | --- | --- | --- |
| `DecoratorRole.Member` | `Code[CodeKind.TypeMember]`（或 `InterfaceMember`） | `TypeDeclInfo` / `FieldDeclInfo` / `FuncDeclInfo` / `DeclInfo` | 向当前类型/接口追加成员 |
| `DecoratorRole.Augment` | `TypeAugment`（或 `InterfaceAugment`） | `TypeDeclInfo` / `DeclInfo` | 同时增补基接口（`bases`）、成员（`members`）和顶层辅助声明（`topLevel`） |
| `DecoratorRole.TopLevel` | `Code[CodeKind.Decl]` | 对应 `*DeclInfo` / `DeclInfo` | 在模块顶层生成辅助函数、`extend` 等 |
| `DecoratorRole.Wrap` | `Code[CodeKind.Stmt]` 或 `FuncWrap` | **必须是 `WrapFuncInfo`** | 拦截并包装函数体（类似 Python 装饰器，但零运行期动态开销！） |
| *省略 `role`* | `void` | `TypeInfo` / `FuncInfo` / `FieldInfo` / `DeclInfo` | **阶段 5 静态校验**（检查布局、约束，不生成代码） |

### 实战一：用 `DecoratorRole.Member` 为私有字段自动生成 Getter

```ink
from std.io import printlnFmt;

public decorator[target = MetaTarget.Field, role = DecoratorRole.Member]
getter(field: FieldDeclInfo, methodName: string) -> Code[CodeKind.TypeMember] {
    const tyCode = field.typeCode;
    return quote[CodeKind.TypeMember] {
        public func $#(methodName)(&const self) -> &const $(tyCode) {
            return self.$#(field);
        }
    };
}

public struct Account {
    @getter("getBalance")
    private var balance: i64 = 100; // 同模块可用合成构造器 Account()；跨模块使用请显式提供 public func __construct__
}

func demoGetter() -> void {
    const acc = Account();
    printlnFmt("balance = {}", acc.getBalance()); // 100
}
```

### 实战二：用 `DecoratorRole.Wrap` 编写编译期计时/日志包装器

`WrapFuncInfo` 提供了 `wrap.funcDecl`、`wrap.original`、`wrap.argExprs` 以及开箱即用的完整转发调用 **`wrap.originalCall`**（自动处理所有形参、默认参数、参数包与 `forward`）：

```ink
from std.io import printlnFmt;

public decorator[target = MetaTarget.FuncBody, role = DecoratorRole.Wrap]
traceCall(wrap: WrapFuncInfo) -> Code[CodeKind.Stmt] {
    const fnName = wrap.funcDecl.name;
    return quote[CodeKind.Stmt] {
        printlnFmt(">> enter {}", $(fnName));
        defer printlnFmt("<< leave {}", $(fnName));
        return $(wrap.originalCall);
    };
}

@traceCall
func compute(a: i32, b: i32) -> i32 {
    return a * 10 + b;
}
```

### 实战三：用无 `role` 装饰器做阶段 5 静态布局校验

```ink
public decorator[target = MetaTarget.Struct]
requireMaxSize(info: TypeInfo, maxBytes: usize) -> void {
    if (!info.size.hasValue()) {
        compileError(info.name + " has no runtime layout");
    }
    const sz = info.size.value();
    if (sz > maxBytes) {
        compileError(info.name + " exceeds max size: " + sz.toString() + " > " + maxBytes.toString());
    }
}

@requireMaxSize(16)
public struct SmallPacket {
    public var head: u64;
    public var tail: u64;
}
```

> [!NOTE]
> 你可以在 IDE 中使用 `ink-lsp` 的 `ink/expandMeta` 或运行 `inkc --emit=expanded-ast file.ink` 直接查看装饰器与 `comptime if`/`for` 展开后的完整 AST，调试元编程非常直观！

---

## 13.6 常见陷阱速查

| 误区 | 阶段与原因 | 正确做法 |
| --- | --- | --- |
| 把 `#[repr("C")]` 写在 `@deriveEq` 上面 | 语法错误：`MetaPrefix` 要求 `Decorator*` 在 `Attribute*` 之前 | 先写 `@deriveEq`，再写 `#[repr("C")]` |
| 在 `quote` 里写 `$(fieldName)` 期望生成字段名 | 语义错误：`string` 值插值得到字符串字面量 `"x"`，不是标识符 | 用动态标识符 `$#(fieldName)` 或 `$#(fieldInfo)` |
| 把单个 `Code` 写成 `$(c)...` 或把切片写成 `$(cs)` | 语义编译错误：单项与序列拼接按载荷类型严格区分 | 单项用 `$(c)`，序列用 `$(cs)...` |
| 在 `Wrap` 装饰器里用裸名字引用原函数形参 `x` | 语义编译错误：词法卫生隔离了原函数形参 | 使用 `wrap.originalCall`、`wrap.argExprs` 或 `$#(p.name)` |
| 在 `DecoratorRole.Member` 装饰器中对宿主调 `typeInfo(Self)` | 语义编译错误：阶段 3 尚未完成布局与语义定型 | 展开期通过第一参数 `TypeDeclInfo` 或 `declShape(Other)` 检查；需布局时改用阶段 5 静态校验装饰器 |
| 在通用泛型模板的展开期装饰器实参中使用模板参数 `T` | 语义编译错误：直接挂在模板上的展开期装饰器在模板定义时只执行一次 | 把依赖逻辑写进生成的 `quote` 体内（配合 `comptime if` / `$$#`），或传入 `quote` 片段 |

---

## 13.7 动手练习

1. 编写一个 `@makeBuilder`（`DecoratorRole.Member`）装饰器，作用在 `struct` 上，遍历 `TypeDeclInfo.fields` 中非静态（`!f.isStatic`）的公开 `var` 字段，为每个字段生成一个链式设置方法 `public func with_<field>(&self, v: <FieldType>) -> &Self`。
2. 定义一个自定义属性 `attribute[target = MetaTarget.Field] MinValue(limit: i64);`，再写一个静态校验装饰器校验标注了 `#[MinValue(...)]` 的字段必须是整数类型（借助第 14 章 `FieldInfo.attrs` 与 `asRecord[MinValue]()`）。
3. 使用 `inkc --emit=expanded-ast` 查看 `@traceCall` 或 `@deriveDebug` 展开后的实际声明结构。

---

## 规范参考

- [展开顺序与 `declShape` `meta-expand-order`](../semantic/08-comptime-and-metaprog.md#meta-expand-order) 与 [实例化期顶层输出 `meta-instantiation-output`](../semantic/08-comptime-and-metaprog.md#meta-instantiation-output)
- [装饰器角色与 `Wrap` 降低 `meta-decorator-slots`](../semantic/08-comptime-and-metaprog.md#meta-decorator-slots) 与 [视图及输出结构 `meta-decorator-views`](../semantic/08-comptime-and-metaprog.md#meta-decorator-views)
- [`quote` 与词法卫生 `meta-quote-hygiene`](../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene) 与 [代码拼接 `meta-quote-splice`](../semantic/08-comptime-and-metaprog.md#meta-quote-splice)
- [属性契约 `attr-model`](../semantic/08-comptime-and-metaprog.md#attr-model)、[元枚举 `attr-meta-enums`](../semantic/08-comptime-and-metaprog.md#attr-meta-enums) 与 [运行期 Tag `attr-runtime-tag`](../semantic/08-comptime-and-metaprog.md#attr-runtime-tag)
- [`std.derive` 派生装饰器](../std/net_rand_encoding.md#编译期派生装饰器stdderive)

---

上一章：[第 12 章：条件编译与编译期计算（Comptime）](12-comptime-and-conditional-compilation.md) ｜ 下一章：[第 14 章：编译期与运行期反射](14-reflection.md)
