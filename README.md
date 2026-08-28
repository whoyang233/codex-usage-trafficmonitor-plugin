# Codex Usage TMPlugin

在 TrafficMonitor 任务栏显示 **Codex 5 小时限额剩余百分比** 与 **每周限额剩余百分比** 的插件。

内置 `codex app-server --stdio` 客户端，**不需要** 单独运行 Node 监控服务。插件会自动启动 Codex 的 app-server 子进程并按 JSON-RPC 协议拉取用量，每 60 秒刷新一次。

## 功能

- 两个任务栏显示项：
  - **Codex 5h限额** — 显示 5 小时窗口的剩余百分比
  - **Codex 7d限额** — 显示 7 天（周）窗口的剩余百分比
- 自带资源占用进度条（TrafficMonitor 原生支持），按已用百分比绘制。
- 鼠标悬停提示显示剩余百分比、重置时间、可用重置额度。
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

### 启用显示项

1. 右键任务栏窗口 →「任务栏窗口设置」→「显示设置」
2. 勾选 **Codex 5h限额** 与 **Codex 7d限额**
3. （可选）在「文本颜色」里为两项设置颜色

## 工作原理

1. 插件加载时（`OnInitialize`）后台启动 `codex.exe app-server --stdio` 子进程，进程隐藏无窗口。
2. 通过子进程 stdin/stdout 以换行分隔的 JSON-RPC 通信：
   - `initialize` / `initialized` 握手
   - `account/read` 获取账户类型与计划
   - `account/rateLimits/read` 获取 5h 与 7d 限额窗口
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
   └─ CodexUsagePlugin.cpp   # 含 app-server 客户端、显示项、插件入口
```

## 已知限制

- 仅 Windows（TrafficMonitor 本身为 Windows 软件）。
- 依赖 Codex app-server 的 `account/rateLimits/read` 与 `account/read`；API Key 或 Bedrock 身份可能不支持。
- 首次刷新前显示 `--%`；app-server 启动通常需要 1–3 秒。
- 若 Codex 未登录，子进程握手会失败，显示项将保持 `--%` 并在 tooltip 提示错误。
