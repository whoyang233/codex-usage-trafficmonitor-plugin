# Codex Usage TMPlugin

原作者：**whoyang233**。按仓库 MIT License 发布。

在 TrafficMonitor 任务栏显示 **Codex 5 小时限额剩余百分比** 与 **每周限额剩余百分比** 的插件。

内置 `codex app-server --stdio` 客户端，**不需要** 单独运行 Node 监控服务。插件会自动启动 Codex 的 app-server 子进程并按 JSON-RPC 协议拉取用量，每 60 秒刷新一次。

## 功能

- 两个任务栏显示项：
  - **Codex 5h限额** — 显示 5 小时窗口的剩余百分比
  - **Codex 7d限额** — 显示 7 天（周）窗口的剩余百分比
- 自带资源占用进度条（TrafficMonitor 原生支持），按已用百分比绘制。
- 鼠标悬停提示显示套餐、剩余百分比、重置时间、可用重置额度；未提供的窗口会明确说明。
- 按 `windowDurationMins` 识别 5 小时（300 分钟）和每周（10080 分钟）窗口，兼容 Pro 系列仅返回每周额度的响应。
- 左键点击显示项立即触发刷新。
- 右键菜单「立即刷新 Codex 用量」命令。

## 依赖

- **不需要** Node.js、PowerShell 服务、外部 HTTP 接口。
- 需要本机已安装并登录的 **Codex 桌面版**（`%LOCALAPPDATA%\OpenAI\Codex\bin\*\codex.exe`），或 `codex.exe` 出现在 `PATH` 中。
- 需要 TrafficMonitor 1.82 及以上版本（支持插件系统，接口版本 8）。

## 构建

### 前置条件

- CMake 3.15+
- Visual Studio 2019/2022（含 C++ 桌面开发组件），或带 MSVC 的 Build Tools

### 编译步骤

```powershell
cd codex-usage-tmplugin
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

若使用 2019 工具链，把 `-G "Visual Studio 17 2022"` 换成 `-G "Visual Studio 16 2019"`。
产物为 `build/Release/CodexUsage.dll`。

## 安装

将 `CodexUsage.dll` 复制到 TrafficMonitor 主程序目录下的 `plugins\` 文件夹：

```powershell
# 常见路径，按实际安装位置调整
Copy-Item .\build\Release\CodexUsage.dll `
  "$env:LOCALAPPDATA\TrafficMonitor\plugins\CodexUsage.dll"
```

启动 TrafficMonitor，在右键菜单 →「其他功能」→「插件管理」中确认插件已加载。

### 1.0.1 兼容更新

旧版本把 `primary` 固定作为 5 小时额度、`secondary` 固定作为每周额度。部分 Pro 系列响应（已用本机 `prolite` 账户验证）只在 `primary` 返回每周窗口，导致每周额度错显在 5H 项，7D 项显示 `--%`。

现在按响应中的实际时长归类，不根据套餐名称推测额度。若只有每周窗口，7D 显示每周剩余百分比，5H 保持 `--%`，悬停说明“5h 窗口: 未提供”。如旧服务端省略或返回空的窗口时长，则保留原有 `primary` / `secondary` 映射。

多额度列表中优先选择 `codex`；列表为空、缺少 `codex` 或该项没有可用窗口时，回退到有效的旧版 `rateLimits`。其他模型的额度不会冒充 Codex 通用额度，未知窗口时长不会标成 5H / 7D，空值不会当作 0% 已用。账户元信息读取失败不再阻止额度读取，套餐信息也可从额度响应获取。

退出 TrafficMonitor 后替换 `plugins\CodexUsage.dll`，再重新启动。升级前可保留旧 DLL 以便回滚。

### 启用显示项

1. 右键任务栏窗口 →「任务栏窗口设置」→「显示设置」
2. 勾选 **Codex 5h限额** 与 **Codex 7d限额**
3. （可选）在「文本颜色」里为两项设置颜色

## 工作原理

1. 插件加载时（`OnInitialize`）后台启动 `codex.exe app-server --stdio` 子进程，进程隐藏无窗口。
2. 通过子进程 stdin/stdout 以换行分隔的 JSON-RPC 通信：
   - `initialize` / `initialized` 握手
   - `account/read` 获取账户类型与计划
   - `account/rateLimits/read` 获取当前可用的限额窗口，按时长映射到 5h 与 7d 显示项
3. 后台轮询线程每 60 秒刷新一次；进程意外退出会自动重启并重新握手。
4. 主线程在 `DataRequired` 回调中读取缓存快照，更新显示文本与进度条。
5. 插件**不读取、不保存、不输出** OAuth 令牌或 API Key，所有认证由已登录的 Codex 子进程处理。

## 目录结构

```
codex-usage-tmplugin/
├─ CMakeLists.txt
├─ include/
│  ├─ PluginInterface.h      # TrafficMonitor 插件接口（从官方仓库拷贝）
│  └─ mini_json.hpp          # 单头 JSON 解析器
└─ src/
   ├─ CodexUsagePlugin.h
   ├─ CodexUsageParser.h     # 额度选择与窗口归类
   └─ CodexUsagePlugin.cpp   # 含 app-server 客户端、显示项、插件入口
```

## 已知限制

- 仅 Windows（TrafficMonitor 本身为 Windows 软件）。
- 依赖 Codex app-server 的 `account/rateLimits/read` 与 `account/read`；API Key 或 Bedrock 身份可能不支持。
- 首次刷新前或服务端未提供该窗口时显示 `--%`；app-server 启动通常需要 1–3 秒。
- 若 Codex 未登录，子进程握手会失败，显示项将保持 `--%` 并在 tooltip 提示错误。

## 验证

默认构建包含回归测试，覆盖每周窗口在 `primary`、窗口顺序变化、旧版无时长响应、空额度列表回退、多额度选择、空值和异常百分比，以及实际显示项更新。

```powershell
ctest --test-dir build -C Release --output-on-failure
```

可选的本机集成验证需要已登录的 Codex；会启动隐藏的 app-server，只读额度，检查显示文本和悬停提示，不消耗模型推理额度，输出仅包含套餐和剩余百分比：

```powershell
.\build\Release\CodexUsageTests.exe --live
```

仅构建插件可在 CMake 配置时传入 `-DBUILD_TESTING=OFF`。

额度协议依据：[OpenAI 官方 app-server 文档](https://learn.chatgpt.com/docs/app-server)。
