# b104 的交付物

日期 2026-12-20。版本 `0.9-74-gDUO` / 253，签名与 b72–b103 相同（可直接 `adb install -r` 覆盖，
**不用重装固件**：b104 只改内核、GPU 宿主与 App）。

## 在这个仓库里

| 件 | 大小 | md5 |
|---|---|---|
| `dist/IDuo-v0.8-b104.apk` | 32,561,910 | `abb77d77c88a1bb3add2015d8b4130a6` |
| `scripts/duo/gpu-base-11.sh` | 运行时工作副本与官方发布的取得与核对 | — |
| `scripts/duo/build104.sh` | 构建 | — |
| `scripts/duo/check104.sh` | 离线验收 | — |
| `docs/交接_b104.md` | pkg103 的判读、进系统为什么慢、这一版改了什么 | — |
| `docs/评估_上游v0.11.0.md` | 上游 v0.11.0 的评估与换底座的分层代价 | — |

## 不在这个仓库里（发布时生成或放在别处）

| 件 | 位置 |
|---|---|
| 源码补丁 `idroid-duo-v0.9-min-b104.patch` | 服务器、资料空间、GitHub Release |
| `IDuo-latest.apk`（固定地址，永远是最新的一版） | 服务器、资料空间、GitHub Release |
| 发布页 `index.html` | 服务器、资料空间（源在 `docs/index.html`） |

## GitHub 上的位置

| 件 | 位置 |
|---|---|
| 仓库（源码、文档、脚本） | `417517338-sketch/iDroid-Duo`，默认分支 `backup/duo-v0.9-min`，每版快照 `duo-bNNN` |
| 这一版的快照 | `417517338-sketch/iDroid-Duo` 的 `duo-b104`，标签 `b104` |
| 上游 fork | `417517338-sketch/iDroid` 的 `feature/duo-v0.9-min` |
| 发布 | `417517338-sketch/iDroid-Duo` 的 Release `b104`：APK、补丁、交接、说明、验收脚本、签名密钥 |

补丁在 upstream v0.9（`aece28c`）上干净应用后，所得的树与本仓库的 HEAD 只差
`dist/` 下的产物（补丁按设计不含二进制）。

## 装完要看什么

1. **桌面**：`frames: N swaps in M ms` 的 N（b102 是 12 / 1552 ms）；
2. **访客自己的状态**：`the guest has N processes, M traps, and the host's memory is at P%`
   ——进程数每期涨几个还是涨十几个；
3. **等回执**：`gpu-host.log` 里 `asleep for completions` 的毫秒数，应 ≤ 100 ms（原来 2,000 ms）；
4. **访客自己找缓存**：`open /usr/lib/dyld (the N)` 的计数，应远小于 2,501；
5. **窗口**：宿主在外屏时，GPU 宿主的窗口应是 `1398 x 2034`（与内核发布的一致）；
6. 若还卡：**把 App 杀掉**（SIGTERM），取运行时的 `rt-diag`，
   里面有 `completed handlers on rt's completion thread: N run`——**N=0 就是运行时的完成线程根本没跑**。
