# SN2LAN — Subnautica 2 直连联机

> **⚠️ 本仓库已停用。**
>
> 独立代理 DLL 版本不再维护，联机功能已迁移为 SN2Loader 插件：
> <https://github.com/tc1911/sn2-lan-plugin>
>
> 新版本不再自带 `dwmapi.dll` 代理和 MinHook，钩子、控制台、日志都交给
> [SN2Loader](https://github.com/tc1911/sn2-loader)。请使用新仓库的插件包。

把 Subnautica 2 的联机数据通道换成 **普通 UDP 直连**（可经 frp 映射到公网），
不再依赖 Epic 的 EOS P2P 中继（relay）。

- 只有一个 `dwmapi.dll`：不需要 UE4SS，也不区分主机包/客户端包
- **谁点「创建多人游戏」，谁就是主机**，引擎改用 `IpNetDriver` 监听 **UDP 7777**
- 启动游戏会额外打开一个 **控制台窗口**：实时显示日志，加入时在里面输入
  `join 主机IP:7777`
- 所有玩家都需要安装本 mod，并且都切到 Steam 的 **experimental 测试分支**（版本 0.2.0.1-141370）

仓库：<https://github.com/tc1911/subnautica2-lan> ｜ 版本 `0.1.0` ｜ 支持 0.2.0.1-141370（experimental）

> 每个人都要用**同一份 DLL**：对比控制台第一行的 `SN2LAN 0.1.0 ...`。
> 握手只校验协议号（目前都是 1），不同构建之间也可能握手成功却进不去，
> 所以版本不一致要靠这行日志确认。

支持的两种模式：

| 模式 | `force_ip_driver` | 数据通道 | 说明 |
| --- | --- | --- | --- |
| IP 直连（默认） | `1` | UDP 7777 | 不需要 EOS 大厅，谁开房谁是主机，其他人按 IP 进 |
| EOS 隧道 | `0` | UDP 28015 | 保留官方邀请流程，只替换数据面，绕开中继 |

## 工作原理

### IP 直连模式

```
  friend A ──UDP 7777──┐
                       ├──> frps（公网）──> frpc ──> host:7777
  friend B ──UDP 7777──┘
```

1. 挂钩 `StaticLoadClass`：游戏要加载 `NetDriverEOS` 时换成 `UIpNetDriver`，
   主机因此用普通 UDP 7777 监听（日志 `IpNetDriver listening on port 7777`）。
2. 握手走 **TCP 7777**（与游戏的 UDP 7777 同号，端口空间独立）：
   客机输入 `join` 后先发 `HELLO`，主机按是否已开房回 `WELCOME`
   （0=可以进、1=还没开房、2=版本不一致），握手成功再调
   `UEngine::SetClientTravel("IP:7777?<登录串>")` 进图。
   IP 模式下不再使用 28015。
3. 登录串优先取配置 `login_options`，否则从游戏日志里抓
   `GetGameLoginOptions returning '...'`（含 `SonarPlayerId`），最后才退回 SteamID。
4. IP 模式下 EOS 语音没有会话，`UUWEVoiceChatWorldSubsystem::Tick` 会空指针崩溃，
   所以 `force_ip_driver=1` 时该 Tick 被跳过（语音因此不可用）。

### EOS 隧道模式（`force_ip_driver = 0`）

挂钩 `EOS_P2P_SendPacket` / `EOS_P2P_ReceivePacket` / `EOS_P2P_GetNextReceivedPacketSize`
（只处理 `socket_name`，默认 `GameNetDriver`），把负载装进 51 字节自定义头
（发送者 PUID、channel、分片号等），经独立 UDP socket 发给主机；主机按包内 PUID
学习 `PUID → 源地址` 并回包。直连被证实可用前仍走原版 EOS 发送，超时自动回退。

## 安装

mod 自带加载器：`dwmapi.dll` 是游戏启动时会加载的系统 DLL，这里换成代理，
在进程内启动 mod。**不需要 UE4SS**（当前版本没有可用的 UE4SS：
SN2 fork 会 `PS scan timed out`，上游 v4.0.0 进大厅后崩溃）。

1. 把 `dwmapi.dll` 复制到
   `Subnautica2\Binaries\Win64\`（与 `Subnautica2-Win64-Test.exe` 同目录）。
   日志写在同目录的 `sn2lan.log`。
2. Linux/Proton 需要让 Wine 优先加载这份 native DLL：

   ```
   WINEDLLOVERRIDES="dwmapi=n,b" %command%
   ```

   或在 prefix 里写注册表：

   ```
   wine reg add 'HKCU\Software\Wine\DllOverrides' /v dwmapi /d "native,builtin" /f
   ```
3. 卸载：删掉这一个文件即可，游戏本体没有改动。

**只有一个 DLL，不需要任何配置文件**：默认值就是推荐配置（IP 直连、握手端口 7777）。
只有当你想改端口、开调试日志或走 EOS 隧道时，才需要在同目录自己建一个
`config.ini`（可选，键见文末「配置」）。

## 开房（主机）

1. 启动游戏，**等主菜单完全出来**（EOS 登录最长约 1 分钟）。
   登录没完成就点创建会报 `Could not retrieve UniqueNetId for Player`。
2. 点「创建多人游戏」并进存档。控制台窗口这时会出现：

   ```
   net driver hook installed: StaticLoadClass -> UIpNetDriver (0.2.0.1-141370)
   handshake port 7777 (tcp) is listening
   room: open (this machine is listening)
   ```

3. 把 **UDP 7777**（游戏数据）和 **TCP 7777**（握手）映射到公网；
   frp 里就是同一个 `remotePort = 7777` 的两条 proxy（`type = "udp"` / `"tcp"`）。
4. 主机什么都不用输入，把公网地址和 7777 告诉朋友即可。

## 加入（客户端）

1. 启动游戏，等主菜单出现。控制台窗口会自动弹出。
2. 在控制台里输入：

   ```
   join 118.190.134.70:7777
   ```

   局域网就填内网地址，例如 `join 192.168.1.20:7777`。端口不写则用
   `control_port`（默认 7777）。
3. 控制台会回答其中一种：

   ```
   handshake ok, joining 118.190.134.70:7777 ...          成功，开始进图
   host is online, but it has not clicked Create multiplayer yet   主机还没开房
   handshake failed: ...                                   地址/frp/防火墙问题
   ```

4. 成功时日志出现：

   ```
   handshake ok, joining <host>:7777
   manual join: ClientTravel to <host>:7777?...
   ```

想省掉每次输入，可以在可选的 `config.ini` 里设置 `auto_connect`（见下）；IP 模式下
它不再等 EOS 隧道的主机信号，启动约 `auto_connect_delay` 秒后（再等最多 45 秒登录串）
自动 `join`。

> 第一次进图要在客户端编译地图着色器，可能超过引擎的 60 秒超时
> （游戏日志 `Connection TIMED OUT` 后被踢回大厅）。这是客户端的加载时间，不是
> 握手或 frp 的问题：再输入一次 `join` 即可，第二次因为着色器已缓存会快很多。

## 控制台窗口

游戏启动时会多出一个标题为 `SN2LAN - log console` 的窗口，内容和 `sn2lan.log`
相同（带时间），并接受命令：

| 命令 | 作用 |
| --- | --- |
| `join <ip[:port]>` | 握手并加入主机，例如 `join 1.2.3.4:7777` |
| `status` | 当前模式、握手端口是否在听、房间状态、玩家数、身份、hook 状态 |
| `port <n>` | 改握手端口（默认 7777，需与主机一致） |
| `version` | 打印 mod 版本 |
| `clear` | 清屏 |
| `help` | 命令列表 |

命令大小写不敏感；`connect` 是 `join` 的别名。窗口关掉不影响游戏，日志仍然写文件。

控制台是**独立的系统窗口**，点它就会从游戏手里抢走焦点：独占全屏下游戏可能因此
重新套用分辨率，看起来像“窗口乱跳”。把游戏设成**窗口化全屏（无边框）**即可
（见文末「排障」）。

## 身份：SteamID、SonarPlayerId 和游客

登录完成后游戏会生成登录串：

```
?SonarPlayerId=1234567?PlatformUserId=7656119XXXXXXXXXX?PlatformProvider=STEAM
```

- `PlatformUserId` 是 SteamID64，服务器靠它匹配玩家存档（物品、角色）。
- `SonarPlayerId` 由 `api.live.subnautica.net` 登录接口下发，需要能访问该域名。
- 接口不通时 `SonarPlayerId` 为空，但只要有 SteamID，主机存档仍能按 Steam 账号
  匹配到原来的 PlayerState；只有连 SteamID 都没有时才会变成「游客」，人物创建变灰。

客户端会先等 45 秒登录串，再退回 SteamID 连接；期间日志每 15 秒提示一次。
手动指定可以用可选 `config.ini` 的 `login_options`（原样拼在 `IP:7777` 后面）。

## 配置（可选）

分发包里不带配置文件。只有需要覆盖默认值时才在 DLL 同目录建 `config.ini`
（缺行即用默认值），常用的：

| 键 | 默认 | 说明 |
| --- | --- | --- |
| `enabled` | `true` | 总开关 |
| `force_ip_driver` | `1` | `1` 用 UIpNetDriver 直连；`0` 走 EOS 隧道 |
| `control_port` | `7777` | IP 模式 TCP 握手端口（与游戏 UDP 同号） |
| `bind_port` | `28015` | EOS 隧道本地端口；客户端建议 `0`（系统分配） |
| `host` / `host_port` | — | EOS 隧道模式下主机地址 |
| `auto_connect` | 空 | 可选：启动后自动进图地址，如 `1.2.3.4:7777`（IP 模式可用） |
| `auto_connect_delay` | `20` | 等多少秒再进（1–600）；之后还会最多等 45 秒登录串 |
| `login_options` | 空 | 手动指定登录串，空则自动抓日志 |
| `mtu` | `1400` | 隧道分片大小（512–2000） |
| `debug` | `false` | 详细日志（排障时打开） |

## frp

`deploy/frps.toml` 与 `deploy/frpc.toml` 是模板，需要映射：

- **TCP 7777 + UDP 7777**（IP 模式必需，同一个 remotePort）
- **UDP 28015**（仅 EOS 隧道模式）

`frpc.toml` 里的 `serverAddr` / `token` 改成自己的服务器。

## 已知限制

- EOS 语音聊天在 IP 模式下被禁用（第三方语音替代）。
- 没有游戏内叠加层：加入要在控制台窗口里输入 `join`（0.1.0 起）。
- 控制台是独立窗口，会抢焦点；独占全屏下切换焦点可能让游戏窗口重新套用分辨率。
- 依赖 Sonar 账号的功能（云端同步等）在 `SonarPlayerId` 为空时不可用。
- 只支持 IPv4；主机存档制，没有专用服务器。
- 主机和客户端必须使用同一游戏版本；主机崩溃/退出后客户端会断开。
- 仅供与同意使用 mod 的玩家联机，注意游戏 ToS 风险。

## 排障

日志：`Binaries\Win64\sn2lan.log`；游戏日志：
`Subnautica2\Saved\Logs\Subnautica2.log`。

| 现象 | 处理 |
| --- | --- |
| 没有控制台窗口 | `dwmapi.dll` 没被加载：确认放在 `Binaries\Win64\`，Proton 要设 `WINEDLLOVERRIDES="dwmapi=n,b"` |
| `EOS SDK module not found` | 仅 EOS 隧道模式需要；确认 `Engine\Binaries\Win64\EOSSDK-Win64-Shipping.dll` 存在 |
| `unsupported game build: expected the 0.2.0.1-141370 experimental executable` | 游戏不是 experimental 分支的构建；Steam → 属性 → 测试版 → `experimental` |
| `MH_CreateHook ... NOT_EXECUTABLE` | mod 与游戏版本不匹配 |
| 主机点创建报 `Could not retrieve UniqueNetId` | EOS 登录未完成，重启 Steam/游戏后再试 |
| `join` 提示 `cannot resolve host` | 地址写错，或用了域名但 DNS 不通 |
| `handshake ... no reply` | 主机侧没有 `handshake port 7777 (tcp) is listening`（没启动/旧 DLL），或 TCP 7777 没映射 |
| `handshake ... connect timeout` | TCP 7777 不通：frp 只映射了 UDP、防火墙、云安全组 |
| 握手成功但进不去 | 主机侧确认 `IpNetDriver listening on port 7777`；UDP 7777 是否映射 |
| 进图时被踢回大厅，日志 `Connection TIMED OUT` | 客户端首次加载/编译着色器超过 60 秒；再 `join` 一次，第二次会快很多 |
| 点控制台后游戏窗口跳动/变小 | 游戏用了独占全屏：设置里改成**窗口化全屏/无边框**，分辨率选显示器原生值；Linux+niri 可给游戏窗口加 `open-fullscreen true` 规则 |
| 进图瞬间崩溃 | 确认 `force_ip_driver=1` 且日志有 `voice chat tick suppressed` |
| 某位玩家掉帧/卡顿 | 与网络无关：先用单人模式对照，排查首次着色器编译、GC、机器性能 |
| 人物创建是灰的 | 登录串里连 SteamID 都没有，检查 `login_options` |

## 构建与测试

```
scripts/build.sh      # MinGW 交叉编译 sn2lan.dll + dwmapi.dll
scripts/test.sh       # 协议单测
scripts/test-tunnel-wine.sh       # Wine 下 UDP 隧道集成测试
scripts/test-integration-wine.sh  # 假 EOS DLL + 端到端
scripts/package.sh    # 生成单一 zip：dist/SN2LAN-<版本>.zip
```

线协议见 [`docs/protocol.md`](docs/protocol.md)，测试说明见
[`docs/testing.md`](docs/testing.md)。

## 许可

MIT；内嵌 MinHook（BSD 2-Clause），见 `LICENSE`。
