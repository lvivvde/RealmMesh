import assert from 'node:assert/strict';
import { EventEmitter, once } from 'node:events';
import { spawn } from 'node:child_process';
import { createRequire } from 'node:module';
import { setTimeout as delay } from 'node:timers/promises';
import { fileURLToPath } from 'node:url';
import { randomBytes } from 'node:crypto';
import { checkFriendPanel } from './browser-friends.mjs';

const serverFile = new URL('../../tools/browser-demo/server.mjs', import.meta.url);
const WebSocket = createRequire(serverFile)('ws');
const host = '127.0.0.1:' + process.argv[6];
const bridge = spawn(process.execPath, [fileURLToPath(serverFile), ...process.argv.slice(2, 6)], {
  env: { ...process.env, REALMMESH_DEMO_SELF_SIGNED: '1', REALMMESH_DEMO_PORT:process.argv[6] },
  stdio: ['ignore', 'pipe', 'inherit']
});
const clients = [];
const operationTimeoutMs = 10000;
const loginTimeoutMs = 70000;
async function waitForEvent(emitter, event, operation = event) {
  const timeout = operation === 'login' ? loginTimeoutMs : operationTimeoutMs;
  try {
    return await once(emitter, event, {signal:AbortSignal.timeout(timeout)});
  } catch (error) {
    if (error.name !== 'AbortError') throw error;
    throw new Error(`浏览器旅程等待 ${operation} 超时（${timeout} ms）`, {cause:error});
  }
}

async function connect(receiveWakeups = false) {
  const protocol = 'realmmesh-scene-v1';
  const ws = new WebSocket('ws://'+host+'/play', receiveWakeups ? [protocol] : [],
                           {origin:'http://'+host});
  clients.push(ws);
  await waitForEvent(ws, 'open');
  assert.equal(ws.protocol, receiveWakeups ? protocol : '');
  const events = new EventEmitter();
  let hints = 0, partyHints = 0, rankHints = 0, accessoryHints = 0, acceptsPartyHints = false;
  const friendUpdates = [];
  let friendOwner;
  ws.on('message', data => {
    const packet = JSON.parse(data);
    if (packet.friendNotice) {
      assert.ok(friendOwner, '未订阅的连接不应收到好友提醒');
      const {ownerId, pendingCount, friendsChanged, requestsChanged} = packet.friendNotice;
      assert.deepEqual(packet, {friendNotice:{ownerId, pendingCount, friendsChanged, requestsChanged}});
      assert.equal(ownerId, friendOwner);
      assert.ok(Number.isInteger(pendingCount) && pendingCount >= 0 && pendingCount <= 256);
      assert.equal(typeof friendsChanged, 'boolean');
      assert.equal(typeof requestsChanged, 'boolean');
      friendUpdates.push(packet.friendNotice);
      events.emit('friendNotice');
    } else if (packet.sceneChanged === true) {
      assert.ok(receiveWakeups, '旧协议不应收到额外推送');
      assert.deepEqual(packet, {sceneChanged:true}, '通知只能提示刷新');
      hints++;
      events.emit('hint');
    } else if (packet.partyChanged === true) {
      assert.ok(acceptsPartyHints, '未订阅组队提醒的窗口收到额外推送');
      assert.deepEqual(packet, {partyChanged:true}, '提醒不携带队伍资料');
      partyHints++;
      events.emit('partyHint');
    } else if (packet.partyAccessoryChanged === true) {
      assert.ok(receiveWakeups, '旧协议不应收到队友换装提醒');
      assert.deepEqual(packet, {partyAccessoryChanged:true}, '换装提醒只要求读取自己的队伍状态');
      accessoryHints++;
      events.emit('accessoryHint');
    } else if (packet.leaderboardChanged === true) {
      assert.ok(receiveWakeups, '旧协议不应收到排行提醒');
      assert.deepEqual(packet, {leaderboardChanged:true}, '排行提醒只说明有变化');
      rankHints++;
      events.emit('rankHint');
    } else if (!('position' in packet)) {
      events.emit('reply', packet);
    }
  });
  const send = async (op, args = {}) => {
    if (op === 'select') {
      acceptsPartyHints = receiveWakeups && args.partyHints === true;
      friendOwner = receiveWakeups && args.friendHints === true ? args.id : undefined;
    }
    const response = waitForEvent(events, 'reply', op);
    ws.send(JSON.stringify({op, ...args}));
    const [msg] = await response;
    assert.equal(msg.error, undefined, msg.error);
    if (msg.party && msg.party.status !== 'grouped') {
      assert.equal(Object.hasOwn(msg.party, 'peerSceneId'), false, '成队前或解散后不应返回队友场景');
      assert.equal(Object.hasOwn(msg.party, 'peerAccessory'), false, '只有队友可以通过队伍查看佩戴的饰品');
    }
    return msg;
  };
  send.wakeupCount = () => hints;
  send.partyHintCount = () => partyHints;
  send.rankHintCount = () => rankHints;
  send.accessoryHintCount = () => accessoryHints;
  send.expectFriendNotice = async (pendingCount, requestsChanged, friendsChanged) => {
    if (!friendUpdates.length) await waitForEvent(events, 'friendNotice');
    assert.deepEqual(friendUpdates.shift(), {ownerId:friendOwner, pendingCount, requestsChanged, friendsChanged});
  };
  send.expectAccessoryHint = async before => {
    if (accessoryHints === before) await once(events, 'accessoryHint', {signal:AbortSignal.timeout(5000)});
    assert.equal(accessoryHints, before + 1);
  };
  send.expectRankHint = async before => {
    if (rankHints === before) await once(events, 'rankHint', {signal:AbortSignal.timeout(5000)});
    assert.equal(rankHints, before + 1);
  };
  send.expectPartyHint = async before => {
    if (partyHints === before) await once(events, 'partyHint', {signal:AbortSignal.timeout(5000)});
    assert.equal(partyHints, before + 1);
  };
  send.waitForClose = () => waitForEvent(ws, 'close');
  send.disconnect = async () => {
    const closed = send.waitForClose();
    ws.close();
    await closed;
  };
  send.expectWake = async before => {
    if (hints === before) await once(events, 'hint', {signal:AbortSignal.timeout(5000)});
    assert.equal(hints, before + 1);
  };
  return send;
}
async function join(send, account, password, name, options = {}) {
  assert.deepEqual((await send('login', {account,password})).characters, []);
  const {characters} = await send('create', {name});
  assert.equal(characters[0].name, name);
  return (await send('select', {id:characters[0].id, ...options})).self;
}
async function observe(send, id, x, y, firstRequest = {}) {
  for (let attempt = 0; attempt < 30; attempt++) {
    const snapshot = await send('state', attempt === 0 ? firstRequest : {});
    const player = snapshot.members.find(member => member.id === id);
    if (player?.x === x && player.y === y) return;
    await delay(50);
  }
  assert.fail('另一窗口未观察到已确认落点');
}

// 观察窗口通过自己的快照读取已提交装备，允许已有排行缓存自然到期。
async function observeEquipment(send, id, exp, tokenEquipped, rubbingEquipped = false) {
  for (let attempt = 0; attempt < 40; attempt++) {
    const state = await send('state');
    assert.equal(state.leaderboardAvailable, true);
    const row = state.leaderboard.find(entry => entry.id === id);
    if (row?.exp === exp && row.trainingTokenEquipped === tokenEquipped &&
        row.starChartRubbingEquipped === rubbingEquipped) return row;
    await delay(100);
  }
  assert.fail('另一窗口未观察到目标角色的排行与装备');
}

async function observeParty(send, status, peerSceneId, peerAccessory) {
  for (let attempt = 0; attempt < 30; attempt++) {
    const {party} = await send('state');
    if (party?.status === status &&
        (peerSceneId === undefined || party.peerSceneId === peerSceneId) &&
        (peerAccessory === undefined || party.peerAccessory === peerAccessory)) return party;
    await delay(50);
  }
  assert.fail(`另一会话未收到队伍状态 ${status}（队友场景 ${peerSceneId ?? '不限'}）`);
}

async function sceneStateReads() {
  const response = await fetch('http://127.0.0.1:' + process.argv[7] + '/metrics', {signal:AbortSignal.timeout(operationTimeoutMs)});
  assert.equal(response.status, 200);
  const sample = (await response.text()).match(/^scene_command_duration_seconds_count\{operation="state"\} (\d+)$/m);
  assert.ok(sample, '缺少 Realm 状态查询计数');
  return Number(sample[1]);
}

function mutation(action, targetId) {
  return {action, realmId:1, targetId, mutationId:randomBytes(16).toString('hex'), issuedAtMs:Date.now()};
}

async function friendCommand(send, command, expected = 'OK') {
  const {friend} = await send('friend', command);
  assert.equal(friend.action, command.action);
  assert.equal(friend.status, expected, JSON.stringify(friend));
  assert.equal(friend.outcomeUnknown, false);
  if (command.targetId) assert.deepEqual(friend.entries, []);
  if (command.action !== 'list') {
    for (const entry of friend.entries) assert.equal(Object.hasOwn(entry, 'presence'), false);
  }
  return friend.entries;
}

async function checkFriendship(a, alpha, b, beta, offlineRequest) {
  const list = send => friendCommand(send, {action:'list'});
  const requests = send => friendCommand(send, {action:'requests'});
  const blocked = send => friendCommand(send, {action:'blocklist'});
  const inbox = await requests(a);
  assert.equal(inbox.length, 1);
  assert.equal(inbox[0].name, 'SceneBeta');
  assert.equal(inbox[0].realmId, 1);
  assert.equal(inbox[0].id, beta);
  assert.ok(inbox[0].expiresAtMs > inbox[0].sinceMs);
  await friendCommand(b, offlineRequest, 'REQUEST_PENDING');
  assert.deepEqual(await requests(a), inbox);
  await friendCommand(a, mutation('reject', beta));
  assert.deepEqual(await requests(a), []);
  await friendCommand(b, mutation('apply', alpha), 'REQUEST_PENDING');
  const accept = mutation('accept', beta);
  await friendCommand(a, accept, 'FRIEND_ADDED');
  await b.expectFriendNotice(0, false, true);
  assert.deepEqual(await requests(a), []);
  const left = await list(a), right = await list(b);
  assert.deepEqual(left.map(item => item.id), [beta]);
  assert.deepEqual(right.map(item => item.id), [alpha]);
  assert.equal(left[0].presence, 'ONLINE');
  assert.equal(right[0].presence, 'ONLINE', '旧客户端选角后也显示在线');
  assert.equal(left[0].sinceMs, right[0].sinceMs);
  await friendCommand(b, mutation('remove', alpha));
  await b.expectFriendNotice(0, false, true);
  await friendCommand(a, accept, 'FRIEND_ADDED');
  assert.deepEqual(await list(a), []);
  assert.deepEqual(await list(b), []);
  await friendCommand(a, mutation('apply', beta), 'REQUEST_PENDING');
  await b.expectFriendNotice(1, true, false);
  assert.deepEqual((await requests(b)).map(item => item.id), [alpha]);
  await friendCommand(b, mutation('apply', alpha), 'FRIEND_ADDED');
  await b.expectFriendNotice(0, true, true);
  await friendCommand(a, mutation('block', beta));
  await b.expectFriendNotice(0, false, true);
  assert.deepEqual(await list(a), []);
  assert.deepEqual(await list(b), []);
  assert.deepEqual((await blocked(a)).map(item => item.id), [beta]);
  assert.deepEqual(await blocked(b), []);
  await assert.rejects(() => b('friend', {action:'blocklist', targetId:alpha}), /名单/);
  await friendCommand(b, mutation('apply', alpha), 'BLOCKED');
  await friendCommand(a, mutation('unblock', beta));
  assert.deepEqual(await blocked(a), []);
  assert.deepEqual(await list(b), []);
  assert.deepEqual(await requests(a), []);
}

async function checkSupplyExchange(customer, other) {
  const train = () => customer('interact', {npcId:'trainer'});
  const redeem = targetCount => customer('redeemSupply', {targetCount});
  const otherBefore = (await other('state')).character;
  await customer('move', {dx:2, dy:2});
  await train();
  await train();
  const equipped = (await customer('equipment', {equipped:true})).character;
  await assert.rejects(() => redeem('1'), /补给|徽记|兑换/);
  assert.deepEqual((await customer('state')).character, equipped, '兑换必须留住佩戴中的徽记');
  const funded = (await train()).character;
  await customer('travel', {sceneId:2});
  await assert.rejects(() => redeem('1'), /林教官|靠近|营地|兑换/);
  await customer('travel', {sceneId:1});
  await assert.rejects(() => customer('redeemSupply', {targetCount:'1', x:4, y:2}), /林教官|靠近|兑换/);
  assert.deepEqual((await customer('state')).character, funded, '换场或伪造坐标都不能扣除徽记');
  await customer('move', {dx:2, dy:2});
  const first = (await redeem('1')).character;
  const quantity = (role, id) => role.inventory.find(item => item.id === id)?.quantity;
  assert.equal(first.supplyPacks, '1');
  assert.equal(quantity(first, 'camp_supply_pack'), 1);
  assert.equal(quantity(first, 'training_token'), 1);
  assert.equal(first.trainingTokenEquipped, true);
  assert.deepEqual((await redeem('1')).character, first, '重放同一目标只返回已确认的兑换结果');
  await train();
  const ready = (await train()).character;
  await assert.rejects(() => redeem('3'), /补给|目标|兑换/);
  assert.deepEqual((await customer('state')).character, ready);
  const second = (await redeem('2')).character;
  assert.equal(second.supplyPacks, '2');
  assert.equal(second.inventory.filter(item => item.id === 'camp_supply_pack').length, 1);
  assert.equal(quantity(second, 'camp_supply_pack'), 2);
  assert.equal(quantity(second, 'training_token'), 1);
  assert.deepEqual((await other('state')).character, otherBefore, '兑换只改变当前角色的背包');
  return second;
}

async function checkLetterQuest(courier, observer) {
  const account = {account:'camp_courier', password:'courier-password'};
  const before = (await observer('state')).character;
  const assertQuest = (character, stage, item) => {
    assert.equal(character.expeditionLetterStage, stage);
    assert.deepEqual(character.inventory.map(({id, quantity}) => [id, quantity]),
                     item ? [[item, 1]] : []);
  };
  await courier('register', account);
  const id = await join(courier, account.account, account.password, 'CampCourier');
  const rejoin = async () => {
    await courier.disconnect();
    courier = await connect();
    const roster = await courier('login', account);
    const saved = roster.characters.find(role => role.id === id);
    const selected = await courier('select', {id});
    assert.deepEqual(saved, selected.character);
    return selected;
  };
  assertQuest((await courier('state')).character, 0);
  const chat = await courier('interact', {npcId:'guide'});
  assert.ok(chat.dialogue);
  assertQuest(chat.character, 0);
  await assert.rejects(() => courier('quest', {action:'deliver'}), /任务/);
  for (let attempt = 0; attempt < 2; attempt++) {
    const accepted = await courier('quest', {action:'accept'});
    assertQuest(accepted.character, 1, 'expedition_letter');
  }
  assertQuest((await rejoin()).character, 1, 'expedition_letter');
  const wearRubbing = {itemId:'star_chart_rubbing', equipped:true};
  await assert.rejects(() => courier('equipment', wearRubbing), /星图拓片/);
  const stillCarrying = (await courier('state')).character;
  assertQuest(stillCarrying, 1, 'expedition_letter');
  assert.equal(stillCarrying.starChartRubbingEquipped, false);

  // 从营地出生点走到老舟身边，通过渡船进入遗迹。
  await courier('move', {dx:2, dy:2});
  await courier('move', {dx:0, dy:2});
  const crossed = await courier('interact', {npcId:'boatman'});
  assert.equal(crossed.adventure.sceneId, 2);
  assertQuest(crossed.character, 1, 'expedition_letter');
  await courier('move', {dx:1, dy:1});
  const keeper = await courier('interact', {npcId:'keeper'});
  assert.ok(keeper.dialogue);
  assertQuest(keeper.character, 1, 'expedition_letter');
  const delivered = await courier('quest', {action:'deliver'});
  assertQuest(delivered.character, 2, 'star_chart_rubbing');
  assert.equal(delivered.character.starChartRubbingEquipped, false);
  const equipped = (await courier('equipment', wearRubbing)).character;
  assertQuest(equipped, 2, 'star_chart_rubbing');
  assert.equal(equipped.starChartRubbingEquipped, true);
  assert.equal(equipped.trainingTokenEquipped, false);
  const resumed = await rejoin();
  assert.equal(resumed.adventure.sceneId, 2);
  assert.deepEqual(resumed.character, equipped);
  assertQuest((await courier('quest', {action:'deliver'})).character, 2, 'star_chart_rubbing');
  await courier('move', {dx:2, dy:2});
  const trained = (await courier('interact', {npcId:'sentinel'})).character;
  assert.deepEqual(trained.inventory.map(({id, quantity}) => [id, quantity]),
                   [['training_token', 1], ['star_chart_rubbing', 1]]);
  // 旧的徽记请求可以换下拓片。随后到达的摘拓片请求应保留新佩戴的徽记。
  const badge = (await courier('equipment', {equipped:true})).character;
  assert.equal(badge.trainingTokenEquipped, true);
  assert.equal(badge.starChartRubbingEquipped, false);
  assert.deepEqual((await courier('equipment', {...wearRubbing, equipped:false})).character, badge);
  const rubbed = (await courier('equipment', wearRubbing)).character;
  assert.equal(rubbed.trainingTokenEquipped, false);
  assert.equal(rubbed.starChartRubbingEquipped, true);
  assert.deepEqual(rubbed.inventory, trained.inventory);
  await observeEquipment(observer, id, trained.exp, false, true);
  assert.deepEqual((await observer('state')).character, before, '交付只影响送信角色');
}
try {
  await Promise.race([
    waitForEvent(bridge.stdout, 'data', 'bridge startup'),
    waitForEvent(bridge, 'exit').then(() => { throw Error('bridge exited'); })
  ]);
  const a = await connect(true), b = await connect(true);
  const spectator = await connect(true);
  const registration={account:'camp_guest',password:'camp-password'};
  assert.equal((await a('register',registration)).registered,true);
  await assert.rejects(()=>a('register',{...registration,password:'different-password'}),/注册未完成/);
  const alpha = await join(a, registration.account, registration.password, 'SceneAlpha');
  const beta = await join(b, 'scene-second', 'second-secret', 'SceneBeta', {partyHints:true, friendHints:true});
  await b.expectFriendNotice(0, true, true);
  await observe(a,beta,0,0);
  await observe(b,alpha,0,0);
  const before = b.wakeupCount();
  await a('move',{dir:'right'});
  await b.expectWake(before);
  // 同一观察者尚未读取状态时，连续移动只能留下一次刷新通知。
  await a('move',{dir:'left'});
  await a('move',{dir:'right'});
  await observe(b,alpha,1,0,{waitForSceneChange:true});
  assert.equal(b.wakeupCount(), before + 1);
  assert.equal(spectator.wakeupCount(), 0, '未选角色的连接不可订阅场景活动');
  const afterRead = b.wakeupCount();
  await assert.rejects(() => a('move',{dx:97,dy:1}), /无效步幅/);
  await b('state');
  assert.equal(b.wakeupCount(), afterRead, '失败的移动不可唤醒观察者');
  await b('move',{dir:'down'});
  await observe(a,beta,0,1);
  const initial = await a('state');
  assert.equal(initial.adventure.sceneId, 1);
  assert.equal(initial.members.find(member => member.id === beta)?.name, 'SceneBeta');
  assert.deepEqual(initial.character.inventory, []);
  assert.equal(initial.adventure.npcs.find(npc => npc.id === 'trainer').nearby, false);
  assert.ok((await a('interact',{npcId:'guide'})).dialogue);
  await assert.rejects(() => a('interact',{npcId:'trainer',x:4,y:2}), /靠近/);
  await assert.rejects(() => a('interact',{npcId:'sentinel'}), /当前场景/);
  const afterRejectedTraining = await a('state');
  assert.equal(afterRejectedTraining.character.exp, initial.character.exp);
  assert.deepEqual(afterRejectedTraining.character.inventory, []);

  await a('move',{dx:2,dy:2});
  const trained = await a('interact',{npcId:'trainer'});
  assert.equal(trained.character.exp, initial.character.exp + 10);
  const earnedInventory = [{id:'training_token', name:'训练徽记', quantity:1}];
  assert.deepEqual(trained.character.inventory, earnedInventory);
  assert.deepEqual((await b('state')).character.inventory, [], '训练奖励只属于完成训练的角色');
  assert.ok(trained.dialogue);
  assert.equal(trained.character.trainingTokenEquipped, false);
  const openRanks = {rankHints:true};
  const priorRank = (await b('state', openRanks)).leaderboard.find(row => row.id === alpha);
  assert.equal(priorRank?.trainingTokenEquipped, false);
  await a('equipment', {equipped:false});
  await assert.rejects(() => a('equipment', {itemId:'star_chart_rubbing', equipped:true}), /星图拓片/);
  await b('state', openRanks);
  assert.equal(b.rankHintCount(), 0, '相同佩戴状态和失败的请求均不触发行刷新');
  const worn = await a('equipment', {equipped:true});
  assert.equal(worn.character.trainingTokenEquipped, true);
  assert.deepEqual(worn.character.inventory, earnedInventory, '佩戴不消耗徽记');
  await b.expectRankHint(0);
  const rankState = await b('state', openRanks);
  assert.equal(rankState.leaderboardAvailable, true);
  const observed = rankState.leaderboard.find(row => row.id === alpha);
  assert.equal(observed?.trainingTokenEquipped, true, '收到提醒后的首个请求应读到已提交装备');
  assert.equal(observed.exp, trained.character.exp);
  assert.equal(observed.starChartRubbingEquipped, false);
  assert.equal(observed.name, 'SceneAlpha');
  assert.equal(observed.rank, 1);
  assert.equal((await b('state')).character.trainingTokenEquipped, false);

  // 旧 scene-v1 窗口可读取邀请，但没有订阅额外的组队通知。
  const legacyOffer = (await b('party', {action:'invite', targetId:alpha})).party;
  assert.equal((await observeParty(a, 'incoming')).relationId, legacyOffer.relationId);
  await a('party', {action:'decline', relationId:legacyOffer.relationId});
  await observeParty(b, 'solo');
  assert.equal(b.partyHintCount(), 0);

  const witness = await connect(true);
  const witnessAccount = {account:'party_witness', password:'witness-password'};
  await witness('register', witnessAccount);
  const witnessId = await join(witness, witnessAccount.account, witnessAccount.password,
                               'PartyWitness', {partyHints:true});
  const offer = (await a('party', {action:'invite', targetId:'0' + beta})).party;
  await b.expectPartyHint(0);
  assert.equal(offer.status, 'outgoing');
  assert.equal(offer.peerId, beta);
  assert.match(offer.relationId, /^[1-9]\d*$/);
  const incoming = await observeParty(b, 'incoming');
  assert.equal(incoming.peerId, alpha);
  assert.equal(incoming.relationId, offer.relationId);
  // 发件人已在等待 Beta。失败的邀请和普通状态请求中的目标字段都不能唤醒第三方。
  await assert.rejects(() => a('party', {action:'invite', targetId:witnessId}));
  assert.equal((await a('state', {action:'invite', targetId:witnessId})).party.peerId, beta);
  assert.equal((await witness('state')).party.status, 'solo');
  assert.equal(witness.partyHintCount(), 0);
  assert.equal((await b('state')).party.status, 'incoming');
  assert.equal(b.partyHintCount(), 1);
  const accepted = (await b('party', {action:'accept', relationId:incoming.relationId})).party;
  assert.equal(accepted.status, 'grouped');
  assert.equal(accepted.relationId, offer.relationId);
  assert.equal(accepted.peerSceneId, '1');
  assert.equal(accepted.peerAccessory, 'training_token');
  assert.equal((await observeParty(a, 'grouped', '1')).peerName, 'SceneBeta');

  // 三个原生客户端都越过 5 秒校准周期。此时没有网页定时轮询或其他场景操作。
  await Promise.all([a('state'), b('state'), witness('state')]);
  await delay(5100);
  const reads = await sceneStateReads();
  const waiting = await witness('state', {waitForSceneChange:true});
  assert.equal(waiting.self, witnessId);
  assert.equal(await sceneStateReads(), reads + 1, '没有新事件的观察者仍须查询权威快照');
  // 已选角后查询名册只会得到 Realm 阶段错误 3003，可区分它与前一操作的场景帧。
  const checkNextReply = send => assert.rejects(() => send('list'), /3003/);
  const moved = await a('move',{dx:-2,dy:-2});
  const [seen] = await Promise.all([b('state',{waitForSceneChange:true}), checkNextReply(a)]);
  await checkNextReply(b);
  for (const snapshot of [moved, seen]) {
    const actor = snapshot.members.find(member => member.id === alpha);
    assert.deepEqual([actor?.x, actor?.y], [1, 0], '移动者和观察者均应收到本次确认的位置');
  }
  // 两个原生会话已分别处理下一条命令，前一步的串行校准也应结束。
  assert.equal(await sceneStateReads(), reads + 3, '到期的移动和观察应各执行一次权威校准');
  const beforeLeave = b.wakeupCount();
  const across = await a('travel',{sceneId:2});
  assert.equal(across.adventure.sceneId, 2);
  assert.equal(across.party.status, 'grouped');
  assert.equal(across.party.relationId, offer.relationId);
  assert.equal(across.party.peerSceneId, '1');
  await b.expectWake(beforeLeave);
  let visible = true;
  for (let i = 0; i < 30 && visible; i++) {
    visible = (await b('state')).members.some(member => member.id === alpha);
    if (visible) await delay(50);
  }
  assert.equal(visible, false, '玩家转场后应退出原分片');
  assert.equal((await observeParty(b, 'grouped', '2')).relationId, offer.relationId);
  assert.equal((await witness('state')).party.status, 'solo');
  const openParty = {partyAccessoryHints:true};
  assert.equal((await b('state', openParty)).party.peerAccessory, 'training_token');
  await witness('state', openParty);
  await a('equipment', {equipped:true});
  await assert.rejects(() => a('equipment', {itemId:'star_chart_rubbing', equipped:true}), /星图拓片/);
  await b('state', openParty);
  assert.equal(b.accessoryHintCount(), 0, '相同状态和失败的换装应保持静默');
  assert.equal((await a('equipment', {equipped:false})).character.trainingTokenEquipped, false);
  await b.expectAccessoryHint(0);
  let observedAccessory = (await b('state', openParty)).party.peerAccessory;
  if (observedAccessory !== '') {
    await b.expectAccessoryHint(1);
    observedAccessory = (await b('state', openParty)).party.peerAccessory;
  }
  assert.equal(observedAccessory, '', '一次提醒及可选补读应显示已摘下的饰品');
  const openPanelHints = b.accessoryHintCount();
  await b('state');  // 关闭队伍面板。
  await a('equipment', {equipped:true});
  await observeParty(b, 'grouped', '2', 'training_token');
  assert.equal(b.accessoryHintCount(), openPanelHints, '关闭后仍能正常读取装备，期间无额外提醒');
  await witness('state', openParty);
  assert.equal(witness.accessoryHintCount(), 0, '打开面板的第三人不应收到队友换装提醒');

  const toAlpha = {relationId:offer.relationId, peerSceneId:'2'};
  await assert.rejects(() => witness('meetParty', toAlpha), /队伍|组队|队友|会合/);
  assert.equal((await witness('state')).adventure.sceneId, 1);
  await assert.rejects(() => b('meetParty', {...toAlpha, relationId:legacyOffer.relationId}),
                       /队伍|组队|队友|会合/);
  await observe(b,beta,0,1);
  const beforeOtherShardMove = b.wakeupCount();
  await a('move',{dir:'right'});
  await b('state');
  assert.equal(b.wakeupCount(), beforeOtherShardMove, '跨分片移动不可唤醒原分片玩家');
  assert.equal(spectator.wakeupCount(), 0);
  const reunited = await a('meetParty', {relationId:offer.relationId, peerSceneId:'1'});
  assert.equal(reunited.adventure.sceneId, 1);
  assert.equal(reunited.party.relationId, offer.relationId);
  await b.expectWake(beforeOtherShardMove);
  await observe(b,alpha,0,0);
  await observeParty(b, 'grouped', '1');
  // Alpha 已离开遗迹；此前显示的分片 2 不能让 Beta 再次离开营地。
  await assert.rejects(() => b('meetParty', toAlpha), /队友|场景|会合/);
  assert.equal((await b('state')).adventure.sceneId, 1);
  await observe(b,beta,0,1);
  const beforeDisconnect = b.wakeupCount();
  clients[0].terminate();
  await b.expectWake(beforeDisconnect);
  assert.equal((await observeParty(b, 'solo')).relationId, '0');
  await assert.rejects(() => b('meetParty', toAlpha), /队伍|组队|队友|会合/);
  assert.equal((await b('state')).adventure.sceneId, 1);
  const supplied = await checkSupplyExchange(witness, b);
  const offlineRequest = mutation('apply', alpha);
  await friendCommand(b, offlineRequest, 'REQUEST_PENDING');
  await witness.disconnect();
  const customerAgain = await connect();
  const {characters} = await customerAgain('login', witnessAccount);
  assert.deepEqual(characters.find(character => character.id === witnessId), supplied);
  assert.deepEqual((await customerAgain('select', {id:witnessId})).character, supplied);
  await customerAgain.disconnect();
  const returning = await connect();
  const roster = await returning('login',registration);
  await assert.rejects(() => returning('friend', {action:'requests'}), /选择角色/);
  const saved = roster.characters.find(character => character.id === alpha);
  assert.equal(saved?.exp, trained.character.exp);
  assert.deepEqual(saved.inventory, earnedInventory);
  assert.equal(saved.trainingTokenEquipped, true);
  const withAlt = await returning('create', {name:'SceneAlt'});
  const alt = withAlt.characters.find(character => character.name === 'SceneAlt');
  assert.deepEqual(alt?.inventory, [], '同账号的新角色拥有独立背包');
  assert.equal(alt.trainingTokenEquipped, false);
  const selectedAgain = await returning('select',{id:alpha, partyHints:true, friendHints:true});
  await checkFriendship(returning, alpha, b, beta, offlineRequest);
  assert.equal(selectedAgain.party.status, 'solo');
  assert.equal(selectedAgain.character.level, trained.character.level);
  assert.deepEqual(selectedAgain.character.inventory, earnedInventory);
  assert.equal(selectedAgain.character.trainingTokenEquipped, true);
  const noProtocolOffer = (await b('party', {action:'invite', targetId:alpha})).party;
  assert.equal((await observeParty(returning, 'incoming')).relationId, noProtocolOffer.relationId);
  await returning('party', {action:'decline', relationId:noProtocolOffer.relationId});
  await b('state', openParty);
  const removed = await returning('equipment', {equipped:false});
  assert.equal(removed.character.trainingTokenEquipped, false);
  assert.deepEqual(removed.character.inventory, earnedInventory);
  await observeEquipment(b, alpha, trained.character.exp, false);
  assert.equal(b.accessoryHintCount(), openPanelHints, '队伍已解散，旧队友不再收到换装提醒');
  await checkLetterQuest(spectator, b);
  assert.equal(b.rankHintCount(), 1, '关闭排行榜后仍可定时读取，期间的换装不会唤醒观察者');
  assert.equal(returning.rankHintCount(), 0);
  const replacement = await connect();
  await Promise.all([
    b.waitForClose(),
    replacement('login', {account:'scene-second', password:'second-secret'}),
  ]);
  await replacement.disconnect();
  if (process.env.REALMMESH_DEMO_PLAYWRIGHT) {
    for (const ws of clients) ws.terminate();
    await runBrowserJourney();
  }
} finally {
  for (const ws of clients) ws.terminate();
  bridge.kill();
}

// 固定页面时钟，逐条释放观察端回包，使通知的顺序和查询上限可重复验证。
async function checkHintBudget(browser, frame) {
  const page = await browser.newPage();
  try {
    await page.clock.install({time: new Date('2026-01-01T00:00:00Z')});
    await page.clock.pauseAt(new Date('2026-01-01T00:01:00Z'));
    await page.addInitScript(() => {
      window.WebSocket = class {
        static OPEN = 1;
        readyState = 1;
        requests = [];
        constructor(url, protocol) {
          this.protocol = protocol;
          window.testSocket = this;
        }
        send(data) { this.requests.push(JSON.parse(data)); }
      };
    });
    await page.goto('http://'+host+'/');
    const deliver = packet => page.evaluate(msg => {
      window.testSocket.onmessage({data:JSON.stringify(msg)});
    }, packet);
    const requests = () => page.evaluate(() => window.testSocket.requests.splice(0));
    const hint = {sceneChanged:true};
    const read = {op:'state', waitForSceneChange:true};
    await deliver(frame);
    assert.deepEqual(await requests(), [{op:'state'}]);
    await deliver(frame);
    await deliver(hint);
    await deliver(hint);
    assert.deepEqual(await requests(), [read], '普通校准后可立即读取，在途仍只有一个请求');
    await deliver(frame);
    assert.deepEqual(await requests(), [read], '第二条提醒可在首个应答后立即读取');
    await deliver(hint);
    await deliver(hint);
    await deliver(frame);
    await page.clock.runFor(99);
    assert.deepEqual(await requests(), [], '连续提醒耗尽突发配额后须等待');
    await page.clock.runFor(1);
    assert.deepEqual(await requests(), [read]);
    await deliver(frame);
    await page.clock.runFor(100);
    assert.deepEqual(await requests(), [], '积压的重复通知只触发一次读取');

    const partyHint = {partyChanged:true};
    const invited = {...frame, party:{status:'incoming', relationId:'77', peerId:'52', peerName:'旅伴'}};
    await deliver(partyHint);
    assert.deepEqual(await requests(), [{op:'state'}], '组队提醒只需读取一次普通状态');
    await deliver(partyHint);
    await deliver(partyHint);
    assert.deepEqual(await requests(), [], '已有请求在途时合并组队提醒');
    await deliver(invited);
    await page.clock.runFor(200);
    assert.deepEqual(await requests(), [], '已收到邀请的应答不会触发补读');
    await page.clock.runFor(800);
    assert.deepEqual(await requests(), [{op:'state'}]);
    await deliver(partyHint);
    await deliver(partyHint);
    assert.deepEqual(await requests(), []);
    await deliver(frame);
    assert.deepEqual(await requests(), [{op:'state'}], '在途校准未读到新邀请时补一次普通读取');
    await deliver(invited);
    await page.clock.runFor(200);
    assert.deepEqual(await requests(), []);

    // 旧服务端的成队回包没有场景字段；自定义分片也可能不在本地目录中。
    const grouped = {...invited.party, status:'grouped'};
    const feedback = page.locator('#feedback');
    assert.match(await feedback.textContent(), /旅伴 邀请你组队/);
    await deliver({...frame, party:grouped});
    assert.doesNotMatch(await feedback.textContent(), /邀请你组队|可在「队伍」中回应/);
    const accessoryHint = {partyAccessoryChanged:true};
    const accessoryRead = {op:'state', partyAccessoryHints:true};
    await deliver(accessoryHint);
    assert.deepEqual(await requests(), [], '隐藏的队伍面板忽略迟到的换装提醒');
    await page.evaluate(() => document.getElementById('partyTab').click());
    assert.deepEqual(await requests(), [accessoryRead], '打开队伍面板时登记换装订阅');
    const location = page.locator('#partyMembers .party-peer-scene');
    const meet = page.locator('[data-party-action="meet"]');
    assert.equal(await location.textContent(), '场景待确认');
    const accessory = page.locator('#partyMembers .party-peer-accessory');
    assert.equal(await accessory.textContent(), '饰品待确认');
    await deliver({...frame, party:{...grouped, peerAccessory:''}});
    await page.clock.runFor(1000);
    assert.deepEqual(await requests(), [accessoryRead], '前台队伍面板的定期读取已发出');
    await deliver(accessoryHint);
    assert.deepEqual(await requests(), [], '在途读取等待自己的应答');
    await deliver({...frame, leaderboard:[], party:{...grouped, peerAccessory:'star_chart_rubbing'}});
    assert.equal(await accessory.getAttribute('data-item-id'), 'star_chart_rubbing');
    assert.match(await accessory.textContent(), /星图拓片/);
    assert.deepEqual(await requests(), [], '在途应答已显示新饰品，无需再次读取');
    assert.equal(await meet.count(), 0);
    const unlisted = '9007199254740993';
    await deliver({...frame, party:{...grouped, peerSceneId:unlisted}});
    assert.equal(await location.getAttribute('data-scene-id'), unlisted);
    assert.equal(await location.textContent(), '场景 #' + unlisted);
    assert.equal(await meet.count(), 0);

    const home = frame.adventure.scenes.find(scene => scene.id === frame.adventure.sceneId);
    const away = frame.adventure.scenes.find(scene => scene.id !== home.id);
    const relationId = '9007199254740995';
    const party = {...grouped, relationId, peerSceneId:String(away.id)};
    await deliver({...frame, party});
    assert.equal(await meet.isEnabled(), true);
    await meet.evaluate(button => button.click());
    assert.deepEqual(await requests(), [{op:'meetParty', relationId, peerSceneId:String(away.id), partyAccessoryHints:true}]);
    await deliver(accessoryHint);
    await deliver(accessoryHint);
    assert.deepEqual(await requests(), [], '在途换装提醒不应结束会合请求');
    const error = '队友已切换场景，请重新确认。';
    await deliver({error});
    assert.equal(await feedback.textContent(), error);
    assert.deepEqual(await requests(), [accessoryRead], '会合失败与在途换装提醒只需一次队伍读取');
    assert.equal(await meet.isDisabled(), true);
    await meet.evaluate(button => button.click());
    await page.clock.runFor(200);
    assert.deepEqual(await requests(), [], '刷新在途时不会再次会合或重复查询');
    await deliver({...frame, party:{...party, peerSceneId:String(home.id)}});
    assert.equal(await location.textContent(), '同场 · ' + home.name);
    assert.equal(await meet.count(), 0);
    assert.deepEqual(await requests(), []);
    await deliver(frame);
    assert.equal(await location.count(), 0);

    await deliver(invited);
    const dialogue = '这次训练已经完成。';
    await deliver({...invited, dialogue});
    await deliver({...frame, party:grouped});
    assert.equal(await feedback.textContent(), dialogue, '更新队伍状态应保留最近的 NPC 对白');
    await deliver(frame);
    await deliver(invited);
    await deliver({...frame, dialogue});
    assert.equal(await feedback.textContent(), dialogue, '邀请结束回包可同时带回 NPC 对白');

    const rankHint = {leaderboardChanged:true};
    const rankRead = {op:'state', rankHints:true};
    await deliver(rankHint);
    assert.deepEqual(await requests(), [], '隐藏的排行面板忽略迟到的提醒');
    await page.locator('#rankTab').evaluate(button => button.click());
    assert.deepEqual(await requests(), [rankRead], '打开面板时立即登记排行订阅');
    await deliver(rankHint);
    await deliver(rankHint);
    assert.deepEqual(await requests(), [], '排行提醒不可提前结束在途命令');
    await deliver(frame);
    assert.deepEqual(await requests(), [rankRead], '在途期间的多次排行变化只需补读一次');
    await deliver(frame);
    assert.deepEqual(await requests(), []);
  } finally { await page.close(); }
}

async function runBrowserJourney() {
  const { chromium } = createRequire(import.meta.url)(process.env.REALMMESH_DEMO_PLAYWRIGHT);
  const browser = await chromium.launch({
    executablePath: process.env.REALMMESH_DEMO_CHROME,
    args: ['--enable-unsafe-swiftshader','--disable-background-timer-throttling',
           '--disable-renderer-backgrounding','--disable-backgrounding-occluded-windows']
  });
  try {
    const registrationPage = await browser.newPage();
    await registrationPage.goto('http://'+host+'/');
    await registrationPage.getByRole('button',{name:'注册账号'}).click();
    const form = registrationPage.locator('#register');
    await form.locator('[name=account]').fill('camp_ui_guest');
    await form.locator('[name=password]').fill('ui-demo-password');
    await form.locator('[name=confirm]').fill('ui-demo-password');
    await form.getByRole('button',{name:'创建账号'}).click();
    await registrationPage.getByText('注册成功，请输入口令登录。').waitFor();
    await registrationPage.getByPlaceholder('口令',{exact:true}).fill('ui-demo-password');
    await registrationPage.getByRole('button',{name:'登录营地'}).click();
    await registrationPage.getByRole('heading',{name:'选择出行角色'}).waitFor();
    await registrationPage.close();
    const joinPage = async (account, password, name, initScript) => {
      const page = await browser.newPage({viewport:{width:1000,height:900}});
      if (initScript) await page.addInitScript(initScript);
      const errors = [];
      page.on('pageerror', err => errors.push(err.message));
      let latest;
      const steps=[], meetings=[], supplyTargets=[];
      const reads = {ordinary:0, hinted:0, rankChanges:0};
      page.on('websocket', socket => {
        let receivedHint = false;
        socket.on('framesent', frame=>{
          const action=JSON.parse(frame.payload.toString());
          if (action.op === 'select') {
            assert.equal(action.partyHints, true);
            assert.equal(action.friendHints, true);
          }
          if (action.waitForSceneChange === true) {
            assert.equal(action.op, 'state');
            assert.ok(receivedHint, '只有收到场景变化提醒后才能等候推送');
            reads.hinted++;
            receivedHint = false;
          } else if (action.op === 'state') reads.ordinary++;
          if(action.op==='move')steps.push(action);
          if(action.op==='meetParty')meetings.push(action);
          if(action.op==='redeemSupply')supplyTargets.push(action.targetCount);
        });
        socket.on('framereceived', frame => {
          const value = JSON.parse(frame.payload.toString());
          if (value.sceneChanged === true) receivedHint = true;
          if (value.leaderboardChanged === true) reads.rankChanges++;
          if (value.members) latest = value;
        });
      });
      await page.goto('http://'+host+'/');
      await page.getByPlaceholder('演示账号').fill(account);
      await page.getByPlaceholder('口令',{exact:true}).fill(password);
      await page.getByRole('button', {name:'登录营地'}).click();
      await page.getByRole('button', {name}).click();
      await page.locator('#world').waitFor({state:'visible'});
      return {page, state:()=>latest, errors, steps, reads, meetings, supplyTargets};
    };
    const a = await joinPage('camp_guest', 'camp-password', 'SceneAlpha');
    await a.page.getByRole('button',{name:'物品栏'}).click();
    assert.equal(await a.page.locator('#slots > .bag-slot').count(),18);
    const badge = a.page.locator('#slots button[data-item-id="training_token"]');
    await badge.click();
    await a.page.locator('#bagDetail').filter({hasText:'训练徽记'}).waitFor();
    assert.equal(await badge.locator('.item-quantity').innerText(), '×1');
    await a.page.getByRole('button',{name:'地图'}).click();
    await a.page.locator('#dots circle').first().waitFor({state:'visible'});
    await waitUntil(() => a.reads.ordinary > 0);
    const b = await joinPage('scene-second', 'second-secret', 'SceneBeta');
    const alphaId = a.state().self, betaId = b.state().self;
    const friendRow = (viewer, id) => viewer.page.locator(`#friendEntries [data-character-id="${id}"]`);
    const presence = (viewer, id, state) => friendRow(viewer, id)
      .locator(`.friend-presence[data-presence="${state}"]`).waitFor();
    await b.page.locator('#friendBtn').click();
    await b.page.locator('[data-friend-tab="requests"]').click();
    await b.page.locator('#friendControls:enabled #friendEntries .friend-empty').waitFor();
    await a.page.locator('#friendBtn').click();
    await a.page.locator('[data-friend-tab="add"]').click();
    await friendRow(a, betaId).locator('[data-friend-action="apply"]').click();
    await a.page.locator('#friendStatus').filter({hasText:'已发送好友申请'}).waitFor();
    await a.page.locator('[data-friend-tab="list"]').click();
    await a.page.locator('#friendControls:enabled #friendEntries .friend-empty').waitFor();
    await b.page.locator('#friendRequestCount').filter({hasText:'1'}).waitFor();
    assert.equal(await b.page.locator('#friendBadge').textContent(), '1');
    await friendRow(b, alphaId).waitFor();
    assert.equal(await friendRow(b, alphaId).locator('.friend-presence').count(), 0);
    await friendRow(b, alphaId).locator('[data-friend-action="accept"]').click();
    await b.page.locator('#friendStatus').filter({hasText:'已成为好友'}).waitFor();
    await b.page.locator('#friendRequestCount').waitFor({state:'hidden'});
    await b.page.locator('#friendEntries .friend-empty').waitFor();
    await b.page.locator('[data-friend-tab="list"]').click();
    for (const [viewer, peer] of [[a,b], [b,a]]) {
      await presence(viewer, peer.state().self, 'ONLINE');
      await friendRow(viewer, peer.state().self).filter({hasText:peer.state().character.name}).waitFor();
      await viewer.page.locator('#friendClose').click();
    }
    await b.page.locator('#partyTab').click();
    await b.page.locator(`[data-party-action="invite"][data-target-id="${a.state().self}"]`).click();
    await a.page.locator('#partyNotice').waitFor();
    await a.page.locator('#partyTab').click();
    await a.page.locator('#partyPanel[data-status="incoming"] [data-party-action="accept"]').click();
    for (const participant of [a,b]) {
      const roster = participant.page.locator('#partyPanel[data-status="grouped"] #partyMembers');
      for (const member of [a,b]) {
        await roster.locator(`[data-character-id="${member.state().self}"]`)
          .filter({hasText: member.state().character.name}).waitFor();
      }
    }
    const peerScene = (viewer, peer) => viewer.page.locator(
      `#partyMembers [data-character-id="${peer.state().self}"] .party-peer-scene`);
    const peerAccessory = (viewer, peer) => viewer.page.locator(
      `#partyMembers [data-character-id="${peer.state().self}"] .party-peer-accessory`);
    const meet = viewer => viewer.page.locator('[data-party-action="meet"]');
    for (const [viewer,peer] of [[a,b],[b,a]]) {
      await peerScene(viewer, peer).filter({hasText:'同场 · 松风营地'}).waitFor();
      assert.equal(await meet(viewer).count(), 0);
    }
    const map = a.page.locator('#map');
    if (!(await map.isVisible())) await a.page.getByRole('button',{name:'地图'}).click();
    await map.getByRole('button',{name:'传送至星落遗迹'}).click();
    await peerScene(b, a).filter({hasText:'异场 · 星落遗迹'}).waitFor();
    await peerScene(a, b).filter({hasText:'异场 · 松风营地'}).waitFor();
    const observedAccessory = peerAccessory(b, a);
    await observedAccessory.filter({hasText:'未佩戴饰品'}).waitFor();
    await a.page.getByRole('button',{name:'物品栏'}).click();
    await badge.click();
    await a.page.getByRole('button',{name:'佩戴徽记',exact:true}).click();
    await observedAccessory.filter({hasText:'训练徽记'}).waitFor();
    assert.equal(await observedAccessory.getAttribute('data-item-id'), 'training_token');
    await a.page.getByRole('button',{name:'摘下徽记',exact:true}).click();
    await observedAccessory.filter({hasText:'未佩戴饰品'}).waitFor();
    await a.page.keyboard.press('Escape');
    const relationId = a.state().party.relationId;
    await meet(a).click();
    await waitUntil(() => a.state().adventure.sceneId === 1 &&
      b.state().members.some(member => member.id === a.state().self && member.x === 0 && member.y === 0));
    assert.deepEqual(a.meetings, [{op:'meetParty', relationId, peerSceneId:'1', partyAccessoryHints:true}]);
    for (const [viewer,peer] of [[a,b],[b,a]]) {
      await peerScene(viewer, peer).filter({hasText:'同场 · 松风营地'}).waitFor();
      assert.equal(viewer.state().party.relationId, relationId);
      assert.equal(await meet(viewer).count(), 0);
    }
    await a.page.locator('[data-party-action="leave"]').click();
    for (const participant of [a,b]) {
      await participant.page.locator('#partyPanel[data-status="solo"]').waitFor();
      assert.equal(await participant.page.locator('.party-peer-scene').count(), 0);
      assert.equal(await participant.page.locator('.party-peer-accessory').count(), 0);
      assert.equal(await meet(participant).count(), 0);
      await participant.page.locator('#npcTab').click();
    }
    async function waitUntil(predicate) {
      for(let i=0;i<100;i++) { if(predicate()) return; await delay(70); }
      assert.fail('页面场景未同步');
    }
    for(const [actor, observer, axis] of [[a,b,'x'],[b,a,'y']]) {
      const id = actor.state().self;
      const locate = participant => participant.state()?.members.find(member=>member.id===id)?.[axis];
      await waitUntil(()=>locate(observer)!==undefined);
      const before = locate(observer);
      const readsBeforeMove = observer.reads.hinted;
      const pad = await actor.page.locator('#stick').boundingBox();
      const x=pad.x+pad.width/2, y=pad.y+pad.height/2;
      const mouse = actor.page.mouse;
      await mouse.move(x,y); await mouse.down();
      await mouse.move(x+(axis==='x'?32:0), y+(axis==='y'?32:0));
      await waitUntil(()=>locate(observer)>before && observer.reads.hinted > readsBeforeMove);
      await mouse.up();
      await delay(500);
      const stopped = locate(actor);
      await delay(650);
      assert.equal(locate(actor),stopped);
      assert.equal(locate(observer),stopped);
      assert.deepEqual(actor.errors,[]);
    }
    await a.page.keyboard.press('Escape');
    await a.page.keyboard.press('F9');
    assert.equal(await a.page.locator('#bag').isVisible(),true);
    await a.page.keyboard.press('Escape');
    const field=await a.page.locator('#world canvas').boundingBox();
    const own=()=>a.state().members.find(m=>m.id===a.state().self);
    const start={...own()};
    await a.page.mouse.click(field.x+field.width*.76,field.y+field.height*.68,{button:'right'});
    await waitUntil(()=>own().x>start.x && own().y>start.y);
    assert.ok(a.steps.some(step=>step.dx===2 && step.dy>0));
    await waitUntil(()=>b.state().members.some(m=>m.id===start.id && m.x>start.x && m.y>start.y));
    await a.page.mouse.click(field.x+field.width*.54,field.y+field.height*.52);
    await waitUntil(()=>a.steps.some(step=>step.dx<0 && Math.abs(step.dx)===1));
    await delay(900);
    const landed={...own()};
    await delay(500);
    assert.deepEqual(own(),landed);
    const mouse=a.page.mouse;
    await mouse.move(field.x+field.width*.88,field.y+field.height*.7);
    await mouse.down();await waitUntil(()=>own().x>landed.x);
    await mouse.move(field.x+field.width*.12,field.y+field.height*.7);
    const turning=own().x;
    await waitUntil(()=>own().x<turning);
    await mouse.up();await delay(350);
    const stopped={...own()};await delay(500);assert.deepEqual(own(),stopped);
    const oldExp=a.state().character.exp;
    await a.page.getByRole('button',{name:/林教官 · (前往|训练)/}).click();
    await waitUntil(()=>a.state().character.exp>oldExp);
    await a.page.getByRole('button',{name:'物品栏'}).click();
    await badge.locator('.item-quantity').filter({hasText:'×2'}).waitFor();
    await badge.click();
    await b.page.getByRole('button',{name:'排行榜'}).click();
    const row = b.page.locator(`#ranks .rank-row[data-character-id="${a.state().self}"]`);
    await row.waitFor();
    assert.equal(await row.locator('.rank-accessory').count(),0);
    await a.page.getByRole('button',{name:'佩戴徽记',exact:true}).click();
    await a.page.locator('#equippedAccessory').filter({hasText:'训练徽记'}).waitFor();
    await row.locator('.rank-accessory').waitFor();
    const redeemSupply = a.page.getByRole('button', {name:'兑换补给包', exact:true});
    assert.equal(await redeemSupply.isDisabled(), true, '两枚徽记中有一枚已佩戴，无法兑换');
    await a.page.getByRole('button',{name:'摘下徽记',exact:true}).click();
    await a.page.locator('#equippedAccessory').filter({hasText:'空'}).waitFor();
    await row.locator('.rank-accessory').waitFor({state:'detached'});
    assert.ok(await row.isVisible());
    assert.ok(b.reads.rankChanges > 0, '观察窗口应收到排行提醒并显示最新饰品');
    assert.equal(await badge.locator('.item-quantity').innerText(),'×2');
    await a.page.keyboard.press('Escape');
    await redeemSupply.click();
    await waitUntil(() => a.state().character.supplyPacks === '1');
    assert.equal(await redeemSupply.isDisabled(), true, '已用完两枚徽记');
    await a.page.getByRole('button',{name:'物品栏'}).click();
    const pack = a.page.locator('#slots button[data-item-id="camp_supply_pack"]');
    await pack.click();
    await a.page.locator('#bagDetail').filter({hasText:'营地补给包'}).waitFor();
    assert.equal(await pack.locator('.item-quantity').innerText(), '×1');
    assert.equal(await badge.count(), 0);
    await a.page.keyboard.press('Escape');
    await a.page.getByRole('button',{name:'排行榜'}).click();
    await a.page.locator('#ranks .mine').filter({hasText:'SceneAlpha'}).waitFor();
    await b.page.locator('#friendBtn').click();
    await presence(b, alphaId, 'ONLINE');
    await a.page.getByRole('button',{name:'切换角色'}).click();
    await a.page.getByRole('heading',{name:'选择出行角色'}).waitFor();
    await presence(b, alphaId, 'OFFLINE');
    await a.page.getByRole('button',{name:'SceneAlt'}).click();
    await a.page.locator('#world').waitFor({state:'visible'});
    await a.page.locator('#friendBtn').click();
    await a.page.locator('#friendEntries .friend-empty').waitFor();
    assert.equal(await friendRow(a, betaId).count(), 0, '同一账号的另一个角色不继承好友');
    assert.equal(await a.page.locator('#friendRequestCount').isVisible(), false);
    await presence(b, alphaId, 'OFFLINE');
    await a.page.locator('#friendClose').click();
    await a.page.getByRole('button',{name:'切换角色'}).click();
    await a.page.getByRole('heading',{name:'选择出行角色'}).waitFor();
    await a.page.getByRole('button',{name:'SceneAlpha'}).click();
    await a.page.locator('#world').waitFor({state:'visible'});
    await presence(b, alphaId, 'ONLINE');
    await a.page.locator('#friendBtn').click();
    await friendRow(a, betaId).locator('[data-friend-action="block"]').click();
    await a.page.locator('#friendConfirm').click();
    await a.page.locator('#friendStatus').filter({hasText:'已拉黑'}).waitFor();
    await b.page.locator('#friendEntries .friend-empty').waitFor();
    assert.equal(await friendRow(b, alphaId).count(), 0);
    await a.page.locator('[data-friend-tab="blocklist"]').click();
    await friendRow(a, betaId).waitFor();
    assert.equal(await friendRow(a, betaId).locator('.friend-presence').count(), 0);
    await a.page.locator('#friendClose').click();
    await b.page.locator('#friendClose').click();
    assert.ok(a.state().character.exp>oldExp);
    await a.page.getByRole('button',{name:'物品栏'}).click();
    await pack.locator('.item-quantity').filter({hasText:'×1'}).waitFor();
    assert.equal(await badge.count(), 0, '重新选角后不会恢复已用于兑换的徽记');
    assert.equal(b.state().character.inventory.some(item => item.id === 'camp_supply_pack'), false);
    assert.deepEqual(a.errors,[]);
    const courier = await joinPage('camp_courier', 'courier-password', 'CampCourier');
    const accessory = courier.page.locator('#equippedAccessory');
    await accessory.filter({hasText:'星图拓片'}).click();
    const rubbing = courier.page.locator('#slots button[data-item-id="star_chart_rubbing"]');
    await courier.page.locator('#bagDetail').filter({hasText:'星图拓片'}).waitFor();
    assert.equal(await rubbing.locator('.item-quantity').innerText(), '×1');
    const courierRank = b.page.locator(`#ranks .rank-row[data-character-id="${courier.state().self}"]`);
    const rankedRubbing = courierRank.getByRole('img', {name:'已佩戴星图拓片'});
    await rankedRubbing.waitFor();
    await courier.page.locator('#slots button[data-item-id="training_token"]').click();
    await courier.page.getByRole('button',{name:'佩戴徽记',exact:true}).click();
    await accessory.filter({hasText:'训练徽记'}).waitFor();
    await courierRank.getByRole('img', {name:'已佩戴训练徽记'}).waitFor();
    await rubbing.click();
    await courier.page.getByRole('button',{name:'佩戴拓片',exact:true}).click();
    await accessory.filter({hasText:'星图拓片'}).waitFor();
    await rankedRubbing.waitFor();
    assert.equal(await courierRank.locator('.rank-accessory').count(), 1);
    await courier.page.getByRole('button',{name:'摘下拓片',exact:true}).click();
    await accessory.filter({hasText:'空'}).waitFor();
    await courierRank.locator('.rank-accessory').waitFor({state:'detached'});
    assert.ok(await courierRank.isVisible());
    assert.equal(await rubbing.locator('.item-quantity').innerText(), '×1');
    assert.deepEqual(courier.errors,[]);
    await checkHintBudget(browser, a.state());
    await checkFriendPanel(browser, host, a.state());
    await Promise.all([a.page.close(), b.page.close(), courier.page.close()]);
    await checkUncertainSupply(joinPage, waitUntil);
  } finally { await browser.close(); }
}

async function checkUncertainSupply(joinPage, waitUntil) {
  const customer = await joinPage('party_witness', 'witness-password', 'PartyWitness', () => {
    // 保留真实连接与服务端提交，仅将第一份成功回包在交给页面前替换为 3010。
    window.WebSocket = class extends WebSocket {
      constructor(...args) {
        super(...args);
        const replaceConfirmation = event => {
          const packet = JSON.parse(event.data);
          if (!packet.dialogue?.startsWith('营地补给包已入账')) return;
          this.removeEventListener('message', replaceConfirmation);
          event.stopImmediatePropagation();
          this.dispatchEvent(new MessageEvent('message', {data:JSON.stringify({
            error:'角色数据暂时不可用，请稍后重试', realmErrorCode:3010
          })}));
        };
        this.addEventListener('message', replaceConfirmation);
      }
    };
  });
  const {page} = customer;
  const train = async () => {
    const before = customer.state().character.exp;
    await page.getByRole('button', {name:/林教官 · (前往|训练)/}).click();
    await waitUntil(() => customer.state().character.exp > before);
  };
  const redeem = page.getByRole('button', {name:'兑换补给包', exact:true});
  const status = page.locator('#supplyAvailability');
  assert.equal(customer.state().character.supplyPacks, '2');
  await train();
  await train();
  await redeem.click();
  await page.locator('#feedback').filter({hasText:'角色数据暂时不可用'}).waitFor();
  await train();
  await status.filter({hasText:'点击重试'}).waitFor();
  assert.equal(customer.state().character.inventory.find(item => item.id === 'training_token').quantity, 2);
  assert.equal(await redeem.isEnabled(), true, '留出已佩戴的徽记后只剩一枚，仍可重试原兑换');
  await page.getByRole('button', {name:'地图'}).click();
  const map = page.locator('#map');
  await map.getByRole('button', {name:'传送至星落遗迹'}).click();
  await map.waitFor({state:'hidden'});
  await page.getByRole('button', {name:'地图'}).click();
  await map.getByRole('button', {name:'传送至松风营地'}).click();
  await map.waitFor({state:'hidden'});
  await status.filter({hasText:'回到林教官身边可重试'}).waitFor();
  assert.equal(await redeem.isDisabled(), true);
  await train();
  await status.filter({hasText:'点击重试'}).waitFor();
  await redeem.click();
  await status.filter({hasText:'可兑换徽记 2 枚'}).waitFor();
  assert.deepEqual(customer.supplyTargets, ['3', '3'], '重试沿用原目标，不能用新训练的徽记再换一份');
  assert.equal(customer.state().character.trainingTokenEquipped, true);
  await page.getByRole('button', {name:'物品栏'}).click();
  for (const id of ['camp_supply_pack', 'training_token']) {
    assert.equal(await page.locator(`#slots button[data-item-id="${id}"] .item-quantity`).innerText(), '×3');
  }
  assert.deepEqual(customer.errors, []);
}
