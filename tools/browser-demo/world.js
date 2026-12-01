// 正交投影的场景画布；单位格与 Scene 的已确认位置一一对应。
const canvas = document.getElementById("field");
const ctx = canvas.getContext("2d");
const actors = new Map();
let self,
  sceneId,
  people = [],
  target = null,
  active = false;
let cameraX = 0,
  cameraY = 0,
  width = 1,
  height = 1,
  scale = 1,
  lastTime;
const inRuins = () => Number(sceneId) === 2;
const screen = (x, y) => [
  (x - cameraX) * scale + width / 2,
  (y - cameraY) * scale * 0.68 + height / 2,
];

const atlas = new Image();
const scenery = new Map();
export const npcCostumes = {
  guide: 2,
  trainer: 3,
  boatman: 4,
  keeper: 5,
  sentinel: 6,
  ferryman: 7,
};
let pendingFrame = 0;
const labels = [];
function loadArt() {
  if (atlas.getAttribute("src")) return;
  atlas.src = "./figures.webp";
  for (const [id, url] of [
    [1, "camp"],
    [2, "ruins"],
  ]) {
    const image = new Image();
    image.onload = () => scenery.set(id, prepareTerrain(image));
    image.src = "./" + url + ".webp";
  }
}

// 镜像拼接边缘的林地，给村落之外的可走坐标铺连续的远郊地表。
function prepareTerrain(image) {
  const tile = document.createElement("canvas");
  tile.width = tile.height = 256;
  const t = tile.getContext("2d");
  for (const dx of [0, 1])
    for (const dy of [0, 1]) {
      t.save();
      t.translate(dx ? 256 : 0, dy ? 256 : 0);
      t.scale(dx ? -1 : 1, dy ? -1 : 1);
      t.drawImage(
        image,
        image.width * 0.79,
        image.height * 0.72,
        image.width * 0.12,
        image.height * 0.12,
        0,
        0,
        128,
        128,
      );
      t.restore();
    }
  const chart = document.createElement("canvas");
  chart.width = image.width;
  chart.height = image.height;
  const c = chart.getContext("2d");
  c.drawImage(image, 0, 0);
  c.globalCompositeOperation = "destination-in";
  for (const [x, y] of [
    [chart.width, 0],
    [0, chart.height],
  ]) {
    const fade = c.createLinearGradient(0, 0, x, y);
    fade.addColorStop(0, "transparent");
    fade.addColorStop(0.05, "black");
    fade.addColorStop(0.95, "black");
    fade.addColorStop(1, "transparent");
    c.fillStyle = fade;
    c.fillRect(0, 0, chart.width, chart.height);
  }
  return { chart, texture: ctx.createPattern(tile, "repeat") };
}
function terrain() {
  ctx.fillStyle = inRuins() ? "#59616e" : "#7b8361";
  ctx.fillRect(0, 0, width, height);
  const art = scenery.get(inRuins() ? 2 : 1);
  if (!art) return;
  const [x, y] = screen(-7.7, -8.2);
  const w = scale * 19.5,
    h = (w * art.chart.height) / art.chart.width;
  const repeat = scale * 7;
  ctx.save();
  ctx.translate(x, y);
  ctx.scale(repeat / 256, repeat / 256);
  ctx.fillStyle = art.texture;
  ctx.fillRect(
    (-x * 256) / repeat,
    (-y * 256) / repeat,
    (width * 256) / repeat,
    (height * 256) / repeat,
  );
  ctx.restore();
  ctx.drawImage(art.chart, x, y, w, h);
}

function figure(x, y, kind, name, costume, motion = 0, npcId) {
  const [sx, sy] = screen(x, y);
  const hero = kind === "self",
    npc = kind === "npc";
  const h = scale * (hero ? 1.48 : 1.37);
  const spriteHeight = h * 0.97;
  const feet = sy - Math.abs(Math.sin(motion)) * 0.027 * scale;
  const w = h * 0.75;
  ctx.fillStyle = "#17231e66";
  ctx.beginPath();
  ctx.ellipse(
    sx + 1,
    sy + 0.01 * scale,
    0.28 * scale,
    0.085 * scale,
    0,
    0,
    Math.PI * 2,
  );
  ctx.fill();
  if (hero) {
    ctx.strokeStyle = "#ffe3a0";
    ctx.lineWidth = 1.8;
    ctx.beginPath();
    ctx.ellipse(sx, sy, 0.37 * scale, 0.145 * scale, 0, 0, Math.PI * 2);
    ctx.stroke();
  }
  if (atlas.complete && atlas.naturalWidth) {
    const sw = atlas.naturalWidth / 4,
      sh = atlas.naturalHeight / 2;
    ctx.drawImage(
      atlas,
      (costume % 4) * sw,
      Math.floor(costume / 4) * sh,
      sw,
      sh,
      sx - w / 2,
      feet - spriteHeight,
      w,
      h,
    );
  } else {
    ctx.fillStyle = hero ? "#eac971" : npc ? "#cde1bd" : "#9cbce3";
    ctx.beginPath();
    ctx.arc(sx, sy - h / 3, h / 6, 0, Math.PI * 2);
    ctx.fill();
  }
  const fontSize = Math.max(11, Math.min(15, scale * 0.26));
  ctx.font = "600 " + fontSize + "px system-ui, sans-serif";
  ctx.textAlign = "center";
  const box = ctx.measureText(name).width + 12;
  const top = feet - spriteHeight - fontSize - 3;
  ctx.fillStyle = hero ? "#3a301dce" : "#182823c7";
  ctx.fillRect(sx - box / 2, top, box, fontSize + 4);
  ctx.fillStyle = hero ? "#ffdc8c" : npc ? "#fff0c9" : "#def3ff";
  ctx.fillText(name, sx, top + fontSize);
  if (npc)
    labels.push({
      id: npcId,
      x: sx - box / 2,
      y: top,
      w: box,
      h: fontSize + 5,
    });
}

export function npcAtLabel(field, event) {
  const r = field.getBoundingClientRect(),
    x = event.clientX - r.left,
    y = event.clientY - r.top;
  return labels.find(
    (label) =>
      x >= label.x &&
      x <= label.x + label.w &&
      y >= label.y &&
      y <= label.y + label.h,
  )?.id;
}

function fitCanvas() {
  const rect = canvas.getBoundingClientRect();
  width = Math.max(1, rect.width);
  height = Math.max(1, rect.height);
  const ratio = Math.min(window.devicePixelRatio || 1, 2);
  const w = Math.round(width * ratio),
    h = Math.round(height * ratio);
  if (canvas.width !== w || canvas.height !== h) {
    canvas.width = w;
    canvas.height = h;
  }
  ctx.setTransform(ratio, 0, 0, ratio, 0, 0);
  scale = Math.min(62, Math.max(26, width / 16));
}

function frame(time) {
  pendingFrame = 0;
  if (!active || document.hidden) return;
  fitCanvas();
  const dt = Math.min(0.1, (time - (lastTime ?? time)) / 1000);
  lastTime = time;
  const blend = 1 - Math.exp(-18 * dt);
  for (const a of actors.values()) {
    a.sx += (a.tx - a.sx) * blend;
    a.sy += (a.ty - a.sy) * blend;
  }
  const me = actors.get(self);
  if (me) {
    const follow = (pos, center, margin) =>
      center +
      (pos - center - Math.max(-margin, Math.min(margin, pos - center))) *
        blend;
    cameraX = follow(me.sx, cameraX, 2);
    cameraY = follow(me.sy, cameraY, 1.4);
  }
  terrain();
  if (target) {
    const [x, y] = screen(target.x, target.y);
    ctx.strokeStyle = "#f4dda5";
    ctx.lineWidth = 2;
    ctx.beginPath();
    ctx.ellipse(x, y, scale * 0.3, scale * 0.14, 0, 0, 7);
    ctx.stroke();
  }
  labels.length = 0;
  const items = people.map((n) => ({
    x: n.x,
    y: n.y,
    kind: "npc",
    npcId: n.id,
    name: n.name,
    costume: npcCostumes[n.id] ?? 2,
    motion: 0,
  }));
  for (const [id, a] of actors) {
    const distance = Math.abs(a.tx - a.sx) + Math.abs(a.ty - a.sy);
    a.motion = distance > 0.05 ? (a.motion ?? 0) + dt * 14 : 0;
    items.push({
      x: a.sx,
      y: a.sy,
      kind: id === self ? "self" : "other",
      name: a.name,
      costume: id === self ? 0 : 1,
      motion: a.motion,
    });
  }
  items.sort((a, b) => a.y - b.y);
  for (const a of items)
    figure(a.x, a.y, a.kind, a.name, a.costume, a.motion, a.npcId);
  queueFrame();
}

function queueFrame() {
  if (!pendingFrame) pendingFrame = requestAnimationFrame(frame);
}

document.addEventListener("visibilitychange", () => {
  if (active && !document.hidden) {
    lastTime = undefined;
    queueFrame();
  }
});
export function draw(msg, heroName) {
  loadArt();
  const next = msg.adventure?.sceneId ?? 1;
  const me = msg.members.find((m) => m.id === msg.self);
  if (!active || next !== sceneId || self !== msg.self) {
    actors.clear();
    target = null;
    cameraX = me?.x ?? 0;
    cameraY = me?.y ?? 0;
  }
  sceneId = next;
  self = msg.self;
  people = msg.adventure?.npcs ?? [];
  const visible = new Set();
  for (const m of msg.members) {
    visible.add(m.id);
    const same = msg.members
      .filter((o) => o.x === m.x && o.y === m.y)
      .map((o) => o.id)
      .sort();
    const tx = m.x + (same.indexOf(m.id) - (same.length - 1) / 2) * 0.37;
    const a = actors.get(m.id) ?? { sx: tx, sy: m.y };
    Object.assign(a, {
      x: m.x,
      y: m.y,
      tx,
      ty: m.y,
      name: m.name || (m.id === self ? heroName : "旅人"),
    });
    actors.set(m.id, a);
  }
  for (const id of actors.keys()) if (!visible.has(id)) actors.delete(id);
  if (!active) {
    active = true;
    queueFrame();
  }
}
export function pause() {
  active = false;
  actors.clear();
  lastTime = undefined;
}
export function mark(cell) {
  target = cell;
}
export function preview(dir, dx, dy) {
  const a = actors.get(self);
  if (!a) return;
  a.tx = Math.max(
    0,
    a.x + (dx ?? Number(dir === "right") - Number(dir === "left")),
  );
  a.ty = Math.max(
    0,
    a.y + (dy ?? Number(dir === "down") - Number(dir === "up")),
  );
}
export function rollback() {
  const a = actors.get(self);
  if (a) {
    a.tx = a.x;
    a.ty = a.y;
  }
}
export function groundCell(field, e) {
  const box = field.getBoundingClientRect();
  const clamp = (n) => Math.max(0, Math.min(10000, Math.round(n)));
  return {
    x: clamp(cameraX + (e.clientX - box.left - width / 2) / scale),
    y: clamp(cameraY + (e.clientY - box.top - height / 2) / (scale * 0.68)),
  };
}
