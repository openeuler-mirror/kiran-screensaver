# kiran-screensaver

Kiran 桌面锁屏与屏保守护进程，通过 D-Bus 服务 `com.kylinsec.Kiran.ScreenSaver` 对外提供锁屏、解锁与抑制接口。可选启用动态模糊背景：锁屏或屏保激活时截取当前桌面，在后台模糊后作为背景。

## 编译

安装依赖：

```bash
sudo yum install qt5-qtbase-devel qt5-qtx11extras-devel qt5-linguist \
  kiran-log-qt5-devel kiranwidgets-qt5-devel gsettings-qt-devel libxcb-devel
```

构建（Ninja 与 Unix Makefiles 均可）：

```bash
cmake -S . -B build -DCMAKE_INSTALL_PREFIX=/usr -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
```

## 安装与卸载

```bash
sudo cmake --install build
```

项目未提供 `uninstall` 目标，需要时可按 `build/install_manifest.txt` 记录的路径逐项删除。

## 运行

重启服务，或在终端直接执行（需先关闭 `mate-screensaver`）：

```bash
/usr/bin/kiran-screensaver
```

## 命令行工具

`tools/` 下的命令行工具随包安装。

### kiran-screensaver-command

通过 D-Bus 操作正在运行的守护进程，随包安装：

| 选项 | 作用 |
|---|---|
| `-q, --query` | 查询屏保是否激活 |
| `-t, --time` | 查询已激活时长 |
| `-l, --lock` | 立即锁屏 |
| `-u, --unlock` | 立即解锁 |
| `-a, --activate` | 打开屏保 |
| `-d, --deactivate` | 若已激活则关闭 |
| `-i, --inhibit` | 阻止屏保激活，命令阻塞直到抑制结束；配合 `-n/--application-name`、`-r/--reason` 说明来源与原因 |

## 配置项

GSettings schema 为 `com.kylinsec.kiran.screensaver`，路径 `/com/kylinsec/kiran/screensaver/`。

| 键 | 类型 | 默认值 | 说明 |
|---|---|---|---|
| `screensaver-locker` | string | `@SCREENSAVER_PLUGIN_DIR@/libkiran-screensaver-dialog.so` | 解锁认证插件路径 |
| `split-screensaver-and-lock` | bool | `false` | 屏保与锁屏是否分开触发；构建时开启 `SPLIT_SCREENSAVER_AND_LOCK` 则为 `true` |
| `idle-activation-lock` | bool | `true` | 空闲时是否锁屏 |
| `idle-activation-screensaver` | bool | `true` | 空闲时是否显示屏保 |
| `can-logout` | bool | `true` | 是否允许从锁屏登出 |
| `can-user-switch` | bool | `true` | 是否允许切换用户 |
| `enable-animation` | bool | `true` | 是否启用动画 |
| `screensaver-theme` | string | `classical` | 屏保主题，`classical` 或 `xembed-<xscreensaver 名称>` |
| `dynamic-background-enabled` | bool | `false` | 是否使用动态截图模糊背景 |
| `dynamic-background-blur-radius` | int | `35` | 静态和动态背景共用的模糊半径，取值 1–100 |
| `dynamic-background-downsample-factor` | int | `4` | 静态和动态精细模糊图的降采样倍率，取值 1–8 |

修改示例：

```bash
gsettings set com.kylinsec.kiran.screensaver dynamic-background-enabled true
gsettings set com.kylinsec.kiran.screensaver dynamic-background-blur-radius 24
gsettings set com.kylinsec.kiran.screensaver dynamic-background-downsample-factor 4
```

### GSettings 不可用时的 ini 兜底

系统未安装该 schema 时，配置回退到 `/etc/kiran-screensaver.ini`，键名使用同义的 camelCase（例如 `dynamicBackgroundEnabled`、`dynamicBackgroundBlurRadius`、`dynamicBackgroundDownsampleFactor`）。文件中缺失的键按默认值回填；布尔值只接受 `true`/`false`（不区分大小写），其他写法按 `false` 处理。

## 锁屏背景

默认关闭，锁屏和屏保继续使用原有静态壁纸。启用后，每次激活会在创建覆盖窗口前逐屏同步截取当前桌面：先按固定 1/16 倍率生成一张粗采样模糊图随窗口上屏，再由后台线程按配置的降采样倍率精修；精修结果到达后直接替换粗图（不重新从黑淡入，无黑闪），精修失败则保留粗图。只有粗采样或截图失败时，该屏才回到纯黑安全底色或静态壁纸。

使用静态壁纸时，屏保显示清晰底图。静态模糊层可在激活准备阶段提前生成，仅在锁定框可见且窗口为当前内容窗时叠加显示，关闭时恢复清晰壁纸。壁纸、尺寸和模糊参数相同的屏幕可复用已生成的图层。

- 降采样倍率默认为 4，即截图宽高各缩小到 1/4 后模糊，半径按同倍率调整；缩小后的结果直接绘制到窗口，不会重新生成原分辨率缓冲。
- 每个初始屏幕在每一激活周期最多截取一次；周期内新增屏幕只创建静态覆盖。激活期间尺寸或 DPR 变化会重新准备静态背景，仅位置变化不重建背景。
- 截图失败或图像尺寸超出单图限制时，仅该屏回退到最新静态壁纸；粗采样失败时该屏先绘制不透明黑色底图等待精修。两种情况都不影响锁屏、认证框与输入控制。
- 原始桌面截图只在进程内存中短暂存在，不写入磁盘、不记录到日志。模糊结果不等于脱敏，敏感环境建议保持静态背景。
- 截图后端仅支持 X11（Qt `xcb`）；Wayland 会话不启用动态背景，也不承诺捕获硬件 overlay 或受保护内容。
- 配置在每次激活入口读取一次，锁定期间修改不会重建当前背景，下一激活周期生效。

### 背景性能日志

锁屏或屏保激活时，服务在 INFO 级别记录以下事件，用于观测真实业务路径：

| 日志事件 | 字段与含义 |
| --- | --- |
| `background activation_begin` | 激活入口：屏幕数、动态背景开关、模糊半径、降采样倍率 |
| `background coarse_ready` | 同步粗图完成：token、request、static、图像尺寸、success、elapsed_ms |
| `background window_created` | 单屏覆盖窗口建立完成：token、窗口尺寸、elapsed_ms |
| `background activation_windows_ready` | 本轮覆盖窗口建立完成：成功窗口数、自激活入口起的 elapsed_ms |
| `background fine_arrived` | GUI 收到当前有效精修结果：token、request、static、图像尺寸、success |

`elapsed_ms` 仅覆盖对应阶段，粗图耗时不包括截图。粗图与精修通过 token、request 及日志时间戳关联，不单独计时。建窗完成不代表屏幕首帧已显示或输入已 Grab。日志不包含截图内容或认证信息。
