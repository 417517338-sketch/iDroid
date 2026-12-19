# b102：GPU 基座是上游 v0.11.0

这一版的改动只有一处，但它是根因那一处：**GPU 的底座换成了上游 v0.11.0**
（2026-12-19 11:10 UTC 发布）。

## 换了什么

| 件 | 从哪来 |
|---|---|
| `libreims_vgpu.so`（运行时）、`libreims_vgpu_compile.so`（编译助手） | 官方 v0.11.0 发布的 APK |
| `assets/gpu/reims-graphics.bundle`（访客侧 Metal driver）、`assets/gpu-watch`、`assets/gpu-mac` | 同上 |
| `libidroid_vulkan.so`（Vulkan shim）、`libvulkan_freedreno.so`（Turnip）、`libvulkan_panfrost.so`（PanVK） | 同上 |
| 宿主（`gpu/host`，即 `libgpuhost.so`） | **我们自己的源码**，用新头文件重编 |
| 内核（`libikernel.so`） | **我们自己的源码**（b101），没动 |

头文件来自 `gpu/sources.lock` 记的那个提交（reims-vgpu `35ae0d81`）加上 `gpu/patches/reims-vgpu/`
这一套补丁——**它们和 `gpu/sources.lock` 必须是一套**：固定点换了而补丁没换，
`scripts/gpu-sources.sh` 就会配出一棵错的树，宿主编出来的头文件也是错的。

## 为什么内核不用动

换底座之前逐条核对过（详见 `docs/交接_b102.md`）：

- 线格式结构体的尺寸**一个没变**（v0.9 的 357 个，v0.11 只新增 3 个）；
- 内核对访客的特性回答与上游 v0.11 **逐字相同**（kext 自己的可选调用一个不开）；
- present 的新 wait 字段**可选**（运行时读不到就没有）；
- 我们的 `kernel/iokit.cpp` 对上游 v0.11 的 `kernel/gpu.h` 编译通过；
- 我们的 `gpu/host/gpu-host.cpp` 对新头文件编译通过（`-Wall -Wextra -Werror` 零警告）。

⇒ **这一版只换二进制，不改协议。**

## 怎么重建

```bash
# 1) 运行时的工作副本与官方发布（会核对 zip 是否完整：镜像的 Range 处理会把文件拼坏）
bash scripts/duo/gpu-base-11.sh

# 2) 构建与离线验收
bash scripts/duo/build102.sh
bash scripts/duo/check102.sh

# 3) 发布（补丁、APK、文档到服务器与输出目录）
bash scripts/duo/publish102.sh
```

## 与上游 v0.11 的差别

上游 v0.11 的宿主比我们的新很多（+3,264 行，含 CA beat 与帧节奏）。我们**没有**搬那些：
那一整套要连内核的 `kernel/iokit.cpp` 一起改（上游那边 +2,791 行 vs 我们 +375 行），
是大合并，回归风险高。**b102 只验证一件事：把底座换成新运行时之后，
访客的命令缓冲完成回执还会不会停。**

我们保留着自己那几处：针对 Mali 的「普通线性缓冲」（`display_out.hpp` 里的 usage 0x103）、
每 4 ms 轮询完成环、b98–b101 的诊断。

## 产物的位置

- `dist/IDuo-v0.8-b102.apk`：这一版的包（32,557,814 B，md5 `89338a8cae84001da73ff531eb1fc625`）；
- `dist/MANIFEST.md`：每一件交付物的校验与下载地址；
- 源码补丁（不含 `dist/`）：`git format-patch --stdout aece28c..HEAD -- . ':(exclude)dist'`；
- 服务器：`https://www.chsrus.com/iDroid-Duo/`；发布页是 `docs/index.html`。