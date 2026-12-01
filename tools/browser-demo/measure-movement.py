#!/usr/bin/env python3
"""测量本机 RealmMesh 网页演示中，移动命令到达两端确认帧的耗时（毫秒）。

需要当前 Python 环境装有 playwright，以及 Chromium 浏览器。
默认两名玩家均选择名册中的第一个角色；请先让两名角色位于同一可见场景。
账号口令通过 REALMMESH_MOVE_SENDER_ACCOUNT / REALMMESH_MOVE_SENDER_PASSWORD
和 REALMMESH_MOVE_OBSERVER_ACCOUNT / REALMMESH_MOVE_OBSERVER_PASSWORD 覆盖。
成功时输出 JSON。探针只记录移动与场景帧，输出不含账号、口令和角色标识。
"""

import argparse
import json
import math
import os
from pathlib import Path
import random
import statistics
import sys

STEPS = 40
PROBE = """
const probe = window.moveProbe = {sent: [], frames: [], states: 0};
const now = () => performance.timeOrigin + performance.now();
const send = WebSocket.prototype.send;
WebSocket.prototype.send = function(payload) {
  const request = JSON.parse(payload);
  if (request.op === 'state') probe.states++;
  if (request.op === 'move') probe.sent.push({t:now(),dir:request.dir});
  this.moveNumber = request.op === 'move' ? probe.sent.length : 0;
  if (!this.moveProbeInstalled) {
    this.moveProbeInstalled = true;
    // 先读取当前请求号，再让页面处理应答并发送下一个请求。
    this.addEventListener('message', e => {
      const frame = JSON.parse(e.data);
      if (frame.members) probe.frames.push({
        t:now(), viewer:frame.self, scene:frame.adventure.sceneId,
        members:frame.members, moveNumber:this.moveNumber
      });
    }, {capture:true});
  }
  return send.call(this, payload);
};
"""
MATCH_FRAME = """
({viewer,actor,scene,x,y,sentAt,moveNumber}) =>
  moveProbe.frames.find(f => f.t >= sentAt && f.viewer === viewer &&
    f.scene === scene && (!moveNumber || f.moveNumber === moveNumber) &&
    f.members.some(m => m.id === actor && m.x === x && m.y === y))?.t
"""


def enter(browser, url, account, password, role):
    page = browser.new_page(viewport={"width": 960, "height": 720})
    page.set_default_timeout(6000)
    page.add_init_script(PROBE)
    try:
        page.goto(url)
        page.locator("#login [name=account]").fill(account)
        page.locator("#login [name=password]").fill(password)
        page.locator("#login button").click()
        page.locator("#list button").first.click(timeout=65_000)
        page.wait_for_function("moveProbe.frames.length > 0")
    except Exception:
        # Playwright 的原始异常可能回显表单值。
        raise RuntimeError(f"{role}登录或选角失败，请检查本机服务、账号和角色名册") from None
    if page.evaluate("document.hidden"):
        raise RuntimeError(f"{role}页面不可见，无法测量前台更新")
    return page


def summary(values):
    return {
        "min": min(values), "median": statistics.median(values),
        "p95": sorted(values)[math.ceil(len(values) * .95) - 1], "max": max(values),
    }


def measure(sender, observer):
    # 两个页面的 performance.timeOrigin + performance.now() 使用可比较的时间戳。
    last = "moveProbe.frames.at(-1)"
    first = sender.evaluate(last)
    actor = first["viewer"]
    viewer = observer.evaluate(last + ".viewer")
    origin = next((m for m in first["members"] if m["id"] == actor), None)
    if not origin or actor == viewer:
        raise RuntimeError("需要两个不同的已入场角色，且移动方快照须包含自身坐标")
    match = dict(actor=actor, viewer=viewer, scene=first["scene"],
                 x=origin["x"], y=origin["y"], sentAt=first["t"], moveNumber=0)
    observer.wait_for_function(MATCH_FRAME, arg=match, timeout=6000)
    idle_start = observer.evaluate("moveProbe.states")
    observer.wait_for_timeout(6000)
    idle_end = observer.evaluate("moveProbe.states")

    rng = random.Random(27)
    samples = []
    for i in range(STEPS):
        sender.wait_for_timeout(rng.uniform(35, 360))
        right = i % 2 == 0
        direction = "right" if right else "left"
        key = "ArrowRight" if right else "ArrowLeft"
        try:
            sender.keyboard.down(key)
            try:
                sender.wait_for_function("n => moveProbe.sent.length > n", arg=i,
                                         polling=5, timeout=3000)
            finally:
                sender.keyboard.up(key)
            command = sender.evaluate("n => moveProbe.sent[n]", i)
            if command.get("dir") != direction:
                raise RuntimeError("实际移动方向与按键不符")
            match.update(x=origin["x"] + int(right), sentAt=command["t"])
            times = []
            for page, page_id, move_number in ((sender, actor, i + 1), (observer, viewer, 0)):
                criteria = dict(match, viewer=page_id, moveNumber=move_number)
                stamp = page.wait_for_function(MATCH_FRAME, arg=criteria,
                                               polling=10, timeout=3000).json_value()
                times.append(round(stamp - command["t"], 1))
            if sender.evaluate("moveProbe.sent.length") != i + 1:
                raise RuntimeError("一次按键产生了多条移动命令")
            samples.append(times)
        except RuntimeError as exc:
            raise RuntimeError(f"第 {i + 1} 步失败：{exc}") from None
        except Exception:
            raise RuntimeError(f"第 {i + 1} 步未收到实际移动命令或两端匹配的确认坐标") from None

    return {
        "n": len(samples), "idle_queries_in_6s": idle_end - idle_start,
        "observer_queries_during_moves": observer.evaluate("moveProbe.states") - idle_end,
        "sender_ack_ms": summary([s[0] for s in samples]),
        "observer_frame_ms": summary([s[1] for s in samples]),
        "samples_ms": samples,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--port", type=int, default=os.getenv("REALMMESH_DEMO_PORT", "3000"),
                        help="本机演示端口（默认 3000）")
    parser.add_argument("--browser", default=os.getenv("REALMMESH_DEMO_CHROME"),
                        help="Chromium 可执行文件（默认系统 Chromium 或 Playwright Chromium）")
    args = parser.parse_args()
    if not 1 <= args.port <= 65535:
        parser.error("本机端口必须在 1 至 65535 之间")
    try:
        from playwright.sync_api import sync_playwright, TimeoutError as PlaywrightTimeout
    except ImportError:
        parser.exit(1, "当前 Python 环境缺少 playwright，请安装后重试。\n")
    executable = args.browser
    if not executable and Path("/usr/bin/chromium").is_file():
        executable = "/usr/bin/chromium"
    url = f"http://127.0.0.1:{args.port}/"
    with sync_playwright() as pw:
        try:
            browser = pw.chromium.launch(executable_path=executable, args=[
                "--disable-dev-shm-usage", "--disable-background-timer-throttling",
                "--disable-renderer-backgrounding", "--disable-backgrounding-occluded-windows",
            ])
        except Exception:
            raise RuntimeError("Chromium 启动失败，请检查 --browser 或 Playwright 浏览器安装") from None
        try:
            pages = [enter(browser, url,
                           os.getenv(f"REALMMESH_MOVE_{key}_ACCOUNT", account),
                           os.getenv(f"REALMMESH_MOVE_{key}_PASSWORD", "dev"), role)
                     for key, account, role in [
                         ("SENDER", "pinned", "移动方"), ("OBSERVER", "chain-test", "观察方")]]
            try:
                result = measure(*pages)
            except PlaywrightTimeout:
                raise RuntimeError("观察方未在同一场景看到移动方的起始坐标") from None
        finally:
            browser.close()
    print(json.dumps(result))


if __name__ == "__main__":
    try:
        main()
    except RuntimeError as error:
        sys.exit(str(error))
