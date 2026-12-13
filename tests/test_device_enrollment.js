// Run with node tests/test_device_enrollment.js. No browser libraries required.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const root = path.join(__dirname, '..');
const sessionCode = fs.readFileSync(path.join(root, 'static/device-session.js'), 'utf8');
const panelCode = fs.readFileSync(path.join(root, 'static/device-enrollment.js'), 'utf8');
for (const code of [sessionCode, panelCode]) assert.doesNotMatch(code, /\b(?:const|let|async)\b|=>|\?\./, 'optional scripts must be ES5');
function browser(mode = 'managed', storageWorks = true) {
    let now = 1800000000000, elapsed = 0;
    const requests = [], timers = [], changes = [], stored = {}, handlers = {}, nodes = {};
    const node = id => nodes[id] || (nodes[id] = {style: {}, value: '', textContent: '', disabled: false, focus() { this.focused = true; }});
    const listen = (name, callback) => (handlers[name] || (handlers[name] = [])).push(callback);
    const window = {location: {origin: 'https://clock.example', hash: '', pathname: '/', search: ''}, performance: {now: () => elapsed}, addEventListener: listen, confirm: () => true,
        history: {replaceState(state, title, url) { window.location.hash = ''; window.location.replaced = url; }},
        localStorage: {getItem(key) { if (!storageWorks) throw Error('storage unavailable'); return stored[key] || null; },
            removeItem(key) { if (!storageWorks) throw Error('storage unavailable'); delete stored[key]; },
            get length() { return Object.keys(stored).length; }, key(index) { return Object.keys(stored)[index]; },
            setItem(key, value) { if (!storageWorks) throw Error('storage unavailable'); stored[key] = value; }},
        WebClockEnrollmentTranslations: {'zh-TW': {}}, currentLanguage: 'zh-TW'};
    const context = vm.createContext({window, document: {hidden: false, documentElement: {lang: 'zh-TW'},
        getElementById: node, querySelectorAll: () => [], addEventListener: listen},
        Date: function () { this.getTime = () => now; },
        setInterval: (callback, delay) => timers.push({callback, delay}),
        XMLHttpRequest: function () {
            this.headers = {}; this.responseHeaders = {};
            this.open = (method, url) => { this.method = method; this.url = url; };
            this.setRequestHeader = (key, value) => { this.headers[key] = value; };
            this.getResponseHeader = key => this.responseHeaders[key] || null;
            this.send = value => { this.body = value; requests.push(this); };
        }, Promise: undefined, fetch: undefined, Intl: undefined});
    vm.runInContext(sessionCode, context);
    const session = window.WebClockDeviceSession;
    session.subscribe(change => changes.push(change));
    session.setSource(window.location.origin, mode);
    function pending(suffix) {
        const found = [...requests].reverse().find(request => !request.replied && request.url.endsWith(suffix));
        assert.ok(found, 'Expected request: ' + suffix + '\n' + requests.map(r => r.method + ' ' + r.url).join('\n'));
        return found;
    }
    function reply(request, data, status = 200, headers = {}) {
        request.replied = true; request.status = status; request.responseHeaders = headers;
        request.responseText = typeof data === 'string' ? data : JSON.stringify(data); request.onload();
    }
    function respond(suffix, data, status, headers) { reply(pending(suffix), data, status, headers); }
    function csrf() { respond('/api/csrf', {csrf_token: 'test-csrf'}); }
    const identity = {device_id: 'device-a', owner_id: 'owner', group_id: 'group-a', credential_generation: 1, assignment_revision: 1, identity_revision: 'scope-a'};
    function activate() {
        session.checkIdentity(); respond('/identity', {status: 'active', identity, group: {id: identity.group_id, name: 'Living room'}});
    }
    function snapshot(extra = {}, who = identity) {
        return {schema_version: 3, identity: who, server_timestamp: now, lease: {issued_at: now, expires_at: now + 300000},
            settings: {mode: 'black', brightness: 0, timezone_offset: 8, language: 'zh-TW', time_format: '24h'},
            events: [{text: 'PRIVATE EVENT'}], next_event: null, config_revision: 'c1', schedule_revision: 's1', holiday_revision: 'h1', ...extra};
    }
    return {window, context, session, requests, stored, changes, node, identity, pending, reply, respond, csrf, activate, snapshot,
        panel() { vm.runInContext(panelCode, context); }, now: () => now,
        advance(ms) { now += ms; elapsed += ms; }, rollback(ms) { now -= ms; },
        dispatch(name, event = {}) { (handlers[name] || []).forEach(fn => fn(event)); }};
}
const page = browser();
assert.equal(page.requests.length, 0, 'loading the clock never creates an attempt');
page.panel();
assert.equal(page.requests.length, 0, 'loading enrollment is also passive');
page.node('device-join-open').onclick();
page.csrf();
assert.deepEqual(JSON.parse(page.pending('/join/prepare').body), {});
page.respond('/join/prepare', {attempt_id: 'attempt-a', expires_at: page.now() + 600000}, 201);
assert.equal(page.node('device-join-submit').disabled, true, 'cookie roundtrip is required');
page.respond('/identity', {status: 'pending', attempt_id: 'attempt-a', expires_at: page.now() + 600000});
assert.equal(page.node('device-join-submit').disabled, false);
page.node('device-join-code').value = 'abc234';
page.node('device-join-form').onsubmit({preventDefault() {}});
assert.equal(page.node('device-join-code').value, '', 'code removed from input immediately');
page.respond('/identity', {status: 'pending', attempt_id: 'attempt-a', expires_at: page.now() + 600000});
page.csrf();
assert.deepEqual(JSON.parse(page.pending('/join').body), {attempt_id: 'attempt-a', code: 'ABC234'});
assert.equal(page.pending('/join').headers['X-CSRF-Token'], 'test-csrf');
page.respond('/join', {schema_version: 3, identity: page.identity, server_timestamp: page.now()}, 201);
assert.equal(page.node('device-join-status').textContent, 'join_submitting', 'join response is not yet cookie confirmation');
page.respond('/identity', {status: 'active', identity: page.identity, group: {id: page.identity.group_id, name: 'Living room'}});
assert.equal(page.node('device-join-status').textContent, 'join_connected');
assert.equal(page.node('device-join-fields').style.display, 'none', 'joined devices hide the code fields');
assert.equal(page.node('device-join-open').style.display, 'none', 'joined devices hide the join entry');
assert.equal(page.node('device-group-name').textContent, 'Living room');
assert.equal(page.node('device-group-leave').style.display, '');
assert.ok(!JSON.stringify(page.stored).includes('ABC234'));
assert.ok(!JSON.stringify(page.stored).includes('attempt-a'));

// A scanned join link opens the panel, fills the code, and keeps submission explicit.
const linked = browser();
linked.window.location.hash = '#join=abc234';
linked.panel();
linked.csrf();
linked.respond('/join/prepare', {attempt_id: 'linked-attempt', expires_at: linked.now() + 600000});
linked.respond('/identity', {status: 'pending', attempt_id: 'linked-attempt', expires_at: linked.now() + 600000});
assert.equal(linked.node('device-join-code').value, 'ABC234');
assert.equal(linked.node('device-join-status').textContent, 'join_code_prefilled');
assert.equal(linked.window.location.hash, '', 'the join code is removed from the address after it is read');
assert.equal(linked.window.location.replaced, '/');
assert.ok(!linked.requests.some(request => /\/join$/.test(request.url)), 'a scanned link never joins without a tap');
linked.node('device-join-form').onsubmit({preventDefault() {}});
linked.respond('/identity', {status: 'pending', attempt_id: 'linked-attempt', expires_at: linked.now() + 600000});
linked.csrf();
assert.deepEqual(JSON.parse(linked.pending('/join').body), {attempt_id: 'linked-attempt', code: 'ABC234'});
assert.ok(!JSON.stringify(linked.stored).includes('ABC234'));
let applied = [];
page.session.fetchDisplay(data => { applied.push(data.events[0].text); return true; });
page.respond('/display', page.snapshot(), 200, {ETag: '"display-a"'});
assert.deepEqual(applied, ['PRIVATE EVENT']);
assert.equal(page.session.hasLease('display'), true);
assert.ok(!JSON.stringify(page.stored).includes('PRIVATE EVENT'));
page.advance(299000);
page.session.fetchDisplay(() => assert.fail('304 must not reapply stale content'));
page.respond('/display', null, 304);
page.advance(1001); page.session.expire();
assert.equal(page.session.hasLease('display'), false, '304 without explicit scoped renewal cannot extend a lease');
assert.ok(page.changes.some(event => event.type === 'expired' && event.resource === 'display'));

const delayed = browser(); delayed.activate();
let snapshotElapsed = null;
delayed.session.fetchDisplay((data, privateSnapshot, requestElapsed) => {
    assert.equal(privateSnapshot, true); snapshotElapsed = requestElapsed;
});
const delayedSnapshot = delayed.snapshot(); delayed.advance(2500);
delayed.respond('/display', delayedSnapshot);
assert.equal(snapshotElapsed, 2500, 'Display deadlines receive conservative request time to subtract from their remaining lifetime');

const denial = browser(); denial.activate();
denial.session.fetchDisplay(() => true); denial.respond('/display', denial.snapshot());
denial.session.fetchDisplay(() => assert.fail('stale success must not revive revoked content'));
const old = denial.pending('/display');
denial.session.fetchDisplay(() => true); denial.respond('/display', '<html>denied</html>', 403);
assert.equal(denial.session.getState().phase, 'revoked', '403 clears even with non-JSON body');
assert.equal(denial.session.hasLease('display'), false);
denial.reply(old, denial.snapshot());
assert.equal(denial.session.getState().identity, null);
assert.ok(!denial.requests.some(request => request.url.includes('/api/status')));

// Host-managed moves and temporary suspension keep the credential, while each
// assignment revision partitions all private responses and cached snapshots.
const moved = browser(); moved.activate();
moved.session.fetchDisplay(() => true); moved.respond('/display', moved.snapshot());
moved.session.fetchAlarms(() => true); moved.respond('/browser-alarms', moved.snapshot());
moved.session.fetchAlarms(() => assert.fail('the former group cannot reappear'));
const oldGroupAlarms = moved.pending('/browser-alarms');
const movedIdentity = {...moved.identity, group_id: 'group-b', assignment_revision: 2, identity_revision: 'scope-b'};
moved.session.fetchDisplay(() => assert.fail('new group content waits for identity confirmation'));
moved.respond('/display', moved.snapshot({}, movedIdentity));
assert.equal(moved.session.hasLease('display'), false); assert.equal(moved.session.hasLease('alarms'), false);
moved.respond('/identity', {status: 'active', identity: movedIdentity, group: {id: 'group-b', name: 'New room'}});
assert.equal(moved.session.getState().group.name, 'New room');
moved.reply(oldGroupAlarms, moved.snapshot());
assert.equal(moved.session.hasLease('alarms'), false);
let restoredDisplays = 0;
moved.session.fetchDisplay(() => { restoredDisplays++; return true; }); moved.respond('/display', moved.snapshot({}, movedIdentity));
moved.session.fetchAlarms(() => true); moved.respond('/browser-alarms', moved.snapshot({}, movedIdentity));
moved.session.fetchDisplay(() => assert.fail('disabled content is not accepted'));
moved.respond('/display', {code: 'device_disabled'}, 403);
assert.equal(moved.session.hasLease('display'), false); assert.equal(moved.session.hasLease('alarms'), false);
assert.equal(moved.session.getState().shared, false, 'Temporary suspension never falls back to shared content');
const resumedIdentity = {...movedIdentity, assignment_revision: 4, identity_revision: 'scope-restored'};
moved.advance(15000);
moved.session.fetchDisplay(() => { restoredDisplays++; return true; });
moved.respond('/identity', {status: 'active', identity: resumedIdentity, group: {id: 'group-b', name: 'New room'}});
moved.respond('/display', moved.snapshot({}, resumedIdentity));
assert.equal(restoredDisplays, 2, 'A restored authorization resumes with the existing cookie on the identity poll');
assert.equal(moved.session.getState().identity.credential_generation, 1);
assert.ok(!moved.requests.some(request => /\/join(?:\/prepare)?$/.test(request.url)), 'Moving and resuming never create a join attempt');

const renewal = browser(); renewal.activate();
renewal.session.fetchAlarms(() => true); renewal.respond('/browser-alarms', renewal.snapshot(), 200, {ETag: '"alarm-a"'});
renewal.advance(250000); renewal.session.fetchAlarms(() => true);
renewal.respond('/browser-alarms', null, 304, {'X-WebClock-Identity-Revision': 'scope-a',
    'X-WebClock-Server-Timestamp': String(renewal.now()), 'X-WebClock-Lease-Expires-At': String(renewal.now() + 300000)});
renewal.advance(60000); assert.equal(renewal.session.hasLease('alarms'), true);
renewal.rollback(1); renewal.session.expire();
assert.equal(renewal.session.hasLease('alarms'), false, 'wall clock rollback cannot lengthen a lease');

const change = browser(); change.activate();
change.session.fetchDisplay(() => assert.fail('old-source data accepted'));
const oldSource = change.pending('/display');
change.session.setSource('https://other.example', 'self');
change.reply(oldSource, change.snapshot());
change.session.fetchDisplay(() => true);
change.respond('/api/health', {status: 'ok', deployment_mode: 'self'});
const shared = change.requests[change.requests.length - 1];
assert.ok(shared.url.includes('/api/status?'));
assert.equal(shared.withCredentials, false);
assert.ok(!change.requests.some(request => request.url.startsWith('https://other.example/api/v2')));

const loss = browser(); loss.panel(); loss.node('device-join-open').onclick(); loss.csrf();
loss.respond('/join/prepare', {attempt_id: 'pending', expires_at: loss.now() + 600000});
loss.respond('/identity', {code: 'device_authentication_required'}, 401);
assert.equal(loss.node('device-join-submit').disabled, true);
assert.equal(loss.node('device-join-status').textContent, 'join_cookie');

const conflict = browser(); conflict.panel(); conflict.node('device-join-open').onclick(); conflict.csrf();
conflict.respond('/join/prepare', {attempt_id: 'first-tab', expires_at: conflict.now() + 600000});
conflict.respond('/identity', {status: 'pending', attempt_id: 'second-tab', expires_at: conflict.now() + 600000});
assert.equal(conflict.node('device-join-submit').disabled, true);
conflict.node('device-join-cancel').onclick();
assert.equal(conflict.node('device-join-panel').style.display, 'none');
assert.equal(conflict.node('device-join-open').style.display, '', 'cancel restores the join entry immediately');

for (const mode of ['managed', 'self']) {
    const blocked = browser(mode, false);
    blocked.session.fetchDisplay(() => assert.fail('unconfirmed storage/cookie must not share private data'));
    blocked.respond('/identity', {code: 'device_authentication_required'}, 401);
    assert.ok(!blocked.requests.some(request => request.url.includes('/api/status')));
}
const network = browser('self');
network.session.fetchDisplay(() => assert.fail('network failure cannot prove unpaired self mode'));
network.pending('/identity').onerror();
assert.equal(network.session.getState().shared, false);
const tab = browser(); tab.activate();
tab.session.fetchDisplay(() => true); tab.respond('/display', tab.snapshot());
tab.dispatch('storage', {key: 'webclock.deviceChanged.https://clock.example'});
assert.equal(tab.session.hasLease('display'), false);
assert.equal(tab.session.getState().identity, null);
console.log('Device enrollment/session checks passed: ES5, manual intent, cookie roundtrip, CSRF, lease, revocation, source isolation, storage failure and multiple tabs.');

// Unpaired managed displays still receive public server time, never shared data.
const anonymous = browser('managed');
function anonymousPoll(client, mode) {
    client.advance(16000);
    client.session.fetchDisplay(() => true);
    client.respond('/identity', {code: 'device_authentication_required'}, 401, {'X-WebClock-Deployment-Mode': mode});
    return client.requests[client.requests.length - 1].url;
}
assert.match(anonymousPoll(anonymous, 'managed'), /api\/time/);
assert.deepEqual(anonymous.stored, {}, 'visiting a managed clock must not record previous pairing');
assert.match(anonymousPoll(anonymous, 'self'), /api\/status/);
assert.equal(anonymous.session.getState().shared, true);
const staleShared = anonymous.requests[anonymous.requests.length - 1];
assert.match(anonymousPoll(anonymous, 'managed'), /api\/time/);
assert.equal(anonymous.session.getState().shared, false);
anonymous.reply(staleShared, anonymous.snapshot());
const previouslyBound = browser();
previouslyBound.activate();
previouslyBound.session.fetchDisplay(() => true);
previouslyBound.respond('/display', {code: 'device_authorization_revoked'}, 403);
assert.match(anonymousPoll(previouslyBound, 'self'), /api\/time/);
assert.equal(previouslyBound.session.getState().shared, false);
assert.match(anonymousPoll(browser('self'), 'restricted'), /api\/time/);
const httpClock = browser('self');
httpClock.session.fetchDisplay(() => true);
httpClock.respond('/identity', {code: 'https_required'}, 403, {'X-WebClock-Deployment-Mode': 'managed'});
assert.equal(httpClock.session.getState().shared, false);
assert.deepEqual(httpClock.stored, {}, 'HTTPS enforcement does not revoke a never-paired clock');
assert.match(anonymousPoll(httpClock, 'self'), /api\/status/);
const publicClock = browser();
let calibration;
publicClock.session.fetchDisplay(data => { calibration = data; });
publicClock.respond('/identity', {code: 'device_authentication_required'}, 401);
publicClock.respond('/api/time?memos=1', {server_timestamp: publicClock.now()});
assert.equal(calibration.public_time_only, true);
assert.equal(calibration.public_memos, undefined, 'old time-only servers still work');
publicClock.session.fetchDisplay(data => { calibration = data; });
publicClock.respond('/api/time?memos=1', {server_timestamp: publicClock.now(), public_memos: [{text: 'Welcome', time: ''}],
    events: [{text: 'ignored'}], settings: {brightness: 0}});
assert.equal(calibration.public_memos[0].text, 'Welcome');
assert.equal(calibration.events, undefined);
assert.equal(calibration.settings, undefined);
assert.equal(publicClock.session.hasLease('display'), false);
assert.ok(!JSON.stringify(publicClock.stored).includes('Welcome'));
assert.ok(!publicClock.requests.some(request => request.url.includes('/api/status') || request.url.includes('/join')));

// A 304 is an authorization renewal and a successful sync application.
const sync = browser(); sync.activate();
sync.session.fetchDisplay(() => true); sync.respond('/display', sync.snapshot(), 200, {ETag: '"stable-display"'});
sync.session.fetchAlarms(() => true); sync.respond('/browser-alarms', sync.snapshot(), 200, {ETag: '"stable-alarms"'});
sync.csrf();
assert.equal(JSON.parse(sync.pending('/status').body).capabilities.display, true);
sync.respond('/status', {identity: sync.identity, commands: [{id: 'command-1', action: 'sync'}]});
function renew(page, endpoint) {
    page.respond(endpoint, null, 304, {'X-WebClock-Identity-Revision': page.identity.identity_revision,
        'X-WebClock-Server-Timestamp': String(page.now()), 'X-WebClock-Lease-Expires-At': String(page.now() + 300000)});
}
sync.session.fetchDisplay(() => assert.fail('304 reapplied display')); renew(sync, '/display');
assert.ok(!sync.requests.some(request => !request.replied && request.url.endsWith('/api/csrf')), 'display alone cannot ACK both snapshots');
sync.session.fetchAlarms(() => assert.fail('304 reapplied alarms')); renew(sync, '/browser-alarms');
sync.csrf();
assert.deepEqual(JSON.parse(sync.pending('/status').body).acknowledged_commands, ['command-1']);
sync.respond('/status', {identity: sync.identity, commands: []});
sync.advance(31000); sync.session.fetchDisplay(() => true); renew(sync, '/display');
sync.csrf();
assert.ok(sync.pending('/status'), 'unchanged snapshots continue heartbeats');
sync.respond('/status', {identity: sync.identity, commands: []});

const recoverCsrf = browser(); recoverCsrf.activate();
recoverCsrf.session.fetchDisplay(() => true); recoverCsrf.respond('/display', recoverCsrf.snapshot());
recoverCsrf.csrf(); recoverCsrf.respond('/status', {code: 'csrf_failed'}, 403);
assert.equal(recoverCsrf.session.hasLease('display'), false, '403 clears private data immediately while identity is rechecked');
recoverCsrf.respond('/identity', {status: 'active', identity: recoverCsrf.identity});
assert.equal(recoverCsrf.session.getState().phase, 'active', 'management CSRF rotation does not revoke the independent device');

const malformed = browser(); malformed.activate();
malformed.session.fetchDisplay(() => true); malformed.respond('/display', malformed.snapshot());
malformed.session.fetchDisplay(() => assert.fail('HTML accepted'));
malformed.respond('/display', '<html>login</html>');
assert.equal(malformed.session.hasLease('display'), true, 'bad payload only retains the already-authorized lease');
malformed.session.fetchDisplay(() => true);
malformed.pending('/display').ontimeout();
malformed.advance(300001); malformed.dispatch('pageshow');
assert.equal(malformed.session.hasLease('display'), false, 'resume expires stale content before identity network response');

const wrongScope = browser(); wrongScope.activate();
wrongScope.session.fetchDisplay(() => true); wrongScope.respond('/display', wrongScope.snapshot(), 200, {ETag: '"a"'});
wrongScope.session.fetchDisplay(() => true);
wrongScope.dispatch('pageshow');
const staleIdentity = wrongScope.pending('/identity');
wrongScope.respond('/display', null, 304, {'X-WebClock-Identity-Revision': 'other-scope'});
assert.equal(wrongScope.session.hasLease('display'), false, 'changed 304 scope clears private content immediately');
assert.equal(wrongScope.session.getState().identity, null);
const newIdentity = wrongScope.pending('/identity');
assert.notEqual(newIdentity, staleIdentity, 'a new generation must start its own identity check');
wrongScope.reply(staleIdentity, {status: 'active', identity: wrongScope.identity});
assert.equal(wrongScope.session.getState().identity, null);
const reassigned = {...wrongScope.identity, identity_revision: 'other-scope'};
let appliedRevision;
wrongScope.session.fetchDisplay(data => { appliedRevision = data.identity.identity_revision; });
wrongScope.reply(newIdentity, {status: 'active', identity: reassigned});
wrongScope.respond('/display', wrongScope.snapshot({}, reassigned));
assert.equal(appliedRevision, 'other-scope');
console.log('Public calibration, valid 304 heartbeat/sync ACK, CSRF recovery, invalid payload and resume expiry checks passed.');

const canceled = browser(); canceled.panel(); canceled.node('device-join-open').onclick();
canceled.node('device-join-cancel').onclick(); canceled.csrf();
assert.ok(!canceled.requests.some(request => request.url.endsWith('/join/prepare')), 'canceling before CSRF returns prevents a later prepare write');
console.log('Canceled enrollment cannot send a delayed write.');

const membership = browser(); membership.activate(); membership.panel();
assert.equal(membership.node('device-join-panel').style.display, 'block', 'reload restores membership without opening enrollment');
assert.equal(membership.node('device-join-code').disabled, true);
membership.node('device-join-retry').onclick();
const checksBeforeResume = membership.requests.length;
membership.dispatch('pageshow');
assert.equal(membership.requests.length, checksBeforeResume, 'resume cannot supersede a manual recheck and strand its callback');
membership.respond('/identity', {status: 'active', identity: membership.identity, group: {id: membership.identity.group_id, name: 'Renamed room'}});
assert.equal(membership.node('device-join-retry').disabled, false);
assert.equal(membership.node('device-group-name').textContent, 'Renamed room', 'recheck fetches the current group name');
assert.ok(!membership.requests.some(request => request.url.endsWith('/join/prepare')), 'rechecking membership never starts another join');
membership.session.fetchDisplay(() => true); membership.respond('/display', membership.snapshot());
membership.session.fetchAlarms(() => true); membership.respond('/browser-alarms', membership.snapshot());
membership.session.fetchDisplay(() => assert.fail('in-flight private display revived after leave'));
const lateDisplay = membership.pending('/display');
membership.stored.localReminder = 'keep me';
membership.window.confirm = () => false;
membership.node('device-group-leave').onclick();
assert.equal(membership.session.hasLease('display'), true, 'canceling leave does not change membership');
membership.window.confirm = () => true;
membership.node('device-group-leave').onclick();
assert.equal(membership.session.hasLease('display'), false);
assert.equal(membership.session.hasLease('alarms'), false, 'leaving immediately clears both private leases');
membership.csrf();
assert.deepEqual(JSON.parse(membership.pending('/leave').body), {});
membership.respond('/leave', {status: 'left'});
membership.reply(lateDisplay, membership.snapshot());
assert.equal(membership.session.getState().identity, null);
assert.equal(membership.session.getState().group, null);
assert.equal(membership.node('device-group-name').textContent, '');
assert.equal(membership.node('device-join-panel').style.display, 'none');
assert.equal(membership.node('device-join-open').style.display, '');
assert.equal(membership.stored.localReminder, 'keep me');
assert.ok(membership.stored['webclock.deviceChanged.https://clock.example'], 'other tabs are told to discard their old identity');
assert.equal(membership.session.getState().shared, false, 'leaving cannot fall back to anonymous private data');
membership.node('device-join-open').onclick(); membership.csrf();
assert.ok(membership.pending('/join/prepare'), 'a new manual join remains available');

for (const failure of ['network', 'storage']) {
    const failed = browser(); failed.activate(); failed.panel();
    failed.node('device-group-leave').onclick(); failed.csrf();
    if (failure === 'network') failed.pending('/leave').onerror();
    else failed.respond('/leave', {code: 'storage_failure'}, 500);
    assert.equal(failed.node('device-join-status').textContent, 'join_leave_failed');
    assert.equal(failed.session.getState().identity.device_id, failed.identity.device_id, 'failed leave is never shown as successful');
    assert.equal(failed.node('device-group-leave').disabled, false);
    failed.node('device-join-retry').onclick();
    failed.respond('/identity', {status: 'active', identity: failed.identity, group: {id: failed.identity.group_id, name: 'Still joined'}});
    assert.equal(failed.node('device-group-name').textContent, 'Still joined');
}

// Regression checks for legacy Safari polling: no-cache headers, concurrent identity wait, 304 fallback, display revision event.
{
    const poll = browser();
    poll.dispatch('pageshow');
    assert.equal(poll.pending('/identity').headers['Cache-Control'], 'no-cache');
    assert.equal(poll.pending('/identity').headers['Pragma'], 'no-cache');
    let concurrentApplied = 0;
    poll.session.fetchDisplay(data => { concurrentApplied += 1; return true; });
    assert.equal(poll.requests.filter(r => r.url.endsWith('/identity')).length, 1, 'concurrent fetchDisplay joins in-flight identity check');
    poll.respond('/identity', {status: 'active', identity: poll.identity, group: {id: poll.identity.group_id, name: 'Living room'}});
    assert.equal(poll.pending('/display').headers['Cache-Control'], 'no-cache');
    assert.equal(poll.pending('/display').headers['Pragma'], 'no-cache');
    poll.respond('/display', poll.snapshot({settings: {mode: 'normal', brightness: 90, timezone_offset: 8, language: 'zh-TW', time_format: '24h', clock_style: 'flip', clock_theme: 'light'}}), 200, {
        ETag: '"v1"', 'X-WebClock-Display-Revision': 'rev-1',
    });
    assert.equal(concurrentApplied, 1);
    assert.equal(poll.changes.filter(e => e.type === 'display_revision').pop().revision, 'rev-1');
    assert.equal(poll.changes.filter(e => e.type === 'display_revision').pop().resource, 'revision');

    poll.session.fetchDisplay(() => true, err => { assert.equal(err.code, 'invalid_response'); });
    poll.respond('/display', null, 304, {'X-WebClock-Identity-Revision': poll.identity.identity_revision});
    poll.session.fetchDisplay(() => { concurrentApplied += 1; return true; });
    assert.equal(poll.pending('/display').headers['If-None-Match'], undefined, 'broken 304 headers drop stale etag for fresh 200 recovery');
    poll.respond('/display', poll.snapshot(), 200, {ETag: '"v2"', 'X-WebClock-Display-Revision': 'rev-2'});
    assert.equal(concurrentApplied, 2);
}
console.log('Membership UI checks passed: restore, real recheck, hidden code, confirmed leave, stale responses, local reminders and failed leave.');

// Paused copies are owner-bound, limited by the server and never a side effect of losing connectivity.
const keep = browser(); keep.activate();
const permission = {device_id: keep.identity.device_id, owner_id: keep.identity.owner_id,
    state: 'paused', revision: 'b'.repeat(64), keep: ['memos', 'alarms'], public_memos: false, server_timestamp: keep.now()};
const snapshotInfo = {retention_revision: 'a'.repeat(64)};
keep.session.fetchDisplay(() => true);
assert.equal(keep.pending('/display').headers['X-WebClock-Retention'], '1');
keep.respond('/display', keep.snapshot({...snapshotInfo, events: [
    {kind: 'reminder', text: 'All screens', time: '', visible_until: null},
    {kind: 'reminder', audience: 'paired', text: 'Only mine', time: '', visible_until: keep.now() + 360000},
    {kind: 'calendar', text: 'Secret calendar', time: '07:00', visible_until: keep.now() + 600000}
]}));
keep.csrf(); keep.respond('/status', {identity: keep.identity});
keep.session.fetchAlarms(() => true);
keep.respond('/browser-alarms', keep.snapshot({...snapshotInfo, alarms: [
    {id: 'wake', name: 'Wake up', starts_at: keep.now() + 480000, custom_sound: 'tone'}
]}));
keep.csrf();
assert.deepEqual(JSON.parse(keep.pending('/retention').body).counts, {display: 1, memos: 1, calendar: 1, alarms: 1, ringtones: 0});
keep.respond('/retention', {status: 'acknowledged'});
assert.ok(!JSON.stringify(keep.stored).includes('Only mine'));
keep.session.fetchAlarms(() => assert.fail('late private response'));
const lateQueue = keep.pending('/browser-alarms');
keep.session.fetchDisplay(() => true);
keep.respond('/display', {code: 'sync_paused'}, 403);
assert.equal(keep.session.hasLease('display'), false);
assert.equal(keep.pending('/retention').method, 'GET');
keep.respond('/retention', permission);
keep.reply(lateQueue, keep.snapshot());
assert.equal(keep.session.getState().phase, 'paused');
assert.equal(keep.session.getState().shared, false);
assert.deepEqual(Object.keys(keep.stored).filter(k => k.startsWith('webclock.paused.')), ['webclock.paused.https://clock.example']);
const savedCopies = JSON.stringify(keep.stored);
assert.ok(savedCopies.includes('Only mine') && savedCopies.includes('Wake up'));
for (const hidden of ['Secret calendar', 'All screens', 'tone', 'brightness', 'scope-a']) assert.ok(!savedCopies.includes(hidden), hidden);
keep.csrf();
assert.deepEqual(JSON.parse(keep.pending('/retention').body), {state: 'paused', revision: permission.revision,
    counts: {display: 0, memos: 1, calendar: 0, alarms: 1, ringtones: 0}});
keep.respond('/retention', {status: 'acknowledged'});
keep.advance(310000);
let retained;
keep.session.fetchDisplay(data => { retained = data; });
assert.equal(retained.events[0].text, 'Only mine');
assert.equal(retained.settings, undefined);
keep.pending('/api/time').onerror();
keep.session.fetchAlarms(data => { retained = data; });
assert.equal(retained.alarms[0].id, 'wake');
assert.equal(retained.alarms[0].custom_sound, undefined);
const quota = browser();
Object.assign(quota.stored, JSON.parse(savedCopies));
const persist = quota.window.localStorage.setItem;
quota.window.localStorage.setItem = (key, value) => {
    if (key.startsWith('webclock.paused.')) throw Error('QuotaExceededError');
    persist(key, value);
};
quota.session.checkIdentity(); quota.respond('/identity', {code: 'sync_paused'}, 403);
quota.respond('/retention', {...permission, keep: ['memos']});
assert.equal(quota.session.getState().phase, 'paused');
assert.ok(!JSON.stringify(quota.stored).includes('Wake up'), 'remove the broader copy first');
assert.equal(quota.requests.some(r => r.url.endsWith('/csrf')), false, 'do not acknowledge a failed write');
quota.window.localStorage.setItem = persist;
quota.session.checkIdentity();
quota.respond('/retention', {...permission, keep: ['memos']});
assert.ok(JSON.stringify(quota.stored).includes('Only mine'));
quota.csrf();
assert.deepEqual(JSON.parse(quota.pending('/retention').body).counts, {display: 0, memos: 1, calendar: 0, alarms: 0, ringtones: 0});
quota.respond('/retention', {status: 'acknowledged'});
const reload = browser();
Object.assign(reload.stored, JSON.parse(savedCopies));
reload.session.checkIdentity(); reload.respond('/identity', {code: 'sync_paused'}, 403);
assert.equal(reload.session.hasLease('display'), false, 'cold page requires cookie-bound permission');
reload.respond('/retention', {...permission, public_memos: true, revision: 'c'.repeat(64)});
reload.session.fetchDisplay(data => { retained = data; });
reload.respond('/api/time?memos=1', {server_timestamp: reload.now(), public_memos: [{text: 'Fresh bulletin', time: ''}]});
assert.equal(retained.events.map(e => e.text).join(','), 'Fresh bulletin,Only mine');
reload.csrf(); reload.respond('/retention', {status: 'acknowledged'});
reload.advance(360001);
reload.session.fetchDisplay(data => { retained = data; });
assert.equal(retained.events.some(e => e.text === 'Only mine'), false);
assert.ok(!JSON.stringify(reload.stored).includes('Only mine'));
reload.respond('/retention', {...permission, state: 'active', revision: 'd'.repeat(64)});
reload.respond('/identity', {status: 'active', identity: reload.identity});
assert.equal(reload.session.getState().phase, 'active');
assert.ok(!JSON.stringify(reload.stored).includes('Wake up'));
const other = browser();
Object.assign(other.stored, JSON.parse(savedCopies));
other.session.checkIdentity(); other.respond('/identity', {code: 'sync_paused'}, 403);
other.respond('/retention', {...permission, device_id: 'device-b', owner_id: 'someone-else'});
other.session.fetchDisplay(data => { retained = data; });
assert.equal(retained.events.length, 0);
assert.ok(!JSON.stringify(other.stored).includes('Only mine'));
keep.respond('/retention', {...permission, state: 'revoked', keep: [], revision: 'e'.repeat(64)});
assert.ok(!JSON.stringify(keep.stored).includes('Only mine'));
assert.equal(keep.session.hasLease('alarms'), false);
keep.csrf();
assert.deepEqual(JSON.parse(keep.pending('/retention').body).counts, {display: 0, memos: 0, calendar: 0, alarms: 0, ringtones: 0});
keep.respond('/retention', {status: 'acknowledged'});
assert.equal(keep.session.getState().phase, 'revoked');
console.log('Paused browser, retained categories, public memos, deadlines, reload, owner isolation and revoke ACK passed.');
