# b102 的交付物

日期 2026-12-19。版本 `0.9-72-gDUO` / 251，签名与 b72–b101 相同（可直接 `adb install -r` 覆盖，
**不用重装固件**）。

## 在这个仓库里

| 件 | 大小 | md5 |
|---|---|---|
| `dist/IDuo-v0.8-b102.apk` | 32,557,814 | `89338a8cae84001da73ff531eb1fc625` |
| `scripts/duo/gpu-base-11.sh` | 运行时工作副本与官方发布的取得与核对 | — |
| `scripts/duo/build102.sh` | 构建 | — |
| `scripts/duo/check102.sh` | 离线验收（30 项） | — |
| `scripts/duo/publish102.sh` | 发布 | — |
| `docs/交接_b102.md` | pkg101 的判读、为什么换基座、兼容性核对 | — |
| `docs/评估_上游v0.11.0.md` | 上游 v0.11.0 的评估与换底座的分层代价 | — |

## 不在这个仓库里（发布时生成或放在别处）

| 件 | 位置 |
|---|---|
| 源码补丁 `idroid-duo-v0.9-min-b102.patch` | 服务器、资料空间、GitHub Release |
| `IDuo-latest.apk`（固定地址，永远是最新的一版） | 服务器、资料空间 |
| 发布页 `index.html` | 服务器、资料空间（源在 `docs/index.html`） |

## GitHub 上的位置

| 件 | 位置 |
|---|---|
| 仓库（源码、文档、脚本） | `417517338-sketch/iDroid-Duo`，默认分支 `backup/duo-v0.9-min`，每版快照 `duo-bNNN` |
| 这一版的快照 | `417517338-sketch/iDroid-Duo` 的 `duo-b102`（`91a8d06`），标签 `b102` |
| 上游 fork | `417517338-sketch/iDroid` 的 `feature/duo-v0.9-min`（同一个 `91a8d06`）；强推前的旧状态留在 `backup/duo-v0.9-min-b69`（`10c8d1a`） |
| 发布 | `417517338-sketch/iDroid-Duo` 的 Release `b102`：APK、补丁、交接、评估、说明、验收脚本、签名密钥 |

补丁在 upstream v0.9（`aece28c`）上干净应用后得到 127 个提交，所得的树与本仓库的 HEAD 只差
`dist/` 下的两个产物（补丁按设计不含二进制）。

## 装完要看什么

1. `frames: N swaps in M ms` 的 N 是不是三位数（b101 是 5，b99 是 411）；
2. `the GPU: …` 那行还停不停（**它是从完成回执来的，停 = 不再有完成**）；
3. `the command buffer N has waited M ms and has not completed` 响了没有；
4. 若还卡：**把 App 杀掉**（SIGTERM），运行时会打印自己的 `rt-diag`，
   里面有 `completed handlers on rt's completion thread: N run`——**N=0 就是运行时的完成线程根本没跑**。