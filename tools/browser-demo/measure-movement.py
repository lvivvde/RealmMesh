#!/usr/bin/env python3
"""测量本机 RealmMesh 网页演示中，移动命令到达两端确认帧的耗时（毫秒）。

需要当前 Python 环境装有 playwright，以及 Chromium 浏览器。
默认一名移动方和一名观察方；--movers 2 增加同时按键的第二名移动方。
请让各账号名册中的第一个角色位于同一场景，彼此可见并能向右走一格。
账号口令通过 REALMMESH_MOVE_SENDER_ACCOUNT / REALMMESH_MOVE_SENDER_PASSWORD
和 REALMMESH_MOVE_OBSERVER_ACCOUNT / REALMMESH_MOVE_OBSERVER_PASSWORD 覆盖。
第二名移动方的账号和口令可用 REALMMESH_MOVE_SENDER2_ACCOUNT / REALMMESH_MOVE_SENDER2_PASSWORD 覆盖。
成功时输出 JSON。探针只记录移动与场景帧，输出不含账号、口令和角色标识。
"""

import argparse
import asyncio
import json
import math
import os
from pathlib import Path
import random
import statistics
import sys

STEPS = 40
PROBE = """
const probe = window.moveProbe = {sent: [], frames: [], states: 0, hints: 0, bytes: 0};
const now = () => performance.timeOrigin + performance.now();
const send = WebSocket.prototype.send;
WebSocket.prototype.send = function(payload) {
  const request = JSON.parse(payload);
  if (request.op === 'state') probe.states++;
  if (request.op === 'move') probe.sent.push({t:now(),dir:request.dir});
  if (!this.moveProbeInstalled) {
    this.moveProbeInstalled = true;
    this.moveProbePending = [];
    // 页面可能在 onmessage 内发送下一条请求，按终态应答顺序关联移动编号。
    this.addEventListener('message', e => {
      const frame = JSON.parse(e.data);
      probe.bytes += new Blob([e.data]).size;
      if (frame.sceneChanged) probe.hints++;
      if (frame.sceneChanged || 'position' in frame) return;
      const moveNumber = this.moveProbePending.shift();
      if (frame.members) probe.frames.push({
        t:now(), viewer:frame.self, scene:frame.adventure.sceneId,
        members:frame.members, moveNumber
      });
    }, {capture:true});
  }
  this.moveProbePending.push(request.op === 'move' ? probe.sent.length : 0);
  return send.call(this, payload);
};
"""
MATCH_FRAME = """
({viewer,actor,scene,x,y,sentAt,moveNumber}) =>
  moveProbe.frames.find(f => f.t >= sentAt && f.viewer === viewer &&
    f.scene === scene && (!moveNumber || f.moveNumber === moveNumber) &&
    f.members.some(m => m.id === actor && m.x === x && m.y === y))?.t
"""


async def enter(browser, url, account, password, role):
    page = await browser.new_page(viewport={"width": 960, "height": 720})
    page.set_default_timeout(6000)
    await page.add_init_script(PROBE)
    try:
        await page.goto(url)
        await page.locator("#login [name=account]").fill(account)
        await page.locator("#login [name=password]").fill(password)
        await page.locator("#login button").click()
        await page.locator("#list button").first.click(timeout=65_000)
        await page.wait_for_function("moveProbe.frames.length > 0")
    except Exception:
        # Playwright 的原始异常可能回显表单值。
        raise RuntimeError(f"{role}登录或选角失败，请检查本机服务、账号和角色名册") from None
    if await page.evaluate("document.hidden"):
        raise RuntimeError(f"{role}页面不可见，无法测量前台更新")
    return page


def summary(values):
    return {
        "min": min(values), "median": statistics.median(values),
        "p95": sorted(values)[math.ceil(len(values) * .95) - 1], "max": max(values),
    }


async def move_once(page, index, key, direction):
    await page.keyboard.down(key)
    try:
        await page.wait_for_function("n => moveProbe.sent.length > n", arg=index,
                                     polling=5, timeout=3000)
    finally:
        await page.keyboard.up(key)
    command = await page.evaluate("n => moveProbe.sent[n]", index)
    if command.get("dir") != direction:
        raise RuntimeError("实际移动方向与按键不符")
    return command["t"]


async def confirmed_at(page, match):
    handle = await page.wait_for_function(MATCH_FRAME, arg=match, polling=10, timeout=3000)
    return await handle.json_value()


def timing_summary(samples):
    return {
        "n": len(samples),
        "sender_ack_ms": summary([s[0] for s in samples]),
        "observer_frame_ms": summary([s[1] for s in samples]),
        "samples_ms": samples,
    }


async def measure(movers, observer):
    last = "moveProbe.frames.at(-1)"
    viewer = await observer.evaluate(last + ".viewer")
    origins = []
    actors = {viewer}
    for page in movers:
        first = await page.evaluate(last)
        actor = first["viewer"]
        origin = next((m for m in first["members"] if m["id"] == actor), None)
        if not origin or actor in actors:
            raise RuntimeError("需要不同的入场角色，且移动方快照须包含自身坐标")
        actors.add(actor)
        match = dict(actor=actor, viewer=viewer, scene=first["scene"],
                     x=origin["x"], y=origin["y"], sentAt=first["t"], moveNumber=0)
        await observer.wait_for_function(MATCH_FRAME, arg=match, timeout=6000)
        origins.append(match)

    counters = "() => ({states: moveProbe.states, hints: moveProbe.hints, bytes: moveProbe.bytes})"
    pages = [*movers, observer]
    idle_start = await observer.evaluate("moveProbe.states")
    await observer.wait_for_timeout(6000)
    before = await asyncio.gather(*(page.evaluate(counters) for page in pages))

    rng = random.Random(27)
    per_mover = [[] for _ in movers]
    send_skew = []
    observed_counts = [0] * (len(movers) + 1)
    partial_gaps = []
    for i in range(STEPS):
        await observer.wait_for_timeout(rng.uniform(35, 360))
        right = i % 2 == 0
        direction = "right" if right else "left"
        key = "ArrowRight" if right else "ArrowLeft"
        try:
            # 每个窗口单独松键，避免一个窗口正在等待状态回包时另一个窗口连续移动。
            sent = await asyncio.gather(*(move_once(page, i, key, direction) for page in movers))
            send_skew.append(round(max(sent) - min(sent), 1))
            for j, (page, origin, sent_at) in enumerate(zip(movers, origins, sent)):
                match = dict(origin, x=origin["x"] + int(right), sentAt=sent_at)
                own = dict(match, viewer=origin["actor"], moveNumber=i + 1)
                ack, seen = await asyncio.gather(confirmed_at(page, own), confirmed_at(observer, match))
                if await page.evaluate("moveProbe.sent.length") != i + 1:
                    raise RuntimeError("一次按键产生了多条移动命令")
                per_mover[j].append([round(ack - sent_at, 1), round(seen - sent_at, 1)])
            # 同一份观察者快照里，两个位置均已确认，才接受下一轮输入。
            if len(movers) > 1:
                frame = await observer.evaluate(last)
                positions = {m["id"]: (m["x"], m["y"]) for m in frame["members"]}
                targets = []
                for origin in origins:
                    expected = (origin["x"] + int(right), origin["y"])
                    if frame["scene"] != origin["scene"] or positions.get(origin["actor"]) != expected:
                        raise RuntimeError("观察方最新快照中的位置与本轮落点不一致")
                    targets.append(dict(id=origin["actor"], x=expected[0], y=expected[1]))
                observed = await observer.evaluate("""([start, targets]) => moveProbe.frames
                    .filter(f => f.t >= start).map(f => [f.t, targets.filter(
                        target => f.members.some(m => m.id === target.id &&
                            m.x === target.x && m.y === target.y)).length])""", [min(sent), targets])
                first_partial = None
                for at, count in observed:
                    observed_counts[count] += 1
                    if count == len(movers):
                        if first_partial is not None:
                            partial_gaps.append(round(at - first_partial, 1))
                        break
                    if count and first_partial is None:
                        first_partial = at
        except RuntimeError as exc:
            raise RuntimeError(f"第 {i + 1} 步失败：{exc}") from None
        except Exception:
            raise RuntimeError(f"第 {i + 1} 步未收到实际移动命令或两端匹配的确认坐标") from None

    after = await asyncio.gather(*(page.evaluate(counters) for page in pages))
    ordered = [sample for step in zip(*per_mover) for sample in step]
    result = timing_summary(ordered)
    result["idle_queries_in_6s"] = before[-1]["states"] - idle_start
    result["observer_queries_during_moves"] = after[-1]["states"] - before[-1]["states"]
    if len(movers) > 1:
        result["movers"] = [timing_summary(samples) for samples in per_mover]
        result["send_skew_ms"] = summary(send_skew)
        result["observer_frames_by_arrived"] = observed_counts
        result["partial_rounds"] = len(partial_gaps)
        result["first_to_all_seen_ms"] = summary(partial_gaps) if partial_gaps else None
        result["client_load"] = {
            role: {key: end[key] - start[key] for key in start}
            for role, start, end in zip(("sender", "sender2", "observer"), before, after)
        }
    return result


async def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--port", type=int, default=os.getenv("REALMMESH_DEMO_PORT", "3000"),
                        help="本机演示端口（默认 3000）")
    parser.add_argument("--browser", default=os.getenv("REALMMESH_DEMO_CHROME"),
                        help="Chromium 可执行文件（默认系统 Chromium 或 Playwright Chromium）")
    parser.add_argument("--movers", type=int, choices=(1, 2), default=1,
                        help="同时移动的角色数，另设一名静止观察者（默认 1）")
    args = parser.parse_args()
    if not 1 <= args.port <= 65535:
        parser.error("本机端口必须在 1 至 65535 之间")
    try:
        from playwright.async_api import async_playwright, TimeoutError as PlaywrightTimeout
    except ImportError:
        parser.exit(1, "当前 Python 环境缺少 playwright，请安装后重试。\n")
    executable = args.browser
    if not executable and Path("/usr/bin/chromium").is_file():
        executable = "/usr/bin/chromium"
    url = f"http://127.0.0.1:{args.port}/"
    async with async_playwright() as pw:
        try:
            browser = await pw.chromium.launch(executable_path=executable, args=[
                "--disable-dev-shm-usage", "--disable-background-timer-throttling",
                "--disable-renderer-backgrounding", "--disable-backgrounding-occluded-windows",
            ])
        except Exception:
            raise RuntimeError("Chromium 启动失败，请检查 --browser 或 Playwright 浏览器安装") from None
        try:
            roles = [("SENDER", "pinned", "移动方")]
            if args.movers == 2:
                roles.append(("SENDER2", "player", "第二移动方"))
            roles.append(("OBSERVER", "chain-test", "观察方"))
            pages = []
            for key, default_account, role in roles:
                pages.append(await enter(browser, url,
                                         os.getenv(f"REALMMESH_MOVE_{key}_ACCOUNT", default_account),
                                         os.getenv(f"REALMMESH_MOVE_{key}_PASSWORD", "dev"), role))
            try:
                result = await measure(pages[:-1], pages[-1])
            except PlaywrightTimeout:
                raise RuntimeError("观察方未在同一场景看到移动方的起始坐标") from None
        finally:
            await browser.close()
    print(json.dumps(result))


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except RuntimeError as error:
        sys.exit(str(error))
