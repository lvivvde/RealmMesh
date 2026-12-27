import {
  draw,
  pause,
  groundCell,
  npcAtLabel,
  npcCostumes,
  mark,
  preview,
  rollback,
} from "./world.js";
import { friendPanel } from "./friends.mjs";

const el = (id) => document.getElementById(id);
const field = el("field");
const friends = friendPanel(el, node, pump);
const socketUrl = new URL("play", location.href);
socketUrl.protocol = location.protocol === "https:" ? "wss:" : "ws:";
let ws;
let credentials = null;
let unconfirmedSupply = null;
let pendingOp = null,
  playing = false,
  queued = null,
  snapshot = null,
  me = null;
let goal = null,
  approach = null,
  direction = "",
  stride = 1;
let nextMove = 0,
  nextState = 0,
  pressed = null,
  stickPointer = null;
// 每次原生操作都会返回当前视图；空闲时只保留低频自检。
const idleRefreshMs = 1000;
// 提醒读取最多积攒两次额度，每 100 毫秒恢复一次。记录两次都恢复的时刻。
const hintRefillMs = 100;
let hintBudgetFullAt = 0;
let sceneHintPending = false;
let partyHintPending = false;
let feedbackInviteId;
let peersBeforeHint = null;
function peerPositions(state) {
  return JSON.stringify(state.members.filter(m => m.id !== state.self)
    .map(m => [m.id, m.x, m.y]).sort((a, b) => a[0].localeCompare(b[0])));
}
let pumpTimer;
let npcKey = "",
  ranksKey = "",
  partyKey = "",
  travelKey = "";

function send(op, args = {}) {
  if (pendingOp || ws.readyState !== WebSocket.OPEN) return false;
  pendingOp = op;
  if (op === "equipment") showEquipmentAction();
  if (op === "redeemSupply") {
    unconfirmedSupply = { owner: snapshot.character.id, targetCount: args.targetCount };
    showSupplyOffer();
  }
  updatePartyControls();
  if (op === "quest" || op === "travel") el("questAction").disabled = true;
  if (playing && op !== "friend") {
    partyHintPending = false;
    if (sceneHintPending && snapshot) {
      peersBeforeHint = peerPositions(snapshot);
      sceneHintPending = false;
    }
    const now = performance.now();
    if (args.waitForSceneChange === true) {
      hintBudgetFullAt = Math.max(hintBudgetFullAt, now) + hintRefillMs;
    }
    nextState = now + idleRefreshMs;
  }
  const request = { op, ...args };
  if (playing && op !== "friend" && panelVisible("rank")) request.rankHints = true;
  if (playing && op !== "friend" && panelVisible("party")) request.partyAccessoryHints = true;
  ws.send(JSON.stringify(request));
  return true;
}
function act(op, args = {}) {
  if (ws.readyState !== WebSocket.OPEN) {
    message("连接已断开，请刷新后重新登录。");
    return;
  }
  if (!send(op, args)) {
    const replaced = queued?.op;
    queued = { op, args };
    if (op === "equipment" || replaced === "equipment") showEquipmentAction();
    if (op === "redeemSupply" || replaced === "redeemSupply") showSupplyOffer();
    updatePartyControls();
  }
}
function message(text, inviteId) {
  feedbackInviteId = inviteId;
  (playing ? el("feedback") : el("status")).textContent = text;
}
function formData(form) {
  return Object.fromEntries(new FormData(form));
}
function tab(register) {
  el("register").hidden = !register;
  el("login").hidden = register;
  el("regTab").setAttribute("aria-pressed", register);
  el("loginTab").setAttribute("aria-pressed", !register);
  message("");
}
el("loginTab").onclick = () => tab(false);
el("regTab").onclick = () => tab(true);
el("login").onsubmit = (e) => {
  e.preventDefault();
  const login = formData(e.currentTarget);
  if (send("login", login)) {
    credentials = login;
    message("正在验证账号并等待排队放行…");
  }
};
el("register").onsubmit = (e) => {
  e.preventDefault();
  const { account, password, confirm } = formData(e.currentTarget);
  if (password !== confirm) {
    message("两次输入的口令不一致");
    return;
  }
  if (send("register", { account, password })) message("正在创建账号…");
};
el("create").onsubmit = (e) => {
  e.preventDefault();
  if (send("create", formData(e.currentTarget))) message("正在创建角色…");
};

function cancelMovement() {
  goal = null;
  approach = null;
  pressed = null;
  direction = "";
  mark(null);
  stickPointer = null;
  el("knob").style.transform = "";
}
function popup(name, open = el(name).hidden) {
  for (const id of ["map", "bag"]) {
    const show = open && id === name;
    el(id).hidden = !show;
    el(id + "Btn").setAttribute("aria-expanded", show);
  }
}
for (const id of ["map", "bag"]) el(id + "Btn").onclick = () => popup(id);
el("friendBtn").onclick = () => {
  if (!playing) return;
  cancelMovement();
  popup("bag", false);
  friends.open(snapshot);
};
document
  .querySelectorAll("[data-close]")
  .forEach((b) => (b.onclick = () => popup(b.dataset.close, false)));
const bagSlots = Array.from({ length: 18 }, () => {
  const slot = node("span", null, "bag-slot");
  el("slots").append(slot);
  return slot;
});
let bagSignature = "",
  bagOwnerId = null,
  selectedItem = null;
const itemDisplay = {
  training_token: {
    icon: "token-medal", unit: "枚",
    name: "训练徽记", shortName: "徽记", symbol: "✥", equippedField: "trainingTokenEquipped",
    purpose: "完成训练获得的荣誉饰品，可佩戴展示。佩戴后仍计入持有总数。",
  },
  camp_supply_pack: {
    icon: "camp-supply-pack", unit: "个",
    purpose: "林教官以两枚训练徽记换给你的营地物资。补给包在这一格内叠放。",
  },
  expedition_letter: {
    icon: "camp-letter", unit: "封",
    purpose: "受托递送的营地书信，交付后可获得星图拓片。",
  },
  star_chart_rubbing: {
    icon: "chart-rubbing", unit: "张",
    name: "星图拓片", shortName: "拓片", symbol: "✧", equippedField: "starChartRubbingEquipped",
    purpose: "收信人回赠的星图拓片，记录着你为营地送信的旅程。",
  },
};
function wornItemId(character) {
  return Object.keys(itemDisplay).find(id => {
    const field = itemDisplay[id].equippedField;
    return field && character?.[field] === true;
  });
}
function showEquipmentAction() {
  const button = el("equipmentAction");
  const item = itemDisplay[selectedItem];
  const equipped = snapshot?.character?.[item?.equippedField];
  button.hidden = typeof equipped !== "boolean";
  if (button.hidden) return;
  button.textContent = (equipped ? "摘下" : "佩戴") + item.shortName;
  button.disabled = !playing || ws.readyState !== WebSocket.OPEN ||
    pendingOp === "equipment" || queued?.op === "equipment";
}
el("equipmentAction").onclick = () => {
  const equipped = snapshot?.character?.[itemDisplay[selectedItem]?.equippedField];
  if (typeof equipped === "boolean") {
    act("equipment", {itemId: selectedItem, equipped: !equipped});
  }
};
function showAccessory(character) {
  const slot = el("equippedAccessory");
  const id = wornItemId(character);
  if (id) {
    slot.textContent = itemDisplay[id].name;
    slot.dataset.itemId = id;
    slot.setAttribute("aria-label", "查看已佩戴的" + itemDisplay[id].name);
  } else {
    slot.textContent = typeof character?.trainingTokenEquipped === "boolean" ? "空" : "—";
    delete slot.dataset.itemId;
    slot.removeAttribute("aria-label");
  }
  slot.disabled = !id;
  slot.dataset.equipped = String(Boolean(id));
  showEquipmentAction();
}
el("equippedAccessory").onclick = () => {
  const item = snapshot?.character?.inventory?.find(i => i.id === el("equippedAccessory").dataset.itemId);
  if (!item) return;
  popup("bag", true);
  inspectItem(item);
  el("slots").querySelector('[aria-pressed="true"]')?.focus();
};
function inspectItem(item) {
  selectedItem = item?.id;
  showEquipmentAction();
  el("bagDetail").hidden = !item;
  if (!item) return;
  for (const button of el("slots").querySelectorAll("button")) {
    button.setAttribute("aria-pressed", button.dataset.itemId === item.id);
  }
  el("itemName").textContent = item.name;
  const detail = itemDisplay[item.id];
  el("itemCount").textContent = "持有 " + item.quantity + " " + (detail?.unit ?? "件");
  const adventure = snapshot?.adventure;
  const keeper = adventure?.letterContacts?.keeper;
  const destination = adventure?.scenes.find(s => s.id === keeper?.sceneId);
  let purpose = detail?.purpose ?? "";
  if (destination && keeper?.name) {
    if (item.id === "expedition_letter")
      purpose = "把这封书信亲手交给" + destination.name + "的" + keeper.name + "。";
    if (item.id === "star_chart_rubbing")
      purpose = destination.name + "的" + keeper.name + "为感谢你递送书信而回赠的拓片。";
  }
  el("itemPurpose").textContent = purpose;
}
function showInventory(character) {
  const inventory = character?.inventory ?? [];
  const owner = character?.id ?? null;
  const signature = JSON.stringify([owner, inventory]);
  if (bagSignature === signature) return;
  bagSignature = signature;
  if (bagOwnerId !== owner) selectedItem = null;
  bagOwnerId = owner;
  el("bagOwner").textContent = character?.name ?? "";
  el("bagUsage").textContent =
    inventory.length + " / " + bagSlots.length + " 格";
  el("bagEmpty").hidden = inventory.length > 0;
  const focused = el("slots").contains(document.activeElement) && document.activeElement.dataset.itemId;
  for (const [i, slot] of bagSlots.entries()) {
    const item = inventory[i];
    slot.replaceChildren();
    if (!item) continue;
    const button = node("button", null, "bag-item");
    button.dataset.itemId = item.id;
    button.setAttribute("aria-label", item.name + "，数量 " + item.quantity);
    const icon = node("i", null, itemDisplay[item.id]?.icon ?? "generic-item");
    icon.setAttribute("aria-hidden", "true");
    button.append(icon, node("b", "×" + item.quantity, "item-quantity"));
    button.onclick = () => inspectItem(item);
    slot.append(button);
    if (item.id === focused) button.focus({ preventScroll: true });
  }
  inspectItem(
    inventory.find((item) => item.id === selectedItem) ?? inventory[0],
  );
}
el("leaveBtn").onclick = () => {
  friends.reset();
  cancelMovement();
  pause();
  showInventory(null);
  showAccessory(null);
  playing = false;
  snapshot = null;
  showSupplyOffer();
  showParty(null);
  me = null;
  queued = null;
  pendingOp = null;
  const oldSocket = ws;
  oldSocket.onmessage = null;
  oldSocket.onclose = null;
  oldSocket.close(1000);
  el("lobby").hidden = false;
  el("auth").hidden = false;
  el("world").hidden = true;
  el("roles").hidden = true;
  document.body.classList.remove("in-game");
  message("正在返回角色名册…");
  connect(true);
};
function panelVisible(name) {
  return !document.hidden && !el(name + "Panel").hidden;
}
function panel(name) {
  const changed = el(name + "Panel").hidden;
  for (const id of ["npc", "rank", "party"]) {
    el(id + "Panel").hidden = name !== id;
    el(id + "Tab").setAttribute("aria-pressed", name === id);
  }
  if (name === "party") showParty(snapshot);
  if (playing && changed) {
    nextState = 0;
    pump();
  }
}
for (const id of ["npc", "rank", "party"]) el(id + "Tab").onclick = () => panel(id);

function node(tag, text, className) {
  const item = document.createElement(tag);
  if (text !== null) item.textContent = text;
  if (className) item.className = className;
  return item;
}
function showRoles(roles) {
  friends.reset();
  playing = false;
  unconfirmedSupply = null;
  snapshot = null;
  me = null;
  queued = null;
  showParty(null);
  cancelMovement();
  popup("map", false);
  el("auth").hidden = true;
  el("roles").hidden = false;
  el("lobby").hidden = false;
  el("world").hidden = true;
  document.body.classList.remove("in-game");
  message(roles.length ? "选择角色进入场景" : "先创建一个角色，再进入场景。");
  const cards = roles.map((role) => {
    const b = node("button", role.name, "role");
    b.setAttribute("aria-label", role.name);
    if (role.level != null)
      b.append(
        node("small", "等级 " + role.level + " · " + role.exp + " 经验"),
      );
    b.title =
      role.level == null
        ? role.name
        : "等级 " + role.level + " · " + role.exp + " 经验";
    b.onclick = () => {
      if (send("select", { id: role.id, partyHints: true, friendHints: true })) {
        el("hero").textContent = role.name;
        message("正在进入场景…");
      }
    };
    return b;
  });
  el("list").replaceChildren(...cards);
}
function npcAction(id, op = "interact", args = {npcId:id}) {
  const npc = snapshot?.adventure?.npcs.find((n) => n.id === id);
  if (!npc) return;
  cancelMovement();
  if (npc.nearby) {
    act(op, args);
    return;
  }
  goal = { x: npc.x, y: npc.y };
  approach = {id, op, args};
  stride = 2;
  nextMove = 0;
  mark(goal);
  message("正在前往" + npc.name + "身边…");
  pump();
}
function showSupplyOffer() {
  const offer = el("supplyOffer");
  if (!offer) return;
  const character = snapshot?.character;
  offer.hidden = !playing || typeof character?.supplyPacks !== "string";
  if (offer.hidden) return;
  const tokens = character.inventory.find(item => item.id === "training_token")?.quantity ?? 0;
  const available = tokens - (character.trainingTokenEquipped ? 1 : 0);
  const nearby = snapshot.adventure.npcs.some(n => n.id === "trainer" && n.nearby);
  const busy = pendingOp === "redeemSupply" || queued?.op === "redeemSupply";
  el("redeemSupply").disabled = !nearby || busy || (!unconfirmedSupply && available < 2);
  let status = "可兑换徽记 " + available + " 枚" + (character.trainingTokenEquipped ? "，已留出佩戴的 1 枚。" : "。");
  if (busy) status = "正在兑换…";
  else if (unconfirmedSupply) status = nearby
    ? "上次兑换尚未确认，点击重试同一次兑换。"
    : "上次兑换尚未确认，回到林教官身边可重试。";
  else if (!nearby) status = "走近林教官可兑换。";
  const label = el("supplyAvailability");
  if (label.textContent !== status) label.textContent = status;
}
function showNpcs(npcs) {
  const key = JSON.stringify(npcs);
  if (npcKey === key) return;
  npcKey = key;
  const rows = npcs.map((n) => {
    const row = node("div", null, "npc");
    const desc = node("div", null, "npc-info");
    desc.append(
      node("b", n.name),
      node("small", n.role + " · " + n.x + ", " + n.y),
    );
    const b = node("button", n.nearby ? n.action : "前往");
    b.setAttribute("aria-label", n.name + " · " + b.textContent);
    b.onclick = () => npcAction(n.id);
    const portrait = node("span", null, "portrait");
    const cell = npcCostumes[n.id] ?? 2;
    portrait.style.backgroundPosition =
      ((cell % 4) * 100) / 3 + "% " + Math.floor(cell / 4) * 100 + "%";
    portrait.setAttribute("aria-hidden", "true");
    row.append(portrait, desc, b);
    if (n.id === "trainer") {
      row.classList.add("trainer");
      const offer = node("div", null, "supply-offer");
      offer.id = "supplyOffer";
      const terms = node("div", null, "supply-terms");
      const price = node("span", "2 枚训练徽记换 1 个营地补给包");
      price.id = "supplyPrice";
      const status = node("small", "");
      status.id = "supplyAvailability";
      terms.append(price, status);
      const redeem = node("button", "兑换补给包");
      redeem.id = "redeemSupply";
      redeem.setAttribute("aria-describedby", "supplyPrice supplyAvailability");
      redeem.onclick = () => {
        if (redeem.disabled) return;
        const targetCount = unconfirmedSupply?.targetCount ?? String(BigInt(snapshot.character.supplyPacks) + 1n);
        cancelMovement();
        act("redeemSupply", {targetCount});
      };
      offer.append(terms, redeem);
      row.append(offer);
    }
    return row;
  });
  el("npcs").replaceChildren(...rows);
}
function showQuest(msg) {
  const stage = msg?.character?.expeditionLetterStage;
  const adventure = msg?.adventure;
  const visible = Boolean(adventure && [0, 1, 2].includes(stage));
  el("letterQuest").hidden = !visible;
  if (!visible) return;
  const button = el("questAction");
  const recipient = stage === 0 ? "guide" : "keeper";
  const contact = adventure.letterContacts?.[recipient];
  const scene = adventure.scenes.find(s => s.id === contact?.sceneId);
  const reward = msg.character.inventory?.find(i => i.id === "star_chart_rubbing");
  el("questStage").textContent = ["待领取", "送信中", "已完成"][stage];
  button.disabled = false;
  if (stage === 2) {
    el("questTarget").textContent = scene && contact?.name
      ? scene.name + "的" + contact.name + "已收到书信。"
      : "书信已交付。";
    button.textContent = "查看拓片";
    button.disabled = !reward;
    button.onclick = () => {
      popup("bag", true);
      inspectItem(reward);
      el("bag").scrollIntoView({block:"nearest"});
    };
    return;
  }
  const action = stage === 0 ? "accept" : "deliver";
  const here = scene && adventure.sceneId === scene.id;
  if (!adventure.letterContacts?.guide || !adventure.letterContacts?.keeper ||
      !scene || !contact?.name || (here && !adventure.npcs.some(n => n.id === recipient))) {
    el("questTarget").textContent = "任务联系人暂不可用。";
    button.textContent = "暂不可用";
    button.disabled = true;
    button.onclick = null;
    return;
  }
  el("questTarget").textContent = stage === 0
    ? "到" + scene.name + "找" + contact.name + "领取书信。"
    : "把营地书信交给" + scene.name + "的" + contact.name + "。";
  button.textContent = here ? (stage === 0 ? "领取书信" : "交付书信") : "前往" + scene.name;
  button.onclick = () => {
    if (here) npcAction(recipient, "quest", {action});
    else {
      cancelMovement();
      act("travel", {sceneId:scene.id});
    }
  };
}
function showRanks(msg) {
  const ranks = msg.leaderboard ?? [];
  const key = JSON.stringify([ranks, msg.self, msg.leaderboardAvailable]);
  if (ranksKey === key) return;
  ranksKey = key;
  const rows = ranks.map((r) => {
    const row = node(
      "li",
      null,
      "rank-row" + (r.id === msg.self ? " mine" : ""),
    );
    row.dataset.characterId = r.id;
    row.append(node("i", r.rank), node("span", r.name));
    const id = wornItemId(r);
    if (id) {
      const item = itemDisplay[id];
      const badge = node("small", item.symbol + " " + item.shortName, "rank-accessory");
      badge.dataset.itemId = id;
      badge.title = "已佩戴" + item.name;
      badge.setAttribute("role", "img");
      badge.setAttribute("aria-label", badge.title);
      row.append(badge);
    }
    row.append(node("strong", r.exp));
    return row;
  });
  if (!rows.length)
    rows.push(
      node(
        "li",
        msg.leaderboardAvailable === false
          ? "排行榜暂时无法读取"
          : "尚无排行记录",
        "muted",
      ),
    );
  else if (msg.leaderboardAvailable === false)
    rows.unshift(node("li", "暂时无法刷新，显示上次排行。", "muted"));
  el("ranks").replaceChildren(...rows);
}
function updatePartyControls() {
  if (el("partyPanel").hidden) return;
  const busy = [pendingOp, queued?.op].some(op => op === "party" || op === "meetParty");
  el("partyControls").disabled = !playing || busy;
  el("partyPending").hidden = !busy;
  const meet = el("partyMeet");
  if (meet) meet.disabled = Boolean(pendingOp || queued);
}
function showParty(msg) {
  const party = msg?.party;
  el("partyTab").hidden = !party;
  el("partyNotice").hidden = party?.status !== "incoming";
  if (partyKey && (!party || el("partyPanel").hidden)) {
    partyKey = "";
    el("partyMembers").replaceChildren();
    el("partyActions").replaceChildren();
    el("partyTitle").textContent = "";
    el("partyStatus").textContent = "";
    delete el("partyPanel").dataset.status;
  }
  if (!party) {
    if (!el("partyPanel").hidden) panel("npc");
    return;
  }
  if (el("partyPanel").hidden) return;
  const {status, relationId, peerId, peerName, peerSceneId = "0", peerAccessory} = party;
  const members = [];
  let meetDestination;
  if (status === "solo") {
    for (const m of msg.members) {
      if (m.id === msg.self) continue;
      const name = m.name || msg.leaderboard?.find(r => r.id === m.id)?.name;
      members.push([m.id, name || "旅人 #" + m.id]);
    }
  } else if (status === "grouped") {
    const scene = msg.adventure?.scenes?.find(s => String(s.id) === peerSceneId);
    let location = "场景待确认";
    if (scene) {
      const sameScene = scene.id === msg.adventure.sceneId;
      location = (sameScene ? "同场 · " : "异场 · ") + scene.name;
      if (!sameScene && msg.adventure.sceneId > 0 &&
          typeof relationId === "string" && /^[1-9]\d*$/.test(relationId))
        meetDestination = scene.name;
    } else if (peerSceneId !== "0") {
      location = "场景 #" + peerSceneId;
    }
    members.push([msg.self, msg.character.name], [peerId, peerName, location]);
  }
  const key = JSON.stringify([party, members, meetDestination]);
  if (key === partyKey) {
    updatePartyControls();
    return;
  }
  partyKey = key;
  el("partyPanel").dataset.status = status;
  el("partyTitle").textContent = status === "solo" ? "附近玩家" :
    status === "grouped" ? "队伍成员 · 2 / 2" : "组队邀请";
  const text = status === "incoming" ? peerName + " 邀请你组队。" :
    status === "outgoing" ? "已邀请 " + peerName + "，等待回应。" :
    status === "solo" && !members.length ? "附近暂无其他玩家。" : "";
  el("partyStatus").textContent = text;
  el("partyStatus").hidden = !text;
  function actionButton(action, label, targetId) {
    const b = node("button", label);
    b.type = "button";
    b.dataset.partyAction = action;
    const args = targetId ? {action, targetId} : {action, relationId};
    if (targetId) b.dataset.targetId = targetId;
    b.onclick = () => act("party", args);
    return b;
  }
  el("partyMembers").replaceChildren(...members.map(([id, name, location]) => {
    const row = node("li", null);
    row.dataset.characterId = id;
    row.append(node("span", name));
    if (status === "solo") {
      const invite = actionButton("invite", "邀请", id);
      invite.setAttribute("aria-label", "邀请 " + name + " 组队");
      row.append(invite);
    } else if (location) {
      const scene = node("small", location, "party-peer-scene");
      scene.dataset.sceneId = peerSceneId;
      const item = itemDisplay[peerAccessory];
      const accessory = node("small", peerAccessory === "" ? "未佩戴饰品" : "饰品待确认",
        "party-peer-accessory");
      if (item?.equippedField) {
        accessory.textContent = "已佩戴" + item.name;
        accessory.dataset.itemId = peerAccessory;
      }
      const details = node("div", null, "party-peer-details");
      details.append(scene, accessory);
      row.append(details);
    } else row.append(node("small", "自己"));
    return row;
  }));
  const actions = el("partyActions");
  actions.replaceChildren();
  if (status === "incoming") actions.append(actionButton("accept", "接受"), actionButton("decline", "拒绝"));
  if (status === "outgoing") actions.append(actionButton("cancel", "撤回邀请"));
  if (meetDestination) {
    const meet = node("button", "前往会合");
    meet.type = "button";
    meet.id = "partyMeet";
    meet.dataset.partyAction = "meet";
    meet.setAttribute("aria-label", "前往" + meetDestination + "与" + peerName + "会合");
    meet.onclick = () => {
      cancelMovement();
      act("meetParty", {relationId, peerSceneId});
    };
    actions.append(meet);
  }
  if (status === "grouped") actions.append(actionButton("leave", "离开队伍"));
  updatePartyControls();
}
function showMap(msg) {
  const scenes = msg.adventure?.scenes ?? [],
    id = msg.adventure?.sceneId;
  const key = JSON.stringify([scenes, id]);
  if (key !== travelKey) {
    travelKey = key;
    const rows = scenes.map((s) => {
      const row = node("div", null, "destination"),
        here = s.id === id;
      row.append(node("strong", s.name));
      if (here) row.append(node("small", "当前场景", "muted"));
      else {
        const b = node("button", "传送");
        b.setAttribute("aria-label", "传送至" + s.name);
        b.onclick = () => {
          cancelMovement();
          act("travel", { sceneId: s.id });
        };
        row.append(b);
      }
      return row;
    });
    el("destinations").replaceChildren(...rows);
  }
  if (!me || el("map").hidden) return;
  function dot(x, y, color, r) {
    const c = document.createElementNS("http://www.w3.org/2000/svg", "circle");
    Object.entries({ cx: x - me.x, cy: y - me.y, r, fill: color }).forEach(
      ([k, v]) => c.setAttribute(k, v),
    );
    return c;
  }
  const dots = (msg.adventure?.npcs ?? []).map((n) =>
    dot(n.x, n.y, "#e8e6c9", 0.16),
  );
  for (const m of msg.members) {
    const teammate = msg.party?.status === "grouped" && msg.party.peerId === m.id;
    dots.push(dot(m.x, m.y, m.id === msg.self ? "#f3c778" : teammate ? "#8bd891" : "#81bbdc", 0.25));
  }
  el("dots").replaceChildren(...dots);
}
function update(msg, repliedOp) {
  const previous = snapshot?.adventure?.sceneId;
  const previousCharacter = snapshot?.character;
  const previousParty = snapshot?.party;
  snapshot = msg;
  if (unconfirmedSupply) {
    // 训练只确认徽记数；移动、训练和普通状态帧中的补给包数来自桥的缓存。
    const freshInventory = ["redeemSupply", "equipment", "quest"].includes(repliedOp);
    if (msg.character?.id !== unconfirmedSupply.owner ||
        (freshInventory && BigInt(msg.character.supplyPacks) >= BigInt(unconfirmedSupply.targetCount))) {
      unconfirmedSupply = null;
    }
  }
  me = msg.members.find((m) => m.id === msg.self);
  const info = msg.adventure,
    place = info?.scenes.find((s) => s.id === info.sceneId)?.name ?? "边境营地";
  if (!playing) {
    playing = true;
    el("lobby").hidden = true;
    el("world").hidden = false;
    document.body.classList.add("in-game");
    message("选择人物，与附近的 NPC 交谈。");
  }
  const party = msg.party;
  if (party?.status === "incoming" && party.relationId !== previousParty?.relationId) {
    message(party.peerName + " 邀请你组队，可在「队伍」中回应。", party.relationId);
  } else if (feedbackInviteId && party?.status !== "incoming") {
    const accepted = party?.status === "grouped" && party.relationId === feedbackInviteId;
    message(accepted ? "已接受组队邀请。" : "组队邀请已结束。");
  }
  if (previous !== undefined && previous !== info?.sceneId) {
    cancelMovement();
    popup("map", false);
    message("已抵达" + place + "。");
  }
  if (msg.character) {
    showInventory(msg.character);
    if (previousCharacter?.id !== msg.character.id ||
        previousCharacter?.trainingTokenEquipped !== msg.character.trainingTokenEquipped ||
        previousCharacter?.starChartRubbingEquipped !== msg.character.starChartRubbingEquipped) {
      showAccessory(msg.character);
    }
    el("hero").textContent = msg.character.name;
    el("level").textContent = "等级 " + msg.character.level;
    el("exp").textContent = "经验 " + msg.character.exp;
  }
  el("sceneName").textContent = place;
  // Scene 的可见成员随 AOI 变化，数量仅表示自己周围的人数。
  el("population").textContent = "附近 " + msg.members.length + " 人";
  el("coords").textContent = me ? me.x + " / " + me.y : "";
  showNpcs(info?.npcs ?? []);
  showSupplyOffer();
  showQuest(msg);
  showRanks(msg);
  showParty(msg);
  friends.update(msg);
  showMap(msg);
  draw(msg, el("hero").textContent);
  if (msg.dialogue) {
    let feedback = msg.dialogue;
    if (previousCharacter && previousCharacter.id === msg.character?.id) {
      const gained = msg.character.exp - previousCharacter.exp;
      if (gained > 0) feedback += " 经验 +" + gained + "。";
    }
    message(feedback);
  }
}
function connect(rejoin = false) {
  unconfirmedSupply = null;
  sceneHintPending = false;
  partyHintPending = false;
  peersBeforeHint = null;
  hintBudgetFullAt = 0;
  ws = new WebSocket(socketUrl, "realmmesh-scene-v1");
  el("connection").textContent = "连接中";
  el("connection").classList.remove("online");
  ws.onopen = () => {
    if (rejoin && credentials) send("login", credentials);
    el("connection").textContent = "已连接";
    el("connection").classList.add("online");
  };
  ws.onclose = () => {
    friends.reset();
    cancelMovement();
    unconfirmedSupply = null;
    pendingOp = null;
    queued = null;
    message("连接已关闭，刷新页面重新登录");
    playing = false;
    showEquipmentAction();
    showSupplyOffer();
    showParty(null);
    el("connection").textContent = "已断开";
    el("connection").classList.remove("online");
  };
  ws.onmessage = (e) => {
    const msg = JSON.parse(e.data);
    if (Object.hasOwn(msg, "friendNotice")) {
      if (playing && ws.protocol === "realmmesh-scene-v1") friends.notice(msg.friendNotice);
      return;
    }
    if (msg.leaderboardChanged === true || msg.partyAccessoryChanged === true) {
      // 桥会核对在途回包的队友饰品，仍旧时才会再次提醒。
      if (msg.partyAccessoryChanged === true && pendingOp && pendingOp !== "friend") return;
      const visible = msg.leaderboardChanged === true ? panelVisible("rank") :
        panelVisible("party") && snapshot?.party?.status === "grouped";
      if (playing && visible && ws.protocol === "realmmesh-scene-v1") {
        nextState = 0;
        pump();
      }
      return;
    }
    if (msg.partyChanged === true) {
      if (playing && ws.protocol === "realmmesh-scene-v1") {
        partyHintPending = true;
        pump();
      }
      return;
    }
    if (msg.sceneChanged === true) {
      if (ws.protocol !== "realmmesh-scene-v1") return;
      // 通知可能与正在处理的命令交错；只有命令的完整应答能清除 pendingOp。
      sceneHintPending = true;
      pump();
      return;
    }
    if ("position" in msg) {
      message("排队位置：" + msg.position);
      return;
    }
    const repliedOp = pendingOp;
    pendingOp = null;
    if (repliedOp === "friend") {
      friends.receive(msg);
    } else if (msg.error) {
      cancelMovement();
      rollback();
      showQuest(snapshot);
      if (repliedOp === "redeemSupply") {
        // 3010 可能发生在存储已经扣款后。只有业务明确拒绝才丢弃目标。
        if (msg.realmErrorCode === 3014 || msg.realmErrorCode === 3007) unconfirmedSupply = null;
        showSupplyOffer();
      }
      message(msg.error);
    } else if (msg.registered) {
      el("login").elements.account.value =
        el("register").elements.account.value;
      el("register").reset();
      tab(false);
      el("login").elements.password.focus();
      message("注册成功，请输入口令登录。");
    } else if (msg.characters) {
      el("login").elements.password.value = "";
      showRoles(msg.characters);
    } else if (msg.members) {
      if (msg.party?.status === "incoming" && msg.party.relationId !== snapshot?.party?.relationId) {
        partyHintPending = false;
      }
      update(msg, repliedOp);
      // 移动方的确认可能比观察方原生事件先到。若可见玩家尚未变化，补读一次。
      if (peersBeforeHint !== null && peerPositions(msg) === peersBeforeHint) {
        nextState = Math.min(nextState, performance.now() + 120);
      }
    }
    if (repliedOp === "equipment") {
      showEquipmentAction();
      if (!msg.error && !msg.dialogue && typeof msg.character?.trainingTokenEquipped === "boolean") {
        message(msg.character.trainingTokenEquipped ? "已佩戴训练徽记。" : "已摘下训练徽记。");
      }
    }
    updatePartyControls();
    peersBeforeHint = null;
    if (repliedOp === "meetParty" && msg.error && send("state")) return;
    if (queued) {
      const { op, args } = queued;
      queued = null;
      send(op, args);
    } else pump();
  };
}
connect();

function point(e) {
  goal = groundCell(field, e);
  approach = null;
  mark(goal);
}
field.oncontextmenu = (e) => e.preventDefault();
field.onpointerdown = (e) => {
  if (!playing || ![0, 2].includes(e.button)) return;
  e.preventDefault();
  if (e.button === 0) {
    const npc = npcAtLabel(field, e);
    if (npc) {
      npcAction(npc);
      return;
    }
  }
  cancelMovement();
  pressed = {
    id: e.pointerId,
    x: e.clientX,
    y: e.clientY,
    at: performance.now(),
    dragged: false,
  };
  field.setPointerCapture(e.pointerId);
  stride = e.button === 2 ? 2 : 1;
  point(e);
  nextMove = 0;
  pump();
};
field.onpointermove = (e) => {
  if (pressed?.id !== e.pointerId) return;
  if (Math.hypot(e.clientX - pressed.x, e.clientY - pressed.y) > 4)
    pressed.dragged = true;
  if (pressed.dragged) {
    point(e);
    pump();
  }
};
field.onpointerup = (e) => {
  if (pressed?.id !== e.pointerId) return;
  const halt = pressed.dragged || performance.now() - pressed.at > 250;
  pressed = null;
  if (halt) cancelMovement();
};
field.onpointercancel = cancelMovement;
field.onlostpointercapture = () => {
  if (pressed) cancelMovement();
};

const keys = {
  w: "up",
  s: "down",
  a: "left",
  d: "right",
  arrowup: "up",
  arrowdown: "down",
  arrowleft: "left",
  arrowright: "right",
};
window.addEventListener("keydown", (e) => {
  if (
    !playing ||
    el("friends").open ||
    e.altKey ||
    e.ctrlKey ||
    e.metaKey ||
    e.target.matches("input,textarea")
  )
    return;
  const key = e.key.toLowerCase();
  if (keys[key]) {
    e.preventDefault();
    if (!e.repeat) {
      cancelMovement();
      direction = keys[key];
      nextMove = 0;
      pump();
    }
    return;
  }
  if (e.repeat) return;
  if (key === "escape") {
    cancelMovement();
    popup("map", false);
  }
  if (key === "b" || key === "f9" || key === "m") {
    e.preventDefault();
    popup(key === "m" ? "map" : "bag");
  }
  if (key === "e") {
    const npcs = snapshot?.adventure?.npcs ?? [];
    const nearby = npcs
      .filter((n) => n.nearby)
      .sort(
        (a, b) =>
          Math.abs(a.x - me.x) +
          Math.abs(a.y - me.y) -
          Math.abs(b.x - me.x) -
          Math.abs(b.y - me.y),
      );
    if (nearby.length) npcAction(nearby[0].id);
    else message("靠近人物，或在场景人物中选择「前往」。");
  }
});
window.addEventListener("keyup", (e) => {
  if (keys[e.key.toLowerCase()] === direction) direction = "";
});
function stickMove(e) {
  if (stickPointer !== e.pointerId) return;
  const rect = el("stick").getBoundingClientRect(),
    x = e.clientX - rect.left - rect.width / 2,
    y = e.clientY - rect.top - rect.height / 2;
  direction =
    Math.hypot(x, y) < 8
      ? ""
      : Math.abs(x) > Math.abs(y)
        ? x > 0
          ? "right"
          : "left"
        : y > 0
          ? "down"
          : "up";
  const factor = Math.min(1, 19 / (Math.hypot(x, y) || 1));
  el("knob").style.transform =
    "translate(" + x * factor + "px," + y * factor + "px)";
  pump();
}
el("stick").onpointerdown = (e) => {
  if (stickPointer !== null) return;
  cancelMovement();
  stickPointer = e.pointerId;
  el("stick").setPointerCapture(e.pointerId);
  nextMove = 0;
  stickMove(e);
};
el("stick").onpointermove = stickMove;
for (const type of ["pointerup", "pointercancel", "lostpointercapture"])
  el("stick").addEventListener(type, (e) => {
    if (e.pointerId === stickPointer) cancelMovement();
  });
window.addEventListener("blur", cancelMovement);
document.addEventListener("visibilitychange", () => {
  cancelMovement();
  if (panelVisible("rank") || panelVisible("party")) nextState = 0;
  pump();
});
function pump() {
  clearTimeout(pumpTimer);
  if (
    !playing ||
    pendingOp ||
    document.hidden ||
    ws.readyState !== WebSocket.OPEN
  )
    return;
  const now = performance.now();
  const friendRequest = friends.take(now);
  if (friendRequest) {
    send("friend", friendRequest);
    return;
  }
  if (
    approach &&
    snapshot.adventure?.npcs.some((n) => n.id === approach.id && n.nearby)
  ) {
    const {op, args} = approach;
    cancelMovement();
    send(op, args);
    return;
  }
  let movement;
  if (goal && me) {
    const clamp = (n) => Math.max(-stride, Math.min(stride, n));
    const dx = clamp(goal.x - me.x), dy = clamp(goal.y - me.y);
    if (dx || dy) movement = {dx, dy};
    else cancelMovement();
  } else if (direction) {
    movement = {dir: direction};
  }
  // 只剩一次额度时也能读取；普通操作可顺带更新视图，不占用提醒额度。
  const stateDue = sceneHintPending ? hintBudgetFullAt - hintRefillMs
    : partyHintPending ? 0 : nextState;
  const due = movement ? nextMove : stateDue;
  if (now < due) {
    pumpTimer = setTimeout(pump, Math.ceil(Math.min(due, friends.refreshDue()) - now));
  } else if (movement) {
    if (send("move", movement)) {
      preview(movement.dir ?? "", movement.dx, movement.dy);
      nextMove = now + 150;
    }
  } else {
    send("state", sceneHintPending ? { waitForSceneChange: true } : {});
  }
}
