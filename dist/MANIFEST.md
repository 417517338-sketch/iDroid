# b103 的交付物

日期 2026-12-19。版本 `0.9-73-gDUO` / 252，签名与 b72–b102 相同（可直接 `adb install -r` 覆盖，
**不用重装固件**：b103 只改内核与 App）。

## 在这个仓库里

| 件 | 大小 | md5 |
|---|---|---|
| `dist/IDuo-v0.8-b103.apk` | 32,557,814 | `fca74bda3d312a42e6005f5f293b1130` |
| `scripts/duo/gpu-base-11.sh` | 运行时工作副本与官方发布的取得与核对 | — |
| `scripts/duo/build103.sh` | 构建 | — |
| `scripts/duo/check103.sh` | 离线验收 | — |
| `scripts/duo/publish103.sh` | 发布 | — |
| `docs/交接_b103.md` | pkg102 的判读、触摸与布局怎么办 | — |
| `docs/评估_上游v0.11.0.md` | 上游 v0.11.0 的评估与换底座的分层代价 | — |

## 不在这个仓库里（发布时生成或放在别处）

| 件 | 位置 |
|---|---|
| 源码补丁 `idroid-duo-v0.9-min-b103.patch` | 服务器、资料空间、GitHub Release |
| `IDuo-latest.apk`（固定地址，永远是最新的一版） | 服务器、资料空间 |
| 发布页 `index.html` | 服务器、资料空间（源在 `docs/index.html`） |

## GitHub 上的位置

| 件 | 位置 |
|---|---|
| 仓库（源码、文档、脚本） | `417517338-sketch/iDroid-Duo`，默认分支 `backup/duo-v0.9-min`，每版快照 `duo-bNNN` |
| 这一版的快照 | `417517338-sketch/iDroid-Duo` 的 `duo-b103`，标签 `b103` |
| 上游 fork | `417517338-sketch/iDroid` 的 `feature/duo-v0.9-min`；强推前的旧状态留在 `backup/duo-v0.9-min-b69`（`10c8d1a`） |
| 发布 | `417517338-sketch/iDroid-Duo` 的 Release `b103`：APK、补丁、交接、评估、说明、验收脚本、签名密钥 |

补丁在 upstream v0.9（`aece28c`）上干净应用后，所得的树与本仓库的 HEAD 只差
`dist/` 下的两个产物（补丁按设计不含二进制）。

## 装完要看什么

1. **触摸**：动不动？日志里应有 `hid: the guest opened the service N (name): usage page P, usage U`
   与 `hid: the touches go to the service N (name), which the guest opened`；
2. **显示类型**：`ikernel: the display: the guest says its display type is N`——N 是几？
3. **合盖状态**：`ikernel: the display: the guest says its clamshell state is N`——出现过没有？
4. **几何**：宿主在外屏时发布的是不是 `1398 x 2034`（`the timing is published: …`）；
5. **桌面**：`frames: N swaps in M ms` 的 N（b102 是 12 / 1552 ms）；
6. 若还卡：**把 App 杀掉**（SIGTERM），取运行时的 `rt-diag`，
   里面有 `completed handlers on rt's completion thread: N run`——**N=0 就是运行时的完成线程根本没跑**。
