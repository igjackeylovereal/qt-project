<p align="center">
  <h1 align="center">局域网即时通讯与文件分发系统</h1>
  <p align="center">基于 C++ / Qt 5.14 的 C/S 架构即时通讯系统</p>
</p>

<p align="center">
  <img src="https://img.shields.io/badge/language-C%2B%2B11-blue" alt="language">
  <img src="https://img.shields.io/badge/Qt-5.14.2-green" alt="Qt">
  <img src="https://img.shields.io/badge/database-MySQL-orange" alt="MySQL">
  <img src="https://img.shields.io/badge/platform-Windows-lightgrey" alt="platform">
  <img src="https://img.shields.io/badge/license-MIT-yellow" alt="license">
</p>

---

## 项目简介

### 当前版本：秒传与断点续传（2026-11-04）

在秒传上新增持久检查点、顺序偏移续传、暂停/恢复/取消与重新登录后的任务恢复。保持原账号数据库表结构；Prepare协议升级到version=2，客户端与服务端必须同时重新构建。

- 秒传：后台计算 SHA-256，服务端核验本账号已完成内容，使用硬链接复用文件；命中时不发送文件主体。
- 分片上传：按顺序发送，每片最多 256 KiB；服务端写入、flush 并提交检查点后才确认进度。
- 断点续传：使用任务 ID 和磁盘检查点，重新登录后可恢复上传；恢复前重新检查源文件，完成后校验整文件大小与摘要。
- 任务控制：显示进度、速度和状态，支持暂停、恢复、取消。
- 构建：`build-fast-upload.ps1`；四组测试：`test-upload.ps1`。
- 运行新构建时保持原服务端工作目录，避免相对文件根变化。当前使用单服务端和支持同卷硬链接的本地文件系统。

2026-11-27 推送前验证：客户端和服务端 Debug 构建通过；秒传核心 25 项、续传核心 33 项、秒传 TCP 7 个场景、续传 TCP 17 项检查通过。TCP 测试使用测试身份注入，真实数据库登录、聊天及全部文件管理回归未验证；跨机器弱网、磁盘满、断电和超 4 GiB 文件也未验证。

本项目采用 C/S 架构，提供**注册登录、好友管理、私聊、在线用户列表和文件传输**功能。自定义二进制应用层协议处理 TCP 粘包/拆包；socket 在事件循环线程中收发，耗时上传文件操作通过 QtConcurrent 投递到工作线程。

**技术栈**：C++11、Qt Widgets、Qt Network、QtConcurrent、MySQL/MariaDB

---


## 系统架构

```
┌─────────────────────────────┐
│         Client 客户端         │
│  client | index | friend     │
│  chat | onlineuser | file    │
│  uploader | reshandler       │
└──────────────┬──────────────┘
               │  TCP (自定义 PDU 协议)
┌──────────────┴──────────────┐
│         Server 服务端         │
│  server | mytcpserver        │
│  mytcpsocket | msghandler    │
│  operatedb | clienttask      │
└──────────────┬──────────────┘
               │
┌──────────────┴──────────────┐
│           MySQL 数据库        │
└──────────────────────────────┘
```

---

## 快速开始

### 环境要求

- **Qt** 5.14.2（MinGW 7.3 64-bit）
- **MySQL** 5.7+
- **Windows** 10/11

### 构建

```bash
# 服务端
cd Server
qmake Server.pro
mingw32-make

# 客户端
cd Client
qmake Client.pro
mingw32-make
```

### 配置文件

`Client/connect.config` 和 `Server/connect.config` 格式相同：

```
127.0.0.1       # 服务端 IP
5000            # 端口号
D:/server_root  # 文件存储根目录
```

### 运行

1. 启动 MySQL，创建数据库和用户表
2. 启动 `Server.exe`
3. 启动 `Client.exe` → 注册 → 登录

---

## 功能清单

- 用户注册与登录（输入校验、状态管理）
- 查找用户（判断存在性、在线状态）
- 在线用户列表（实时刷新、双击添加好友）
- 好友管理（双向确认添加、删除、列表刷新）
- 私聊（一对一实时消息）
- 文件系统（目录浏览、新建文件夹、删除、重命名）
- 文件上传（分片传输、异步发送、跨线程安全）

---

## 协议设计

自定义二进制应用层协议，解决 TCP 字节流传输中的粘包与拆包问题。

### PDU 结构体

```cpp
struct PDU {
    uint uiTotalLen;    // 总长度 = sizeof(PDU) + uiMsgLen
    uint uiMsgLen;      // 柔性数组长度
    uint uiType;        // 消息类型（枚举值）
    char caData[64];    // 固定 64 字节参数区
    char caMsg[];       // 柔性数组，变长消息体
};
```

**设计要点**：
- `uiTotalLen` 用于接收端判断一条消息是否完整接收（粘包处理的核心）
- `caData[64]` 用于短参数（用户名、密码），`caMsg[]` 用于长数据（聊天内容、文件路径）
- 消息类型成对设计：`REQUEST`（客户端→服务端）与 `RESPOND`（服务端→客户端）

### 消息类型

| 业务 | REQUEST | RESPOND |
|------|---------|---------|
| 注册 | `REGIST_REQUEST` | `REGIST_RESPOND` |
| 登录 | `LOGIN_REQUEST` | `LOGIN_RESPOND` |
| 添加好友 | `ADD_FRIEND_REQUEST` | `ADD_FRIEND_RESPOND` |
| 聊天 | `CHAT_REQUEST` | `CHAT_RESEND` |
| 文件操作 | `MKDIR_REQUEST` 等 | `MKDIR_RESPOND` 等 |

---

## 客户端模块

| 模块 | 文件 | 职责 |
|------|------|------|
| 接入与会话 | `client.h/.cpp` | TCP 连接、收发消息、粘包/半包处理 |
| 响应处理 | `reshandler.h/.cpp` | 服务端回复分流到 UI 动作 |
| 主界面编排 | `index.h/.cpp` | 好友页/文件页导航切换 |
| 好友管理 | `friend.h/.cpp` | 查找用户、添加/删除好友 |
| 在线用户 | `onlineuser.h/.cpp` | 在线用户列表、双击添加好友 |
| 即时聊天 | `chat.h/.cpp` | 私聊窗口、消息收发 |
| 文件管理 | `file.h/.cpp` | 目录浏览、文件操作、上传 |
| 上传控制 | `uploader.h/.cpp` | 后台哈希、顺序分片、确认进度、任务恢复与控制 |

### 消息收发流程

```
on_xxx_clicked()      → 收集输入 → 构造 PDU → 设置 uiType
        ↓
sendMsg(pdu)          → socket.write() → free(pdu)
        ↓
    [TCP 传输]
        ↓
recvMsg()             → readAll → buffer.append → while 循环拆包
        ↓                         ↑
handleMsg(pdu)        → switch(uiType) → ResHandler::xxx()
        ↓
ResHandler            → 取结果 → 更新 UI
```

**粘包处理核心**：`recvMsg()` 中用 `QByteArray buffer` 积累数据，通过 `uiTotalLen` 判断单条消息是否完整，不完整则 `break` 等待下次触发。

---

## 服务端模块

| 模块 | 文件 | 职责 |
|------|------|------|
| 启动配置 | `server.h/.cpp` | 读配置、启动监听 |
| 连接接入 | `mytcpserver.h/.cpp` | 接收连接、维护在线列表、消息转发 |
| 连接会话 | `mytcpsocket.h/.cpp` | 每连接收发、拆包、业务分派 |
| 业务处理 | `msghandler.h/.cpp` | 注册、登录、好友、聊天、文件请求处理 |
| 数据库 | `operatedb.h/.cpp` | MySQL 增删改查 |
| 上传服务 | `fastupload.h/.cpp` | 秒传、分片校验、完成发布与取消 |
| 上传检查点 | `uploadcheckpoint.h/.cpp` | 磁盘任务元数据、单写入者锁与恢复 |

### 请求处理流程

```
incomingConnection()  → new MyTcpSocket → 加入在线列表 → 绑定事件循环信号
        ↓
recvMsg()             → readAll → buffer → while 拆包
        ↓
handleMsg()           → switch(uiType) → MsgHandler::xxx()
        ↓
业务处理              → 查 MySQL / 操作文件系统；耗时上传操作投递工作线程
        ↓
构造 RESPOND PDU      → sendMsg 回复 / resend 转发
```



---




## 构建与测试入口

- 两端构建：[build-fast-upload.ps1](build-fast-upload.ps1)。
- 四组核心与 TCP 测试：[test-upload.ps1](test-upload.ps1)。
- 中文路径需要映射时：[Map-QtWorkspace.ps1](Map-QtWorkspace.ps1)。

## WebRTC 发布构建与自检

Windows Qt 6 MSVC x64 **Release** 客户端默认启用 WebRTC，使用 C++20、MSVC STL 和 `/MD`。项目验证使用 Qt 6.10.3 和 MSVC2022。Qt 5、非 MSVC 或 Debug 的默认构建无需此 SDK。若要用受支持的 Release Kit 构建普通客户端，可传 `CONFIG+=no_webrtc`。

依赖需单独准备在源码仓库之外：WebRTC 固定提交为 `2ee3d0ca17c93bc2e8519efb6cb27625cf3efefd`，其配套 depot_tools 固定为 `8efa575d754b8703d99b0f827528e45aeaa167aa`。先同步该提交的 DEPS 并完成官方构建准备，将源码放在 `<依赖根目录>/checkout/src`、depot_tools 放在 `<依赖根目录>/depot_tools`；VS 2022 需有 x64 C++ 与 MFC/ATL，SDK 使用 10.0.26100.4654。随后在源码仓库执行：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\prepare-webrtc-sdk.ps1 -DependencyRoot D:\webrtc-m144
```

[SDK 构建脚本](prepare-webrtc-sdk.ps1)核验固定提交、保留 CRT 配置备份并应用 `/MD` 调整，自动补齐聚合目标中的 builtin 视频编码/解码工厂依赖，构建 Release 静态库，再导出本地 `package` 中的库、Qt 配置、版本及哈希记录和许可证。包内配置仍引用同版源码及生成头文件目录，使用期间需保留依赖树，不能只复制 webrtc.lib 或把该目录当成可独立分发的 SDK。脚本保留根 BUILD.gn 修改前备份及差异，并在版本清单记录该补丁的哈希；重复执行不会重复添加依赖。仅导出模式（-PackageOnly）发现依赖缺失时会要求先构建。依赖树、package 和构建产物不提交到本仓库。

SDK 默认从 `D:/webrtc-m144/package` 读取。安装在其他位置时，通过 qmake 的 `WEBRTC_PACKAGE` 参数或同名环境变量指定路径。在已初始化 VS x64 工具链、Qt 与 depot_tools 的终端，新建独立构建目录后执行：

```text
qmake ../Client/Client.pro -spec win32-msvc CONFIG-=debug CONFIG+=release
nmake
Client.exe --webrtc-check
```

诊断在原客户端内执行三轮引擎/连接对象创建与释放，并输出设备数量，不登录账号、不交换信令、不采集音视频。摄像头数量为 `-1` 表示枚举不可用，不等同于零台设备。退出码 0 表示诊断通过，1 表示诊断失败，2 表示运行的是未启用 WebRTC 的客户端。设备枚举通过不代表媒体通话通过；Debug 不得链接此 Release 包。

## 一对一音视频通话雏形

启用 WebRTC 的客户端正常启动后，好友聊天窗口提供“语音通话”和“视频通话”入口。普通构建保留原有功能，通话按钮禁用。两端需要同时升级：新增 PDU 类型 200 承载 version=1 的 JSON 信令，原消息类型和上传数据格式不变；旧服务端不支持通话，旧客户端不会响应来电。

已接入：通话前选择麦克风、扬声器和摄像头，来电接听/拒绝，主叫取消，双方挂断，单通话忙线、离线和超时处理，麦克风静音，摄像头关闭/重开，以及本地/远端画面。摄像头不可用时继续协商音频和接收远端视频；语音模式不启动摄像头。服务端使用连接认证身份、参数化好友关系查询和会话参与者检查，不新增数据库表。

媒体在 WebRTC 线程运行，回调排队交给 Qt；画面只保留最新一帧，由 UI 定时刷新。挂断、断线及退出会释放媒体对象和设备；异步消息检查 callId，避免旧通话回调进入下一通呼叫。来电等待 30 秒，初次媒体连接最多 45 秒。媒体连接中断时显示恢复状态，主叫发起 ICE 重新协商，等待最多 15 秒；每通最多三次主动重连。信令 TCP 断开则结束本次通话，需要重新登录后重新呼叫，不跨账号恢复通话。

运行步骤：

1. 用现有方式构建并运行更新后的 Server，保持原来的服务端工作目录和文件根。
2. 在 Qt Creator 选择 Qt 6.10.3 MSVC2022 64bit Kit 和 Release。使用默认 SDK 路径时 qmake 额外参数留空，重新运行 qmake 并构建 Client。准备好匹配的 Qt DLL，直接启动生成的 `Client.exe`。
3. 使用两个已有真实账号登录，确保双方已是好友；打开好友聊天窗口，选择语音或视频，选好设备后点击“发起呼叫”。对方可以在来电窗口选择设备后接听或拒绝。同机试用建议使用耳机，避免扬声器与麦克风反馈。

部署配置：将 [call-config.example.json](call-config.example.json) 复制为可执行文件旁的 `call-config.json`，或通过环境变量 `QT_CHAT_CALL_CONFIG` 指定文件路径。客户端读取 `network.serverHost/serverPort`，服务端读取 `network.listenHost/listenPort`；未提供配置时继续使用原资源端点，文件根不由该配置改变。示例端口仅是示例，使用时让两端端口一致。支持客户端 DNS 主机名；服务端监听地址使用本机有效 IP。迁移时分别调整连接目标和监听地址。

`iceServers` 为数组，每项包含 `urls` 字符串数组，可选 `username` 和 `credential`。未配置 ICE 服务时先验证本机和局域网；跨公网仍需要可达的信令入口以及合适的 STUN/TURN 部署。真实 TURN 凭据只放受控的本地配置，不提交到仓库或写入日志。配置服务地址不代表服务器已部署或网络可达。

验证入口：

- [test-call.ps1](test-call.ps1)：呼叫状态、权限及注入身份的 TCP 信令检查；不连接真实账号数据库。
- 启用 WebRTC 的客户端运行 `Client.exe --webrtc-call-check`：两轮进程内双向合成视频协商、接收及 ICE 重新协商，使用虚拟音频设备，不采集真实麦克风或摄像头，不登录账号。退出码 0 为通过、1 为失败、2 为未启用 WebRTC。
- [test-upload.ps1](test-upload.ps1)：既有四组上传回归。

当前交付为雏形。合成媒体检查不能替代真实双账号、实际声音、摄像头权限/占用、两机局域网、弱网及公网验证。通话初始化仍有同步设备操作，尚无 UI 响应时间或通话质量承诺。暂未实现多人、屏幕共享、通话中切换设备、热插拔或信令断开后的原通话恢复；短时网络恢复也需在真实网络验证。
