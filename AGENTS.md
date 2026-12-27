<!-- FOR AI AGENTS - Human readability is a side effect, not a goal -->
<!-- Managed by agent: keep sections and order; edit content, not structure -->
<!-- Last updated: 2026-12-27 | Last verified: 2026-12-27 -->

# AGENTS.md

**Precedence:** the **closest `AGENTS.md`** to the files you're changing wins. Root holds global defaults only.

## 项目

- Windows 原生 Skills 浏览、分类、翻译与快速调用工具
- 技术栈：C++20 + Win32 + WebView2 + 原生 HTML/CSS/JS
- 许可证：GPL-3.0

## 目录结构

| 路径 | 责任 |
| --- | --- |
| `src/app/` | 应用宿主、Win32 窗口、WebView2 初始化、命令分发 |
| `src/bridge/` | WebView 消息协议、JSON 请求/响应封装与命令处理器桥接 |
| `src/core/` | 配置、`SKILL.md` 扫描与解析、分类、文件监听 |
| `src/net/` | WinHTTP、模型客户端、翻译与输出清洗 |
| `src/platform/` | 剪贴板、DPAPI、文件夹选择 |
| `web/` | WebView2 界面源码，构建时内嵌进 exe |
| `assets/` | 图标、`app.rc`、内嵌资源脚本 `web.rc` |
| `tests/` | CTest 单元测试 |
| `CMakeLists.txt` | 依赖、目标、资源嵌入、编译选项 |
| `CMakePresets.json` | `windows-x64` 配置与 Debug/Release 构建预设 |

## 构建与测试

在 Visual Studio 2022 Developer PowerShell（x64）中执行：

| 目的 | 命令 |
| --- | --- |
| 配置 | `cmake --preset windows-x64` |
| Release 构建 | `cmake --build --preset release` |
| Debug 构建 | `cmake --build --preset debug` |
| 单元测试 | `ctest --test-dir .\build\windows-x64 -C Release --output-on-failure` |
| 运行产物 | `build\windows-x64\Release\SkillBox.exe` |

每次构建后的交付：退出运行中的 SkillBox，把 `build\windows-x64\Release\SkillBox.exe` 复制到 `C:\Users\LYNX\Desktop\SkillBox.exe`，重新启动并做实机验证。

依赖由 CMake FetchContent 固定版本并校验 SHA-256：yaml-cpp `0.8.0`（静态库）、nlohmann.json `3.11.3`、WebView2 SDK `1.0.4258.31`。

## 关键约束

- **资源内嵌**：`web/` 只是源码，由 `assets/web.rc` 编进 exe，启动时释放到 `%LOCALAPPDATA%\SkillBox\runtime\1.2`。
- **重编链**：保留 `SkillBox` 对 `assets/web.rc` 的 `PRE_BUILD` 触达，网页改动才会进入 exe。
- **编码**：`assets/app.rc` 用 UTF-8 BOM 和 `#pragma code_page(65001)`，其余源码 UTF-8；界面文案中文。

## 改哪里

| 需求 | 入口 |
| --- | --- |
| 新增/修改命令 | `src/app/Application.cpp` |
| 窗口、托盘、WebView2、资源释放 | `src/app/MainWindow.cpp` |
| 配置字段与迁移 | `src/core/Config.h` / `Config.cpp` |
| 技能扫描、分类增删排序 | `src/core/SkillCatalog.cpp` |
| frontmatter 解析 | `src/core/SkillParser.cpp` |
| 模型协议与请求 | `src/net/ModelClient.cpp` |
| 翻译提示词与校验 | `src/net/TranslationService.cpp` / `TranslationOutput.cpp` |
| 全部界面逻辑 | `web/app.js` |
| 全部界面样式 | `web/styles.css` |
| 界面 HTML 与图标符号 | `web/index.html` |

## 验证清单

1. Release 构建通过，配置期版本校验通过。
2. `ctest` 通过（当前 1/1）。
3. 只拷贝 `SkillBox.exe` 到空目录仍能启动。
4. 首次启动在同级目录生成 `config.json`。
5. 修改 `web/` 后，运行目录中的 `app.js` / `styles.css` 与源码一致。
6. 构建产物已替换桌面 `C:\Users\LYNX\Desktop\SkillBox.exe`。

## 规则与强制

| 规则 | 强制 |
| --- | --- |
| **四处一致**：`CMakeLists.txt` `project(VERSION)`、`assets/app.rc`、`app.ping`、`web/index.html` | CMake 配置期校验，漂移时报出具体文件 |
| **路径迁移**：分类、备注、译文、排序随软链接或根目录变化迁移 | `ReconcileCatalogConfig` + `TestCatalogRemapAcrossSymlinkedRoot`、`TestReconcileRemapsMovedSkillByName` |
| **完整译文**：译文覆盖源描述，截断即失效 | `IsUsableTranslation` 长度校验 + `truncated title-only translation is rejected` |
| **宿主随版本**：斜杠宿主跟随 `slash-skills.js` 版本刷新 | `slash-host.ps1` 版本探测 + `reinstallPending` |
| **密文密钥**：API Key 只存 DPAPI 密文 | `ProtectSecret` / `UnprotectSecret` |
| **单文件**：发布物只有一个 exe | 静态 yaml-cpp；无安装器、无运行时资源目录 |

## 不要做

- 仓库只跟踪源码；`build/`、`out/`、`config.json` 留在本地。
## Index of scoped AGENTS.md

本项目为单根目录，无 scoped `AGENTS.md`。若未来新增子模块，优先在对应目录放置 scoped 文件并在本节登记。
