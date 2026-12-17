# iDroid × iPhone Duo × 小米 18 Fold

在**小米 18 Fold** 上跑 **iPhone Duo（iPhone19,4，A20 Pro，arm64e.x1）** 的 iOS 27。

上游是 [tiann/iDroid](https://github.com/tiann/iDroid)（在安卓上跑 iOS 用户态；本仓库的基线是它的 **v0.9**）。
上游只认 iPhone 14 的固件常量，也**完全没有 arm64e.x1（A20 Pro 的指令切片）的任何支持**；
本仓库把 Duo 作为第二个机型加进去，并把 x1 指令、共享缓存、dyld 启动链这几处补齐。

## 分支

| 分支 | 内容 |
| --- | --- |
| `main` | 上游 v0.9 的原样（基线） |
| **`feature/duo-v0.9-min`** | **本项目的工作分支**（当前 40 个提交） |
| 标签 `b67` | 病根修好、访客能跑到「建立数据卷」之后的那一版 |

## 现在到哪一步了

固件安装流水线：**system → cryptex → cache → registry → data → done**。

- 前四步：**通过** ✔
- **data（数据卷）：通过** ✔（`newfs_apfs` 在访客里把 128GB 稀疏 APFS 卷格式化出来了）
- 之后：**首次启动 iOS** 卡在约 1 分钟处 ⇒ 下一步是查访客停在哪（内核侧已有心跳诊断）

## 这一路最关键的三件事

1. **arm64e.x1 指令切片**：A20 Pro 的二进制里有宿主处理器没有的指令（带认证的新分支、带移位的加法、
   乘加、`irg`…）。内核把它们改写成普通形式（`kernel/plain_forms.h`），
   **语义由编译器裁决**（`scripts/x1/verify_plain_forms.py`、`scripts/x1/verify_new_branch.py`）。
2. **磁盘上那个 dyld 的启动链**：真机上先跑的是磁盘上的 `/usr/lib/dyld`，它自己 fixup、自己填镜像表、
   自己跳进缓存里的那份；本仓库照此实现，并把它的**文件、段表、节表、符号表**都带进了崩溃报告。
3. **「新分支」不是返回**：`0xf3a0`/`0x5520` 两个族是**跳到 pc 偏移目标的分支**（磁盘上的 dyld 里 1996 处，
   399/399 与 1595/1597 落在别的函数序言上）。我们曾把它们写成 `ret`，
   于是**访客的尾调用全变成了返回**，分配器的新元数据构造函数永不被调用 ⇒ 每次分配都发同一块内存 ⇒
   状态对象与它持有的向量叠在一起 ⇒ 时间戳落在 `_capacity` 上 ⇒ `reserve()` 不分配 ⇒ 写 NULL ⇒ SIGSEGV。
   修法与逐条对拍见 `scripts/x1/verify_new_branch.py`。

## 工具

| 工具 | 用途 |
| --- | --- |
| `scripts/x1/verify_plain_forms.py` | 每一条 x1 指令的普通形式，由编译器（clang）裁决 |
| `scripts/x1/verify_new_branch.py` | 新分支的落点：原指令与普通形式必须一致 |
| `scripts/x1/symbols.py` | 把日志里的地址说成名字（磁盘上的 dyld 带完整符号表） |
| `scripts/x1/disk_dyld.py` | 磁盘上那个 dyld 的文件 vs 内存 |
| `tests/host/allocchaintest.cpp` | 分配器的块链读法（纯算术，可证伪） |
| `tests/host/plainformtest.cpp` | 普通形式的期望值（来自编译器） |

## 文档

- `docs/iDroid-Duo适配说明.md`：**正式说明文档**（第 9～20 节按机制组织：每一轮真机日志的判读、每一个根因、每一个坑）
- `docs/交接_bNN.md`：**每轮的交接**（状态、硬坐标、已排除的假设、下一轮怎么走）

## 每轮的真机日志怎么说

日志包里会有：

| 文件 | 内容 |
| --- | --- |
| `fwprep.log` | 固件准备各步的耗时与访客的话 |
| `ikernel.log` | 内核的日志（访客启动链、缓存映射、崩溃报告） |
| `dyld-guest-out.bin` | **访客自己的话**（内核的话与访客的输出都写在这里，一遍跑一边写） |
| `dyld-disk-*.bin` | 磁盘上那个 dyld 的文件与它在内存里的每一段 |
| `dyld-*.bin` | 缓存里那个 dyld 的段 |

## 许可

上游 iDroid 是 **GPL-3.0**，本仓库沿用。
