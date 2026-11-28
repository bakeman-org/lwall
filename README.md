# lwall

`lwall` 把网页项目或 Lua 脚本渲染成 Linux 桌面壁纸：

- Wayland：使用 `zwlr_layer_shell_v1`
- X11：使用 override-redirect 桌面窗口，并同步写入 root 背景
- Web 页面始终运行在 `GtkOffscreenWindow` 中，只把变化后的快照复制到桌面

## 构建

```sh
cd /home/etcix/code/own/ltopwall
./build-lwall.sh
```

现在只生成一个二进制：`./lwall`。控制工具已经合并进 `lwall ctl`。

依赖：`glib-2.0`、`gio-2.0`、`lua5.4`、`x11`、`wayland-client`、
`xkbcommon`、`gtk+-3.0`、`webkit2gtk-4.1`、`libsoup-3.0`、`libevdev`。

## 运行

```sh
./lwall -s zola-blog-dist/
./lwall -s pixijs-game-dist/ --render-scale 0.5
./lwall -s demo.html -l top --keys
./lwall -s plugins/lwall-dashboard.lua -f 30 -l bottom
```

常用选项：

- `--fps N`：目标帧率，默认 30
- `--render-scale N`：WebKit 渲染比例，默认 0.75；越低越省 CPU
- `--low-power`：省电预设，15fps + 0.5 渲染比例 + rAF 节流
- `--keys`：把键盘事件转发给网页
- `--no-nav`：关闭浏览器式前进/后退
- `--global-keys`：用 libevdev 捕获全局快捷键
- `--socket PATH`：指定控制 socket
- `--replace`：先退出旧实例，再用当前参数启动
- `--workspace-map MAP`：按 i3 workspace 切换不同壁纸
- `-V/--verbose`：输出详细日志

完整说明：

```sh
./lwall --help
```

## 单实例与 --replace

默认同一 socket 只能运行一个 lwall。再次启动会提示并退出：

```sh
./lwall -s macos-portfolio-dist/
# lwall: 检测到已有实例正在运行...
```

如果要替换旧实例，加 `--replace`：

```sh
./lwall -s macos-portfolio-dist/ --replace
```

`--replace` 会：

1. 通知旧实例退出
2. 等待控制 socket 释放
3. 用**当前命令行参数**启动新实例
4. 重新加载新项目并刷新桌面内容

如果项目路径不存在，旧实例不会被退出。

## 控制命令（已合并 lwallctl）

控制命令现在直接通过 `lwall ctl` 调用：

```sh
lwall ctl ping
lwall ctl back
lwall ctl forward
lwall ctl reload
lwall ctl stop
lwall ctl script ./pixijs-game-dist
lwall ctl quit
```

别名：

- `prev` = `back`
- `next` = `forward`
- `refresh` = `reload`

指定 socket：

```sh
lwall ctl -s /tmp/lwall-blog.sock reload
```

默认连接 `$LWALL_SOCKET` 或 `/tmp/lwall-$UID.sock`。

桌面环境全局快捷键示例（Hyprland）：

```conf
bind = ALT, Left, exec, lwall ctl back
bind = ALT, Right, exec, lwall ctl forward
bind = CTRL, R, exec, lwall ctl reload
```

i3/sway 示例：

```conf
bindsym $mod+Left exec --no-startup-id lwall ctl back
bindsym $mod+Right exec --no-startup-id lwall ctl forward
bindsym $mod+r exec --no-startup-id lwall ctl reload
```

## 浏览器式导航

Web 插件支持：

- `Alt+←` / `Alt+→`：后退/前进
- 鼠标侧键 8/9：后退/前进
- `Ctrl+R` / `F5`：刷新
- `Esc`：停止加载

键盘输入需要 `--keys` 或 `-l top` / `-l overlay`，也可使用 `--global-keys`。

## i3 每个 workspace 不同壁纸

推荐用法是**每个 workspace 跑一个 lwall 实例**，用 `-w` 绑定编号（1-10）：

```sh
./lwall -s ./zola-blog-dist   -w 1
./lwall -s ./pixijs-game-dist -w 2
./lwall -s ./macos-portfolio-dist -w 3
```

注意：使用 `-w` 前，请先退出未绑定 workspace 的全局实例：

```sh
lwall ctl quit
```

否则全局实例会继续覆盖所有 workspace 的壁纸。lwall 现在会检测这种冲突并直接拒绝启动。

行为：

- 每个 workspace 有独立 socket：`/tmp/lwall-$UID-wN.sock`
- 同一个 workspace 仍然互斥；不同 workspace 可以同时运行
- 只有当前 workspace 对应的实例会显示 X11 绘制窗口并提交桌面帧，
  其他实例会隐藏窗口，在后台待命
- 切回 workspace 时，对应实例会强制刷新最新快照
- 离开某个 workspace 时，该实例会释放 root 背景并恢复启动前的背景；
  因此如果那个 workspace 没有启动对应实例，就不会继续显示上一个 workspace 的壁纸
- `--replace` 只替换同一个 workspace 上的实例

控制某个 workspace 的实例：

```sh
LWALL_SOCKET=/tmp/lwall-$UID-w2.sock lwall ctl reload
LWALL_SOCKET=/tmp/lwall-$UID-w2.sock lwall ctl quit
```

兼容旧方式：也可以用 `--workspace-map` 让**单实例**按 workspace 切换项目，但它和 `-w` 不能同时使用：

```sh
./lwall -s ./zola-blog-dist --workspace-map \
  '1=./zola-blog-dist,2=./pixijs-game-dist'
```

## 调试

```sh
./lwall -s zola-blog-dist -V
```

关键日志：

- `lwall[ipc]: listening on ...`
- `lwall[ipc]: command '...'`
- `lwall[web]: IPC switch script to ...`
- `lwall[web]: page loaded ...`
- `lwall[web]: snapshot took ...ms`
- `lwall[x11]: commit frame ... (root background)`

测试键注入：

```sh
LWALL_TEST_KEY=alt+left ./lwall -s zola-blog-dist --global-keys -V
LWALL_TEST_KEY=ctrl+r   ./lwall -s zola-blog-dist --global-keys -V
```

测试点击：

```sh
LWALL_TEST_CLICK=640,360 ./lwall -s zola-blog-dist -V
```

## Smoke test

```sh
./build-lwall.sh
./lwall --help
lwall ctl --help

LWALL_SOCKET=/tmp/lwall-test-$UID.sock ./lwall -s zola-blog-dist --no-interactive -V &
pid=$!
sleep 2

LWALL_SOCKET=/tmp/lwall-test-$UID.sock lwall ctl ping
LWALL_SOCKET=/tmp/lwall-test-$UID.sock lwall ctl reload
LWALL_SOCKET=/tmp/lwall-test-$UID.sock lwall ctl quit
wait $pid
```

## 说明

- Web 资源由内置本地 HTTP 服务提供，并带缓存头；大文件二次加载更快。
- 静态页面无变化时不会重复提交壁纸帧，CPU 占用很低。
- PixiJS/WebGL 这类重页面建议使用 `--render-scale 0.5` 或 `--low-power`。
