# 测试与验证

## 自动测试（Linux）

需要 `x86_64-w64-mingw32-g++` 与 `wine`。

| 命令 | 覆盖 |
| --- | --- |
| `./scripts/test.sh` | 协议单测：分片/重组、坏帧、超时丢弃、在途消息上限、接收队列上限 |
| `./scripts/test-tunnel-wine.sh` | Wine 下真实 UDP 回环 + 分片重组（18 项） |
| `./scripts/test-integration-wine.sh` | 端到端：假 `EOSSDK-Win64-Shipping.dll` + 两个进程 + 真实 hook |
| `./scripts/build.sh` | 交叉编译 `sn2lan.dll` 与 `dwmapi.dll` |
| `./scripts/package.sh` | 生成单一包 `dist/SN2LAN-<version>.zip` |

`test-integration-wine.sh` 在 `build/integration/` 放一个假的
`EOSSDK-Win64-Shipping.dll`（P2P 函数永远返回「没有包」），两个 `harness.exe`
分别以 host/client 角色通过 `sn2lan.dll` 的导出函数收发。通过标准：

- host 学到 client 的 PUID 与源地址，收到 4000 字节（跨 MTU 分片）的包；
- client 在收到 host 回包后转入直连（日志 `direct tunnel to host is alive`）；
- 引导阶段 client 的包仍走 EOS（`eos_sends > 0`），之后
  `direct_sends` 增长、`parse_errors=0`。

这套测试只覆盖 **EOS 隧道**（`force_ip_driver=0`）；IP 直连模式依赖引擎的
`UIpNetDriver`，只能在真机游戏里验证。

## 真机测试（Windows，IP 直连模式）

所有玩家都使用同一份包、同一个游戏分支（Steam → 属性 → 测试版 →
`experimental`，版本 0.2.0.1-141370）。控制台第一行的 `SN2LAN 0.1.0 ...`
应完全一致。

### 主机

1. 把 `dwmapi.dll` 放进 `Subnautica2\Binaries\Win64\`（只需这一个文件，不需要配置）
   （不需要 UE4SS；当前所有 UE4SS 都不支持这个构建）。
2. 启动 Steam 并登录，再启动游戏，**等主菜单完全出来**（EOS 登录最长约 1 分钟）。
   控制台窗口标题是 `SN2LAN - log console`。
3. 点「创建多人游戏」并进存档。控制台依次出现：

   ```
   net driver hook installed: StaticLoadClass -> UIpNetDriver (0.2.0.1-141370)
   handshake port 7777 (tcp) is listening
   room: open (this machine is listening) - friends can join now
   ```

   游戏日志同时出现 `IpNetDriver listening on port 7777`。

4. 公网联机时把 **TCP 7777 + UDP 7777** 都映射出去（frp 用同一 `remotePort`）。
5. 在控制台输入 `status` 应看到 `room : open`、`handshake : tcp 7777 (listening)`。

### 客机

1. 只放 `dwmapi.dll` 这一个文件，**不需要改任何配置**。
2. 启动游戏，等主菜单出现，然后在控制台窗口输入：

   ```
   join <主机地址>:7777
   ```

   局域网用内网地址（`join 192.168.1.20:7777`），公网用映射后的地址。
3. 控制台会回答其中一种：

   ```
   handshake ok, joining <host>:7777 ...                          成功，开始进图
   host is online, but it has not clicked Create multiplayer yet  主机还没开房
   handshake failed: ...                                          地址/frp/防火墙问题
   ```

4. 日志：

   ```
   handshake ok, joining <host>:7777
   manual join: ClientTravel to <host>:7777?PlatformUserId=...
   ```

   游戏日志 `Subnautica2\Saved\Logs\Subnautica2.log` 出现
   `Welcomed by server (Level: /Game/Maps/Main/L_Main)` 即已进入主机世界。

5. 客户端**第一次**进图要编译地图着色器，可能超过引擎的 60 秒超时：
   日志出现 `UNetConnection::Tick: Connection TIMED OUT` 后被踢回大厅。
   再执行一次 `join` 即可（着色器已缓存，第二次通常 10–30 秒进图）。

### 免输入的自动加入（可选）

在 DLL 同目录自建 `config.ini`：

```ini
[tunnel]
auto_connect = <host>:7777
auto_connect_delay = 3
```

启动后 `auto_connect_delay` 秒 + 最多 45 秒等登录串，然后自动握手进图；
IP 模式下不需要 EOS 隧道的主机信号（`hostReady`）。

### 控制台可用命令

`join <ip[:port]>`、`status`、`port <n>`、`version`、`clear`、`help`。

## 排查顺序

| 现象 | 先看 |
| --- | --- |
| 没有控制台窗口 | `dwmapi.dll` 没放到 `Binaries\Win64\`，或被别的 `dwmapi.dll` 抢先加载；Proton 需 `WINEDLLOVERRIDES="dwmapi=n,b"` |
| `unsupported game build: expected the 0.2.0.1-141370 experimental executable` | 游戏不是 experimental 分支构建 |
| `MH_CreateHook ... NOT_EXECUTABLE` | mod 与游戏版本不匹配 |
| `join` 提示 `usage: join ...` | 没带地址，或端口不是数字 |
| `handshake failed: ... cannot resolve host` | 域名写错或 DNS 不通 |
| `handshake failed: ... no reply` | 主机侧没有 `handshake port 7777 (tcp) is listening`（没启动/旧 DLL），或 TCP 7777 没映射 |
| `handshake failed: ... connect timeout` | TCP 7777 不通：frp 只映射了 UDP、防火墙、云安全组 |
| 握手成功但进不去 | 主机侧看 `IpNetDriver listening on port 7777`；UDP 7777 是否映射；进图瞬间是否崩溃（语音 Tick） |
| 某位玩家掉帧、卡顿 | 与网络无关：先单人模式对照，检查是否首次着色器（PSO）编译、GC 或机器性能 |

## 回归 EOS 隧道模式（可选）

把两端 `force_ip_driver` 改成 `0`，走官方邀请流程：

- 主机：`role = host`、`bind_port = 28015`（或任意）；
- 客户端：`role = client`、`host` = 主机公网地址、`host_port` = 映射端口；
- 日志：`EOS P2P hooks installed (socket filter: GameNetDriver)`；主机
  `peer <PUID> learned at <ip:port>`；客户端 `direct tunnel to host is alive`；
- 60 秒一条 `health:`，`direct_sends` / `direct_receives` 持续增长、
  `parse_errors` 保持 0；若只有 `eos_fallback_sends` 增长，说明直连没建立，
  检查 frp UDP 映射、防火墙、`bind_address`（应为 `0.0.0.0`）。
