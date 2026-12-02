# 桌面 UI 组件统计与 NativeWinUI 覆盖情况

本文档记录 `src/app.cpp` 中每个界面元素当前使用的实现，用于确认哪些组件已经由 NativeWinUI 0.1.4 绘制、哪些是本轮新接入的库组件，以及仍然保留自绘或系统原生实现的部分及原因。

组件采用 NativeWinUI 的 `WidgetModel` + 组件类（如 `Button`、`ComboBox`）构建，再由库的 `SurfaceRenderer` 统一绘制、命中测试和键盘导航。因此“是否使用 UI 库组件”的标准是：**该元素是否由库的组件类生成并负责交互**，而不是应用自行拼装视觉。

## 一、当前组件清单

| 界面区域 | 元素 | 实现组件 | 状态 |
| --- | --- | --- | --- |
| 窗口框架 | 自定义标题栏、最小化/最大化/关闭、拖拽与贴靠 | `TitleBar` | 库组件 |
| 侧边导航 | 会话 / 账号与模型池 / 队列管理 / 设置 | `NavigationView`（本轮启用 `backdrop_layer`，Mica 下导航栏透出系统材质） | 库组件 |
| 页面标题、正文、表头、状态行 | 所有文本 | `TextBlock` | 库组件 |
| 按钮 | 导入、保存、删除、测试连接、向导按钮等 | `Button`（含 primary / busy / enabled） | 库组件 |
| 输入框 | 配置路径、队列名、并发数、账号名、模型 ID | `TextBox` | 库组件 |
| 下拉选择 | 关闭行为、连接配置、思考强度、主题、材质 | `ComboBox` | 库组件 |
| 开关 | 模型启用 | `ToggleSwitch` | 库组件 |
| 分组折叠（旧实现） | 设置分组、账号卡片 | `Expander` + 自绘卡片 | 本轮迁移 |
| 标签页 | 待处理 / 已确认 | `Pivot` | 库组件 |
| 滚动条 | 会话、设置、账号池、引导 | `ScrollBar` + 应用侧虚拟滚动 | 库组件 |
| 图片 | 标题栏图标、关于页 Logo | `Image` | 库组件 |
| 设置分组 | 外观 / 常规 / DSH 连接 | **`SettingsExpander` + `SettingsCard`** | 本轮新接入 |
| 账号与模型池 | 账号卡片、模型行、重命名、添加、删除 | **`SettingsExpander` + `SettingsCard` + `CheckBox` + `ComboBox` + `Button`** | 本轮新接入 |
| 列表筛选 | 全部 / 仅已启用 | **`Segmented`** | 本轮新接入 |
| 页面提示 | 操作结果、错误 | **`InfoBar`**（账号池、设置页） | 本轮新接入 |
| 确认与提示对话框 | 删除账号/模型/队列、清空、清理下架、关闭提示、连接测试、版本检测 | **`ContentDialog`** | 本轮新接入，替换 `TaskDialog` 与 `MessageBoxW` |
| 会话表格 | 进行中 / 待处理 / 已确认 / 团队管理器 | 库的 `list_view_item` 视觉 + `ScrollBar`，行内容由应用投影 | 部分自绘，见下 |
| 托盘菜单 | 打开、复制接入说明、设置、进入托盘、退出 | 系统原生 `TrackPopupMenu` | 例外 |
| 会话详情 | 刷新、取消、确认处理、标记为失败 | `Button`（本轮把右键菜单的动作移到详情页按钮） | 库组件 |
| 使用引导 | 四步进度指示 | 应用自绘文本 | 后续 |
| 关于卡片 | 版本与说明 | 库的 `Surface` + `Image` + `TextBlock` 绘制 | 库绘制 |
| 启动期错误 | 窗口创建失败 | 原生 `MessageBoxW` | 例外 |

## 二、本轮完成的替换

1. **设置页**：原来的自绘面板 + `Expander` 改为 `SettingsExpander` 分组 + `SettingsCard` 行，控件放在卡片右侧的 content 槽位；新增「外观」分组（主题、窗口材质）。
2. **账号与模型池**：自绘卡片改为 `SettingsExpander`（账号）+ `SettingsCard`（重命名、每个模型、添加模型），行内使用 `CheckBox`、`ComboBox` 和 `Button`；筛选改用 `Segmented`。
3. **提示与确认**：`TaskDialog` 关闭提示、`MessageBoxW` 的删除队列确认、连接测试与版本检测结果、以及新增的账号/模型/清空/清理确认，全部改为 `ContentDialog`。
4. **提示条**：账号池与设置页的成功/失败信息改用 `InfoBar`，可关闭，并推动页面内容下移而不是覆盖。
5. **右键菜单**：移除会话列表的原生右键菜单，把「标记为失败」放到会话详情页，减少一处非库组件。

## 三、保留的例外与后续计划

| 例外 | 原因 | 后续 |
| --- | --- | --- |
| 托盘右键菜单（`TrackPopupMenu`） | 托盘菜单在窗口隐藏时也要弹出，属于 Shell 层菜单；`MenuFlyout` 是窗口内浮层，窗口隐藏后没有宿主窗口可锚定 | 保持系统原生菜单；如后续需要图标/多级菜单，可改用 Shell 的 `IContextMenu` |
| 会话表格行 | 每 5 秒重建快照、按队列切换、窄屏重排列宽、行内状态色、行点击进入详情，并且需要虚拟滚动；迁移到 `ListView` 模板需要重写行投影、选中语义和滚动同步 | 下一轮评估 `ListView::set_template` + `ViewportDataSource` 迁移 |
| 使用引导步骤条 | 静态四步文本，未使用可交互组件 | 可用 `Pivot` 或 `SelectorBar` 重做 |
| 启动失败提示 | 窗口、`WidgetModel` 与渲染器尚未创建，无法显示 `ContentDialog` | 保持原生提示 |

## 四、实现备注

- **内容槽位的坐标系**：`SettingsCard` 的 content 槽位是库创建的子面板，应用放在其中的控件使用槽位局部坐标。用 `append` 直接放进该子面板的复合控件（例如 `ToggleSwitch`）会带着自己的标题栏偏移，绘制位置与命中区域不一致；因此模型启用改用宿主创建的 `CheckBox`（`CheckBox::apply`），它和输入框、下拉框一样落在槽位的命中几何里。
- **列表视口必须是 page 表面**：列表滚动视口只负责裁剪，要用 `SurfaceKind::page`。用 `panel()`（`SurfaceKind::panel`）创建时，渲染器会按面板绘制它在边界处的边线/阴影，在列表右侧表现为一条 2 DIP 的竖线，看着像滚动条旁多出来的分割线。列表视口改为 page 表面后该线条消失，同时视口比卡片多留几个 DIP，避免卡片圆角被裁切。
- **主题**：`ThemeResources` 同时提供浅色与深色色板，并在窗口内切换；「跟随系统」读取 `AppsUseLightTheme`，并响应 `WM_SETTINGCHANGE`。
- **窗口材质**：窗口以 `WS_EX_NOREDIRECTIONBITMAP` 创建，使用库的预乘合成链，并通过 `DWMWA_SYSTEMBACKDROP_TYPE` 请求 Mica / Mica 替代 / 亚克力；系统不支持时自动回退为不透明，主题切换时同步 `DWMWA_USE_IMMERSIVE_DARK_MODE`。
