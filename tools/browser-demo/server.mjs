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
const sockets = new WebSocketServer({ noServer: true, maxPayload: 2048 });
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
  let pending = false;
  ws.on("message", (data, binaryMessage) => {
    if (pending || binaryMessage) return ws.close(1008);
    try {
      const request = JSON.parse(data.toString());
      if (typeof request?.op !== "string") return ws.close(1007);
      pending = true;
      child.stdin.write(JSON.stringify(request) + "\n");
    } catch {
      ws.close(1007);
    }
  });
  createInterface({ input: child.stdout }).on("line", (line) => {
    if (!pending || ws.readyState !== 1) return;
    try {
      const message = JSON.parse(line);
      if (!Object.hasOwn(message, "position")) pending = false;
      ws.send(line);
    } catch {
      ws.close(1011);
    }
  });
  child.on("error", () => ws.close(1011));
  child.on("exit", () => ws.close());
  child.stdin.on("error", () => ws.close());
  ws.on("error", () => child.kill());
  ws.on("close", () => child.kill());
});
server.listen(port, process.env.REALMMESH_DEMO_BIND ?? "127.0.0.1", () =>
  console.log("RealmMesh: http://" + localHost),
);
