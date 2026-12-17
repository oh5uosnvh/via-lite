# via-lite

一个**超轻量 Linux 有头浏览器**原型，思路同安卓版 Via：应用只打包一个极小的浏览器壳，网页渲染完全交给发行版维护的 WebKitGTK，不把引擎塞进包里。

C + GTK4 + WebKitGTK 6.0，单窗口单 WebView。附带一个可选插件：自动识别并点击 Cloudflare Turnstile 复选框。

> 非官方移植。仅供自有站点/授权环境使用。

## 特性

- **超小体积**：`.deb` 约 8 KB，strip 后二进制约 26 KB（引擎由系统提供）
- **懒加载引擎**：`about:blank` 启动不映射 `libwebkitgtk`（通过 `dlopen` 实现），空白启动内存约 28 MiB
- **低内存回收**：内置 WebKit 内存压力策略（192 MiB，conservative 0.30 / strict 0.50 / 0.5s 轮询）
- **纯 CPU 渲染模式**：`--software` 适配 Xvfb / 无 GPU 环境
- **地址栏搜索**：无 scheme 且含点/localhost 视为网址，否则 DuckDuckGo 搜索
- 前进 / 后退 / 刷新 / 停止，`Ctrl+L` `Ctrl+R` `Alt+←/→` `Ctrl+Q`

## 构建

```sh
sudo apt install gcc make pkg-config libc6-dev libwebkitgtk-6.0-dev
make                # → ./via-lite
make stripped       # strip 过的二进制
make deb            # → via-lite_0.1.0_<arch>.deb
```

运行（桌面普通用户）：

```sh
./via-lite https://example.com/
```

无桌面 / Xvfb：

```sh
dbus-run-session -- xvfb-run -a -s '-screen 0 1024x768x24 -nolisten tcp -extension GLX' \
  ./via-lite --software --private https://example.com/
```

## 参数

| 参数 | 说明 |
|---|---|
| `--software` | 软件渲染（GSK cairo、关 GL/Vulkan/WebGL、关 DMABUF），适合虚拟屏 |
| `--private` | 临时会话，退出不保留 cookie/缓存 |
| `--no-images` | 不自动加载图片（约省 20 MiB） |
| `-V, --version` | 版本 |
| `--auto-cf` | 启用 Turnstile 自动点击插件（需 `make cf`） |
| `--auto-login FILE` | 过盾后按 DOM 填表登录，FILE 为 `{"email":"..","password":".."}` |

## 内存实测

Debian 13 amd64、WebKitGTK 2.54.3、Xvfb 1024×768×24（关 GLX）、普通用户、沙箱开启，3 次启动中位数（浏览器进程树 / Xvfb / 合计，MiB）：

| 场景 | 浏览器 | Xvfb | 合计 |
|---|---:|---:|---:|
| 空白启动 | 28.1 | 12.7 | **40.7** |
| 本地轻页（CSS+SVG+JS） | 242.4 | 14.1 | 256.5 |
| 真实站点大图页 | 333.5 | 14.1 | 347.8 |

空白启动的收益来自「壳不加载引擎」；真实页面的大头在 WebKit WebProcess（渲染），与壳无关。

## 插件：Turnstile 自动点击

见 [`plugin/README.md`](plugin/README.md)。核心：纯 DOM 探测（不截图、不写死站点坐标），状态驱动——发现复选框点一次，盯到 token 出现或页面跳转即停。`make cf` 构建带插件的版本。

## 目录

```
via-lite.c        浏览器主程序（单文件）
Makefile          make / make cf / make deb
smoke.sh          冒烟测试（example.com 导航 + 后退 + 退出）
package-deb.sh    打 .deb
bench.py          PSS 内存基准
plugin/           Turnstile 自动点击插件
```

## 已知限制

- 单窗口、无标签页、无下载。
- Rust 手写绑定 / C 版均只验证 Debian 13 + WebKitGTK 2.54.3。
- 过 Cloudflare 严格验证（托管挑战、指纹交叉校验）受 WebKitGTK 的 TLS/JA3、canvas 等底层指纹限制，做不到像真 Chrome 那样稳定一次过；如需稳定过盾请用真 Chromium 内核。
