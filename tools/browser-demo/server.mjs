import http from "node:http";
import { readFile } from "node:fs/promises";
import { spawn } from "node:child_process";
import { createInterface } from "node:readline";
import { fileURLToPath } from "node:url";
import { WebSocketServer } from "ws";

const [binary, ...ports] = process.argv.slice(2);
if (!binary || ports.length !== 3 ||
    ports.some((p) => !/^\d+$/.test(p) || +p < 1 || +p > 65535)) {
  throw Error("用法：node server.mjs <realm_browser_client> <登录端口> <排队端口> <Gateway端口>");
}
const port = Number(process.env.REALMMESH_DEMO_PORT ?? 8787);
const localHost = "127.0.0.1:" + port;
const origins = new Set(["http://" + localHost, "http://localhost:" + port]);
if (process.env.REALMMESH_DEMO_ORIGIN) {
  const preview = new URL(process.env.REALMMESH_DEMO_ORIGIN);
  if (!["https:", "http:"].includes(preview.protocol) || preview.username || preview.password) {
    throw Error("REALMMESH_DEMO_ORIGIN 需要有效的 HTTP(S) 站点地址");
  }
  origins.add(preview.origin);
}
const hosts = new Set(Array.from(origins, (origin) => new URL(origin).host));
const files = new Map([
  ["/", ["index.html", "text/html; charset=utf-8"]],
  ["/world.js", ["world.js", "text/javascript"]],
  ["/client.js", ["client.js", "text/javascript"]],
  ["/client.css", ["client.css", "text/css"]],
  ...["frontier", "camp", "ruins", "figures"].map(name => [
    "/" + name + ".webp", [name + ".webp", "image/webp"],
  ]),
]);
const server = http.createServer(async (req, res) => {
  const file = files.get(req.url?.split("?")[0]);
  if (!hosts.has(req.headers.host) || req.method !== "GET" || !file) {
    res.writeHead(404).end();
    return;
  }
  try {
    const bytes = await readFile(new URL(file[0], import.meta.url));
    res.writeHead(200, {
      "Content-Type": file[1],
      "X-Content-Type-Options": "nosniff",
      "Cache-Control": "no-cache",
    }).end(bytes);
  } catch {
    res.writeHead(404).end();
  }
});
const sceneProtocol = "realmmesh-scene-v1";
const sockets = new WebSocketServer({
  noServer: true,
  maxPayload: 2048,
  handleProtocols: protocols => protocols.has(sceneProtocol) ? sceneProtocol : false,
});
// 只从原生客户端应答登记可见性。通知只唤醒观察方，坐标仍由观察方自己的 Scene 返回。
const views = new Map();
const notified = new Set();
// 顶替登录期间旧原生进程可能仍有一份已确认视图，无法判断归属时等正常刷新。
function partySubscriber(characterId) {
  let match;
  for (const [ws, view] of views) {
    if (ws.readyState !== 1 || view.self !== characterId) continue;
    if (match) return;
    match = view;
  }
  return match?.wakeForInvite;
}
function matchesCharacterId(requested, confirmed) {
  return typeof requested === "string" && typeof confirmed === "string" &&
    confirmed !== "" && requested.replace(/^0+/, "") === confirmed;
}
function visibleTo(actor, observer) {
  return actor && actor.sceneId === observer.sceneId &&
    (actor.members.has(observer.self) || observer.members.has(actor.self));
}
function notifyObservers(sender, before, after) {
  for (const [ws, observer] of views) {
    if (ws === sender || ws.protocol !== sceneProtocol ||
        ws.readyState !== 1 || notified.has(ws)) continue;
    if (visibleTo(before, observer) || visibleTo(after, observer)) {
      notified.add(ws);
      ws.send('{"sceneChanged":true}');
    }
  }
}
function sendNativeReply(ws, message, line) {
  const me = message.adventure && Array.isArray(message.members) &&
    message.members.find(member => member.id === message.self);
  if (!me) {
    ws.send(line);
    return;
  }
  const before = views.get(ws);
  const after = {
    self: me.id, x: me.x, y: me.y, sceneId: message.adventure.sceneId,
    name: message.character?.id === me.id ? message.character.name : undefined,
    partyRelationId: message.party?.relationId,
    wakeForInvite: before?.wakeForInvite,
    members: new Set(message.members.map(member => member.id)),
  };
  views.set(ws, after);
  // 名字来自同分片角色自己的回包。只有观察者的 Scene 已列出的成员才能补名。
  const names = new Map();
  for (const view of views.values()) {
    if (view.sceneId === after.sceneId && view.name) names.set(view.self, view.name);
  }
  for (const member of message.members) {
    if (!Object.hasOwn(member, "name") && names.has(member.id)) member.name = names.get(member.id);
  }
  ws.send(JSON.stringify(message));
  if (!before || before.sceneId !== after.sceneId ||
      before.x !== after.x || before.y !== after.y) {
    notifyObservers(ws, before, after);
  }
}
server.on("upgrade", (req, socket, head) => {
  if (req.url !== "/play" || !hosts.has(req.headers.host) ||
      !origins.has(req.headers.origin) || sockets.clients.size >= 8) {
    socket.destroy();
    return;
  }
  sockets.handleUpgrade(req, socket, head, (ws) => sockets.emit("connection", ws));
});
sockets.on("connection", (ws) => {
  const child = spawn(binary, ports, {
    stdio: ["pipe", "pipe", "inherit"],
    env: {
      ...process.env,
      REALMMESH_DEMO_CATALOG: process.env.REALMMESH_DEMO_CATALOG ??
        fileURLToPath(new URL("./adventure.json", import.meta.url)),
    },
  });
  let pending;
  let deferredInvite;
  let partyHintOutstanding = false;
  function wakeForInvite(relationId) {
    if (ws.readyState !== 1 || partyHintOutstanding ||
        views.get(ws)?.partyRelationId === relationId) return;
    if (pending) {
      // 已在读取原生会话。若这份回包已包含邀请，就省去另一次 state。
      deferredInvite = relationId;
      return;
    }
    partyHintOutstanding = true;
    ws.send('{"partyChanged":true}');
  }
  ws.on("message", (data, binaryMessage) => {
    if (pending || binaryMessage) return ws.close(1008);
    try {
      const request = JSON.parse(data.toString());
      if (typeof request?.op !== "string") return ws.close(1007);
      pending = request;
      partyHintOutstanding = false;
      notified.delete(ws);
      child.stdin.write(JSON.stringify(request) + "\n");
    } catch {
      ws.close(1007);
    }
  });
  createInterface({ input: child.stdout }).on("line", (line) => {
    if (!pending || ws.readyState !== 1) return;
    try {
      const message = JSON.parse(line);
      if (Object.hasOwn(message, "position")) {
        ws.send(line);
        return;
      }
      const request = pending;
      pending = null;
      sendNativeReply(ws, message, line);
      if (request.op === "select" && matchesCharacterId(request.id, message.self) && message.party &&
          views.get(ws)?.self === message.self) {
        views.get(ws).wakeForInvite = ws.protocol === sceneProtocol && request.partyHints === true
          ? wakeForInvite : undefined;
      }
      const party = message.party;
      if (request.op === "party" && request.action === "invite" &&
          party?.status === "outgoing" && matchesCharacterId(request.targetId, party.peerId) &&
          typeof party.relationId === "string" && /^[1-9][0-9]*$/.test(party.relationId) &&
          views.get(ws)?.self === message.self && message.self !== party.peerId) {
        partySubscriber(party.peerId)?.(party.relationId);
      }
      if (deferredInvite) {
        const relationId = deferredInvite;
        deferredInvite = undefined;
        if (partySubscriber(views.get(ws)?.self) === wakeForInvite) wakeForInvite(relationId);
      }
    } catch {
      ws.close(1011);
    }
  });
  child.on("error", () => ws.close(1011));
  child.on("exit", () => ws.close());
  child.stdin.on("error", () => ws.close());
  ws.on("error", () => child.kill());
  ws.on("close", () => {
    const previous = views.get(ws);
    views.delete(ws);
    notified.delete(ws);
    child.kill();
    if (previous) notifyObservers(ws, previous, null);
  });
});
server.listen(port, process.env.REALMMESH_DEMO_BIND ?? "127.0.0.1", () =>
  console.log("RealmMesh: http://" + localHost),
);
