/* global ClockSync, ClockTools, ClockI18n */
(() => {
    const M = ClockSync;
    const T = ClockTools;
    const serverDownloads = 'https://github.com/kcayut/webclock/releases/latest';
    const serverSource = 'https://github.com/kcayut/webclock/blob/main/doc/development/source-installation.md#source-install';
    const deskSetup = 'http://192.168.4.1/webclock-pair';
    const deskPairingCodePath = '/devices/pairing-code';
    const I = ClockI18n;
    const app = document.getElementById('app');
    const ios = !!window.webkit?.messageHandlers?.WC;
    document.body.classList.toggle('ios', ios);
    const bridge = ios ? window.webkit.messageHandlers.WC : window.WC;
    const pending = new Map();
    let callId = 0;
    let state;
    let serial = Promise.resolve();
    let busy = false;
    let refreshWork = false;
    let flushAfterRefresh = false;
    let screen = 'alarms';
    let editor = null;
    let deviceDetail = null;
    let tool = null;
    let nearbyMode = 'wifi';
    let deskKeys = [];
    let deskAlarmName, deskAlarmSnapshot, deskAlarmEdit, deskAlarmConfirm;
    let localServer = null;
    let notice = '';
    let syncNotice = '';
    let networkFailures = 0, retryAt = 0;
    let retentionWork, retentionSignal = '', retentionAt = -Infinity;
    let phone = {};
    let delivery = {};
    let alarmDevices = null;
    let deskPairing = null;
    let deskPairManual = false;
    let existingDeskInvite = false;
    let deskInviteToReplace = null;
    let reminderDraft = '';
    let reminderDate = '';
    let reminderRevision;
    let focus = '';
    let cityQuery = null;
    let timerDraft = null;
    let selectedPresetId = null;
    let presetEditor = null;
    let presetDrag = null;
    let clockAnchor = null;
    let clockTick;
    let locale = I.resolve(navigator.language);
    const t = (key, values) => I.text(locale, key, values);

    async function appearance() {
        const system = await call('appearance').catch(() => null);
        const language = I.resolve(system?.language ?? navigator.language);
        const changed = locale !== language;
        locale = language;
        document.documentElement.lang = locale;
        const scale = Number(system?.textScale) || 1;
        document.documentElement.style.fontSize = Math.max(85, Math.min(200, scale * 100)) + '%';
        document.documentElement.classList.toggle('large-text', scale >= 1.4);
        return changed;
    }

    window.clockReply = (id, envelope) => {
        const reply = pending.get(id);
        if (!reply) return;
        pending.delete(id);
        if (envelope.ok) reply.resolve(envelope.result);
        else reply.reject(Object.assign(new Error(envelope.code), envelope));
    };
    function call(op, options = {}) {
        return new Promise((resolve, reject) => {
            const id = ++callId;
            pending.set(id, { resolve, reject });
            try { bridge.postMessage(JSON.stringify({ id, op, ...options })); }
            catch (error) { pending.delete(id); reject(error); }
        });
    }
    const encode = encodeURIComponent;
    const uuid = () => M.uuid();
    const sameScope = (a, b) => !!a && !!b && a.url === b.url && a.owner === b.owner && a.client === b.client;
    const retentionMode = () => state.retention?.state === 'revoked' ? 'revoked' :
        retentionSignal || state.retentionBlocked ? 'blocked' : state.retention?.state;
    const connected = () => !!state.profile && !state.profile.paused && !['paused', 'revoked', 'blocked'].includes(retentionMode()) &&
        (state.retention?.state !== 'active' || state.retentionAck === state.retention.revision);
    const visibleRemote = () => connected() || (retentionMode() === 'paused' && state.retention.keep.includes('alarms'));
    const authorizationError = code => Object.assign(new Error(code), { code, status: 403 });
    async function syncSignal(error, scope) {
        if (!sameScope(state.profile, scope) || error.status !== 403 || !['sync_paused', 'sync_revoked'].includes(error.code)) return error;
        retentionSignal = error.code;
        clearServerViews();
        drawIfIdle();
        try { await checkRetention(true); }
        catch (failure) { if (failure.code === 'unauthorized') return failure; }
        const mode = retentionMode();
        return authorizationError(mode === 'paused' ? 'sync_paused' : mode === 'revoked' || !state.profile ? 'sync_revoked' : 'sync_unavailable');
    }
    async function api(method, route, body, match) {
        await retentionWork;
        const scope = state.profile;
        if (!connected()) throw authorizationError('sync_unavailable');
        try {
            const result = await call('api', { method, route, body, match, scope });
            if (!sameScope(state.profile, scope) || !connected()) throw authorizationError('sync_unavailable');
            return result;
        } catch (error) {
            throw await syncSignal(error, scope);
        }
    }
    const dateLabel = (value, timeZone) => {
        const date = new Date(value);
        return Number.isFinite(date.getTime()) ? new Intl.DateTimeFormat(locale, {
            month: 'numeric', day: 'numeric', hour: '2-digit', minute: '2-digit', hourCycle: 'h23', timeZone
        }).format(date) : '';
    };
    const safe = value => String(value ?? '').replace(/[&<>"']/g, c => ({
        '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;'
    })[c]);
    const tabs = { alarms: ['◴', '鬧鐘'], world: ['◎', '世界時鐘'], watch: ['⏱︎', '碼錶'], timer: ['⌛︎', '計時器'] };
    const labels = { ...tabs, devices: ['▣', '裝置管理'], settings: ['⚙', '設定'] };
    const alarmName = alarm => alarm.name || t('鬧鐘');
    const checked = value => value ? ' checked' : '';
    const button = (label, task, value = '', style = 'link') =>
        '<button type="button" class="' + style + '" data-task="' + task + '" data-value="' + safe(value) + '">' + label + '</button>';
    const message = code => ({
        sync_paused: t('伺服器已暫停私人同步。保留的伺服器資料目前唯讀。'),
        sync_revoked: t('伺服器已撤銷這支手機的授權。'),
        sync_unavailable: t('私人同步目前無法使用。'),
        unauthorized: t('伺服器授權已失效。請到設定重新連結，待同步的變更已保留。'),
        network: t('連不到伺服器。已儲存的變更會在可連線時重試。'),
        scope: t('這個伺服器或帳號與目前連結不同。'),
        transport: t('請輸入有效的 HTTPS 伺服器網址。'),
        invalid_login: t('帳號、密碼或手機憑證無法驗證。'),
        desk_alarm_key: t('找不到授權。請重新掃描裝置 QR Code。'),
        desk_alarm_bluetooth: t('請開啟藍牙並允許 WebClock 使用附近裝置。'),
        desk_alarm_unreachable: t('無法連線裝置。請靠近裝置，並確認授權仍有效。'),
        desk_alarm_invalid: t('裝置未接受這項操作。'),
        desk_scan_cancelled: t('已取消操作。'),
        desk_scan_unavailable: t(state?.profile?.local_https ? '目前無法使用相機掃碼。請允許相機權限，或改用電腦和 USB 配對。' :
            '目前無法使用相機掃碼。請允許相機權限，或使用瀏覽器配對。'),
        desk_ble_unavailable: t('請允許相機與藍牙權限，再掃描裝置的 BLE 設定 QR Code。'),
        desk_hotspot_failed: t('無法加入裝置 Wi-Fi。請重新開啟裝置的手機 App 配對再掃碼。'),
        desk_portal_failed: t(state?.profile?.local_https ? '無法確認裝置收到資料。請查看裝置畫面，或改用電腦和 USB 配對。' :
            '無法確認裝置收到資料。請查看裝置畫面，或使用瀏覽器配對。'),
        desk_invite_expired: t('配對碼無效或已到期。請重新開始。'),
        device_not_reported: t('裝置尚未向伺服器回報。'),
        permission: t('請允許手機鬧鐘權限，才能在鎖定時響鈴。'),
        storage: t('無法寫入手機儲存空間。'),
        unsupported: t('這個裝置尚未支援排程套用回報。')
    })[code] || t('操作尚未完成。請確認伺服器支援 Mobile API、連線與權限。');

    function persist(edit, arm = false) {
        const work = serial.then(async () => {
            const updated = M.clone(state);
            edit(updated);
            if (typeof arm === 'function') arm = arm(updated, state);
            const result = await call('save', { state: updated, arm });
            state = updated;
            if (arm) phone = result;
        });
        serial = work.catch(() => {});
        return work;
    }

    const emptyCache = () => ({ targets: { devices: [], groups: [] }, devices: [], groups: [], schedules: [] });
    function clearServerData(next, decision) {
        const paused = decision?.state === 'paused';
        const keepAlarms = paused && decision.keep.includes('alarms');
        const schedules = keepAlarms ? next.cache.schedules : [];
        next.cache = { ...emptyCache(), schedules };
        if (!keepAlarms) {
            next.defaults = { phone: next.defaults.phone ?? true };
            next.alarms = next.alarms.flatMap(item => {
                const remote = item.remote;
                // A pending creation belongs to this phone until the same link receives its server ID.
                if (paused && remote && !remote.id && !remote.base && (remote.desired || remote.flight)) return [item];
                return item.phone && !item.deleted ? [{ ...item, remote: null }] : [];
            });
        }
    }

    function clearServerViews() {
        alarmDevices = null;
        delivery = {};
        deviceDetail = deskPairing = deskInviteToReplace = null;
        deskPairManual = existingDeskInvite = false;
        reminderDraft = reminderDate = '';
        reminderRevision = undefined;
        if (screen === 'devices' && !['nearby', 'desk-alarms'].includes(tool)) tool = null;
        if (editor?.existing && !editor.original.phone) editor = null;
        if (editor) {
            editor.serverEdit = false;
            editor.alarm.phone = true;
            const form = app.querySelector('form[data-form="alarm"]');
            if (form) editDraft(form);
            draw();
        }
    }

    function alarmCount(journal) {
        const ids = new Set(journal.cache.schedules.map(item => item.id));
        for (const alarm of journal.alarms) {
            if (alarm.remote?.id) ids.add(alarm.remote.id);
        }
        return ids.size;
    }

    async function finishRevocation(scope) {
        await call('unlink', { scope, localOnly: true });
        await persist(next => {
            if (!sameScope(next.profile, scope)) return;
            next.profile = null;
            delete next.retention;
            delete next.retentionAck;
            delete next.retentionReview;
            delete next.retentionBlocked;
            delete next.retentionChallenge;
        });
        retentionSignal = '';
        syncNotice = message('sync_revoked');
        tool = null;
    }

    async function readRetention(scope) {
        const request = (method, body) => call('api', { method, route: '/retention', body, scope });
        if (retentionSignal && !state.retentionChallenge) await persist(next => {
            next.retentionBlocked = true;
            next.retentionReview = true;
            next.retentionChallenge = true;
        });
        for (let attempt = 0; attempt < 2; attempt++) {
            let response;
            try { response = await request('GET'); }
            catch (error) {
                if (!sameScope(state.profile, scope)) return;
                if (error.status === 404 && !retentionSignal && !state.retentionChallenge &&
                    (!state.retention || state.retention.state === 'active')) {
                    if (state.retention || state.retentionBlocked) await persist(next => {
                        delete next.retention;
                        delete next.retentionAck;
                        delete next.retentionBlocked;
                    });
                    return;
                }
                if (['unauthorized', 'invalid'].includes(error.code) || error.status === 401 || error.status === 403) {
                    if (state.retention?.state === 'revoked' && (error.status === 401 || error.code === 'unauthorized')) {
                        await finishRevocation(scope);
                        return;
                    }
                    if (!state.retentionBlocked) await persist(next => {
                        next.retentionBlocked = true;
                        next.retentionReview = true;
                    });
                    if (state.retentionBlocked) {
                        clearServerViews();
                        drawIfIdle();
                    }
                    if (error.code === 'invalid') throw authorizationError('sync_unavailable');
                    throw Object.assign(error, { code: 'unauthorized' });
                }
                throw error;
            }
            if (!sameScope(state.profile, scope)) return;
            const decision = M.retention(response, scope);
            if (!decision) {
                await persist(next => { next.retentionBlocked = next.retentionReview = true; });
                clearServerViews();
                drawIfIdle();
                throw authorizationError('sync_unavailable');
            }
            const changed = decision.revision !== state.retention?.revision || decision.state !== state.retention?.state;
            if (changed || state.retentionBlocked || retentionSignal) {
                const restricted = decision.state !== 'active';
                await persist(next => {
                    next.retention = decision;
                    next.retentionBlocked = false;
                    delete next.retentionChallenge;
                    if (restricted) {
                        clearServerData(next, decision);
                        next.retentionReview = decision.state === 'paused';
                    }
                    if (changed) delete next.retentionAck;
                });
                retentionSignal = '';
                if (restricted) {
                    syncNotice = '';
                    clearServerViews();
                }
                if (editor && (decision.state === 'revoked' || (restricted && !decision.keep.includes('alarms')))) {
                    editor.alarm.remote = editor.original.remote = null;
                }
                drawIfIdle();
            }
            const count = alarmCount(state);
            if (state.retentionAck === decision.revision && state.retention.reported === count) return;
            try {
                const ack = await request('POST', { state: decision.state, revision: decision.revision,
                    counts: { alarms: count } });
                if (ack?.status !== 'acknowledged') throw authorizationError('sync_unavailable');
            } catch (error) {
                if (error.status !== 409) throw error;
                retentionSignal = 'sync_unavailable';
                await persist(next => { next.retentionBlocked = next.retentionReview = next.retentionChallenge = true; });
                continue;
            }
            if (!sameScope(state.profile, scope)) return;
            if (decision.state === 'revoked') await finishRevocation(scope);
            else await persist(next => {
                next.retentionAck = decision.revision;
                next.retention.reported = count;
            });
            return;
        }
        throw authorizationError('sync_unavailable');
    }

    function checkRetention(force) {
        if (retentionWork) return retentionWork;
        if (!state.profile || (!force && performance.now() < retentionAt + 60_000)) return;
        retentionAt = performance.now();
        retentionWork = readRetention(state.profile).finally(() => { retentionWork = null; });
        return retentionWork;
    }

    function row(id, from = state) { return from.alarms.find(alarm => alarm.id === id); }
    function serverRows() {
        const mapped = new Set(state.alarms.map(alarm => alarm.remote?.id).filter(Boolean));
        return visibleRemote() ? state.cache.schedules.filter(alarm => !mapped.has(alarm.id)) : [];
    }

    function remoteStatus(remote) {
        if (!remote) return '';
        if (remote.issue) return ({
            conflict: t('伺服器也改了這筆鬧鐘，可在編輯頁查看和處理。'),
            gone: t('伺服器已移除這筆鬧鐘。手機變更已保留。'),
            token_changed: t('原憑證送出的新增結果尚未確認。待同步紀錄仍保留。'),
            expired: t('單次鬧鐘已過期，已保留同步紀錄。'),
            request_incomplete: t('伺服器尚未完成原請求，已保留同步紀錄。')
        })[remote.issue] || t('伺服器拒絕這筆變更。可調整後重試。');
        if (!connected()) return t('伺服器連結已暫停');
        if (remote.flight || !M.equal(remote.base, remote.desired)) return t('等待同步到伺服器');
        return t('已寫入伺服器 · 可查看裝置套用狀態');
    }

    async function applyMutation(id, supportsDuration) {
        let selected;
        const scope = state.profile;
        await persist(next => {
            if (!connected() || !sameScope(next.profile, scope)) return;
            const remote = row(id, next)?.remote;
            if (!remote || remote.issue) return;
            if (!supportsDuration && M.requiresServerDuration(remote)) return;
            if (remote.flight?.method === 'POST' && remote.flight.client !== next.profile.client) {
                remote.issue = 'token_changed';
                return;
            }
            if (!remote.flight && remote.desired?.rule.dates?.length === 1
                && Date.parse(remote.desired.rule.dates[0] + 'T' + remote.desired.time + ':00+08:00') <= Date.now()
                && remote.desired.enabled && !M.equal(remote.base, remote.desired)) {
                remote.issue = 'expired';
                return;
            }
            selected = M.plan(remote, next.profile.client);
            if (selected) remote.flight = selected;
        });
        if (!selected) return;
        try {
            const response = await api(selected.method, selected.route, selected.body, selected.match);
            await persist(next => {
                if (!connected() || !sameScope(next.profile, scope)) return;
                const alarm = row(id, next);
                alarm.remote = M.acknowledge(alarm.remote, selected, response);
                if (selected.method === 'DELETE') {
                    next.cache.schedules = next.cache.schedules.filter(item => item.id !== alarmRemoved(selected));
                }
                if (alarm.deleted && !alarm.remote) next.alarms = next.alarms.filter(item => item.id !== id);
            });
        } catch (error) {
            if ([409, 404].includes(error.status) && selected.method !== 'POST') {
                let latest;
                try { latest = await api('GET', selected.route); }
                catch (readError) { if (readError.status !== 404) throw readError; }
                await persist(next => {
                    if (!connected() || !sameScope(next.profile, scope)) return;
                    const alarm = row(id, next);
                    alarm.remote = M.reconcile(alarm.remote, latest);
                    if (!latest) next.cache.schedules = next.cache.schedules.filter(item => item.id !== alarmRemoved(selected));
                    if (alarm.deleted && !alarm.remote) next.alarms = next.alarms.filter(item => item.id !== id);
                });
            } else if ([400, 409, 415, 422].includes(error.status)) {
                await persist(next => {
                    if (!connected() || !sameScope(next.profile, scope)) return;
                    const remote = row(id, next).remote;
                    remote.issue = error.code || 'rejected';
                    if (remote.issue !== 'request_incomplete') remote.flight = null;
                });
            } else {
                throw error;
            }
        }
    }
    const alarmRemoved = request => decodeURIComponent(request.route.split('/').at(-1));
    const outstanding = alarm => alarm.remote && !alarm.remote.issue &&
        (alarm.remote.flight || !M.equal(alarm.remote.base, alarm.remote.desired));

    async function sync(force = false, checkOffers = false) {
        if (!state?.profile || refreshWork) return;
        if (!force && performance.now() < retryAt) return;
        const scope = state.profile;
        const previousMode = retentionMode();
        let offersOnly = !force && !networkFailures && !state.alarms.some(outstanding);
        const previousNotice = syncNotice;
        refreshWork = true;
        try {
            await checkRetention(force);
            if (!sameScope(state.profile, scope)) return;
            if (!connected()) {
                networkFailures = retryAt = 0;
                return;
            }
            const review = state.retentionReview === true;
            offersOnly = !force && !review && previousMode === retentionMode() && !networkFailures && !state.alarms.some(outstanding);
            if (offersOnly && !checkOffers) return;
            if (offersOnly) {
                alarmDevices = await api('GET', '/devices');
                syncNotice = '';
                return;
            }
            const targets = await api('GET', '/targets');
            const supportsDuration = targets.alarm_ring_duration === true;
            if (review) {
                const { schedules } = await api('GET', '/alarms');
                const latest = new Map(schedules.map(item => [item.id, item]));
                await persist(next => {
                    if (!connected() || !sameScope(next.profile, scope)) return;
                    for (const alarm of next.alarms.filter(outstanding)) {
                        alarm.remote = M.reviewAlarm(alarm.remote, latest.get(alarm.remote.id));
                    }
                    next.alarms = next.alarms.filter(alarm => !alarm.deleted || alarm.remote);
                    delete next.retentionReview;
                });
            }
            for (const id of state.alarms.filter(outstanding).map(alarm => alarm.id)) {
                if (!connected() || !sameScope(state.profile, scope)) return;
                await applyMutation(id, supportsDuration);
            }
            if (!connected() || !sameScope(state.profile, scope)) return;
            const [devices, groups, alarms] = await Promise.all([
                api('GET', '/devices'), api('GET', '/groups'), api('GET', '/alarms')
            ]);
            alarmDevices = devices;
            await persist(next => {
                if (!connected() || !sameScope(next.profile, scope)) return;
                next.cache = { targets, devices: devices.devices, groups: groups.groups, schedules: alarms.schedules };
                for (const local of next.alarms) {
                    if (!local.remote?.id || outstanding(local) || local.remote.issue) continue;
                    const latest = alarms.schedules.find(item => item.id === local.remote.id);
                    // A paused phone may have been edited independently. Only migrate
                    // legacy rows or follow the server while both were in agreement.
                    const followsServer = local.skipHolidays == null ||
                        local.skipHolidays === local.remote.base?.skip_holidays;
                    local.remote = latest ? M.adopt(latest) : null;
                    if (followsServer && local.phone && latest && local.days.length && typeof latest.skip_holidays === 'boolean') {
                        local.skipHolidays = latest.skip_holidays;
                    }
                    if (!ios && local.phone && latest && supportsDuration) {
                        local.ring_duration_minutes = local.remote.desired.ring_duration_minutes;
                    }
                }
                next.alarms = next.alarms.filter(local => local.phone || outstanding(local) || local.remote?.issue);
            }, (next, prior) => {
                const previous = new Map(prior.alarms.filter(a => a.phone).map(a => [a.id, !!a.skipHolidays]));
                return next.alarms.some(a => a.phone && previous.get(a.id) !== !!a.skipHolidays);
            });
            networkFailures = retryAt = 0;
            syncNotice = !supportsDuration && state.alarms.some(alarm => outstanding(alarm) && M.requiresServerDuration(alarm.remote)) ?
                t('請更新伺服器以同步響鈴時長。') : '';
        } catch (error) {
            alarmDevices = null;
            if (['sync_paused', 'sync_revoked', 'sync_unavailable'].includes(error.code)) {
                networkFailures = retryAt = 0;
            } else if (error.code === 'network' || [408, 429, 502, 503, 504].includes(error.status)) {
                retryAt = performance.now() + [15000, 30000, 60000, 120000, 300000][Math.min(networkFailures++, 4)];
            } else if (!offersOnly || error.status === 401 || error.status === 403 || error.code === 'unauthorized') {
                networkFailures = 0;
                retryAt = error.status === 401 || error.status === 403 || error.code === 'unauthorized'
                    ? performance.now() + 300000 : 0;
                syncNotice = message(error.code);
            }
        } finally {
            refreshWork = false;
            if (offersOnly && previousNotice === syncNotice) updateAlarmOccurrences();
            else drawIfIdle();
            if (flushAfterRefresh) {
                flushAfterRefresh = false;
                void sync();
            }
        }
    }

    async function status(request = false) {
        try { phone = await call(request ? 'authorize' : 'alarms'); }
        catch (error) { notice = message(error.code); }
        drawIfIdle();
    }
    window.clockResume = () => {
        if (!state) return;
        void appearance().then(changed => { if (changed) drawIfIdle(); });
        void refreshClock().then(() => tickTools(), () => {});
        void status();
        if (!busy) void sync(true);
    };

    const nameFor = (type, id) => (state.cache[type].find(item => item.id === id)?.name || id);
    const labelTargets = target => ['devices', 'groups'].flatMap(type =>
        (target?.[type === 'devices' ? 'device_ids' : 'group_ids'] || []).map(id => nameFor(type, id)));
    function dayLabel(rule) {
        if (rule.dates?.length) return rule.dates.length === 1 ? rule.dates[0] : t('指定日期');
        if (rule.workday_only) return t('工作日');
        if (rule.holiday_only) return t('假日');
        const selected = rule.weekdays ?? [1, 2, 3, 4, 5, 6, 7];
        if (selected.length === 7) return t('每天');
        if (selected.join('') === '12345') return t('週一至週五');
        if (selected.join('') === '67') return t('週末');
        return selected.map(day => I.weekday(locale, day, 'short')).join(locale === 'en' ? ', ' : '、');
    }

    function skipPlan(alarm, server, now) {
        const remote = connected() ? (server ? alarm : alarm.remote?.desired) : null;
        const source = server ? alarm : state.cache.schedules.find(item => item.id === alarm.remote?.id);
        if (remote && (alarm.advanced || isAdvanced(source) || remote.rule?.dates?.length)) return null;
        if (!server && alarm.phone && !alarm.days.length) return null;
        const local = !server && alarm.phone ? { ...alarm, enabled: true } : null;
        const localAt = local && M.nextLocal({ ...local, skipDate: null }, now);
        const localDate = localAt ? M.localDay(localAt) : null;
        const remoteAt = remote ? M.nextTaipei({ ...remote, skipped_occurrences: [] }, now) : null;
        if (!localDate && !remoteAt) return null;
        const pending = alarm.enabled && ((localDate && localDate === alarm.skipDate) || (remoteAt &&
            remote.skipped_occurrences?.some(value => Date.parse(value) === Date.parse(remoteAt))));
        const localNext = localDate && M.nextLocal(pending ? local : { ...local, skipDate: localDate }, now);
        const remoteNext = remoteAt && M.nextTaipei({ ...remote,
            skipped_occurrences: pending ? remote.skipped_occurrences : [...(remote.skipped_occurrences || []), remoteAt] }, now);
        const phoneLabel = localNext && dateLabel(localNext);
        const deskLabel = remoteNext && dateLabel(remoteNext, 'Asia/Taipei');
        const label = phoneLabel && deskLabel && phoneLabel !== deskLabel
            ? t('手機 {phone} 響鈴 · 裝置 {desk} 響鈴（臺北時間）', { phone: phoneLabel, desk: deskLabel })
            : deskLabel && !phoneLabel ? t('{time} 響鈴（臺北時間）', { time: deskLabel }) : t('{time} 響鈴', { time: phoneLabel || deskLabel });
        return { localDate, remoteAt, label, pending: !!pending };
    }

    function alarmOccurrences(alarm, server, now) {
        const time = !server && M.nextLocal(alarm, now);
        const phoneLine = time ? '<p>' + safe([t('這支手機'), dateLabel(time), phone.items?.[alarm.id] === 'armed' &&
            phone.permission === 'ok' ? t('已排程') : t('手機鬧鐘尚未確認')].join(' · ')) + '</p>' : '';
        const remote = visibleRemote() ? (server ? alarm : alarm.remote?.desired) : null;
        if (!remote?.enabled) return phoneLine;

        const saved = server ? alarm : state.cache.schedules.find(item => item.id === alarm.remote.id);
        const id = server ? alarm.id : alarm.remote.id;
        const version = server ? alarm.revision : alarm.remote.revision;
        const waiting = !server && (alarm.remote.issue || outstanding(alarm));
        const offers = connected() ? alarmDevices?.alarm_offers : null;
        const advanced = isAdvanced(saved) || (!server && alarm.advanced);
        const at = advanced ? (!waiting && Date.parse(saved?.next_occurrence) > now ? saved.next_occurrence : null)
            : M.nextTaipei(remote, now);
        const when = at ? t('{time}（臺北時間）', { time: dateLabel(at, 'Asia/Taipei') }) : t('目前沒有下一次裝置排程');
        const target = remote.targets || {};
        const devices = (alarmDevices?.devices ?? state.cache.devices).filter(device =>
            target.device_ids?.includes(device.id) || target.group_ids?.includes(device.group_id) ||
            (!hasTargets(target) && Object.hasOwn(offers?.[device.id]?.schedules ?? {}, id)));
        const quiet = saved && saved.revision === version && (saved.browser_sound === 'silent' || saved.browser_volume === 0);
        const statuses = devices.map(device => {
            const offer = offers?.[device.id];
            let status = '裝置狀態未確認';
            if (!connected()) status = '伺服器連結已暫停';
            else if (waiting) status = alarm.remote.issue ? '裝置狀態未確認' : '等待伺服器同步';
            else if (!alarmDevices) status = '裝置狀態未確認';
            else if (!device.enabled || !device.group_enabled || device.rejoin_required) status = '裝置目前無法接收排程';
            else if (['browser', 'homeassistant'].includes(device.device_type)) status = '此裝置不提供逐筆鬧鐘回報';
            else if (offer?.schedules[id] === version && version) {
                status = offer.unsupported_schedule_ids.includes(id) ? '裝置不支援此排程' : ({
                    pending: '等待裝置同步', clock_not_ready: '裝置時間尚未校準',
                    applied: quiet ? '已套用 · 靜音' : '裝置已回報套用', expired: '排程已失效，等待重連'
                })[offer.state] || status;
            } else if (offers && (offer || !device.alarm_sync)) status = '等待裝置同步';
            return [device.name || device.id, t(status), device.capabilities?.audio === false &&
                t('不支援聲音')].filter(Boolean).join(' · ');
        });
        for (const id of target.device_ids ?? []) {
            if (!devices.some(device => device.id === id)) statuses.push(nameFor('devices', id) + ' · ' + t('裝置狀態未確認'));
        }
        for (const id of target.group_ids ?? []) {
            if (!devices.some(device => device.group_id === id)) statuses.push(nameFor('groups', id) + ' · ' + t('群組裝置未確認'));
        }
        if (!statuses.length) statuses.push(t('依群組與網頁設定'));
        return phoneLine + '<p>' + safe(t('下次裝置排程') + ' · ' + when) + '</p><ul>' +
            statuses.map(status => '<li>' + safe(status) + '</li>').join('') + '</ul>';
    }

    function updateAlarmOccurrences() {
        if (busy || editor || screen !== 'alarms') return;
        const now = new Date();
        if (onDesk()) {
            for (const node of app.querySelectorAll('[data-desk-next]')) {
                const row = deskAlarmSnapshot?.slots[node.dataset.deskNext];
                if (row?.value) node.textContent = deskNext(row, now);
            }
            return;
        }
        const remoteRows = serverRows();
        for (const node of app.querySelectorAll('[data-alarm-occurrences]')) {
            const ref = node.dataset.alarmOccurrences;
            const server = ref.startsWith('server:');
            const alarm = server ? remoteRows.find(item => item.id === ref.slice(7)) : row(ref);
            if (!alarm) continue;
            const html = alarmOccurrences(alarm, server, now);
            if (html !== node.innerHTML) node.innerHTML = html;
        }
    }

    function alarmCard(alarm, server = false) {
        const ref = (server ? 'server:' : '') + alarm.id;
        const locked = !connected() && (server || !alarm.phone);
        const remote = visibleRemote() ? alarm.remote : null;
        const now = new Date();
        const active = alarm.enabled && (server || !alarm.phone || alarm.days.length || !!M.nextLocal(alarm, now));
        const skips = server ? alarm.skipped_occurrences : remote?.desired?.skipped_occurrences;
        const plan = !locked && (!active || alarm.skipDate || skips?.length) ? skipPlan(alarm, server, now) : null;
        const skipped = active && plan?.pending;
        const showsDestinations = server ? alarm.enabled : remote?.desired?.enabled || (active && alarm.phone);
        const labels = showsDestinations ? [] : server ? [t('伺服器'), ...labelTargets(alarm.targets)]
            : [alarm.phone ? t('這支手機') : '', ...labelTargets(remote?.desired?.targets)].filter(Boolean);
        const when = server ? dayLabel(alarm.rule || {}) : alarm.days.length
            ? dayLabel({ weekdays: alarm.days }) : active ? t('一次') : (alarm.enabled ? t('已結束') : t('一次'));
        const states = [];
        if (active && alarm.skipHolidays && alarm.phone && !M.nextLocal(alarm, now))
            states.push(t('沒有符合的日期，請調整星期或假日設定。'));
        const phoneStatus = phone.items?.[alarm.id];
        const phoneIssue = !server && alarm.phone && (phoneStatus === 'cancel_failed' ||
            (active && (phoneStatus === 'failed' || phone.permission === 'failed')));
        if (phoneIssue) states.push(t('手機鬧鐘尚未更新'));
        if (remote && (remote.issue || !remote.desired?.enabled || !connected())) {
            const remoteTime = remote.desired?.time;
            states.push((remoteTime && alarm.time !== remoteTime ? t('裝置') + ' ' + remoteTime + ' · ' : '') + remoteStatus(remote));
        }
        const skip = plan && (!active || skipped) ? '<div class="alarm-skip">' +
            (skipped ? '<p role="status">' + (phoneIssue ? t('跳過尚未套用') : t('已設定跳過下一次')) + '</p>' : button(t('跳過下一次'), 'skip-alarm',
                JSON.stringify([ref, plan.localDate, plan.remoteAt]))) + '<p>' +
            (!active ? t('跳過後') + ' ' : phoneIssue ? t('預定') + ' ' : t('下次') + ' ') + safe(plan.label) + '</p></div>' : '';
        return '<article class="row ' + (active && !skipped ? '' : 'off') + '">' +
            (locked ? '<div class="alarm-open">' : '<button class="alarm-open" type="button" data-task="edit" data-value="' + safe(ref) +
            '" aria-label="' + safe(t('編輯 {name}', { name: alarmName(alarm) + ' ' + alarm.time })) + '">') + '<time class="alarm-time">' + safe(alarm.time) +
            '</time><span class="meta"><strong>' + safe(alarmName(alarm)) + '</strong> · ' + safe([when, ...labels, (alarm.phone ? alarm.skipHolidays : alarm.skip_holidays || remote?.desired?.skip_holidays) && t('假日不響')].filter(Boolean).join(' · ')) +
            (locked ? '</span></div>' : '</span></button><label class="switch"><input type="checkbox" role="switch" data-toggle="' + safe(ref) +
            '" aria-label="' + safe(alarmName(alarm)) + '"' + checked(active && !skipped) + '><span aria-hidden="true"></span></label>') +
            skip + '<div class="alarm-occurrences" data-alarm-occurrences="' + safe(ref) + '"' +
            ((server ? alarm.enabled : remote?.desired?.enabled) ? ' data-remote-occurrence' : '') + '>' +
            alarmOccurrences(alarm, server, now) + '</div>' +
            (states.length ? '<p class="sync">' + safe(states.join(' · ')) + '</p>' : '') + '</article>';
    }

    const byTime = (a, b) => a.time.localeCompare(b.time);
    const pairedClocks = () => deskKeys.filter(entry => !entry.pending);
    const onDesk = () => screen === 'alarms' && tool === 'desk-alarms';
    function alarmTabs() {
        if (!deskKeys.length && !onDesk()) return '';
        return '<div class="alarm-tabs">' +
            button(connected() ? t('手機與伺服器') : t('手機'), 'screen', 'alarms', onDesk() ? '' : 'selected') +
            button(t('裝置'), 'desk-alarm-home', '', onDesk() ? 'selected' : '') + '</div>';
    }
    function nearbyName(name) {
        const nickname = state.nearbyNames?.[name];
        return nickname ? nickname + ' · ' + name : name;
    }
    function directTargets(devices) {
        const single = devices.length === 1 ? devices[0].name : null;
        const picker = single ? '<input type="hidden" name="deskName" value="' + safe(single) + '">' :
            '<label data-device-picker hidden>' + t('選擇裝置') + '<select name="deskName">' +
            '<option value="">' + t('請選擇') + '</option>' + devices.map(({ name }) =>
                '<option value="' + safe(name) + '">' + safe(nearbyName(name)) + '</option>').join('') + '</select></label>';
        const choices = [['phone', t('手機')], ['clock', t('裝置')], ['both', t('兩邊都響')]];
        return '<fieldset class="panel direct"><legend>' + t('在哪裡響鈴') + '</legend><div>' +
            choices.map(([id, label]) => '<label><input type="radio" name="location" value="' + id + '"' +
                checked(id === 'phone') + '><span>' + label + '</span></label>').join('') +
            '</div>' + picker + '<p class="meta" data-location-hint hidden>' +
            (single ? safe(nearbyName(single)) + ' · ' : '') + t('裝置鬧鐘每週重複，使用臺北時間。') +
            '<span data-both-hint> ' + t('儲存後可分別編輯，手機使用本地時間。') + '</span></p></fieldset>';
    }

    const directClock = data => ['clock', 'both'].includes(data.get('location'));
    function alarmsView() {
        if (onDesk()) return (deskAlarmEdit ? '' : alarmTabs()) + deskAlarmsView();

        const alarms = state.alarms.filter(item => !item.deleted && (item.phone || visibleRemote())).sort(byTime);
        const deletions = visibleRemote() ? state.alarms.filter(item => item.deleted && item.remote) : [];
        const upcoming = alarms.map(alarm => ({ alarm, time: M.nextLocal(alarm) }))
            .filter(item => item.time && phone.items?.[item.alarm.id] === 'armed')
            .sort((a, b) => a.time - b.time)[0];
        const remoteRows = serverRows().sort(byTime);
        return alarmTabs() + '<section class="next" aria-label="' + t('下次手機響鈴') + '"><p>' + t('下次手機響鈴') + '</p><time>' +
            (upcoming ? safe(upcoming.alarm.time) : '—') + '</time><p>' +
            (upcoming ? safe(dateLabel(upcoming.time) + ' · ' + alarmName(upcoming.alarm)) : t('目前沒有已排程的手機鬧鐘')) + '</p></section>' +
            (phone.permission === 'required' || phone.permission === 'notification' || phone.permission === 'fullscreen'
                ? '<div class="panel notice" role="status">' + t(({ notification: '請開啟鬧鐘通知。',
                    fullscreen: '請允許全螢幕鬧鐘通知。', required: '請允許手機鬧鐘權限，才能在鎖定時響鈴。' })[phone.permission]) +
                    button(t('前往設定'), 'permission') + '</div>' : '') +
            (phone.permission === 'failed' || Object.values(phone.items || {}).includes('cancel_failed') ?
                '<p class="notice" role="status">' + t('系統鬧鐘尚未更新。請重新開啟 App 或檢查系統權限。') + '</p>' : '') +
            '<h2 class="section-title">' + t('我的鬧鐘') + '</h2>' + (alarms.length ?
                '<div class="list">' + alarms.map(item => alarmCard(item)).join('') + '</div>' : '<p class="empty">' + t('點選「新增」設定第一個鬧鐘。') + '</p>') +
            (remoteRows.length ? '<h2 class="section-title">' + t('伺服器鬧鐘 · 臺北時間') + '</h2><div class="list">' +
                remoteRows.map(item => alarmCard(item, true)).join('') + '</div>' : '') +
            (deletions.length ? '<h2 class="section-title">' + t('待同步的刪除') + '</h2>' + deletions.map(item =>
                '<div class="panel"><h3>' + safe(alarmName(item)) + '</h3><p class="meta">' + safe(remoteStatus(item.remote)) + '</p>' +
                (connected() && item.remote.issue ? button(t('處理同步'), 'edit', item.id) : '') + '</div>').join('') : '');
    }

    function hardwareSummary(capabilities) {
        if (!capabilities) return '';
        return [capabilities.audio === true ? t('聲音') : '',
            capabilities.vibration === true && t('震動'), capabilities.light === true && t('燈光'),
            capabilities.display === true && t('畫面顯示'), capabilities.audio === false && t('不支援聲音')]
            .filter(Boolean).join(' · ');
    }

    function targetInputs(selected, includesPhone = false, memo = false) {
        const result = includesPhone ? '<label><input type="checkbox" name="phone"' + checked(selected.phone) + '>' + t('這支手機') + '</label>' : '';
        return result + ['devices', 'groups'].map(type => {
            const key = type === 'devices' ? 'device_ids' : 'group_ids';
            const options = state.cache.targets[type].concat((selected[key] || []).filter(id =>
                !state.cache.targets[type].some(item => item.id === id)).map(id => ({ id, name: nameFor(type, id) })));
            return options.map(item => {
                const group = type === 'groups';
                if (memo && !group && item.capabilities?.display === false) return '';
                const name = (group ? t('群組 ·') + ' ' : '') + (item.name || item.id);
                const summary = group || memo ? '' : hardwareSummary(item.capabilities);
                return '<label><input type="checkbox" name="' + key + '" value="' + safe(item.id) +
                    '"' + checked(selected[key]?.includes(item.id)) + '>' +
                    (summary ? '<span>' + safe(name) + '<small class="meta">' + safe(summary) + '</small></span>' :
                        safe(name)) + '</label>';
            }).join('');
        }).join('');
    }
    const defaults = () => ({ phone: true, device_ids: [], group_ids: [], ...state.defaults });
    const selectedTargets = data => ({
        device_ids: data.getAll('device_ids').sort(), group_ids: data.getAll('group_ids').sort()
    });
    const hasTargets = target => !!(target.device_ids?.length || target.group_ids?.length);
    const usesServerDuration = (remote, targets) => hasTargets(targets) ||
        !!(remote?.id && remote.desired && !hasTargets(remote.desired.targets || {}));
    const supportsServerDuration = () => state.cache.targets?.alarm_ring_duration === true;
    const canEditRingDuration = (remote, targets, phone) =>
        (!ios && phone) || (supportsServerDuration() && usesServerDuration(remote, targets));
    const newAlarm = () => ({ id: uuid(), name: '', time: '07:00', days: [], date: '',
        phone: connected() ? defaults().phone : true, enabled: true, sound: 'webclock', snooze: 5, vibrate: true, remote: null });
    function fromServer(schedule) {
        return { id: uuid(), name: schedule.name, time: schedule.time, days: schedule.rule?.weekdays ??
            (schedule.rule?.dates?.length ? [] : [1, 2, 3, 4, 5, 6, 7]), date: schedule.rule?.dates?.[0] || '', enabled: schedule.enabled,
            skipHolidays: !!schedule.skip_holidays, phone: false, sound: 'webclock', snooze: 5, vibrate: true, advanced: isAdvanced(schedule), remote: M.adopt(schedule) };
    }
    function isAdvanced(server) {
        return !!(server?.calendar_link || server?.rule?.workday_only ||
            server?.rule?.holiday_only || server?.rule?.dates?.length > 1);
    }
    function openEditor(ref) {
        const server = ref.startsWith('server:') ? serverRows().find(item => item.id === ref.slice(7)) : null;
        if (ref && !connected() && !row(ref)?.phone) throw authorizationError('sync_unavailable');
        const alarm = M.clone(server ? fromServer(server) : row(ref) || newAlarm());
        editor = { alarm, ref, original: M.clone(alarm), existing: !!(row(ref) || server), remove: false, serverEdit: connected() };
        focus = 'select[name=hour]';
        draw();
    }
    function serverDelivery(remote, target) {
        const candidates = state.cache.devices.filter(d => target?.device_ids?.includes(d.id) || target?.group_ids?.includes(d.group_id));
        const upToDate = !remote.flight && !remote.issue && M.equal(remote.base, remote.desired);
        const record = delivery['alarm:' + remote.id];
        return {
            devices: candidates,
            states: { pending: t('等待裝置同步'), applied: t('裝置已回報套用'), clock_not_ready: t('裝置時間尚未校準'),
                unsupported: t('裝置不支援此排程'), removed: t('裝置已回報移除'), unknown: t('尚無裝置同步回報') },
            values: upToDate && record?.revision === remote.revision ? record.values : {},
            upToDate
        };
    }
    function editView() {
        const { alarm, existing, remove } = editor;
        const serverEdit = connected() && editor.serverEdit;
        const remote = serverEdit ? alarm.remote : null;
        const target = remote?.desired?.targets || (existing || !serverEdit ? {} : defaults());
        const selected = { ...target, phone: alarm.phone };
        const duration = (supportsServerDuration() ? remote?.desired?.ring_duration_minutes : undefined) ??
            alarm.ring_duration_minutes ?? M.defaultRingMinutes;
        const allowDuration = canEditRingDuration(remote, target, selected.phone);
        const advanced = alarm.advanced;
        const direct = !serverEdit && !existing ? pairedClocks() : [];
        const details = remote?.issue === 'conflict' && remote.base
            ? '<div class="panel notice" role="status">' + t('伺服器目前為') + ' ' + safe(remote.base.name + ' · ' + remote.base.time) +
                '<div class="actions">' + button(t('採用伺服器版本'), 'use-server') + button(t('以手機變更覆寫'), 'retry') + '</div></div>'
            : remote?.issue ? '<div class="panel notice" role="status">' + safe(remoteStatus(remote)) +
                (remote.issue === 'token_changed' ? recoverView(remote) :
                    button(remote.issue === 'gone' ? t('重新建立伺服器排程') : t('重試同步'), 'retry')) + '</div>' : '';
        const deliveryInfo = remote?.id && connected() ? serverDelivery(remote, target) : null;
        return '<form class="editor" data-form="alarm"' + (ios ? ' role="dialog" aria-modal="true" aria-labelledby="edit-title"' : '') +
            '><header class="edit-head">' + button(t('取消'), 'close') +
            '<h1 id="edit-title">' + (existing ? t('編輯鬧鐘') : t('新增鬧鐘')) + '</h1>' +
            (ios ? '<button class="link" type="submit">' + t('儲存') + '</button>' : '<span aria-hidden="true"></span>') + '</header><section class="content">' +
            (notice ? '<p class="notice" role="status">' + safe(notice) + '</p>' : '') + details +
            timePicker(alarm.time, advanced) +
            (serverEdit ? '<fieldset class="panel targets"><legend>' + t('提醒位置') + '</legend>' + targetInputs(selected, !advanced) +
                '<p class="meta">' + t('手機使用本機時區。裝置與群組使用臺北時間。') + '</p></fieldset>' :
                direct.length ? directTargets(direct) : '') +
            (advanced ? '<p class="notice">' + t('這筆排程的時間與重複規則可在網頁管理中調整。') + '</p>' :
                repeatFields(alarm.days, alarm.skipHolidays ?? remote?.desired?.skip_holidays)) +
            '<div class="panel"><label class="field">' + t('名稱') + '<input name="name" placeholder="' + t('鬧鐘') + '" maxlength="60" value="' + safe(alarm.name) + '"></label>' +
            (!advanced ? '<div data-phone-options><label class="field">' + t('手機鈴聲') + '<select name="sound"><option value="webclock"' +
                (alarm.sound === 'webclock' ? ' selected' : '') + '>WebClock</option><option value="system"' +
                (alarm.sound !== 'webclock' && alarm.sound !== 'classic' ? ' selected' : '') + '>' + t('系統預設') + '</option><option value="classic"' +
                (alarm.sound === 'classic' ? ' selected' : '') + '>' + t('經典') + '</option></select></label>' +
                (!ios ? '<label class="field">' + t('手機震動') + '<input name="vibrate" type="checkbox"' + checked(alarm.vibrate) + '></label>' : '') +
                '<label class="field">' + t('手機稍後響鈴') + '<select name="snooze">' + [0, 5, 10].map(value =>
                    '<option value="' + value + '"' + (alarm.snooze === value ? ' selected' : '') + '>' + (value ? t('{count} 分鐘', { count: value }) : t('關閉')) + '</option>').join('') +
                '</select></label></div>' : '') + '</div>' +
            '<details class="panel alarm-advanced"><summary>' + t('進階設定') + '</summary>' +
            '<div data-ring-duration-field' + (allowDuration ? '' : ' hidden') + '><label class="field">' + t('響鈴時長') +
            '<span class="ring-duration-value"><input type="number" name="ring_duration_minutes" inputmode="numeric" min="1" max="60" step="1" required value="' +
            safe(duration) + '" aria-describedby="mobile-ring-duration-hint"' + (allowDuration ? '' : ' disabled') + '>' +
            t('分鐘') + '</span></label>' +
            '<p id="mobile-ring-duration-hint" class="meta">' + t('可設定 1–60 分鐘，預設為 10 分鐘。') + '</p></div>' +
            '<p data-ring-duration-upgrade class="meta"' + (!supportsServerDuration() && usesServerDuration(remote, target) ? '' : ' hidden') +
            '>' + t('請更新伺服器以同步響鈴時長。') + '</p>' +
            (ios ? '<p class="meta">' + t('iPhone 本機響鈴由 iOS 控制。這項設定適用於伺服器鬧鐘。') + '</p>' : '') + '</details>' +
            (deliveryInfo?.devices.length ? '<div class="panel"><h2>' + t('裝置套用狀態') + '</h2>' +
                deliveryInfo.devices.map(d => '<p class="meta">' + safe(d.name) + ' · ' +
                    safe(deliveryInfo.states[deliveryInfo.values[d.id]] || (deliveryInfo.upToDate ? t('尚未查詢') : t('等待伺服器同步'))) + '</p>').join('') +
                    (deliveryInfo.upToDate ? button(t('更新套用狀態'), 'deliveries', remote.id) : '') + '</div>' : '') +
            (existing && alarm.enabled && !alarm.deleted && !remove ? button(t('停用鬧鐘'), 'disable-alarm', editor.ref) : '') +
            (existing ? remove ? '<div class="panel"><p>' + t(serverEdit ? '刪除這筆鬧鐘及其已連動的排程？' : '刪除這支手機的鬧鐘？') + '</p><div class="actions">' +
                button(t('刪除鬧鐘'), 'delete', '', 'link danger') + button(t('取消刪除'), 'cancel-delete') + '</div></div>' :
                button(t('刪除鬧鐘'), 'confirm-delete', '', 'link danger') : '') + '</section>' +
            (ios ? '' : '<div class="edit-actions"><button type="submit" class="primary">' + t('儲存鬧鐘') + '</button></div>') + '</form>';
    }

    function recoverView(remote) {
        if (!connected()) return '';
        if (!editor.recover) return button(t('核對原新增請求'), 'check-creation');
        const attempted = remote.flight.body.schedule;
        const linked = new Set(state.alarms.map(alarm => alarm.remote?.id));
        const candidates = state.cache.schedules.filter(item => !linked.has(item.id) && M.equal(M.shape(item), M.shape(attempted)));
        return '<p>' + safe(t('請在伺服器核對 {name} 是否已建立。', { name: attempted.name + ' ' + attempted.time })) + '</p>' +
            candidates.map(item => button(t('連回既有排程') + ' ' + safe(item.id.slice(-8)), 'bind-creation', item.id)).join('') +
            button(t('已確認伺服器未建立'), 'reset-creation');
    }

    function wifiFields(optional = false) {
        const fields = '<div class="wifi-fields"><label>' + t('Wi-Fi 名稱（2.4 GHz）') +
            '<input name="ssid" maxlength="32" autocapitalize="off" autocomplete="off" spellcheck="false"' +
            (optional ? '' : ' required') + '></label><label>' + t('Wi-Fi 密碼') +
            '<input type="password" name="psk" autocomplete="new-password" maxlength="64"></label>' +
            '<p class="meta">' + t('僅透過藍牙送到裝置。開放網路請留空密碼。') + '</p></div>';
        return optional ? '<details class="alarm-advanced"><summary>' + t('一起設定 Wi-Fi（新裝置）') +
            '</summary>' + fields + '</details>' : fields;
    }

    function deskWifi(data, required = false) {
        const ssid = data.get('ssid') || '', psk = data.get('psk') || '';
        if (!required && !ssid && !psk) return {};
        if (!ssid || /[\0\r\n]/.test(ssid) || new TextEncoder().encode(ssid).length > 32 ||
            (psk && !/^(?:[ -~]{8,63}|[0-9a-fA-F]{64})$/.test(psk)))
            throw new Error(t('請確認 Wi-Fi 名稱在 32 位元組內，密碼為 8 至 63 個英數符號或 64 位十六進位數。'));
        return { ssid, psk };
    }

    function nearbyView() {
        const modes = { wifi: t('設定 Wi-Fi'), clock: t('校正時間'), alarm: t('每日鬧鐘') };
        return '<form class="panel" data-form="nearby"><h2>' + t('附近裝置') + '</h2>' +
            '<p class="meta">' + t('在 RLCD 開啟「用手機藍牙設定」，或在 EE04 開啟「手機設定 (BLE)」，掃碼後在裝置確認。無須連上伺服器。') + '</p>' +
            '<div class="actions">' + Object.entries(modes).map(([mode, label]) =>
                '<button type="button" class="link" data-task="nearby" data-value="' + mode +
                '" aria-pressed="' + (nearbyMode === mode) + '">' + label + '</button>').join('') + '</div>' +
            (nearbyMode === 'wifi' ? wifiFields() : nearbyMode === 'alarm' ?
                '<label>' + t('鬧鐘時間') + '<input type="time" name="time" required></label><label>' +
                t('每天響鈴') + '<input type="checkbox" name="enabled" checked></label>' :
                '<p class="meta">' + t('用手機校時，保留裝置的時區。') + '</p>') +
            '<button type="submit" class="primary">' + t('掃描裝置 QR Code') + '</button>' +
            button(t('返回裝置管理'), 'close-nearby') + '</form>';
    }

    async function scanDeskSettings(data) {
        const settings = { mode: nearbyMode };
        if (nearbyMode === 'wifi') Object.assign(settings, deskWifi(data, true));
        if (nearbyMode === 'alarm') {
            const time = data.get('time');
            if (!/^([01]\d|2[0-3]):[0-5]\d$/.test(time)) throw new Error(t('請輸入有效資料。'));
            const [hours, minutes] = time.split(':').map(Number);
            settings.alarm = hours * 60 + minutes + (data.has('enabled') ? 1440 : 0);
        }
        try {
            await call('scanDeskSettings', settings);
            tool = null;
            notice = t('設定已送到裝置，請在裝置核對後確認。');
        } catch (error) {
            if (error.code === 'desk_scan_cancelled') return;
            if (error.code === 'desk_portal_failed') notice = t('請先查看裝置是否收到設定，再決定是否重試。');
            else notice = message('desk_ble_unavailable');
        }
    }

    const deskDays = [1, 2, 3, 4, 5, 6, 7];
    const deskDayMask = day => 1 << (day - 1);
    const deskValueLabel = value => value ? [value.name || t('鬧鐘'), value.time,
        dayLabel({ weekdays: deskDays.filter(day => value.days & deskDayMask(day)) }),
        t(value.enabled ? '啟用響鈴' : '停用響鈴'), t(value.tone === 1 ? '短嗶聲' : '依裝置設定')].join(' · ') : t('無鬧鐘');

    const deskAlarmConflict = (row, slot) =>
        '<p class="meta">' + t('裝置版本') + ' · ' + safe(deskValueLabel(row.value)) + '</p>' +
        '<p class="meta">' + t('伺服器版本') + ' · ' + safe(deskValueLabel(row.server)) + '</p><div class="actions">' +
        button(t('採用裝置版本'), 'desk-alarm-resolve-local', slot) +
        button(t('採用伺服器版本'), 'desk-alarm-resolve-server', slot) + '</div>';

    function timePicker(time, disabled = false) {
        const [hour, minute] = time.split(':').map(Number);
        const part = (key, label, count, value) => {
            const digits = n => String(n).padStart(2, '0');
            const step = offset => '<button type="button" data-step="' + offset + '" tabindex="-1" aria-hidden="true"' +
                (disabled ? ' disabled' : '') + '>' + digits((value + offset + count) % count) + '</button>';
            return '<div class="time-part">' + step(-1) + '<select aria-label="' + label + '" name="' + key + '"' +
                (disabled ? ' disabled' : '') + '>' + Array.from({ length: count }, (_, n) =>
                    '<option value="' + n + '"' + (n === value ? ' selected' : '') + '>' + digits(n) + '</option>').join('') +
                '</select>' + step(1) + '</div>';
        };
        return '<div class="time-picker">' + part('hour', t('小時'), 24, hour) +
            '<span aria-hidden="true">:</span>' + part('minute', t('分鐘'), 60, minute) + '</div>';
    }

    function repeatFields(days, filtered, desk = false) {
        const end = desk ? deskAlarmSnapshot.workdaysEnd : M.calendar.end;
        const available = /^\d{4}-\d{2}-\d{2}$/.test(end || '');
        const caption = available ? t('依台灣辦公日曆，含補假與補班。{date} 後暫停。', { date: end }) :
            t('請更新裝置韌體以支援假日不響。');
        return '<fieldset class="panel repeat"><legend>' + t('重複') + '</legend>' +
            '<div class="day-presets">' + (desk ? '' : button(t('一次'), 'days', 'once')) +
            button(t('週一至週五'), 'days', 'week') + button(t('每天'), 'days', 'daily') + '</div>' +
            '<div class="days">' + deskDays.map(day => '<label><input type="checkbox" name="days" value="' + day +
                '" aria-label="' + I.weekday(locale, day, 'long') + '"' + checked(days.includes(day)) + '><span aria-hidden="true">' +
                I.weekday(locale, day, locale === 'en' ? 'short' : 'narrow') + '</span></label>').join('') + '</div>' +
            '<label class="holiday">' + t('假日不響') + '<input type="checkbox" role="switch" name="skipHolidays"' +
            checked(filtered) + (available ? '' : ' disabled') + '></label>' +
            '<p class="meta" data-calendar-hint' + (filtered || !available ? '' : ' hidden') + '>' + safe(caption) +
            (ios ? '<span data-ios-window> ' + t('iPhone 預排 6 次，開啟 App 或按停止時補排。更換時區請重開 App。') + '</span>' : '') + '</p>' +
            '<p class="repeat-preview" aria-live="polite" data-repeat-preview></p></fieldset>';
    }

    const readTime = data => data.get('time') || ['hour', 'minute'].map(key => String(data.get(key)).padStart(2, '0')).join(':');
    function singleServerDate(time) {
        const original = editor?.original?.remote?.desired?.rule?.dates;
        return original?.length === 1 ? original[0] : M.dateAt(time, 'Asia/Taipei');
    }

    function updateRepeat(form) {
        const preview = form?.querySelector('[data-repeat-preview]');
        if (!preview) return;
        const data = new FormData(form), days = data.getAll('days').map(Number);
        const filtered = data.has('skipHolidays');
        const desk = form.dataset.form === 'desk-alarm' || directClock(data);
        const locationHint = form.querySelector('[data-location-hint]');
        if (locationHint) {
            locationHint.hidden = !desk;
            const picker = form.querySelector('[data-device-picker]');
            if (picker) picker.hidden = !desk;
            form.querySelector('[data-both-hint]').hidden = data.get('location') !== 'both';
            form.querySelector('[data-value="once"]').hidden = desk;
        }
        const options = form.querySelector('[data-phone-options]');
        if (options) {
            options.hidden = data.get('location') === 'clock' || (editor.serverEdit && !data.has('phone'));
            form.querySelector('.alarm-advanced').hidden = data.get('location') === 'clock';
        }
        const time = readTime(data);
        const taipei = desk || (editor?.serverEdit && !data.has('phone'));
        const now = new Date();
        const forecast = skip => taipei ? M.nextTaipei({ time, rule: days.length ? { weekdays: days } :
            { dates: [singleServerDate(time)] }, skip_holidays: skip }, now) :
            M.nextLocal({ time, days, date: days.length ? '' : M.dateAt(time), phone: true, enabled: true, skipHolidays: skip }, now);
        const next = forecast(filtered);
        const first = filtered && next && forecast(false);
        const zone = taipei ? 'Asia/Taipei' : undefined;
        const skipped = first && +new Date(first) !== +new Date(next) ?
            t('假日略過 {date}', { date: new Intl.DateTimeFormat(locale, {
                month: 'numeric', day: 'numeric', timeZone: zone
            }).format(new Date(first)) }) + '\n' : '';
        preview.textContent = desk && !days.length ? t('請至少選擇一個響鈴日。') :
            next ? (days.length ? dayLabel({ weekdays: days }) : t('一次')) + ' · ' +
                skipped + t('下次 {time}', { time: dateLabel(next, zone) }) + (taipei ? t('（臺北時間）') : '') :
                t('沒有符合的日期，請調整星期或假日設定。');
        const hint = form.querySelector('[data-calendar-hint]');
        if (ios) hint.querySelector('[data-ios-window]').hidden = form.dataset.form === 'desk-alarm' ?
            !data.has('copyPhone') : data.get('location') === 'clock' || (editor.serverEdit && !data.has('phone'));
        hint.hidden = !filtered && !form.elements.skipHolidays.disabled;
        for (const b of form.querySelectorAll('[data-task="days"]')) {
            const wanted = { once: '', week: '12345', daily: '1234567' }[b.dataset.value];
            b.setAttribute('aria-pressed', String(wanted === days.join('')));
        }
    }

    function deskAlarmEditor() {
        const { slot, remove, review } = deskAlarmEdit;
        const current = deskAlarmSnapshot?.slots[slot];
        if (review) return '<section class="panel"><h2>' + t('核對過期的編輯') + '</h2><p class="meta">' +
            t('你要儲存的版本') + ' · ' + safe(deskValueLabel(review.value)) + (review.skipHolidays ? ' · ' + t('假日不響') : '') + '</p>' +
            (current?.state === 'conflict' ?
                '<p class="meta">' + t('請先處理裝置與伺服器的同步衝突。') + '</p>' + deskAlarmConflict(current, slot) :
                current ? '<p class="meta">' + t('裝置目前的版本') + ' · ' + safe(deskValueLabel(current.value)) + (current.skipHolidays ? ' · ' + t('假日不響') : '') + '</p>' : '') +
            '<div class="actions">' + (current ? (current.state === 'conflict' ? '' :
                button(t('重套我的變更'), 'desk-alarm-reapply', '', 'primary')) : button(t('讀取鬧鐘'), 'desk-alarm-list')) +
            button(t('取消這次編輯'), 'desk-alarm-cancel-edit') + '</div></section>';
        const existing = current.value;
        const value = existing || { name: '', time: '07:00', days: 127, enabled: true, tone: 0 };
        if (remove) return '<section class="panel"><h2>' + t('刪除鬧鐘') + '</h2><p>' +
            safe(deskValueLabel(existing)) + '</p><div class="actions">' +
            button(t('確認刪除'), 'desk-alarm-delete', '', 'link danger') +
            button(t('取消'), 'desk-alarm-keep') + '</div></section>';
        return '<form class="desk-editor" data-form="desk-alarm"><div class="edit-head">' +
            button(t('取消'), 'desk-alarm-cancel-edit') + '<h2>' + t(existing ? '編輯鬧鐘' : '新增鬧鐘') + '</h2>' +
            '<button type="submit" class="link">' + t('儲存') + '</button></div>' +
            timePicker(value.time) + repeatFields(deskDays.filter(day => value.days & deskDayMask(day)), !!current.skipHolidays, true) +
            '<div class="panel"><label>' + t('名稱') + '<input name="name" maxlength="48" value="' + safe(value.name) + '"></label>' +
            '<label>' + t('啟用響鈴') + '<input type="checkbox" name="enabled"' + checked(value.enabled) + '></label>' +
            '<label>' + t('鈴聲') + '<select name="tone"><option value="0">' + t('依裝置設定') + '</option>' +
            '<option value="1"' + (value.tone === 1 ? ' selected' : '') + '>' + t('短嗶聲') + '</option></select></label>' +
            (!existing ? '<label>' + t('也在手機新增一份') + '<input type="checkbox" name="copyPhone"></label>' +
                '<p class="meta">' + t('儲存後可分別編輯，手機使用本地時間。') + '</p>' : '') + '</div>' +
            (existing ? button(t('刪除鬧鐘'), 'desk-alarm-confirm-delete', '', 'link danger') : '') + '</form>';
    }

    function deskNext(row, now) {
        const { time, days } = row.value;
        const next = M.nextTaipei({ time, rule: { weekdays: deskDays.filter(d => days & deskDayMask(d)) },
            skip_holidays: row.skipHolidays }, now);
        return next ? t('下次 {time}', { time: dateLabel(next, 'Asia/Taipei') }) + t('（臺北時間）') :
            t('沒有符合的日期，請調整星期或假日設定。');
    }

    function deskAlarmsView() {
        const current = deskKeys.find(entry => entry.name === deskAlarmName);
        const actions = onDesk() && current && !current.pending ? '' :
            '<div class="actions">' + button(t('掃描裝置 QR Code'), 'desk-alarm-pair') +
            (onDesk() ? '' : button(t('返回裝置管理'), 'desk-alarm-close')) + '</div>';
        const progress = '<p class="meta" data-desk-alarm-progress role="status" hidden>' + t('正在連線裝置…') + '</p>';
        if (deskAlarmEdit) return deskAlarmEditor() + progress;
        const intro = onDesk() && current && !current.pending && deskKeys.length === 1 ? progress : '<section class="panel"><h2>' + t('裝置鬧鐘') + '</h2>' + (deskKeys.length === 0 ?
            '<p class="meta">' + t('在 RLCD 開啟「用手機藍牙設定」，掃描裝置 QR Code。') + '</p>' : '') + actions +
            deskKeys.map(entry => '<button type="button" class="link" data-task="desk-alarm-select" data-value="' +
                safe(entry.name) + '" aria-pressed="' + (entry === current) + '">' + safe(entry.pending ? entry.name : nearbyName(entry.name)) +
                (entry.pending ? ' · ' + t('待核對') : '') + '</button>').join('') + progress + '</section>';
        if (!current) return intro;
        const name = safe(current.pending ? current.name : nearbyName(current.name));
        if (deskAlarmConfirm === 'nickname' && !current.pending) {
            return intro + '<form class="panel" data-form="nickname"><h2>' + safe(current.name) + '</h2>' +
                '<label>' + t('裝置暱稱') + '<input name="nickname" maxlength="32" value="' +
                safe(state.nearbyNames?.[current.name]) + '"></label><p class="meta">' +
                t('只在這支手機顯示。留空可恢復識別碼。') + '</p><div class="actions">' +
                button(t('取消'), 'desk-alarm-cancel') + '<button class="primary" type="submit">' +
                t('儲存') + '</button></div></form>';
        }
        if (deskAlarmConfirm) {
            const unlink = deskAlarmConfirm === 'unlink';
            return intro + '<section class="panel"><h2>' + name + '</h2><p>' +
                t(unlink ? '要解除這支手機在裝置上的授權嗎？鬧鐘會保留。' :
                    '要從這支手機移除儲存的授權嗎？如需撤銷裝置上的授權，請在裝置操作。') +
                '</p><div class="actions">' + button(t(unlink ? '解除授權' : '僅清除此手機'),
                    unlink ? 'desk-alarm-unlink' : 'desk-alarm-forget', '', 'link danger') +
                button(t('取消'), 'desk-alarm-cancel') + '</div></section>';
        }
        const reload = button(t(current.pending ? '已在裝置確認，讀取鬧鐘' : '讀取鬧鐘'), 'desk-alarm-list', '', 'primary');
        const forget = button(t('僅清除此手機'), 'desk-alarm-confirm', 'forget');
        const manage = onDesk() && current && !current.pending ?
            (deskAlarmSnapshot ? button(t('重新整理'), 'desk-alarm-list') : reload) : '<div class="actions">' + reload +
            (!current.pending ? button(t('裝置暱稱'), 'desk-alarm-confirm', 'nickname') +
                button(t('解除授權'), 'desk-alarm-confirm', 'unlink') : '') + forget + '</div>';
        if (current.pending) return intro + '<section class="panel"><h2>' + name + '</h2><p>' +
            t('請核對裝置畫面上的驗證碼 {name}，並在裝置確認授權。', { name }) + '</p>' + manage + '</section>';
        if (!deskAlarmSnapshot) return intro + '<section class="panel"><h2>' + name + '</h2>' + manage + '</section>';
        const labels = { local: '僅裝置', pending: '等待同步到伺服器', synced: '與伺服器一致', conflict: '同步衝突' };
        const add = deskAlarmSnapshot.slots.findIndex(row => row.value === null && row.state !== 'conflict');
        const entries = deskAlarmSnapshot.slots.map((row, slot) => ({ row, slot }));
        if (onDesk()) entries.sort((a, b) => byTime(a.row.value || { time: '99' }, b.row.value || { time: '99' }));
        const rows = entries.map(({ row, slot }) => {
            if (!row.value && !['conflict', 'pending'].includes(row.state)) return '';
            if (onDesk() && row.value && row.state !== 'conflict') {
                const a = row.value;
                const days = deskDays.filter(day => a.days & deskDayMask(day));
                const next = a.enabled ? '<span class="meta" data-desk-next="' + slot + '">' +
                    safe(deskNext(row, new Date())) + '</span>' : '';
                const subtitle = [dayLabel({ weekdays: days }), row.skipHolidays && t('假日不響'),
                    deskAlarmSnapshot.linked && t(labels[row.state])].filter(Boolean).join(' · ');
                return '<article class="row desk-row' + (a.enabled ? '' : ' off') + '">' +
                    button('<time class="alarm-time">' + safe(a.time) + '</time><span class="meta"><strong>' +
                        safe(alarmName(a)) + '</strong> · ' + safe(subtitle) + '</span>' + next, 'desk-alarm-edit', slot, 'alarm-open') +
                    '<button type="button" role="switch" aria-checked="' + a.enabled + '" aria-label="' +
                    safe(alarmName(a)) + '" class="switch" data-task="desk-alarm-toggle" data-value="' + slot +
                    '"><span aria-hidden="true"></span></button></article>';
            }
            const details = '<p class="meta">' + safe(deskValueLabel(row.value)) + '</p>';
            return '<article class="panel"><h3>' + t('第 {index} 組', { index: slot + 1 }) + ' · ' + t(labels[row.state]) + '</h3>' +
                (row.state === 'conflict' ? deskAlarmConflict(row, slot) : details + (row.value ? button(t('編輯'), 'desk-alarm-edit', slot) : '')) + '</article>';
        }).join('');
        if (onDesk()) return intro + '<div class="desk-heading"><strong>' + name + '</strong>' + manage +
            (add >= 0 ? button('＋ ' + t('新增鬧鐘'), 'desk-alarm-edit', add, 'primary') : '') + '</div>' +
            (add < 0 ? '<p class="meta">' + t('最多可儲存 8 組鬧鐘。') + '</p>' : '') +
            (deskAlarmSnapshot.rebind ? '<p class="notice">' + t('要同步到新伺服器，請在裝置藍牙掃碼頁長按左鍵 3 秒後確認。') + '</p>' : '') +
            '<div class="list">' + (rows || '<p class="empty">' + t('點選「新增」設定第一個鬧鐘。') + '</p>') + '</div>';
        return intro + '<section class="panel"><h2>' + name + '</h2><p class="meta">' +
            t(deskAlarmSnapshot.linked ? '裝置已設定伺服器同步' : '裝置獨立運作') + '</p>' +
            (deskAlarmSnapshot.rebind === true ? '<p class="notice" role="status">' +
                t('要同步到新伺服器，請在裝置藍牙掃碼頁長按左鍵 3 秒後確認。') + '</p>' : '') + manage +
            (add < 0 ? '<p class="meta">' + t('最多可儲存 8 組鬧鐘。') + '</p>' : button(t('新增鬧鐘'), 'desk-alarm-edit', add)) +
            '</section>' + rows;
    }

    function validDeskAlarmValue(value) {
        return value === null || (value && Object.keys(value).length === 5 && typeof value.name === 'string' &&
            new TextEncoder().encode(value.name).length <= 48 && !/\p{Cc}/u.test(value.name) &&
            /^([01]\d|2[0-3]):[0-5]\d$/.test(value.time) && Number.isInteger(value.days) && value.days >= 1 &&
            value.days <= 127 && typeof value.enabled === 'boolean' && [0, 1].includes(value.tone));
    }

    function validDeskAlarmSnapshot(result) {
        return typeof result?.linked === 'boolean' && Array.isArray(result.slots) && result.slots.length === 8 &&
            result.slots.every(row => row && Number.isInteger(row.rev) && row.rev >= 0 && row.rev <= 2147483647 &&
                ['local', 'pending', 'synced', 'conflict'].includes(row.state) && validDeskAlarmValue(row.value) &&
                (row.state !== 'conflict' || validDeskAlarmValue(row.server)));
    }

    async function readDeskKeys() {
        deskKeys = (await call('deskAlarmKeys')).filter(entry => /^WA[A-F0-9]{6}$/.test(entry.name));
        if (!deskKeys.some(entry => entry.name === deskAlarmName)) deskAlarmName = deskKeys[0]?.name;
    }

    async function saveNearbyName(name, nickname) {
        if (!nickname && !state.nearbyNames?.[name]) return;
        await persist(next => {
            if (nickname) (next.nearbyNames ??= {})[name] = nickname;
            else delete next.nearbyNames[name];
        });
    }

    async function deskAlarmCommand(command) {
        const progress = app.querySelector('[data-desk-alarm-progress]');
        const saving = app.querySelector('form button[type="submit"]');
        const originalLabel = saving?.textContent;
        if (saving) saving.textContent = t('正在連線裝置…');
        if (progress) progress.hidden = false;
        let result;
        try { result = await call('deskAlarm', { name: deskAlarmName, command }); }
        finally {
            if (progress) progress.hidden = true;
            if (saving) saving.textContent = originalLabel;
        }
        if (command.op === 'unlink' && result?.status === 'ok') {
            const removed = deskAlarmName;
            deskAlarmConfirm = deskAlarmSnapshot = null;
            deskAlarmName = null;
            await readDeskKeys();
            await saveNearbyName(removed, '');
            notice = t('裝置已解除這支手機的授權。');
            return;
        }
        const snapshotValid = validDeskAlarmSnapshot(result);
        if (snapshotValid) deskAlarmSnapshot = result;
        if (result?.status === 'stale' || result?.status === 'conflict') {
            if (!snapshotValid) deskAlarmSnapshot = null;
            if ((command.op === 'set' && deskAlarmEdit) || deskAlarmEdit?.review) {
                if (command.op === 'set') deskAlarmEdit.review = command;
                notice = t('裝置資料已變更。請核對後選擇重套或取消。');
            } else {
                deskAlarmEdit = null;
                notice = t('裝置資料已變更。請核對清單再操作。');
            }
            return;
        }
        if (result?.status !== 'ok' || !snapshotValid) {
            throw new Error(t(result?.status === 'storage' ? '裝置無法儲存變更。' : '裝置未接受這項操作。'));
        }
        if (command.op === 'list' && deskKeys.some(entry => entry.name === deskAlarmName && entry.pending))
            await readDeskKeys();
        if (command.op === 'set' && !M.equal(result.slots[command.slot].value, command.value))
            throw new Error(t('請重新讀取裝置，確認是否已儲存。'));
        if (command.op === 'set' && command.skipHolidays !== undefined &&
            !!result.slots[command.slot].skipHolidays !== command.skipHolidays)
            throw new Error(t('請重新讀取裝置，確認是否已儲存。'));
        if (command.op === 'set' || !deskAlarmEdit?.review) deskAlarmEdit = null;
        return true;
    }

    async function deskAlarmAction(task, value) {
        switch (task) {
        case 'desk-alarm-home':
            if (onDesk()) return;
            tool = 'desk-alarms';
            deskAlarmEdit = deskAlarmConfirm = deskAlarmSnapshot = null;
            window.scrollTo(0, 0);
            draw();
            if (pairedClocks().length === 1) {
                deskAlarmName = pairedClocks()[0].name;
                await deskAlarmCommand({ op: 'list' });
            }
            break;
        case 'desk-alarm-toggle': {
            const slot = Number(value), row = deskAlarmSnapshot?.slots[slot];
            if (row?.value && row.state !== 'conflict') await deskAlarmCommand({
                op: 'set', slot, rev: row.rev, value: { ...row.value, enabled: !row.value.enabled }
            });
            break;
        }
        case 'desk-alarm-open':
            tool = 'desk-alarms';
            deskAlarmEdit = deskAlarmConfirm = deskAlarmSnapshot = null;
            await readDeskKeys();
            break;
        case 'desk-alarm-close':
            tool = deskAlarmEdit = deskAlarmConfirm = deskAlarmSnapshot = null;
            break;
        case 'desk-alarm-pair': {
            const before = new Set(deskKeys.map(entry => entry.name));
            let scanCode;
            try { await call('scanDeskSettings', { mode: 'alarmAccess' }); }
            catch (error) { scanCode = error.code || 'desk_scan_unavailable'; }
            await readDeskKeys();
            const pending = deskKeys.find(entry => entry.pending && !before.has(entry.name));
            if (pending) {
                deskAlarmName = pending.name;
                deskAlarmSnapshot = deskAlarmConfirm = null;
            }
            if (scanCode && scanCode !== 'desk_scan_cancelled') {
                notice = scanCode === 'desk_portal_failed' ? t('請先查看裝置是否收到設定，再決定是否重試。') :
                    scanCode === 'desk_scan_unavailable' ? t('請允許相機與藍牙權限，並在 RLCD 開啟「用手機藍牙設定」。') :
                    message(scanCode);
            }
            break;
        }
        case 'desk-alarm-select':
            if (!deskKeys.some(entry => entry.name === value)) return;
            deskAlarmName = value;
            deskAlarmSnapshot = deskAlarmConfirm = null;
            if (onDesk() && pairedClocks().some(entry => entry.name === value)) {
                draw();
                await deskAlarmCommand({ op: 'list' });
            }
            break;
        case 'desk-alarm-list': await deskAlarmCommand({ op: 'list' }); break;
        case 'desk-alarm-edit': {
            const slot = Number(value), row = deskAlarmSnapshot?.slots[slot];
            if (row && row.state !== 'conflict') {
                deskAlarmEdit = { slot, rev: row.rev, remove: false };
                window.scrollTo(0, 0);
            }
            break;
        }
        case 'desk-alarm-cancel-edit': deskAlarmEdit = null; break;
        case 'desk-alarm-reapply': {
            const draft = deskAlarmEdit;
            const row = draft && deskAlarmSnapshot?.slots[draft.slot];
            if (draft?.review && row && row.state !== 'conflict') {
                const saved = await deskAlarmCommand({ ...draft.review, rev: row.rev });
                if (saved && draft.copy) await copyToPhone(draft.copy);
            }
            break;
        }
        case 'desk-alarm-confirm-delete': deskAlarmEdit.remove = true; break;
        case 'desk-alarm-keep': deskAlarmEdit.remove = false; break;
        case 'desk-alarm-delete':
            await deskAlarmCommand({ op: 'set', slot: deskAlarmEdit.slot, rev: deskAlarmEdit.rev, value: null });
            break;
        case 'desk-alarm-resolve-local':
        case 'desk-alarm-resolve-server': {
            const slot = Number(value), row = deskAlarmSnapshot?.slots[slot];
            if (row?.state === 'conflict') await deskAlarmCommand({
                op: 'resolve', slot, rev: row.rev, use: task === 'desk-alarm-resolve-local' ? 'local' : 'server'
            });
            break;
        }
        case 'desk-alarm-confirm': deskAlarmConfirm = value; break;
        case 'desk-alarm-cancel': deskAlarmConfirm = null; break;
        case 'desk-alarm-unlink': await deskAlarmCommand({ op: 'unlink' }); break;
        case 'desk-alarm-forget': {
            const removed = deskAlarmName;
            await call('deskAlarmForget', { name: removed });
            deskAlarmName = deskAlarmConfirm = deskAlarmSnapshot = null;
            await readDeskKeys();
            await saveNearbyName(removed, '');
            break;
        }
        }
    }

    async function saveDeskAlarm(data) {
        const value = { name: data.get('name').trim(), time: readTime(data), enabled: data.has('enabled'),
            days: data.getAll('days').reduce((mask, day) => mask | deskDayMask(Number(day)), 0), tone: Number(data.get('tone')) };
        if (!value.days) throw new Error(t('請至少選擇一個響鈴日。'));
        if (!validDeskAlarmValue(value)) throw new Error(t('請輸入有效時間，名稱最多 48 位元組且不可含控制字元。'));
        const filter = data.has('skipHolidays');
        const days = data.getAll('days').map(Number);
        if (value.enabled) validateFilter(filter, days, value.time, true);
        const copy = data.has('copyPhone') && !deskAlarmSnapshot.slots[deskAlarmEdit.slot].value;
        const draft = deskAlarmEdit;
        draft.copy = copy ? { ...newAlarm(), phone: true, name: value.name,
            time: value.time, days, enabled: value.enabled, skipHolidays: filter } : null;
        const saved = await deskAlarmCommand({ op: 'set', slot: draft.slot, rev: draft.rev, value,
            ...(deskAlarmSnapshot.workdaysEnd ? { skipHolidays: filter } : {}) });
        if (saved && draft.copy) await copyToPhone(draft.copy);
    }

    function validateFilter(enabled, days, time, taipei) {
        if (!enabled) return;
        if (!days.length) throw new Error(t('假日不響需要重複日期，請選擇星期。'));
        const next = taipei ? M.nextTaipei({ time, rule: { weekdays: days }, skip_holidays: true }, new Date()) :
            M.nextLocal({ time, days, phone: true, enabled: true, skipHolidays: true });
        if (!next) throw new Error(t('沒有符合的日期，請調整星期或假日設定。'));
    }

    async function copyToPhone(alarm) {
        try {
            await keepAlarm(alarm, null, false);
            notice = alarm.enabled && (phone.permission !== 'ok' || phone.items?.[alarm.id] !== 'armed') ?
                t('裝置已儲存，手機尚未確認排程。請檢查手機鬧鐘權限。') : t('已分別儲存到手機和裝置。');
        } catch { notice = t('裝置已儲存，手機儲存失敗。請從手機新增。'); }
    }

    const memoAudiences = () => state.cache.targets.memo_audiences || [];
    const reminderRoute = (task = tool) => task === 'new-reminder' ? '/reminders' : '/devices/' + encode(deviceDetail.id) + '/reminders';
    const reminderDeadline = () => t(tool === 'new-reminder' ? '顯示到 {date} 當天結束（依管理端時區）。' :
        '顯示到 {date} 當天結束（依裝置時區）。', { date: reminderDate });

    function reminderForm() {
        const shared = tool === 'new-reminder';
        const canPublish = memoAudiences().includes('public');
        const recipients = shared ? '<label for="memo-audience">' + t('傳送對象') + '</label>' +
            '<select name="audience" id="memo-audience">' +
            '<option value="paired">' + t('所有已配對裝置') + '</option>' +
            '<option value="selected">' + t('指定群組或裝置') + '</option>' +
            (canPublish ? '<option value="public">' + t('所有畫面（公開廣播）') + '</option>' : '') + '</select>' +
            '<p class="meta" data-audience="paired">' + t('此帳號的所有已配對裝置，包括日後加入的裝置。') + '</p>' +
            (canPublish ? '<p class="danger" role="alert" data-audience="public" hidden>' +
                t('任何能開啟這台伺服器時鐘頁面的人都能看到，含未配對畫面及其他帳號的裝置。') + '</p>' : '') +
            '<fieldset class="targets" data-audience="selected" hidden disabled><legend>' + t('指定群組或裝置') +
            '</legend>' + (targetInputs({}, false, true) || t('目前沒有裝置')) + '</fieldset>' : '';
        return '<form class="desk-reminder" data-form="send-reminder">' + recipients +
            '<label for="desk-reminder-text">' + t('備忘內容') + '</label>' +
            '<textarea id="desk-reminder-text" name="text" maxlength="1000" rows="2" required>' +
            safe(reminderDraft) + '</textarea>' +
            '<p class="meta" data-deadline>' + safe(reminderDeadline()) + '</p>' +
            '<div class="actions"><button type="submit" class="primary">' + t('送出') + '</button>' +
            button(t('取消'), 'close-reminder') + '</div></form>';
    }

    function devicesView() {
        if (tool === 'nearby') return nearbyView();
        if (tool === 'desk-alarms') return deskAlarmsView();
        const localAlarms = button(t('裝置鬧鐘'), 'desk-alarm-open');
        const nearby = button(t('附近裝置'), 'nearby', 'wifi');
        if (!connected()) return '<div class="actions">' + localAlarms + '</div><div class="panel"><h2>' + t('連結 WebClock Server') + '</h2><p class="meta">' +
            (retentionMode() === 'paused' ? message('sync_paused') : t('連結後可管理裝置與群組。')) + '</p>' +
            button(t('前往設定'), 'screen', 'settings') + nearby + '</div>';
        if (tool === 'pair-desk') return deskPairingView();
        if (tool === 'new-reminder') return '<div class="panel"><h2>' + t('新增備忘') + '</h2>' + reminderForm() + '</div>';
        const availableGroups = state.cache.groups.filter(group => group.enabled === true);
        const cards = type => state.cache[type].map(item => {
            const selected = deviceDetail?.type === type && deviceDetail.id === item.id;
            const paired = type === 'devices';
            const groupName = paired && item.can_revoke ? item.group_name ||
                (item.group_id ? nameFor('groups', item.group_id) : t('未分組')) : '';
            const canSendReminder = paired && item.capabilities?.display !== false && state.cache.targets.desk_reminders === true &&
                item.can_revoke && item.group_enabled && item.enabled && !item.rejoin_required;
            const sendingReminder = selected && tool === 'send-reminder';
            const info = paired ? [networkFailures ? t('上次同步的資料') : item.online === true ? t('上線') : item.online === false ? t('離線') : t('尚未回報'),
                groupName, hardwareSummary(item.capabilities)].filter(Boolean).join(' · ')
                : t('{count} 台裝置', { count: state.cache.devices.filter(d => d.group_id === item.id).length });
            return '<article class="panel"><h2>' + safe(item.name || item.id) + '</h2><p class="meta">' + safe(info) + '</p>' +
                (sendingReminder ? reminderForm() :
                    selected ? '<div class="actions">' + (item.revision ? button(t('改名'), 'rename', '') : '') +
                    (canSendReminder ? button(t('送出備忘'), 'send-reminder') : '') +
                    (paired && item.reported ? button(t('要求同步'), 'device-sync') : '') + '</div>' +
                    (paired && delivery[item.id] ? '<p class="meta">' + safe(delivery[item.id]) + '</p>' : '') +
                    (paired && item.can_revoke && item.revision && !item.rejoin_required ?
                        '<form data-form="move" data-current-group="' + safe(item.group_id) + '"><label>' +
                        t('所屬群組') + '<select name="group_id" aria-label="' + t('所屬群組') + '"><option value=""' +
                        (item.group_id === null ? ' selected' : '') + '>' + t('未分組') + '</option>' +
                        availableGroups.map(g => '<option value="' + safe(g.id) + '"' +
                            (item.group_id === g.id ? ' selected' : '') + '>' + safe(g.name) + '</option>').join('') +
                        (item.group_id && !availableGroups.some(group => group.id === item.group_id) ?
                            '<option value="' + safe(item.group_id) + '" selected disabled>' +
                            safe(groupName) + ' · ' + t('目前群組不可用') + '</option>' : '') +
                        '</select></label><button class="link" type="submit" disabled>' + t('移動群組') + '</button></form>' : '') +
                    (tool === 'rename' ? '<form data-form="rename"><label>' + t('新名稱') + '<input name="name" required maxlength="60" value="' +
                        safe(item.name) + '"></label><button class="link" type="submit">' + t('儲存名稱') + '</button></form>' : '') :
                    button(t('查看'), 'device', type + ':' + item.id)) + '</article>';
        }).join('');
        return (networkFailures ? '<p class="meta">' + t('連線恢復後會自動同步。') + '</p>' : '') +
            '<div class="actions">' + localAlarms + button(t('新增裝置'), 'pair-desk') +
            (memoAudiences().includes('paired') ? button(t('新增備忘'), 'new-reminder') : '') + button(t('重新整理'), 'refresh') +
            button(t('新增群組'), 'new-group') + (networkFailures ? nearby : '') + '</div>' +
            (tool === 'new-group' ? '<form class="panel" data-form="group"><label>' + t('群組名稱') + '<input name="name" required maxlength="60"></label>' +
                '<button class="primary" type="submit">' + t('建立群組') + '</button></form>' : '') +
            '<h2 class="section-title">' + t('裝置清單') + '</h2>' + (cards('devices') || '<p class="empty">' + t('目前沒有裝置') + '</p>') +
            (networkFailures ? '' : nearby) +
            '<h2 class="section-title">' + t('群組') + '</h2>' + (cards('groups') || '<p class="empty">' + t('目前沒有群組') + '</p>');
    }

    function deskPairingView() {
        const available = deskPairing?.client === state.profile.client && deskPairing.expires > Date.now();
        const back = button(t('返回裝置管理'), 'close-desk-pair');
        if (state.cache.targets.desk_pairing !== true) {
            const status = refreshWork ? t('正在讀取裝置…') : t('請更新 WebClock Server 以使用手機配對。');
            return '<div data-pairing-support>' + (!refreshWork && (syncNotice || networkFailures) ? button(t('重新整理'), 'refresh') :
                '<p>' + status + '</p>') + back + '</div>';
        }
        const heading = '<h2>' + t('新增裝置') + '</h2>';
        const scanHint = t('在 RLCD 開啟「用手機藍牙設定」，或在 EE04 開啟「手機設定 (BLE)」再掃碼。已連上 Wi-Fi 的舊版裝置可選「手機 App 配對」。');
        const canIssueCode = state.cache.targets.device_pairing_code === true;
        if (available) {
            const panel = '<section class="panel">' + heading;
            const actions = button(t(canIssueCode ? '換用配對碼' : '重新輸入配對碼'), 'reset-desk-pair') + back;
            if (deskPairManual && !state.profile.local_https) return panel + '<ol class="desk-pair-steps"><li>' +
                button(t('複製配對資料'), 'copy-desk-pair') + '</li><li>' +
                t('在 RLCD 選「手動配對」。EE04 選「手機配對」。') + '</li><li>' +
                t('加入裝置顯示的 Wi-Fi。若手機詢問是否保持連線，請選擇保持連線。') +
                '</li><li><a class="link" href="' + deskSetup + '">' + t('開啟配對頁') + '</a><p class="meta">' +
                t('若裝置顯示不同網址，請在手機瀏覽器輸入裝置上的網址。') + '</p></li><li>' +
                t('貼上資料並送出。') + '</li><li>' +
                t('在裝置核對伺服器網址。RLCD 按右鍵，EE04 按中鍵確認。') + '</li></ol>' + actions + '</section>';
            return panel + '<p>' +
                (deskPairing.sent ? t('已送到裝置。請在裝置核對伺服器網址並確認，再返回裝置清單查看。') : scanHint) + '</p><form data-form="rescan-desk-pair">' +
                (deskPairing.withWifi ? wifiFields() + button(t('沿用裝置的 Wi-Fi'), 'use-desk-wifi') : wifiFields(true)) +
                '<button type="submit" class="' + (deskPairing.sent ? 'link' : 'primary') + '">' +
                t(deskPairing.sent ? '重新掃描' : '掃描裝置 QR Code') + '</button></form>' +
                (state.profile.local_https ? '<p class="meta">' + t('無法掃碼時，可用電腦透過 USB 配對。') + '</p>' :
                    button(t('使用瀏覽器配對'), 'manual-desk-pair')) + actions + '</section>';
        }
        if (deskInviteToReplace) return '<section class="panel"><p>' + t('關閉目前的配對碼並建立新的配對碼？') +
            '</p>' + button(t('更換配對碼'), 'replace-desk-invite') + button(t('取消'), 'keep-desk-invite') + '</section>';
        return '<form class="panel" data-form="pair-desk">' + heading +
            (canIssueCode ? '' : '<p class="meta">' + t('請在 WebClock Server 1.8.15 以上的「裝置管理 → 新增裝置」產生六碼配對碼。') + '</p>') +
            (existingDeskInvite || !canIssueCode ? '<label>' + t('配對碼') + '<input name="code" required maxlength="6" autocomplete="off" ' +
                'autocapitalize="characters" spellcheck="false" pattern="[A-HJ-KM-NP-Z2-9a-hj-km-np-z]{6}"></label>' : '') +
            '<p class="meta">' + t('配對完成後，可在裝置清單指派群組。') + '</p>' +
            '<p class="meta">' + scanHint + '</p>' + wifiFields(true) +
            '<p class="meta">' + t(state.profile.local_https ? '無法掃碼時，可用電腦透過 USB 配對。' :
                '畫面沒有 QR Code 時，可使用瀏覽器配對。') + '</p>' +
            '<button type="submit" class="primary">' + t('掃描裝置 QR Code') + '</button>' +
            (state.profile.local_https ? '' : '<button type="submit" name="manual" value="1" class="link">' +
                t('使用瀏覽器配對') + '</button>') +
            (canIssueCode ? (existingDeskInvite ? button(t('忘了配對碼'), 'check-desk-invite') :
                button(t('使用現有配對碼'), 'use-desk-invite')) : '') +
            back + '</form>';
    }

    function keepDeskInvite(code, expiresAt, revision, invite) {
        // An already deployed Server can validate a code even when its Mobile API cannot read the deadline.
        const localDeadline = Date.now() + 600_000;
        const expires = expiresAt === undefined ? localDeadline : Math.min(Date.parse(expiresAt), localDeadline);
        if (!/^[A-HJKM-NP-Z2-9]{6}$/.test(code) || !Number.isFinite(expires) || expires <= Date.now())
            throw new Error(t('配對碼無效或已到期。請重新開始。'));
        deskPairing = { client: state.profile.client, revision, expires, id: invite?.id, used: invite?.used,
            value: JSON.stringify({ url: state.profile.url, group: '', code }) };
    }

    async function issueDeskPairingCode() {
        try {
            const issued = await api('POST', deskPairingCodePath, { capacity: 1 });
            keepDeskInvite(issued.code, issued.expires_at, issued.revision, issued);
            return true;
        } catch (error) {
            if (error.code !== 'invite_is_active') throw error;
            notice = t('目前已有有效配對碼。請輸入原配對碼，或更換配對碼。');
            existingDeskInvite = true;
            return false;
        }
    }

    async function cancelDeskInvite() {
        const draft = deskPairing;
        if (!connected() || !draft?.revision || draft.client !== state.profile.client) return;
        try {
            await api('DELETE', deskPairingCodePath, null, draft.revision);
            if (deskPairing === draft) deskPairing = null;
        } catch (error) {
            if (deskPairing === draft && (error.status === 409 || error.status === 412 || error.status === 404))
                deskPairing = null;
        }
    }

    async function checkDeskEnrollment() {
        const draft = deskPairing;
        if (!draft?.id || !draft.submitted || !connected() || draft.client !== state.profile.client) return;
        let invite;
        try { ({ invite } = await api('GET', deskPairingCodePath)); }
        catch (error) {
            if (error.code === 'network' && draft.uncertain) return;
            throw error;
        }
        if (deskPairing !== draft || !connected() || draft.client !== state.profile.client || tool !== 'pair-desk') return;
        if (invite?.id === draft.id && invite.used > draft.used) {
            deskPairing = null;
            tool = null;
            notice = t('伺服器已接受配對碼，請查看裝置的連線狀態。');
            void sync(true);
        } else if (invite?.id !== draft.id || invite.status !== 'active') {
            deskPairing = null;
            notice = t('配對碼無效或已到期。請重新開始。');
        }
    }

    async function scanDeskPairing(wifi) {
        if (!connected() || !deskPairing || deskPairing.client !== state.profile.client || deskPairing.expires <= Date.now()) {
            deskPairing = null;
            notice = t('配對碼無效或已到期。請重新開始。');
            return;
        }
        await checkDeskEnrollment();
        if (!deskPairing) return;
        try {
            deskPairing.submitted = true;
            deskPairing.withWifi = !!wifi.ssid;
            await call('scanDeskPairing', { value: deskPairing.value, expires: deskPairing.expires, scope: state.profile, ...wifi });
            deskPairing.revision = null;
            deskPairing.sent = true;
            deskPairing.uncertain = false;
            deskPairManual = false;
        } catch (error) {
            if (['desk_scan_cancelled', 'desk_scan_unavailable', 'desk_hotspot_failed', 'desk_ble_unavailable'].includes(error.code))
                await cancelDeskInvite();
            else if (deskPairing) {
                deskPairing.revision = null;
                deskPairing.uncertain = error.code === 'desk_portal_failed';
            }
            if (error.code === 'desk_invite_expired') deskPairing = null;
            if (error.code !== 'desk_scan_cancelled') notice = message(error.code);
        }
    }
    const hasPendingChanges = () => state.alarms.some(item => outstanding(item) || item.remote?.issue);
    function settingsView() {
        const discard = hasPendingChanges() ? '<p>' + t('移除連結會捨棄這支手機尚未同步的變更。') + '</p>' : '';
        const mode = retentionMode();
        const serverPaused = mode === 'paused' || mode === 'revoked' || !!retentionSignal || state.retentionChallenge || state.retention?.state === 'paused';
        return '<div class="panel"><h2>WebClock Server</h2><p class="meta">' +
            (connected() ? safe(state.profile.url) : state.profile ? safe(state.profile.url) + ' · ' +
                (mode === 'paused' ? message('sync_paused') : mode === 'revoked' ? message('sync_revoked') : mode === 'blocked'
                    ? message('sync_unavailable') : t('連結已暫停。手機鬧鐘可獨立使用。')) : t('未連結。手機鬧鐘可獨立使用。')) +
            '</p>' + (connected() ? '<div class="actions">' + button(t('暫停連結'), 'pause') +
                button(t('重新授權'), 'show-link') + '</div>' : state.profile && mode !== 'revoked' ? button(t('移除連結'), 'confirm-unlink') : '') +
            (tool === 'unlink-failed' ? '<div class="notice"><p>' +
                t('未能確認伺服器已撤銷授權。僅清除此手機後，請在伺服器的程式存取頁撤銷舊憑證。') +
                '</p>' + discard + button(t('重試'), 'unlink') + button(t('僅清除此手機'), 'unlink-local', '', 'link danger') +
                button(t('取消'), 'cancel-unlink') + '</div>' : '') +
            (tool === 'confirm-unlink' ? '<div class="notice"><p>' + t('手機鬧鐘及已寫入伺服器的鬧鐘都會保留。') + '</p>' + discard +
                '<div class="actions">' + button(t('移除這個伺服器連結'), 'unlink', '', 'link danger') +
                button(t('取消'), 'cancel-unlink') + '</div></div>' : '') +
            (!serverPaused && (!connected() || tool === 'show-link') ? '<form data-form="link">' +
                '<label>' + t('伺服器網址') + '<input name="url" type="url" placeholder="https://clock.example.com" required value="' +
                safe(state.profile?.url || localServer?.url) + '"' + (state.profile || localServer ? ' readonly' : '') + '></label>' +
                (state.profile ? '' : localServer ? button(t('清除掃碼的伺服器'), 'clear-local-server') :
                    button(t('掃描伺服器 QR Code'), 'scan-local-server') + '<p class="meta">' +
                    t('請掃描可信任的 HTTPS 管理頁「新增裝置 → 連結手機 App」或安裝主機上的 pairing.html。') + '</p>') +
                '<label>' + t('帳號') + '<input name="username" autocomplete="username"></label><label>' + t('密碼') + '<input name="password" type="password" autocomplete="current-password"></label>' +
                '<p class="meta">' + t('自用模式可留空帳號與密碼。') + '</p><button type="submit" class="primary">' + t('連結伺服器') + '</button></form>' +
                '<div class="server-download"><div><p class="meta">' + t('還沒有管理伺服器？請從 GitHub 安裝 WebClock Server 1.8.2 以上版本。') + '</p>' +
                '<a class="link" href="' + serverDownloads + '">' + t('前往 GitHub 下載') + '</a>' +
                '<a class="link" href="' + serverSource + '">' + t('原始碼安裝') + '</a></div>' +
                '<img src="server-download.png" width="123" height="123" alt="' + t('WebClock Server 下載頁 QR Code') + '"></div>' : '') + '</div>' +
            (connected() ? '<form class="panel targets" data-form="defaults"><h2>' + t('新鬧鐘的預設響鈴位置') + '</h2>' +
                targetInputs(defaults(), true) + '<button class="link" type="submit">' + t('儲存預設') + '</button></form>' : '') +
            '<div class="panel"><h2>' + t('手機鬧鐘權限') + '</h2>' + button(t('檢查系統權限'), 'permission') + '</div>';
    }

    function toolStamp() {
        if (!clockAnchor) return { wall: Date.now(), mono: 0, boot: '' };
        return { ...clockAnchor.stamp, wall: Date.now(), mono: clockAnchor.stamp.mono + performance.now() - clockAnchor.at };
    }
    async function refreshClock() {
        const stamp = await call('clock');
        if (!stamp || !Number.isFinite(stamp.mono) || !Number.isFinite(stamp.wall) || typeof stamp.boot !== 'string') {
            throw new Error(t('無法讀取系統時鐘，請再試一次。'));
        }
        clockAnchor = { stamp, at: performance.now() };
        return stamp;
    }
    function editTools(edit, arm = false) {
        return persist(next => { edit(next.tools ??= {}); }, arm);
    }
    const selectedCities = () => state.tools?.cities ?? T.initialCities;
    const currentWatch = () => state.tools?.watch ?? T.newWatch();

    function cityMatches() {
        return T.findCities(cityQuery || '', selectedCities(), locale).map(([zone]) =>
            '<li>' + button(safe(T.cityName(zone, locale)) + '<span class="meta">' + safe(zone) + '</span>', 'city-save', zone) + '</li>').join('') ||
            '<li class="empty">' + t('找不到符合的城市。') + '</li>';
    }
    function worldView() {
        if (cityQuery !== null) {
            return '<div class="city-picker panel"><label>' + t('搜尋城市') + '<input type="search" data-city-query value="' + safe(cityQuery) +
                '" placeholder="' + t('城市或時區') + '" autocomplete="off"></label>' + button(t('取消'), 'city-close') +
                '<ul class="city-results" data-city-results>' + cityMatches() + '</ul></div>';
        }
        const current = new Date();
        return '<div class="list">' + (selectedCities().map(zone => {
            const display = T.cityTime(zone, current, locale);
            const name = T.cityName(zone, locale);
            return '<article class="panel world-row"><div><h2>' + safe(name) + '</h2><p class="meta" data-world-day="' +
                zone + '">' + display.day + ' · ' + display.date + '</p></div><time data-world-time="' + zone + '">' + display.time +
                '</time><button type="button" class="link world-remove" data-task="city-remove" data-value="' + zone +
                '" aria-label="' + safe(t('移除 {name}', { name })) + '">' + t('移除') + '</button></article>';
        }).join('') || '<p class="empty">' + t('點選「新增城市」查看當地時間。') + '</p>') + '</div>';
    }

    function watchView() {
        const current = currentWatch();
        const hasRun = current.spent > 0 || current.laps.length > 0;
        const controls = current.start ? button(t('分圈'), 'watch-lap', '', 'secondary') + button(t('停止'), 'watch-pause', '', 'primary') :
            (hasRun ? button(t('重設'), 'watch-reset', '', 'secondary') : '') + button(hasRun ? t('繼續') : t('開始'), 'watch-start', '', 'primary');
        const times = current.laps.map((total, index) => '<tr><td>' + (index + 1) + '</td><td>' +
            T.formatWatch(total - (current.laps[index - 1] ?? 0)) + '</td><td>' + T.formatWatch(total) + '</td></tr>').reverse();
        return '<section class="watch-face"><time data-watch-time aria-label="' + t('碼錶經過時間') + '">' +
            T.formatWatch(T.watchTime(current, toolStamp())) + '</time><div class="time-actions">' + controls + '</div></section>' +
            (times.length ? '<div class="panel laps"><table><thead><tr><th scope="col">' + t('圈次') + '</th><th scope="col">' + t('分圈') + '</th><th scope="col">' + t('累計') + '</th></tr></thead>' +
                '<tbody>' + times.join('') + '</tbody></table></div>' : '');
    }

    const timerState = () => state.tools?.timer;
    const presets = () => T.timerPresets(state.tools?.timerPresets);
    const timerDraftDuration = () => timerDraft ?? state.tools?.lastTimer ?? 300000;
    const timerUnits = [['hours', '時', '小時', 99], ['minutes', '分', '分鐘', 59], ['seconds', '秒', '秒鐘', 59]];
    const inputDuration = data => T.timerDuration(...timerUnits.map(([key]) => Number(data.get(key))));

    function timerFields(durationMs) {
        const parts = T.formatTimer(durationMs).split(':');
        return '<div class="timer-fields" role="group" aria-label="' + t('倒數時間') + '">' + timerUnits.map(([name, label, hint, max], index) =>
            '<label><input name="' + name + '" type="number" aria-label="' + t(hint) + '" inputmode="numeric" min="0" max="' + max +
            '" step="1" required value="' + parts[index] + '"><span aria-hidden="true">' + t(label) + '</span></label>').join('<span class="timer-colon" aria-hidden="true">:</span>') + '</div>';
    }

    function presetView() {
        if (presetEditor) {
            const heading = presetEditor.id ? t('編輯常用時間') : t('新增常用時間');
            return '<form class="timer-preset-editor" data-form="timer-preset" aria-labelledby="preset-title">' +
                '<h2 id="preset-title">' + heading + '</h2><label class="preset-name">' + t('名稱') + '<input name="preset-name" maxlength="40" ' +
                'placeholder="' + t('例如 煮咖啡') + '" value="' + safe(presetEditor.name) + '"></label>' + timerFields(presetEditor.durationMs) +
                '<div class="timer-controls">' + button(t('取消'), 'timer-preset-close', '', 'secondary') +
                '<button class="primary" type="submit">' + t('儲存') + '</button></div>' + (presetEditor.id ?
                    '<details class="preset-delete"><summary>' + t('刪除這筆') + '</summary>' + button(t('確認刪除'), 'timer-preset-delete', presetEditor.id, 'link danger') + '</details>' : '') + '</form>';
        }
        const items = presets();
        const rows = items.map((item, index) => {
            const time = T.formatTimer(item.durationMs);
            const title = item.name || time;
            return '<li class="preset-row" data-preset-id="' + safe(item.id) + '"><button type="button" class="preset-handle" data-preset-handle' +
                (items.length < 2 ? ' disabled' : '') + ' aria-keyshortcuts="ArrowUp ArrowDown" aria-label="' +
                safe(t('排序 {name}，第 {index} 筆，共 {count} 筆，可拖曳或按上下方向鍵', { name: title, index: index + 1, count: items.length })) +
                '"><span aria-hidden="true"></span></button>' +
                '<button type="button" class="preset-choice" data-task="timer-preset" data-value="' + safe(item.id) +
                '" aria-pressed="' + (item.id === selectedPresetId) + '"><span>' + safe(title) + '</span>' +
                (item.name ? '<time>' + time + '</time>' : '') + '</button><button type="button" class="link preset-edit" data-task="timer-preset-edit" data-value="' +
                safe(item.id) + '" aria-label="' + safe(t('編輯 {name}', { name: title })) + '">' + t('編輯') + '</button></li>';
        });
        return '<section class="timer-presets" aria-labelledby="preset-title"><div class="preset-heading"><h2 id="preset-title">' + t('常用時間') + '</h2>' +
            button(t('＋ 新增'), 'timer-preset-add') + '</div>' + (rows.length ? '<ul>' + rows.join('') + '</ul>' : '') + '</section>';
    }

    const timerStopped = timer => phone.timer === 'stopped' && phone.timerId === timer.run?.id;
    const remainingTime = timer => timerStopped(timer) ? 0 : T.timerLeft(timer, toolStamp());
    const timerPhase = (timer, left) => left <= 0 ? 'done' : timer.run ? 'running' : 'paused';
    function timerView() {
        const cancelFailed = Object.values(phone.items || {}).includes('cancel_failed') || phone.timer === 'cancel_failed';
        const cancellation = cancelFailed ? '<p class="notice" role="status">' + t('有系統排程尚未取消，請重新開啟 App 或檢查權限。') + '</p>' : '';
        const timer = timerState();
        if (!timer) {
            return '<div class="timer-page">' + cancellation + (presetEditor ? '' :
                '<form data-form="timer" class="timer-setup">' + timerFields(timerDraftDuration()) +
                '<button type="submit" class="primary">' + t('開始') + '</button></form>') + presetView() + '</div>';
        }
        const left = remainingTime(timer);
        const phase = timerPhase(timer, left);
        const controls = button(phase === 'done' ? t('重設') : t('取消'), 'timer-reset', '', 'secondary') +
            button(({ running: t('暫停'), paused: t('繼續'), done: t('再一次') })[phase], 'timer-' + phase, '', 'primary');
        const alert = phase === 'running' && (phone.permission !== 'ok' || phone.timer !== 'armed');
        const missed = phase === 'done' && !timerStopped(timer) && phone.timer === 'failed';
        return '<section class="timer-page timer-face" data-timer-phase="' + phase + '"><div class="timer-readout">' +
            '<p class="meta" role="status">' + (timerStopped(timer) ? t('已停止') : ({ running: t('正在倒數'), paused: t('已暫停'), done: t('計時結束') })[phase]) +
            (timer.label ? ' · ' + safe(timer.label) : '') + '</p><time data-timer-time aria-label="' + t('剩餘時間') + '">' + T.formatTimer(left) +
            '</time></div><progress class="timer-progress" aria-label="' + t('剩餘倒數進度') + '" max="' + timer.durationMs + '" value="' + left + '"></progress>' +
            '<div class="timer-controls">' + controls + '</div>' + cancellation +
            (alert ? '<div class="notice" role="status">' + (({ required: t('請允許鬧鐘權限以啟用背景響鈴。'),
                notification: t('請開啟通知權限，以在鎖定畫面看到計時通知。'), fullscreen: t('可開啟全螢幕通知，以在鎖定畫面顯示計時結果。')
            })[phone.permission] || t('系統還沒排程背景響鈴。')) + button(t('檢查權限'), 'permission') + '</div>' : '') +
            (missed ? '<p class="notice" role="status">' + t('這次倒數未啟用系統響鈴。') + '</p>' : '') + '</section>';
    }

    function tickTools() {
        clearTimeout(clockTick);
        if (document.hidden || !state || editor) return;
        if (screen === 'world' && cityQuery === null) {
            const now = new Date();
            const entries = new Map(selectedCities().map(zone => [zone, T.cityTime(zone, now, locale)]));
            app.querySelectorAll('[data-world-time]').forEach(node => { node.textContent = entries.get(node.dataset.worldTime).time; });
            app.querySelectorAll('[data-world-day]').forEach(node => {
                const shown = entries.get(node.dataset.worldDay);
                node.textContent = shown.day + ' · ' + shown.date;
            });
            clockTick = setTimeout(tickTools, 1000);
        } else if (screen === 'watch' && currentWatch().start) {
            const display = app.querySelector('[data-watch-time]');
            if (display) display.textContent = T.formatWatch(T.watchTime(currentWatch(), toolStamp()));
            clockTick = setTimeout(tickTools, 40);
        } else if (screen === 'timer' && timerState()) {
            const timer = timerState();
            const face = app.querySelector('[data-timer-phase]');
            if (!face) return;
            const left = remainingTime(timer);
            const phase = timerPhase(timer, left);
            if (!busy && face.dataset.timerPhase !== phase) { draw(); return; }
            face.querySelector('.timer-progress').value = left;
            face.querySelector('[data-timer-time]').textContent = T.formatTimer(left);
            if (phase === 'running' || busy) clockTick = setTimeout(tickTools, 200);
        }
    }

    function draw() {
        if (!state) return;
        const views = { alarms: alarmsView, world: worldView, watch: watchView, timer: timerView, devices: devicesView, settings: settingsView };
        const mode = retentionMode();
        const serverNotice = tool === 'desk-alarms' ? '' : syncNotice || (mode === 'paused' && screen === 'alarms' ? message('sync_paused') :
            mode === 'revoked' && screen !== 'settings' ? message('sync_revoked') :
            mode === 'blocked' && ['alarms', 'devices'].includes(screen) ? message('sync_unavailable') : '');
        const manage = ['devices', 'settings'].map(key => '<button type="button" class="link" data-task="screen" data-value="' + key +
            '"' + (screen === key ? ' aria-current="page"' : '') + '>' + t(labels[key][1]) + '</button>').join('');
        const base = () => '<header class="app-head"><div class="app-bar"><div class="brand"><img src="icon.png" alt="">WebClock</div>' +
            '<div class="app-manage">' + manage + '</div></div><div class="app-bar app-title"><h1>' + t(labels[screen][1]) + '</h1>' +
            (onDesk() ? '' : screen === 'alarms' ? '<button type="button" class="add" data-task="edit" aria-label="' + t('新增鬧鐘') + '">＋<span> ' + t('新增') + '</span></button>' :
                screen === 'world' && cityQuery === null ? button('＋<span> ' + t('新增城市') + '</span>', 'city-open', '', 'link city-add') : '') + '</div>' +
            '</header><section class="content">' + (notice || serverNotice ?
                '<p class="notice" role="status">' + safe(notice || serverNotice) + '</p>' : '') +
            views[screen]() + '</section><nav aria-label="' + t('主要導覽') + '">' +
            Object.entries(tabs).map(([key, [icon, label]]) =>
                '<button type="button" data-task="screen" data-value="' + key + '"' + (key === screen ? ' aria-current="page"' : '') +
                '><span aria-hidden="true">' + icon + '</span>' + t(label) + '</button>').join('') + '</nav>';
        if (onDesk() && deskAlarmEdit) {
            app.innerHTML = '<section class="content desk-sheet">' + (notice ? '<p class="notice" role="status">' +
                safe(notice) + '</p>' : '') + deskAlarmsView() + '</section>';
        } else if (!editor) app.innerHTML = base();
        else if (ios) app.innerHTML = '<div class="behind" inert>' + base() + '</div><div class="shade" aria-hidden="true"></div>' + editView();
        else app.innerHTML = editView();
        updateRepeat(app.querySelector('form[data-form="alarm"],form[data-form="desk-alarm"]'));
        if (focus) app.querySelector(focus)?.focus({ preventScroll: true });
        focus = '';
        tickTools();
    }
    function drawIfIdle() {
        const waitingForPairingSupport = tool === 'pair-desk' && app.querySelector('[data-pairing-support]');
        if (!busy && !editor && (!tool || waitingForPairingSupport) && !presetEditor && !presetDrag &&
            cityQuery === null && !app.contains(document.activeElement?.form)) draw();
    }

    function editDraft(form) {
        const data = new FormData(form);
        const alarm = editor.alarm;
        const original = editor.original;
        const advanced = alarm.advanced;
        if (!advanced) {
            const time = readTime(data);
            alarm.skipHolidays = data.has('skipHolidays');
            const chosenDays = data.getAll('days').map(Number);
            if (alarm.time !== time || !M.equal(alarm.days, chosenDays)) delete alarm.skipDate;
            if (!chosenDays.length && (!alarm.date || alarm.time !== time || alarm.days.length)) alarm.date = M.dateAt(time);
            Object.assign(alarm, { time, days: chosenDays, date: chosenDays.length ? '' : alarm.date,
                sound: data.get('sound'), snooze: Number(data.get('snooze')), vibrate: !ios && data.has('vibrate') });
        }
        alarm.name = data.get('name').trim();
        const serverEdit = connected() && editor.serverEdit;
        if (serverEdit) alarm.phone = !advanced && data.has('phone');
        const minutes = data.get('ring_duration_minutes');
        const duration = minutes === null ? M.defaultRingMinutes : Number(minutes);
        const changedDuration = minutes !== null && duration !== Number(form.elements.ring_duration_minutes.defaultValue);
        if (!ios && alarm.phone && minutes !== null) alarm.ring_duration_minutes = duration;
        if (!serverEdit) {
            if (!alarm.phone) throw authorizationError('sync_unavailable');
            return;
        }
        const targets = selectedTargets(data);
        const untargeted = original.remote?.id && original.remote.desired && !hasTargets(original.remote.desired.targets);
        if (!alarm.phone && !hasTargets(targets) && !untargeted) throw new Error(t('請選擇至少一個響鈴位置。'));
        if (hasTargets(targets) || untargeted) {
            const previous = alarm.remote?.desired;
            let rule = previous?.rule;
            if (!advanced) {
                if (!previous || alarm.time !== original.time || !M.equal(alarm.days, original.days)) {
                    rule = alarm.days.length ? { weekdays: alarm.days } : { dates: [singleServerDate(alarm.time)] };
                }
            }
            const desired = { name: previous && alarm.name === original.name ? previous.name : alarmName(alarm),
                time: previous && alarm.time === original.time ? previous.time : alarm.time,
                rule, enabled: previous?.enabled ?? alarm.enabled, targets,
                skip_holidays: advanced ? !!previous?.skip_holidays : !!alarm.skipHolidays,
                skipped_occurrences: previous?.skipped_occurrences ?? [],
                ring_duration_minutes: supportsServerDuration() && (changedDuration || !previous) ? duration :
                    previous?.ring_duration_minutes ?? M.defaultRingMinutes };
            if (!alarm.remote) alarm.remote = { id: null, base: null, flight: null, issue: null, desired };
            else {
                alarm.remote.desired = desired;
                if (!['conflict', 'gone', 'token_changed', 'request_incomplete'].includes(alarm.remote.issue)) alarm.remote.issue = null;
            }
        } else if (alarm.remote) {
            if (!alarm.remote.id && !alarm.remote.flight) alarm.remote = null;
            else alarm.remote.desired = null;
        }
    }
    async function keepAlarm(alarm, original = null, serverEdit = connected()) {
        const scope = state.profile;
        await persist(next => {
            const index = next.alarms.findIndex(item => item.id === alarm.id);
            const stored = next.alarms[index];
            // The form was opened before a possible acknowledgement. Preserve its receipt and merge the edited intent.
            if (!serverEdit || !connected() || !sameScope(next.profile, scope)) {
                if (!alarm.phone) throw authorizationError('sync_unavailable');
                alarm.remote = stored?.remote || null;
            } else if (stored?.remote && alarm.remote) {
                let desired = alarm.remote.desired;
                if (original?.remote?.desired && desired && stored.remote.desired) {
                    desired = { ...stored.remote.desired, ...M.diff(original.remote.desired, desired) };
                    if (!ios && alarm.phone && supportsServerDuration()) {
                        alarm.ring_duration_minutes = desired.ring_duration_minutes ?? M.defaultRingMinutes;
                    }
                }
                const issue = original && stored.remote.issue === original.remote?.issue ? alarm.remote.issue : stored.remote.issue;
                alarm.remote = { ...stored.remote, desired, issue };
            }
            if (index < 0) next.alarms.push(alarm);
            else next.alarms[index] = alarm;
        }, true);
    }
    async function toggle(ref, on, skip = null, serverEdit = connected()) {
        const server = ref.startsWith('server:') ? serverRows().find(item => item.id === ref.slice(7)) : null;
        const original = server ? fromServer(server) : row(ref);
        if (!original) throw new Error(t('這筆鬧鐘已更新，請重新選擇。'));
        if (!serverEdit && !original.phone) throw authorizationError('sync_unavailable');
        const now = new Date();
        const plan = skipPlan(server || original, !!server, now);
        if (skip && (!plan || original.enabled || plan.localDate !== skip.localDate || plan.remoteAt !== skip.remoteAt)) {
            throw new Error(t('下一次響鈴時間已更新，請重新確認。'));
        }
        const alarm = M.clone(original);
        alarm.enabled = on;
        if (skip?.localDate) alarm.skipDate = skip.localDate;
        else delete alarm.skipDate;
        if (on && alarm.phone && !alarm.days.length && !M.nextLocal(alarm)) alarm.date = M.dateAt(alarm.time);
        if (serverEdit && alarm.remote?.desired) {
            alarm.remote.desired.enabled = on;
            const remote = alarm.remote.desired;
            if (skip?.remoteAt) {
                const minuteStart = Math.floor(now.getTime() / 60_000) * 60_000;
                remote.skipped_occurrences = [...new Set([...(remote.skipped_occurrences || [])
                    .filter(value => Date.parse(value) >= minuteStart), skip.remoteAt])].sort();
            } else if (on && plan?.remoteAt) {
                remote.skipped_occurrences = (remote.skipped_occurrences || [])
                    .filter(value => Date.parse(value) !== Date.parse(plan.remoteAt));
            }
            if (on && !server && remote.rule.dates?.length === 1 &&
                Date.parse(remote.rule.dates[0] + 'T' + remote.time + ':00+08:00') <= Date.now()) {
                remote.rule = { dates: [M.dateAt(remote.time, 'Asia/Taipei')] };
            }
            if (alarm.remote.issue === 'expired') alarm.remote.issue = null;
        }
        await keepAlarm(alarm, original, serverEdit);
        if (refreshWork) flushAfterRefresh = true;
        else void sync();
    }
    async function resolveIssue(task) {
        if (!connected() || !editor?.serverEdit) throw authorizationError('sync_unavailable');
        const reference = editor.alarm.id;
        await persist(next => {
            const alarm = row(reference, next);
            const remote = alarm?.remote;
            if (!remote) return;
            if (task === 'use-server') {
                remote.desired = M.clone(remote.base);
                remote.flight = null;
                if (alarm.deleted) {
                    next.alarms = next.alarms.filter(item => item.id !== reference);
                    return;
                }
            }
            if (remote.issue === 'gone') Object.assign(remote, { id: null, revision: null, base: null, flight: null });
            if (remote.issue === 'expired' && remote.desired) remote.desired.rule = { dates: [M.dateAt(remote.desired.time, 'Asia/Taipei')] };
            remote.issue = null;
        });
        editor = null;
        void sync();
    }

    async function recoverCreation(id) {
        if (!connected() || !editor?.serverEdit) throw authorizationError('sync_unavailable');
        const reference = editor.alarm.id;
        const latest = id ? await api('GET', '/alarms/' + encode(id)) : null;
        await persist(next => {
            const alarm = row(reference, next);
            const remote = alarm.remote;
            const attempted = remote.flight.body.schedule;
            if (latest) {
                if (!M.equal(M.shape(latest.schedule), M.shape(attempted)) || next.alarms.some(item => item.remote?.id === id)) {
                    throw new Error(t('這筆伺服器排程已變更或已經連結。'));
                }
                const adopted = M.adopt(latest.schedule, latest.revision);
                adopted.desired = remote.desired ? { ...adopted.base, ...M.diff(attempted, remote.desired) } : null;
                alarm.remote = adopted;
            } else if (remote.desired) {
                Object.assign(remote, { flight: null, issue: null });
            } else {
                next.alarms = next.alarms.filter(item => item.id !== reference);
            }
        });
        editor = null;
        void sync(true);
    }
    async function deleteAlarm() {
        const alarm = editor.alarm;
        if (!connected() || !editor.serverEdit) {
            if (!alarm.phone) throw authorizationError('sync_unavailable');
            await persist(next => {
                const stored = row(alarm.id, next);
                if (stored?.remote) stored.phone = false;
                else next.alarms = next.alarms.filter(item => item.id !== alarm.id);
            }, true);
            editor = null;
            return;
        }
        alarm.deleted = true;
        alarm.enabled = false;
        if (alarm.remote) {
            if (alarm.remote.id || alarm.remote.flight) alarm.remote.desired = null;
            else alarm.remote = null;
        }
        await keepAlarm(alarm);
        if (!alarm.remote) await persist(next => { next.alarms = next.alarms.filter(item => item.id !== alarm.id); });
        editor = null;
        void sync();
    }

    async function watchAction(action) {
        if (action === 'watch-reset') { await editTools(tools => { tools.watch = T.newWatch(); }); return; }
        const stamp = await refreshClock();
        await editTools(tools => {
            const watch = tools.watch ??= T.newWatch();
            if (action === 'watch-start' && !watch.start) watch.start = stamp;
            else if (action === 'watch-pause' && watch.start) {
                watch.spent = T.watchTime(watch, stamp);
                watch.start = null;
            } else if (action === 'watch-lap' && watch.start && watch.laps.length < 1000) {
                watch.laps.push(Math.max(watch.laps.at(-1) ?? 0, T.watchTime(watch, stamp)));
            }
        });
    }
    async function startTimer(durationMs, initial = durationMs, label = '') {
        const stamp = await refreshClock();
        const timer = { durationMs: initial, left: durationMs, label, run: T.newRun(durationMs, stamp, uuid()) };
        await editTools(tools => { tools.timer = timer; tools.lastTimer = initial; }, true);
    }

    async function presetAction(action, id) {
        const item = presets().find(preset => preset.id === id);
        if (action === 'timer-preset' && item) {
            timerDraft = item.durationMs;
            selectedPresetId = item.id;
            focus = '.timer-setup > button';
            window.scrollTo(0, 0);
        } else if (action === 'timer-preset-add' || (action === 'timer-preset-edit' && item)) {
            presetEditor = item ?? { id: null, name: '', durationMs: timerDraftDuration() };
            focus = '[name="preset-name"]';
        } else if (action === 'timer-preset-close') {
            presetEditor = null;
            focus = '[data-task="timer-preset-add"]';
        } else if (action === 'timer-preset-delete' && item && presetEditor?.id === id) {
            await editTools(tools => { tools.timerPresets = T.timerPresets(tools.timerPresets).filter(row => row.id !== id); });
            if (selectedPresetId === id) selectedPresetId = null;
            presetEditor = null;
            focus = '[data-task="timer-preset-add"]';
        }
    }

    async function timerAction(action) {
        const timer = timerState();
        if (!timer) return;
        if (action === 'timer-reset') {
            await editTools(tools => { tools.timer = null; }, true);
            timerDraft = null;
        } else if (action === 'timer-paused') await startTimer(timer.left, timer.durationMs, timer.label);
        else if (action === 'timer-done') await startTimer(timer.durationMs, timer.durationMs, timer.label);
        else if (action === 'timer-running') {
            const left = Math.ceil(T.timerLeft(timer, await refreshClock()));
            if (left > 0) await editTools(tools => { tools.timer = { ...timer, left, run: null }; }, true);
        }
    }

    async function activate(task, value, buttonElement) {
        if (task === 'screen') {
            screen = value;
            notice = '';
            editor = deviceDetail = tool = null;
            cityQuery = null;
            presetEditor = null;
            window.scrollTo(0, 0);
            if (connected() && screen === 'devices') void sync(true);
        } else if (task === 'city-open') {
            cityQuery = '';
            focus = '[data-city-query]';
        } else if (task === 'city-close') cityQuery = null;
        else if (task === 'city-save' || task === 'city-remove') {
            if (!T.cityNames.has(value)) return;
            await editTools(tools => {
                const cities = tools.cities ?? T.initialCities;
                tools.cities = task === 'city-save' ? [...new Set([...cities, value])] : cities.filter(city => city !== value);
            });
            cityQuery = null;
        } else if (task.startsWith('watch-')) await watchAction(task);
        else if (task.startsWith('timer-preset')) await presetAction(task, value);
        else if (task.startsWith('timer-')) await timerAction(task);
        else if (task === 'edit') {
            notice = '';
            openEditor(value);
            window.scrollTo(0, 0);
        } else if (task === 'close') {
            editor = null;
            notice = '';
        } else if (task === 'disable-alarm') {
            await toggle(value, false, null, connected() && editor?.serverEdit);
            editor = null;
        } else if (task === 'skip-alarm') {
            const [ref, localDate, remoteAt] = JSON.parse(value);
            await toggle(ref, true, { localDate, remoteAt });
        } else if (task === 'permission') await status(true);
        else if (task === 'refresh') void sync(true);
        else if (task.startsWith('desk-alarm-')) await deskAlarmAction(task, value);
        else if (task === 'nearby') {
            tool = task;
            nearbyMode = value;
            focus = '[data-task="nearby"][aria-pressed="true"]';
        } else if (task === 'close-nearby') {
            tool = null;
            focus = '[data-task="nearby"]';
        } else if (task === 'pair-desk') {
            tool = 'pair-desk';
            if (!deskPairing || deskPairing.client !== state.profile?.client || deskPairing.expires <= Date.now())
                deskPairing = null;
            deskPairManual = false;
            existingDeskInvite = false;
            deskInviteToReplace = null;
            if (deskPairing?.submitted && !deskPairing.id) deskPairing = null;
            await checkDeskEnrollment();
        } else if (task === 'close-desk-pair') {
            await cancelDeskInvite();
            tool = null;
            void sync(true);
        }
        else if (task === 'reset-desk-pair') {
            await cancelDeskInvite();
            deskPairing = null;
            deskPairManual = false;
            existingDeskInvite = false;
        }
        else if (task === 'use-desk-wifi' && deskPairing) deskPairing.withWifi = false;
        else if (task === 'scan-local-server') {
            try { localServer = await call('scanLocalServer'); }
            catch (error) {
                if (error.code !== 'desk_scan_cancelled') notice = t('無法讀取伺服器 QR Code。請掃描安裝主機上的配對頁。');
            }
        }
        else if (task === 'clear-local-server') localServer = null;
        else if (task === 'manual-desk-pair') deskPairManual = true;
        else if (task === 'use-desk-invite') existingDeskInvite = true;
        else if (task === 'check-desk-invite') {
            const { invite } = await api('GET', deskPairingCodePath);
            deskInviteToReplace = invite?.status === 'active' ? invite.revision : null;
            if (!deskInviteToReplace) existingDeskInvite = false;
        } else if (task === 'keep-desk-invite') deskInviteToReplace = null;
        else if (task === 'replace-desk-invite') {
            const revision = deskInviteToReplace;
            deskInviteToReplace = null;
            try { await api('DELETE', deskPairingCodePath, null, revision); }
            catch (error) {
                if (error.status !== 409) throw error;
                notice = t('配對碼已變更。請重新確認。');
                return;
            }
            await issueDeskPairingCode();
        }
        else if (task === 'copy-desk-pair') {
            if (!connected() || deskPairing?.client !== state.profile.client || deskPairing.expires <= Date.now()) {
                throw new Error(t('配對碼無效或已到期。請重新開始。'));
            }
            await checkDeskEnrollment();
            if (!deskPairing) return;
            await call('copyDeskPairing', { value: deskPairing.value, expires: deskPairing.expires });
            deskPairing.revision = null;
            deskPairing.submitted = true;
            notice = t('已複製配對資料。');
        }
        else if (task === 'pause') {
            await persist(next => { next.profile.paused = true; next.retentionReview = true; });
            clearServerViews();
        }
        else if (task === 'confirm-unlink') tool = task;
        else if (task === 'cancel-unlink') tool = null;
        else if (task === 'unlink' || task === 'unlink-local') {
            if (refreshWork || retentionWork) throw new Error(t('正在同步，請稍後重新連結。'));
            if (tool !== 'confirm-unlink' && tool !== 'unlink-failed') return;
            if (task === 'unlink-local' && tool !== 'unlink-failed') return;
            const scope = state.profile;
            try { await call('unlink', { scope, localOnly: task === 'unlink-local' }); }
            catch (error) {
                const observed = await syncSignal(error, scope);
                if (!sameScope(state.profile, scope)) return;
                if (task === 'unlink-local' || ['storage', 'scope'].includes(error.code)) throw error;
                if (observed !== error) notice = message(observed.code);
                tool = 'unlink-failed';
                return;
            }
            await persist(next => {
                if (!sameScope(next.profile, scope)) return;
                next.profile = null;
                clearServerData(next);
                delete next.retention;
                delete next.retentionAck;
                delete next.retentionReview;
                delete next.retentionBlocked;
                delete next.retentionChallenge;
            });
            retentionSignal = '';
            networkFailures = retryAt = 0;
            syncNotice = '';
            clearServerViews();
            tool = null;
        }
        else if (task === 'show-link' || task === 'rename' || task === 'new-group') tool = task;
        else if (task === 'send-reminder' || task === 'new-reminder') {
            const info = await api('GET', reminderRoute(task));
            reminderDate = info.display_date;
            reminderRevision = info.revision;
            tool = task;
            reminderDraft = '';
            focus = task === 'new-reminder' ? '#memo-audience' : '#desk-reminder-text';
        } else if (task === 'close-reminder') {
            focus = '[data-task="' + tool + '"]';
            tool = null;
            reminderDraft = '';
        }
        else if (task === 'confirm-delete' || task === 'cancel-delete') editor.remove = task === 'confirm-delete';
        else if (task === 'delete') await deleteAlarm();
        else if (task === 'use-server' || task === 'retry') await resolveIssue(task);
        else if (task === 'check-creation') { await sync(true); editor.recover = true; }
        else if (task === 'bind-creation' || task === 'reset-creation') await recoverCreation(value);
        else if (task === 'device') {
            const [type, id] = value.split(':');
            deviceDetail = { type, id };
            tool = null;
            if (type === 'devices') {
                try {
                    const result = await api('GET', '/devices/' + encode(id) + '/alarm-sync');
                    delivery[id] = ({ pending: t('等待套用排程'), clock_not_ready: t('裝置時間尚未校準'),
                        applied: t('裝置回報已套用 ·') + ' ' + dateLabel(result.report?.applied_at) })[result.state];
                } catch (error) { delivery[id] = message(error.status === 404 ? 'unsupported' : error.code); }
            }
        } else if (task === 'device-sync') {
            await api('POST', '/devices/' + encode(deviceDetail.id) + '/sync', { action: 'sync' });
            notice = t('已要求裝置重新同步，等待回報。');
        } else if (task === 'deliveries') {
            editDraft(buttonElement.form);
            const remote = editor.alarm.remote;
            const status = serverDelivery(remote, remote.desired?.targets);
            if (!status.upToDate) throw new Error(t('請先儲存變更，等伺服器同步後再查詢。'));
            const candidates = status.devices.map(item => item.id);
            const updates = {};
            for (let start = 0; start < candidates.length; start += 10) {
                const query = candidates.slice(start, start + 10).map(id => 'device_id=' + encode(id)).join('&');
                try {
                    const response = await api('GET', '/alarms/' + encode(value) + '/deliveries?' + query);
                    for (const item of response.deliveries) updates[item.device_id] = !item.desired && item.state === 'applied' ? 'removed' : item.state;
                } catch (error) {
                    if (error.status !== 404) throw error;
                    for (const id of candidates.slice(start, start + 10)) updates[id] = 'unknown';
                }
            }
            const current = await api('GET', '/alarms/' + encode(value));
            if (current.revision !== remote.revision) throw new Error(t('伺服器排程已更新。請回鬧鐘清單重新開啟。'));
            delivery['alarm:' + value] = { revision: remote.revision, values: updates };
        }
    }
    async function createDirect(alarm, data) {
        const name = data.get('deskName');
        if (!name) throw new Error(t('請選擇要儲存鬧鐘的裝置。'));
        if (editor.attempted && editor.attemptedDevice !== name)
            throw new Error(t('請先確認上一台裝置是否已儲存，再重新新增。'));
        if (editor.existing || !pairedClocks().some(entry => entry.name === name)) throw new Error(t('找不到授權。請重新掃描裝置 QR Code。'));
        const value = { name: alarm.name, time: alarm.time, enabled: true, tone: 0,
            days: alarm.days.reduce((mask, day) => mask | deskDayMask(day), 0) };
        if (!value.days) throw new Error(t('請至少選擇一個響鈴日。'));
        if (!validDeskAlarmValue(value)) throw new Error(t('請輸入有效時間，名稱最多 48 位元組且不可含控制字元。'));
        deskAlarmName = name;
        deskAlarmSnapshot = deskAlarmEdit = null;
        await deskAlarmCommand({ op: 'list' });
        if (alarm.skipHolidays && !deskAlarmSnapshot.workdaysEnd) throw new Error(t('請更新裝置韌體以支援假日不響。'));
        // A lost reply is ambiguous. Confirm the exact change in the same slot
        // before completing the phone half, never an unrelated concurrent edit.
        const previous = editor.attempted;
        const row = previous && deskAlarmSnapshot.slots[previous.slot];
        const alreadySaved = deskAlarmSnapshot.slots.some(entry => entry.state !== 'conflict' &&
            M.equal(entry.value, value) && !!entry.skipHolidays === !!alarm.skipHolidays);
        if (row?.value) {
            if (row.state === 'conflict' || row.rev !== previous.rev + 1 || !M.equal(previous.value, value) ||
                !M.equal(row.value, value) || !!row.skipHolidays !== !!alarm.skipHolidays ||
                !!previous.skipHolidays !== !!alarm.skipHolidays)
                throw new Error(t('請重新讀取裝置，確認是否已儲存。'));
        } else if (!alreadySaved) {
            const slot = deskAlarmSnapshot.slots.findIndex(row => !row.value && row.state !== 'conflict');
            if (slot < 0) throw new Error(t('最多可儲存 8 組鬧鐘。'));
            editor.attemptedDevice = name;
            editor.attempted = { op: 'set', slot, rev: deskAlarmSnapshot.slots[slot].rev, value,
                ...(alarm.skipHolidays ? { skipHolidays: true } : {}) };
            if (!await deskAlarmCommand(editor.attempted)) {
                editor.attempted = null; // Definitive stale/conflict. A fresh read can choose another slot.
                throw new Error(t('裝置資料已變更。請核對清單再操作。'));
            }
        }
        editor = null;
        tool = 'desk-alarms';
        if (data.get('location') === 'both') await copyToPhone(alarm);
        else notice = alreadySaved ? t('裝置已有相同鬧鐘，已保留原設定。') : t('已儲存到裝置。');
        window.scrollTo(0, 0);
    }

    async function submit(form, submitter) {
        const data = new FormData(form);
        const kind = form.dataset.form;
        if (kind === 'desk-alarm') await saveDeskAlarm(data);
        else if (kind === 'timer') {
            const duration = inputDuration(data);
            if (!duration) throw new Error(t('倒數時間至少要 1 秒。'));
            const choice = presets().find(item => item.id === selectedPresetId && item.durationMs === duration);
            await startTimer(duration, duration, choice?.name);
            timerDraft = null;
        } else if (kind === 'timer-preset' && presetEditor) {
            const durationMs = inputDuration(data);
            if (!durationMs) throw new Error(t('常用時間至少要 1 秒。'));
            const item = { id: presetEditor.id ?? uuid(), name: data.get('preset-name').trim(), durationMs };
            await editTools(tools => { tools.timerPresets = T.saveTimerPreset(tools.timerPresets, item); });
            if (!presetEditor.id || selectedPresetId === item.id) {
                timerDraft = item.durationMs;
                selectedPresetId = item.id;
                focus = '[data-task="timer-preset"][aria-pressed="true"]';
            } else focus = '[data-task="timer-preset-add"]';
            presetEditor = null;
        } else if (kind === 'alarm') {
            editDraft(form);
            const alarm = editor.alarm;
            if (!alarm.advanced && alarm.skipHolidays &&
                (alarm.days.length || editor.original.days.length || !editor.original.skipHolidays || alarm.phone))
                validateFilter(true, alarm.days, alarm.time, directClock(data) || !alarm.phone);
            if (directClock(data)) return createDirect(alarm, data);
            await keepAlarm(editor.alarm, editor.original, connected() && editor.serverEdit);
            editor = null;
            if (refreshWork) flushAfterRefresh = true;
            void sync();
        } else if (kind === 'link') {
            if (refreshWork) throw new Error(t('正在同步，請稍後重新連結。'));
            await checkRetention(true)?.catch(error => {
                if (error.code !== 'unauthorized') throw error;
            });
            if (retentionSignal || state.retentionChallenge || ['paused', 'revoked'].includes(state.retention?.state)) throw authorizationError('sync_unavailable');
            const expected = state.profile;
            const profile = await call('link', { url: data.get('url'), username: data.get('username'),
                password: data.get('password'), expected, localProfile: localServer?.value })
                .catch(async error => { throw await syncSignal(error, expected); });
            localServer = null;
            await persist(next => {
                if (next.profile && !sameScope(next.profile, profile)) {
                    delete next.retention;
                    delete next.retentionAck;
                    delete next.retentionBlocked;
                    delete next.retentionChallenge;
                    next.retentionReview = true;
                }
                if (next.profile?.paused) next.retentionReview = true;
                next.profile = profile;
            });
            retentionAt = -Infinity;
            tool = null;
            void sync(true);
        } else if (kind === 'defaults') {
            const targets = selectedTargets(data);
            if (!data.has('phone') && !hasTargets(targets)) throw new Error(t('請選擇至少一個預設響鈴位置。'));
            await persist(next => { next.defaults = { ...targets, phone: data.has('phone') }; });
            notice = t('已儲存預設響鈴位置。');
        } else if (kind === 'send-reminder') {
            const shared = tool === 'new-reminder';
            const text = data.get('text').trim();
            if (!text) throw new Error(t('請輸入備忘內容。'));
            const body = { text, display_date: reminderDate };
            if (shared) {
                body.audience = data.get('audience');
                if (!memoAudiences().includes(body.audience))
                    throw new Error(t('無法傳送給所選對象。請重新整理裝置清單並確認權限。'));
                if (body.audience === 'selected') {
                    body.targets = selectedTargets(data);
                    if (!hasTargets(body.targets)) throw new Error(t('請選擇至少一個群組或裝置。'));
                }
            }
            try {
                await api('POST', reminderRoute(), body, reminderRevision);
            } catch (error) {
                if (['sync_paused', 'sync_revoked', 'sync_unavailable'].includes(error.code)) throw error;
                if (error.code === 'network') throw new Error(t('連不到伺服器。請連線後再送出。'));
                if (error.code === 'reminder_day_changed') {
                    const info = await api('GET', reminderRoute());
                    reminderDate = info.display_date;
                    reminderRevision = info.revision;
                    form.querySelector('[data-deadline]').textContent = reminderDeadline();
                    throw new Error(t('日期已變更，請確認新的顯示日期再送出。'));
                }
                if (shared && error.code === 'revision_conflict')
                    throw new Error(t('備忘清單已變更。請先確認是否已送出，再重新開啟「新增備忘」。'));
                if (shared && [400, 403, 404].includes(error.status))
                    throw new Error(t('無法傳送給所選對象。請重新整理裝置清單並確認權限。'));
                if (error.code === 'device_authorization_revoked' || error.status === 404)
                    throw new Error(t('裝置目前無法接收備忘。請重新整理裝置清單。'));
                throw error;
            }
            notice = shared ? t('已送出備忘，等待裝置同步。') :
                t('已送出到「{device}」，等待裝置同步。', { device: nameFor('devices', deviceDetail.id) });
            focus = '[data-task="' + tool + '"]';
            tool = null;
            reminderDraft = '';
        } else if (kind === 'nickname') {
            if (deskAlarmConfirm !== 'nickname' || !pairedClocks().some(entry => entry.name === deskAlarmName)) return;
            await saveNearbyName(deskAlarmName, data.get('nickname').trim().slice(0, 32));
            deskAlarmConfirm = null;
        } else if (kind === 'nearby') {
            await scanDeskSettings(data);
        } else if (kind === 'rescan-desk-pair') {
            await scanDeskPairing(deskWifi(data, deskPairing?.withWifi));
        } else if (kind === 'pair-desk') {
            const wifi = deskWifi(data);
            if (wifi.ssid && submitter?.name === 'manual')
                throw new Error(t('一起設定 Wi-Fi 時，請選擇掃描裝置 QR Code。'));
            const canIssueCode = state.cache.targets.device_pairing_code === true;
            if (!canIssueCode) keepDeskInvite(data.get('code').toUpperCase());
            else if (existingDeskInvite) {
                const { invite } = await api('GET', deskPairingCodePath);
                if (invite?.status !== 'active') throw new Error(t('配對碼無效或已到期。請重新開始。'));
                keepDeskInvite(data.get('code').toUpperCase(), invite.expires_at, null, invite);
            } else if (!await issueDeskPairingCode()) return;
            deskPairManual = submitter?.name === 'manual';
            if (!deskPairManual) await scanDeskPairing(wifi);
        } else if (kind === 'group') {
            const name = data.get('name').trim();
            if (!name) throw new Error(t('請輸入群組名稱。'));
            await api('POST', '/groups', { name });
            tool = null;
            void sync(true);
        } else {
            const { type, id } = deviceDetail;
            const item = state.cache[type].find(one => one.id === id);
            const group = data.get('group_id');
            const body = kind === 'move' ? { group_id: group || null } : { name: data.get('name').trim() };
            if (kind === 'move' && (group === null || body.group_id === item.group_id)) return;
            if (kind !== 'move' && !body.name) throw new Error(t('請輸入有效資料。'));
            try {
                await api('PATCH', '/' + type + '/' + encode(id) + (kind === 'move' ? '/authorization' : ''), body, item.revision);
                tool = null;
            } catch (error) {
                if (error.status !== 409) throw error;
                notice = t(error.code === 'group_disabled' ? '這個群組已停用。請選其他群組或未分組。' :
                    '這筆裝置資料也被修改。已要求更新，請核對後再儲存。');
                tool = null;
            }
            void sync(true);
        }
    }

    async function run(work) {
        if (busy || presetDrag) return;
        busy = true;
        app.setAttribute('aria-busy', 'true');
        notice = '';
        const previousMode = retentionMode();
        let failed = false;
        try { await work(); }
        catch (error) {
            failed = true;
            notice = error.code ? message(error.code) : error.message;
        } finally {
            busy = false;
            app.removeAttribute('aria-busy');
            if (failed && previousMode === retentionMode() && app.querySelector('form')) {
                const previous = app.querySelector('[data-error]');
                if (previous) previous.remove();
                const error = document.createElement('p');
                error.className = 'notice';
                error.dataset.error = '';
                error.setAttribute('role', 'alert');
                error.textContent = notice;
                const form = app.querySelector('form');
                (form.querySelector('.content') || form).prepend(error);
                error.scrollIntoView({ block: 'center' });
            } else draw();
        }
    }

    async function savePresetPosition(id, position) {
        await editTools(tools => { tools.timerPresets = T.moveTimerPreset(tools.timerPresets, id, position); });
        focus = '[data-preset-id="' + CSS.escape(id) + '"] [data-preset-handle]';
    }

    function movePresetAt(drag) {
        const before = [...drag.list.children].find(row => {
            if (row === drag.row) return false;
            const box = row.getBoundingClientRect();
            return drag.y < box.top + box.height / 2;
        }) ?? null;
        if (drag.row.nextElementSibling !== before) drag.list.insertBefore(drag.row, before);
    }

    function scrollWhileDragging() {
        const drag = presetDrag;
        if (!drag || !drag.moved) return;
        drag.frame = 0;
        const bottom = Math.min(window.innerHeight, app.querySelector('nav')?.getBoundingClientRect().top ?? window.innerHeight);
        const oldPosition = window.scrollY;
        if (drag.y < 46) window.scrollBy(0, -8);
        else if (drag.y > bottom - 46) window.scrollBy(0, 8);
        movePresetAt(drag);
        if (oldPosition !== window.scrollY) drag.frame = requestAnimationFrame(scrollWhileDragging);
    }

    function finishPresetDrag(accept) {
        const drag = presetDrag;
        if (!drag) return;
        presetDrag = null;
        cancelAnimationFrame(drag.frame);
        drag.row.classList.remove('preset-dragging');
        if (drag.list.hasPointerCapture(drag.pointer)) drag.list.releasePointerCapture(drag.pointer);
        const position = [...drag.list.children].indexOf(drag.row);
        if (!drag.moved || position === drag.start) return;
        if (accept) void run(async () => {
            try { await savePresetPosition(drag.row.dataset.presetId, position); }
            catch (error) { draw(); throw error; }
        });
        else draw();
    }

    app.addEventListener('pointerdown', event => {
        const handle = event.target.closest('[data-preset-handle]');
        if (busy || presetDrag || !handle || handle.disabled || !event.isPrimary || event.button !== 0) return;
        const row = handle.closest('[data-preset-id]');
        const list = row.parentElement;
        list.setPointerCapture(event.pointerId);
        presetDrag = { row, list, pointer: event.pointerId, start: [...list.children].indexOf(row), originY: event.clientY,
            y: event.clientY, moved: false, frame: 0 };
    });
    app.addEventListener('pointermove', event => {
        const drag = presetDrag;
        if (!drag || drag.pointer !== event.pointerId) return;
        drag.y = event.clientY;
        if (!drag.moved && Math.abs(drag.y - drag.originY) < 6) return;
        drag.moved = true;
        drag.row.classList.add('preset-dragging');
        if (!drag.frame) drag.frame = requestAnimationFrame(scrollWhileDragging);
    });
    app.addEventListener('pointerup', event => {
        if (presetDrag?.pointer !== event.pointerId) return;
        if (presetDrag.moved) {
            presetDrag.y = event.clientY;
            movePresetAt(presetDrag);
        }
        finishPresetDrag(true);
    });
    for (const type of ['pointercancel', 'lostpointercapture']) {
        app.addEventListener(type, event => { if (presetDrag?.pointer === event.pointerId) finishPresetDrag(false); });
    }
    app.addEventListener('keydown', event => {
        const handle = event.target.closest('[data-preset-handle]');
        if (!handle || !['ArrowUp', 'ArrowDown'].includes(event.key)) return;
        event.preventDefault();
        const row = handle.closest('[data-preset-id]');
        const current = [...row.parentElement.children].indexOf(row);
        const position = current + (event.key === 'ArrowUp' ? -1 : 1);
        if (position >= 0 && position < row.parentElement.children.length) void run(() => savePresetPosition(row.dataset.presetId, position));
    });

    function updateWheel(part) {
        const select = part.querySelector('select');
        for (const button of part.querySelectorAll('[data-step]')) {
            const n = (select.selectedIndex + Number(button.dataset.step) + select.length) % select.length;
            button.textContent = select.options[n].text;
        }
        updateRepeat(select.form);
    }
    function stepTime(part, delta) {
        const select = part.querySelector('select');
        if (select.disabled) return;
        select.selectedIndex = (select.selectedIndex + delta % select.length + select.length) % select.length;
        updateWheel(part);
    }

    let swipe;
    app.addEventListener('pointerdown', event => {
        const part = event.target.closest('.time-part');
        if (!part || busy || !event.isPrimary) return;
        swipe = { part, id: event.pointerId, y: event.clientY };
    });
    app.addEventListener('pointermove', event => {
        if (!swipe || swipe.id !== event.pointerId) return;
        const delta = Math.trunc((swipe.y - event.clientY) / 24);
        if (!delta) return;
        swipe.part.setPointerCapture(event.pointerId);
        swipe.y -= delta * 24;
        stepTime(swipe.part, delta);
    });
    app.addEventListener('pointerup', () => { swipe = null; });
    app.addEventListener('pointercancel', () => { swipe = null; });
    app.addEventListener('click', event => {
        const step = event.target.closest('[data-step]');
        if (step?.dataset.step && !busy) {
            stepTime(step.parentElement, Number(step.dataset.step));
            return;
        }
        const button = event.target.closest('[data-task]');
        if (!busy && button?.dataset.task === 'days') {
            const form = button.form;
            const days = { week: 5, daily: 7, once: 0 }[button.dataset.value];
            for (const input of form.querySelectorAll('[name="days"]')) input.checked = Number(input.value) <= days;
            if (!days) form.elements.skipHolidays.checked = false;
            updateRepeat(form);
            return;
        }
        if (button) void run(() => activate(button.dataset.task, button.dataset.value || '', button));
    });
    app.addEventListener('change', event => {
        const field = event.target;
        if (['alarm', 'desk-alarm'].includes(field.form?.dataset?.form)) {
            const form = field.form;
            if (['hour', 'minute'].includes(field.name)) updateWheel(field.closest('.time-part'));
            if ((field.name === 'skipHolidays' || (field.name === 'location' && field.value !== 'phone')) && field.checked &&
                !form.querySelector('[name="days"]:checked')) {
                for (const day of form.querySelectorAll('[name="days"]')) day.checked = true;
            }
            updateRepeat(form);
        }
        if (event.target.dataset.toggle) void run(() => toggle(event.target.dataset.toggle, event.target.checked));
        if (event.target.form?.dataset.form === 'send-reminder' && notice === t('請選擇至少一個群組或裝置。'))
            event.target.form.querySelector('[data-error]')?.remove();
        if (event.target.id === 'memo-audience') {
            const form = event.target.form;
            form.querySelectorAll('[data-audience]').forEach(element => {
                element.hidden = element.dataset.audience !== event.target.value;
                if (element.tagName === 'FIELDSET') element.disabled = element.hidden;
            });
            form.querySelector('[type="submit"]').textContent = event.target.value === 'public' ? t('公開廣播') : t('送出');
        }
        if (event.target.matches('form[data-form="move"] select[name="group_id"]')) {
            const form = event.target.form;
            form.querySelector('button[type="submit"]').disabled = event.target.value === form.dataset.currentGroup;
        }
        if (editor && event.target.matches('input[name="phone"], input[name="device_ids"], input[name="group_ids"]')) {
            const form = event.target.form;
            if (form.dataset.form !== 'alarm') return;
            const data = new FormData(form);
            const targets = selectedTargets(data);
            const remote = editor.original.remote;
            const allowed = canEditRingDuration(remote, targets, data.has('phone'));
            form.querySelector('[data-ring-duration-field]').hidden = !allowed;
            form.elements.ring_duration_minutes.disabled = !allowed;
            form.querySelector('[data-ring-duration-upgrade]').hidden = supportsServerDuration() || !usesServerDuration(remote, targets);
        }
    });
    app.addEventListener('invalid', event => {
        if (event.target.name === 'ring_duration_minutes') event.target.closest('details').open = true;
    }, true);
    app.addEventListener('input', event => {
        if (event.target.id === 'desk-reminder-text') {
            reminderDraft = event.target.value;
        } else if (event.target.matches('[data-city-query]')) {
            cityQuery = event.target.value;
            app.querySelector('[data-city-results]').innerHTML = cityMatches();
        } else if (event.target.form?.dataset.form === 'timer') {
            timerDraft = inputDuration(new FormData(event.target.form));
            const selected = presets().find(item => item.id === selectedPresetId);
            if (selected && selected.durationMs !== timerDraft) {
                selectedPresetId = null;
                app.querySelector('.preset-choice[aria-pressed="true"]')?.setAttribute('aria-pressed', 'false');
            }
        }
    });
    app.addEventListener('submit', event => {
        event.preventDefault();
        void run(() => submit(event.target, event.submitter));
    });
    window.clockBack = () => {
        if (busy) return true;
        if (presetDrag) { finishPresetDrag(false); return true; }
        if (editor) void run(() => activate('close', ''));
        else if (tool === 'send-reminder' || tool === 'new-reminder') void run(() => activate('close-reminder', ''));
        else if (tool === 'desk-alarms') void run(() => activate(deskAlarmEdit ?
            (deskAlarmEdit.remove && !deskAlarmEdit.review ? 'desk-alarm-keep' : 'desk-alarm-cancel-edit') :
            deskAlarmConfirm ? 'desk-alarm-cancel' : 'desk-alarm-close', ''));
        else if (tool === 'nearby') void run(() => activate('close-nearby', ''));
        else if (tool === 'pair-desk') void run(() => activate('close-desk-pair', ''));
        else if (cityQuery !== null) void run(() => activate('city-close', ''));
        else if (presetEditor) void run(() => activate('timer-preset-close', ''));
        else if (screen !== 'alarms') void run(() => activate('screen', 'alarms'));
        else return false;
        return true;
    };
    let checkingEnrollment = false;
    setInterval(async () => {
        if (busy || checkingEnrollment || document.hidden || tool !== 'pair-desk' || !deskPairing?.submitted ||
            deskPairing.expires <= Date.now()) return;
        checkingEnrollment = true;
        try {
            await checkDeskEnrollment();
            if (!deskPairing && !busy) draw();
        } catch { /* The phone may still be on the desk hotspot. */ }
        finally { checkingEnrollment = false; }
    }, 4000);

    // shortcut: retry while open and when foregrounded, adopt native background transfers if closed-app uploads are required.
    setInterval(() => {
        if (busy || document.hidden) return;
        void sync(false, screen === 'alarms' && !editor && !!app.querySelector('[data-remote-occurrence]'));
        updateAlarmOccurrences();
        if (screen === 'alarms' && app.querySelector('.alarm-skip') && !app.contains(document.activeElement)) drawIfIdle();
    }, 15000);
    window.addEventListener?.('online', () => {
        if (!busy && !document.hidden && networkFailures) void sync(true);
    });
    document.addEventListener('visibilitychange', () => {
        if (document.hidden) finishPresetDrag(false);
        else window.clockResume();
    });

    (async () => {
        try {
            await appearance();
            state = (await call('load')) || { alarms: [], profile: null, defaults: {},
                cache: emptyCache() };
            if (state.retention && !sameScope(state.profile, state.retention)) await persist(next => {
                clearServerData(next);
                delete next.retention;
                delete next.retentionAck;
                delete next.retentionChallenge;
                next.retentionBlocked = true;
                next.retentionReview = true;
            });
            for (const alarm of state.alarms) {
                if (alarm.remote?.base) alarm.remote.base.skipped_occurrences ??= [];
                if (alarm.remote?.desired) alarm.remote.desired.skipped_occurrences ??= [];
            }
            // Loading stored names never starts Bluetooth. Only an explicit tap connects.
            await readDeskKeys().catch(() => {});
            draw();
            window.clockResume();
        } catch {
            app.textContent = t('無法開啟手機鬧鐘資料。請重新啟動 App。');
        }
    })();
})();
