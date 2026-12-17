#!/usr/bin/env python3
"""cfa11y.py — 通过 AT-SPI 无障碍树精确定位 Turnstile 复选框（不截图、不猜坐标）。

只做三件事：
  1. 在无障碍树里找 role=check box 且 name 含 "Verify you are human"（多语言兜底）
  2. 只有 [存在 + enabled + 未 checked + 有可见 extents] 时才点它的 extents 中心
  3. 点完观察：checkbox 变 checked / 消失 / 出现 Success 文本 -> 判定完成

用法：
  cfa11y.py --app-regex 'via-lite|Via' --timeout 90 --interval 1.0 [--max-clicks 2]
输出：每轮 JSON；结束 RESULT={...}
"""
import argparse, json, subprocess, sys, time

import gi
gi.require_version("Atspi", "2.0")
from gi.repository import Atspi  # noqa: E402

NAMES = ("verify you are human", "验证您是人类", "验证你是人类", "确认您是真人",
         "verify you are human.", "i am human", "我是人类")


def walk(node, depth=0, out=None, limit=4000):
    if out is None:
        out = []
    if depth > 40 or len(out) >= limit:
        return out
    try:
        role = node.get_role_name()
        name = (node.get_name() or "")
        out.append((node, role, name))
        n = node.get_child_count()
    except Exception:
        return out
    for i in range(min(n, 200)):
        try:
            child = node.get_child_at_index(i)
        except Exception:
            continue
        if child is not None:
            walk(child, depth + 1, out, limit)
    return out


def find_checkbox():
    desktop = Atspi.get_desktop(0)
    nodes = walk(desktop)
    cands = []
    for node, role, name in nodes:
        if role != "check box":
            continue
        lname = name.strip().lower()
        if any(k in lname for k in NAMES) or lname == "":
            try:
                ss = node.get_state_set()
                checked = ss.contains(Atspi.StateType.CHECKED)
                enabled = ss.contains(Atspi.StateType.ENABLED)
                showing = ss.contains(Atspi.StateType.SHOWING)
                ex = node.get_extents(Atspi.CoordType.SCREEN)
            except Exception:
                continue
            cands.append({
                "name": name, "checked": bool(checked), "enabled": bool(enabled),
                "showing": bool(showing),
                "x": ex.x, "y": ex.y, "w": ex.width, "h": ex.height,
            })
    # 优先：有名、可见、有尺寸
    cands.sort(key=lambda c: (0 if c["name"] else 1, 0 if c["showing"] else 1))
    return cands[0] if cands else None


def find_success_text():
    desktop = Atspi.get_desktop(0)
    for node, role, name in walk(desktop, limit=2500):
        if role in ("label", "static text", "text") and name:
            ln = name.strip().lower()
            if "success" in ln or "成功" in name:
                return True
    return False


def xdo(*args):
    return subprocess.run(["xdotool", *args], capture_output=True, text=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--timeout", type=float, default=90)
    ap.add_argument("--interval", type=float, default=1.0)
    ap.add_argument("--max-clicks", type=int, default=2)
    ap.add_argument("--settle", type=float, default=8.0, help="点击后等待结果的秒数")
    a = ap.parse_args()

    clicks = 0
    no_cb = 0
    start = time.time()
    last_click = 0.0
    result = {"mode": "unknown", "clicks": 0, "state": "timeout", "elapsed": 0}

    while time.time() - start < a.timeout:
        cb = find_checkbox()
        now = time.time()
        if cb is None:
            if find_success_text():
                result.update(state="passed", mode="click" if clicks else "auto")
                print(json.dumps({"t": round(now - start, 1), "state": "success-text"}), flush=True)
                break
            no_cb += 1
            print(json.dumps({"t": round(now - start, 1), "state": "no-checkbox", "streak": no_cb}), flush=True)
            if clicks >= 1 and no_cb >= 5:
                result.update(state="passed", mode="click")
                break
            if clicks == 0 and no_cb >= 12:
                result.update(state="passed", mode="auto")
                break
            time.sleep(a.interval)
            continue

        no_cb = 0
        print(json.dumps({"t": round(now - start, 1), "checkbox": cb}), flush=True)

        if cb["checked"]:
            result.update(state="passed", mode="click" if clicks else "auto")
            break
        if not (cb["enabled"] and cb["showing"] and cb["w"] > 4 and cb["h"] > 4):
            time.sleep(a.interval)
            continue
        if clicks >= a.max_clicks:
            result.update(state="gave_up")
            break
        # 点击后必须等 settle 秒看结果，禁止连点
        if last_click and now - last_click < a.settle:
            time.sleep(min(a.interval, a.settle - (now - last_click)))
            continue

        # extents 覆盖“方框+文字”整行，方框在左侧：取左侧 10% 且至少 10px、至多 18px
        inset = max(10, min(18, cb["w"] // 10))
        cx, cy = cb["x"] + inset, cb["y"] + cb["h"] // 2
        xdo("mousemove", "--sync", str(max(0, cx - 20)), str(max(0, cy + 12)))
        time.sleep(0.15)
        xdo("mousemove", "--sync", str(cx), str(cy))
        time.sleep(0.2)
        xdo("click", "1")
        clicks += 1
        last_click = time.time()
        print(json.dumps({"t": round(now - start, 1), "clicked": [cx, cy], "n": clicks}), flush=True)
        time.sleep(a.settle)

    result["elapsed"] = round(time.time() - start, 1)
    result["clicks"] = clicks
    print("RESULT=" + json.dumps(result, ensure_ascii=False), flush=True)
    return 0 if result["state"] == "passed" else 1


if __name__ == "__main__":
    sys.exit(main())
