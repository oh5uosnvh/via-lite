# cfclick 插件 — Turnstile 自动通过（纯 DOM 定位，无视觉）

`--auto-cf`：自动识别并处理 Cloudflare Turnstile，**不用截图、不用图像库、不用固定坐标**。
`--auto-login FILE`：过盾后按 DOM 填表提交（JSON: `{"email":"...","password":"..."}`）。

## 定位方式（不依赖站点）

1. 找 light DOM 里的 `input[id^="cf-chl-widget-"]`（Turnstile 的响应 input，一定存在）
2. 向上找第一个「宽≥120 且 高≥36」的祖先 → 得到组件卡片 rect
3. 退化路径：`iframe[src*=challenges.cloudflare.com|turnstile]`；再退化 `#challenge-stage`
4. 点击点 = 卡片左上 + **(宽×10%, 高×50%)** —— 这是 Turnstile 组件的**自身布局规范**
   （复选框固定在组件左侧约 10% 宽、垂直居中），与站点无关；不写任何站点坐标

> 为什么要用这个比例：新版整页盾把复选框放进**封闭 shadow root**，页面 JS 永远拿不到它的 rect。
> 但卡片几何可以从 light DOM 的 input 反推，比例来自组件规范，所以跨站点、跨尺寸都成立。

## 判定逻辑（每 2~4 秒一轮）

| 探测结果 | 含义 | 动作 |
|---|---|---|
| `state=passed`（`input` 已有 token，长度>10） | 已通过 | 若 token 是新的 → 提交登录；继续观察 |
| `state=ready` | 有组件但未通过 | 点复选框；间隔 4s，最多 10 次 |
| `state=scroll` | 组件不在视口 | 先滚动到可见，下轮再点 |
| `none` | 无组件 | 连续 2 轮 → 视为已跳转；连续 4 轮且从未点过 → **自动通过，无需点击** |

关键经验：**判定"通过"不能靠组件消失**。SPA 里组件成功后仍留在 DOM，早期版本因此连点 30 次；改用隐藏 input 的 token 值后立刻正确。

**多轮重试**：SPA 点「登录」会消费掉旧 token 并重新发挑战 —— 状态机常驻，检测到新 token 再提交，做到「点→提交→新挑战→再点→再提交」自动循环，直到登录完成或 150s 超时。

## 实测

在 Debian 13 / WebKitGTK 2.54.3 / Xvfb 下对多个目标站点做过验证（站点已脱敏）。结论：

- 全屏拦截页与页面内嵌组件两种形态都能自动定位复选框；
- 同一复选框只点一次；若点击后仍为未勾选会重试；token 出现或页面跳转即停；
- 实测点击数 1–4 次、耗时约 20–45 秒（含 CF 自身加载），能否一次过取决于目标站的 IP 信誉与 CF 策略。

## 构建

```sh
sudo apt install libxtst-dev libx11-dev
make cf        # → via-lite-cf（自动把补丁打到临时副本，基础源码不动）
```

`objdump -p via-lite-cf | grep webkitgtk` 应为空：插件用 `dlopen(RTLD_NOLOAD)` 取
`webkit_web_view_evaluate_javascript{,_finish}` 与 `jsc_value_to_string`，**不链接引擎**，
所以 `about:blank` 启动仍然不映射 libwebkitgtk（40.7 MiB 的空白优势保留）。

## 用法

```sh
via-lite-cf --software --private --auto-cf https://example.com/
via-lite-cf --software --private --auto-cf --auto-login ./login.json https://example.com/
```

`login.json`（600 权限）：`{"email":"you@example.com","password":"..."}`

## 局限

- 比例 `10%/50%` 取自 Turnstile 标准组件；若 Cloudflare 改版组件布局需重标（集中在一个常量里）。
- 页面缩放≠1 或 GTK scale>1 时 CSS px ≠ 设备像素，需乘缩放系数（Xvfb scale=1 无影响）。
- 只处理勾选框型；滑动拼图或强制交互熵的严格模式过不去。
- 频繁自动点击可能被站点风控标记该 IP/会话。

## 文件

| 文件 | 作用 |
|---|---|
| `cfclick.c` | 插件本体（探测 + 状态机 + XTest 点击 + DOM 填表） |
| `apply-plugin.py` | 幂等注入 via-lite.c：开关、`--auto-cf`/`--auto-login`、挂载点 |
