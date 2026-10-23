# Codex Usage TrafficMonitor Plugin

在 TrafficMonitor 任务栏中显示 Codex 的 **5 小时和每周剩余额度**，支持自动布局和黑白灰显示。

原作者：**whoyang233**。遵循仓库 [LICENSE](LICENSE)。

[下载最新 DLL](https://github.com/whoyang233/codex-usage-trafficmonitor-plugin/releases/latest) · [v1.0.3 发布说明](https://github.com/whoyang233/codex-usage-trafficmonitor-plugin/releases/tag/v1.0.3)

## 显示效果

![额度显示预览](docs/display-preview.png)

上图使用真实插件绘制函数和模拟额度生成。上方依次展示双额度、仅每周额度、无色模式、0% 和 100%；下方展示与网速、CPU、内存文字并排时的效果。此图为离屏预览。

- **双额度**：上行 `5H`，下行 `7D`，数值下方显示细横向进度条。
- **仅每周额度**：已识别的 Pro 系列、Business、Enterprise 等套餐，在成功读取每周额度且未提供 5 小时窗口时，自动隐藏 5H；7D 的标签在上、数字在下，右侧细进度条从上向下填充，使用任务栏双行高度。
- **透明背景**：不绘制整块彩色底板、卡片边框或阴影，保留宿主背景。标签和数字默认白色，并分别跟随 TrafficMonitor 的标签和数值文字颜色设置。
- **无色模式**：只使用黑白灰显示文字和进度，自定义文字颜色也会转换为灰阶。

进度条表示**剩余额度**。彩色模式下，剩余 ≥80% 为绿色，30–79% 为黄色，<30% 为红色。`7D` 表示每周窗口，不是 7 小时。

## 安装与升级

### 环境要求

- Windows x64；Release 中的 DLL 适用于 **64 位 TrafficMonitor**。
- TrafficMonitor 1.82+，宿主需支持插件接口版本 8；全高布局依赖该接口的独占双行功能。
- 已安装并登录 Codex。插件从 `PATH` 中查找 `codex.exe`，或使用 `%LOCALAPPDATA%\OpenAI\Codex\bin\*\codex.exe`。
- 插件内置 app-server 客户端，无需另外运行 Node.js、PowerShell 监控服务或外部 HTTP 服务。

### 安装步骤

1. 从 [Release](https://github.com/whoyang233/codex-usage-trafficmonitor-plugin/releases/latest) 下载 `CodexUsage.dll`。
2. 退出 TrafficMonitor。升级时先备份原来的 `plugins\CodexUsage.dll`，再将新 DLL 放入 TrafficMonitor 主程序目录的 `plugins` 文件夹。
3. 重启 TrafficMonitor，在「其他功能 → 插件管理」中确认 Codex Usage 已加载，版本为 `1.0.3`。
4. 在「任务栏窗口设置 → 显示设置」中勾选 **Codex 额度**。

**从 1.0.0 / 1.0.1 升级时，需要重新勾选一次「Codex 额度」。** 原有两个显示项已合并为一个自动布局显示项，避免隐藏 5H 后留下空白占位。原来的轮询间隔配置继续有效。

## 设置与操作

| 操作 | 作用 |
| --- | --- |
| 左键单击显示项 | 立即刷新额度 |
| 右键插件菜单「立即刷新 Codex 用量」 | 立即刷新额度 |
| 右键插件菜单「无色模式（黑白灰）」 | 切换无色模式，勾选状态代表已启用 |
| 插件管理 → Codex Usage → 选项 | 设置轮询间隔与无色模式 |
| TrafficMonitor 文字颜色设置 | 分别调整标签与数值文字颜色 |

默认每 60 秒刷新一次，可设置为 15–3600 秒。设置保存至 TrafficMonitor 插件配置目录中的 `codex_usage.ini`：

```ini
[settings]
pollIntervalSec=60
monochrome=0
```

`monochrome=1` 开启无色模式，`0` 使用彩色细进度条。

## 额度读取与异常显示

插件在后台启动隐藏的 `codex.exe app-server --stdio` 子进程，通过 JSON-RPC 的 `account/read` 和 `account/rateLimits/read` 获取套餐与额度，缓存结果供 TrafficMonitor 绘制。子进程意外退出时会尝试重启。

- 根据 `windowDurationMins` 识别 5 小时（300 分钟）与每周（10080 分钟）窗口，不固定假定 `primary` 一定是 5 小时额度。旧服务端省略或返回空的窗口时长时，保留历史位置映射。
- 优先选择多额度列表中的 `codex`；无可用窗口时回退到有效的旧版 `rateLimits`，不混用其他模型的额度。
- 只有有效的每周额度响应且确认没有 5 小时窗口时，才对已识别的 Pro 系列及更高套餐收起 5H。套餐或可用窗口变化后自动调整布局。
- 已有有效结果时，单次刷新无结果、超时或启动/握手异常会保留上一次的数值、布局和重置时间；连续第二次失败才清空并显示 `--%`。任意一次有效额度刷新都会重置连续失败计数。失败按完整刷新尝试计数，不按界面重绘次数或重复断线通知计数；缓存仅保留在当前进程内存中。
- 首次刷新前、尚无有效缓存、未知套餐，或已报告 5 小时窗口但用量未知时，保留相应占位。未知用量不会显示成 100% 剩余；鼠标悬停可查看套餐、重置时间、未提供的窗口或连续失败后的错误信息。
- API Key 或 Bedrock 身份可能不支持订阅额度查询。未知窗口时长不会标为 5H / 7D。

插件不直接读取、保存或输出 OAuth 令牌与 API Key，认证由已登录的 Codex 子进程处理。协议参考：[OpenAI app-server 文档](https://learn.chatgpt.com/docs/app-server)。

## 构建与验证

需要 CMake 3.15+、Visual Studio 2019/2022 或 MSVC Build Tools，以及 Windows SDK 和 C++ 桌面开发组件。

```powershell
git clone https://github.com/whoyang233/codex-usage-trafficmonitor-plugin.git
cd codex-usage-trafficmonitor-plugin
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

使用 Visual Studio 2019 时，将生成器改为 `Visual Studio 16 2019`。插件产物为 `build/Release/CodexUsage.dll`。仅构建插件时，可在配置命令中添加 `-DBUILD_TESTING=OFF`。

回归测试覆盖额度格式兼容、自动布局与恢复、透明背景、竖向进度方向、0% / 100% 边界、灰阶像素、绘制边界，以及无色模式的保存和恢复；缓存验证覆盖首次失败保留、连续第二次失败清空、成功后重置计数、0% / 100% 以及清空后恢复。

可选的本机集成验证需要已登录的 Codex，只读查询额度，不发起模型推理请求：

```powershell
.\build\Release\CodexUsageTests.exe --live
```

生成离屏绘制预览，不访问账户：

```powershell
.\build\Release\CodexUsageTests.exe --preview display-preview.bmp
```

本次发布已通过 Windows x64 编译、回归测试和本机 Pro Lite 额度读取验证；修正后的显示尚未在 TrafficMonitor 任务栏中完成安装验证。

## 更新记录

- **1.0.3**：增加刷新结果缓存；首次失败保留上次显示，连续第二次失败清空，成功刷新后重新计数。
- **1.0.2**：合并为自动布局显示项；支持仅周额度时隐藏 5H、全高竖向细进度、透明背景、跟随宿主文字颜色、可保存的无色模式。
- **1.0.1**：修复 Pro 系列响应中每周窗口位于 `primary` 时的额度错位问题，补充多额度列表回退及格式兼容。
- **1.0.0**：首次发布，内置 app-server 额度读取与任务栏显示。
