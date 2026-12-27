const titles = {list: "好友名单", requests: "收到的申请", blocklist: "好友黑名单", add: "附近玩家"};
const actions = {apply: "申请", accept: "同意", reject: "拒绝", remove: "删除", block: "拉黑", unblock: "解除拉黑"};
const choices = {
  list: ["remove", "block"],
  requests: ["accept", "reject", "block"],
  blocklist: ["unblock"],
  add: ["apply", "block"],
};
const empty = {
  list: "还没有好友。可以向附近或离线的玩家发送申请。",
  requests: "暂时没有待处理的好友申请。",
  blocklist: "好友黑名单为空。",
  add: "附近没有其他玩家。也可以直接输入对方的编号。",
};
const feedback = {
  REQUEST_PENDING: "已发送好友申请，等待对方同意。",
  FRIEND_ADDED: "已成为好友。",
  ALREADY_FRIENDS: "你们已经是好友。",
  INVALID: "好友操作无效，请核对角色编号。",
  FORBIDDEN: "当前角色无法执行此操作。",
  CHARACTER_NOT_FOUND: "找不到这个角色，请核对 Realm 和角色编号。",
  REQUEST_NOT_FOUND: "申请已过期或已被处理。",
  LIST_FULL: "名单已满，无法新增。",
  EXPIRED: "操作已过期，请核对名单和设备时间。",
  ID_CONFLICT: "操作编号冲突，请先核对名单。",
  UNAVAILABLE: "好友服务暂不可用，请稍后再试。",
  BUSY: "好友服务繁忙，请稍后再试。",
  BLOCKED: "双方目前无法建立好友关系。",
};
const completed = {
  reject: "已拒绝好友申请。",
  remove: "已解除双方的好友关系。",
  block: "已拉黑，双方的好友关系和申请已清除。",
  unblock: "已解除拉黑。如需成为好友，请重新申请。",
};
const presenceText = {ONLINE: "在线", OFFLINE: "离线", PRESENCE_UNSPECIFIED: "状态未知"};
const noticeRefreshMs = 250;
const replayWindowMs = 24 * 60 * 60 * 1000;
const localTime = new Intl.DateTimeFormat("zh-CN", {
  year: "numeric", month: "2-digit", day: "2-digit", hour: "2-digit", minute: "2-digit",
});

function formatTime(ms) {
  const date = new Date(ms);
  return Number.isFinite(date.getTime()) ? localTime.format(date) : "时间未知";
}
function validTarget(realmId, id) {
  return Number.isInteger(realmId) && realmId > 0 && realmId <= 4294967295 &&
    typeof id === "string" && /^[1-9][0-9]{0,19}$/.test(id) && BigInt(id) <= 18446744073709551615n;
}
function newMutation(action, realmId, targetId) {
  const bytes = crypto.getRandomValues(new Uint8Array(16));
  const mutationId = Array.from(bytes, b => b.toString(16).padStart(2, "0")).join("");
  return {action, realmId, targetId, mutationId, issuedAtMs: Date.now()};
}
const outstanding = new Map();
function store(key, mutation) {
  if (mutation) outstanding.set(key, mutation);
  else outstanding.delete(key);
  try {
    if (mutation) sessionStorage.setItem(key, JSON.stringify(mutation));
    else sessionStorage.removeItem(key);
  } catch {}
}
function restore(key) {
  let request = outstanding.get(key);
  if (!request) {
    try { request = JSON.parse(sessionStorage.getItem(key)); } catch {}
  }
  if (!request) return null;
  const {action, realmId, targetId, mutationId, issuedAtMs} = request;
  if (typeof action === "string" && Object.hasOwn(actions, action) && validTarget(realmId, targetId) &&
      typeof mutationId === "string" && /^[0-9a-f]{32}$/.test(mutationId) &&
      Number.isSafeInteger(issuedAtMs) && issuedAtMs > 0)
    return {action, realmId, targetId, mutationId, issuedAtMs};
  return null;
}

export function friendPanel(el, node, pump) {
  const dialog = el("friends");
  const tabs = dialog.querySelectorAll("[data-friend-tab]");
  const status = el("friendStatus");
  const list = el("friendEntries");
  let owner, key, active, frame, nearbyKey;
  let waiting, sent, previous, confirmation;
  let operationNotice = "";
  let pendingCount = 0, alertTimer;
  let refresh = null, nextRefresh = 0;
  const lists = new Map();

  function showPending(count) {
    for (const badge of [el("friendBadge"), el("friendRequestCount")]) {
      badge.hidden = !count;
      badge.textContent = count ? String(count) : "";
    }
    el("friendBtn").setAttribute("aria-label", count ? "好友，待处理申请 " + count + " 条" : "好友");
    const alert = el("friendAlert");
    clearTimeout(alertTimer);
    if (count > 0 && count >= pendingCount) {
      const prefix = count > pendingCount ? "收到好友申请 · " : "好友申请 · 仍有 ";
      alert.textContent = prefix + count + " 条待处理";
      alertTimer = setTimeout(() => { alert.textContent = ""; }, 4500);
    } else {
      alert.textContent = "";
    }
    pendingCount = count;
  }
  function refreshDue() {
    if (!dialog.open || confirmation) return Infinity;
    if (refresh === "notice") return nextRefresh;
    if (refresh === "retry") return nextRefresh + noticeRefreshMs;
    return Infinity;
  }
  function controls() {
    const busy = Boolean(waiting || sent);
    el("friendControls").disabled = busy || Boolean(confirmation);
    el("friendConfirmation").hidden = !confirmation;
    el("friendUnconfirmed").hidden = !previous;
    el("friendRetry").disabled = busy;
    if (previous) {
      el("friendUnknown").textContent = "对 Realm " + previous.realmId + " · #" +
        previous.targetId + " 的「" + actions[previous.action] + "」尚未确认。";
    }
    el("friendApply").disabled = el("friendBlock").disabled = Boolean(previous);
    for (const button of list.querySelectorAll("[data-friend-action]"))
      button.disabled = Boolean(previous);
  }
  function submit(request) {
    if (waiting || sent || !owner) return;
    operationNotice = "";
    waiting = request;
    status.textContent = request.mutationId ? "正在确认操作…" : "正在刷新…";
    controls();
    pump();
  }
  function modify(action, realmId, id, name) {
    if (previous || waiting || sent || confirmation) return;
    if (!validTarget(realmId, id)) {
      status.textContent = "请填写有效的 Realm 编号和角色编号。";
    } else if (realmId === 1 && id === owner) {
      status.textContent = "不能对自己的角色执行此操作。";
    } else if (action === "block" || action === "remove") {
      confirmation = {action, realmId, id};
      const player = (name ? name + " · " : "") + "Realm " + realmId + " · #" + id;
      el("friendWarning").textContent = action === "block"
        ? "拉黑 " + player + "？将解除好友关系并清除双方申请，解除拉黑也不会恢复。"
        : "删除 " + player + "？双方都会从好友名单中移除对方。";
      el("friendConfirm").textContent = "确认" + actions[action];
      controls();
      el("friendCancel").focus();
    } else {
      submit(newMutation(action, realmId, id));
    }
  }
  function row({id, name, realmId, sinceMs, expiresAtMs, presence}) {
    const item = node("li", null);
    item.dataset.characterId = id;
    item.dataset.realmId = realmId;
    const info = node("div", null, "friend-info");
    const heading = node("div", null, "friend-name");
    heading.append(node("b", name || "旅人"));
    if (active === "list") {
      const state = Object.hasOwn(presenceText, presence) ? presence : "PRESENCE_UNSPECIFIED";
      const badge = node("span", presenceText[state], "friend-presence");
      badge.dataset.presence = state;
      heading.append(badge);
    }
    info.append(heading, node("small", "Realm " + realmId + " · #" + id));
    if (active !== "add") {
      const label = {list: "成为好友", requests: "申请", blocklist: "拉黑"}[active];
      info.append(node("small", label + " " + formatTime(sinceMs)));
      if (active === "requests")
        info.append(node("small", "到期 " + formatTime(expiresAtMs)));
    }
    const buttons = node("div", null, "friend-actions");
    for (const action of choices[active]) {
      const button = node("button", actions[action]);
      button.type = "button";
      button.dataset.friendAction = action;
      button.dataset.targetId = id;
      button.setAttribute("aria-label", actions[action] + " " + (name || "#" + id));
      button.onclick = () => modify(action, realmId, id, name);
      buttons.append(button);
    }
    item.append(info, buttons);
    return item;
  }
  function render(entries) {
    el("friendCount").textContent = titles[active] + (entries ? " · " + entries.length : "");
    list.replaceChildren(...(entries ?? []).map(row));
    if (entries?.length === 0) {
      const hint = node("li", empty[active], "friend-empty");
      if (active === "list") {
        const add = node("button", "去结识旅伴");
        add.onclick = () => select("add");
        hint.append(add);
      }
      list.append(hint);
    }
    controls();
  }
  function nearby() {
    const entries = frame.members.filter(m => m.id !== owner).map(m => ({
      id: m.id, realmId: 1, name: m.name || frame.leaderboard?.find(r => r.id === m.id)?.name,
    }));
    const signature = JSON.stringify(entries);
    if (signature === nearbyKey) return;
    nearbyKey = signature;
    render(entries);
  }
  function select(tab) {
    refresh = null;
    active = tab;
    for (const button of tabs)
      button.setAttribute("aria-pressed", button.dataset.friendTab === active);
    el("friendForm").hidden = tab !== "add";
    el("friendRefresh").hidden = tab === "add";
    status.textContent = "";
    if (tab === "add") {
      nearbyKey = null;
      nearby();
    } else {
      render(lists.get(tab));
      submit({action: tab});
    }
  }
  for (const button of tabs) button.onclick = () => select(button.dataset.friendTab);
  el("friendRefresh").onclick = () => submit({action: active});
  el("friendForm").onsubmit = event => {
    event.preventDefault();
    const id = el("friendTarget").value.replace(/^0+/, "");
    modify(event.submitter === el("friendBlock") ? "block" : "apply", Number(el("friendRealm").value), id);
  };
  el("friendRetry").onclick = () => submit(previous);
  el("friendCopy").onclick = async () => {
    const id = owner;
    if (!id) return;
    try {
      await navigator.clipboard.writeText(id);
      if (id === owner && dialog.open) el("friendCopy").textContent = "已复制";
    } catch {
      if (id !== owner || !dialog.open) return;
      const range = document.createRange();
      range.selectNodeContents(el("friendCharacterId"));
      const selection = window.getSelection();
      selection.removeAllRanges();
      selection.addRange(range);
      el("friendCopy").textContent = "请手动复制";
    }
  };
  el("friendCancel").onclick = () => {
    confirmation = null;
    controls();
    pump();
  };
  el("friendConfirm").onclick = () => {
    const {action, realmId, id} = confirmation;
    confirmation = null;
    submit(newMutation(action, realmId, id));
  };
  el("friendClose").onclick = () => dialog.close();
  dialog.onclose = () => {
    if (dialog.open) return;
    refresh = null;
    confirmation = null;
    if (!waiting?.mutationId) waiting = null;
  };

  return {
    open(snapshot) {
      refresh = null;
      frame = snapshot;
      owner = frame.self;
      key = "realmmesh.friend.1." + owner;
      el("friendCharacterId").textContent = owner;
      el("friendCopy").textContent = "复制编号";
      if (!sent && !waiting) previous = restore(key);
      dialog.showModal();
      if (!sent && !waiting) select("list");
      else controls();
    },
    update(snapshot) {
      if (owner !== snapshot.self) {
        if (owner) this.reset();
        owner = snapshot.self;
        el("friendBtn").disabled = false;
      }
      if (!dialog.open) return;
      frame = snapshot;
      if (active === "add") nearby();
    },
    reset() {
      dialog.close();
      el("friendBtn").disabled = true;
      showPending(0);
      refresh = null;
      nextRefresh = 0;
      operationNotice = "";
      owner = frame = sent = waiting = previous = confirmation = null;
      lists.clear();
      list.replaceChildren();
      el("friendCharacterId").textContent = status.textContent = "";
      el("friendUnknown").textContent = el("friendWarning").textContent = "";
      el("friendCount").textContent = "";
      el("friendForm").reset();
    },
    notice(update) {
      if (!owner || update?.ownerId !== owner || !Number.isInteger(update.pendingCount) ||
          update.pendingCount < 0 || update.pendingCount > 256) return;
      if (pendingCount !== update.pendingCount || update.requestsChanged === true)
        showPending(update.pendingCount);
      if (!dialog.open) return;
      if ((active === "list" && update.friendsChanged === true) ||
          (active === "requests" && update.requestsChanged === true)) {
        refresh = "notice";
        pump();
      }
    },
    refreshDue,
    take(now) {
      if (!waiting && now >= refreshDue()) {
        waiting = {action: active};
        refresh = refresh === "notice" ? "reading" : null;
      } else if (waiting && !waiting.mutationId) {
        refresh = null;
      }
      if (!waiting) return;
      sent = waiting;
      waiting = null;
      if (sent.mutationId) store(key, sent);
      controls();
      return sent;
    },
    receive({friend, error}) {
      const request = sent;
      sent = null;
      const {action} = request;
      const reply = friend?.action === action ? friend : null;
      const code = reply?.status;
      const detail = error || feedback[code] || "未收到有效的好友应答。";
      if (!request.mutationId) {
        nextRefresh = performance.now() + noticeRefreshMs;
        if (refresh === "reading")
          refresh = dialog.open && (code === "BUSY" || code === "UNAVAILABLE") ? "retry" : null;
        if (code === "OK") {
          lists.set(action, reply.entries);
          if (action === active) render(reply.entries);
          status.textContent = operationNotice;
        } else {
          if (action === "list" && lists.has(action)) {
            const stale = lists.get(action).map(entry => ({...entry, presence: "PRESENCE_UNSPECIFIED"}));
            lists.set(action, stale);
            if (action === active) render(stale);
          }
          status.textContent = operationNotice + detail + (lists.has(action) ? " 显示上次的名单。" : "");
        }
      } else {
        const expired = code === "EXPIRED" && Date.now() - request.issuedAtMs >= replayWindowMs;
        const unknown = !reply || reply.outcomeUnknown ||
          (previous && !reply.mutationConfirmed && !expired);
        previous = unknown ? request : null;
        store(key, previous);
        if (unknown) {
          const reason = code === "EXPIRED" ? "请核对设备时间。" : error || "操作结果未知。";
          operationNotice = reason + " 请重试原操作，或刷新名单核对。";
          status.textContent = operationNotice;
        } else {
          operationNotice = code === "OK" ? completed[action] : detail;
          status.textContent = operationNotice;
          if (code === "REQUEST_PENDING") el("friendTarget").value = "";
          if (dialog.open && active !== "add" && reply.mutationConfirmed) waiting = {action: active};
        }
      }
      controls();
    },
  };
}
