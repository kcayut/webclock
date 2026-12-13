/* Optional ES5 device authorization. Only explicitly retained copies survive a page refresh. */
(function () {
    'use strict';
    var origin = window.webclockBase || window.location.origin || (window.location.protocol + '//' + window.location.host);
    var source = '', mode = 'unknown', identity = null, group = null, pending = null, phase = 'unknown';
    var generation = 0, sequence = 0, handled = {}, listeners = [], joining = 0, enrolling = false;
    var resources = {}, bound = false, checked = false, checking = false, lastIdentityCheck = 0, identityWaiters = [];
    var unpairAck = null;
    var applied = {display: 0, alarms: 0}, revisions = {}, commands = [], reporting = false, lastReport = 0;
    var MAX_LEASE = 300000;
    function wall() { return new Date().getTime(); }
    function mono() { return window.performance && typeof window.performance.now === 'function' ? window.performance.now() : wall(); }
    function number(value) { return typeof value === 'number' && isFinite(value); }
    function object(value) { return value && typeof value === 'object' && !Array.isArray(value); }
    function sameOrigin() { return source === origin; }
    function validIdentity(value) {
        var fields = ['device_id', 'owner_id', 'identity_revision'];
        if (!object(value)) return false;
        for (var i = 0; i < fields.length; i++) if (typeof value[fields[i]] !== 'string' || !value[fields[i]] || value[fields[i]].length > 256) return false;
        if (value.group_id !== null && (typeof value.group_id !== 'string' || !value.group_id || value.group_id.length > 256)) return false;
        return number(value.credential_generation) && value.credential_generation >= 1 && Math.floor(value.credential_generation) === value.credential_generation &&
            number(value.assignment_revision) && value.assignment_revision >= 1 && Math.floor(value.assignment_revision) === value.assignment_revision;
    }
    function identityKey(value) {
        return value ? [value.device_id, value.owner_id, value.group_id, value.credential_generation,
            value.assignment_revision, value.identity_revision].join('|') : '';
    }
    function scope() { return source + '|' + (identity ? identityKey(identity) : 'public'); }
    function storageKey() { return 'webclock.deviceBound.' + source; }
    function markBound() {
        bound = true;
        try { window.localStorage.setItem(storageKey(), '1'); } catch (error) {}
    }
    function notify(type, resource) {
        var state = getState();
        for (var i = 0; i < listeners.length; i++) {
            try { listeners[i]({type: type, resource: resource || 'all', state: state}); } catch (error) {}
        }
    }
    function clear(reason, forget) {
        generation += 1;
        checking = false; identityWaiters = [];
        handled = {}; resources = {}; commands = []; revisions = {}; applied = {display: 0, alarms: 0};
        reporting = false; unpairAck = null;
        copies = {}; permission = null; storageReady = false; lastAck = ''; acknowledging = checkingRetention = false;
        nextCheck = lastPublic = 0; publicItems = [];
        if (forget) { identity = null; group = null; pending = null; }
        notify(reason || 'clear');
    }
    function getState() {
        return {source: source, mode: mode, phase: phase, keep: permission ? permission.keep.slice() : [], identity: identity, group: group, scope: scope(),
            sameOrigin: sameOrigin(), attempt_id: pending ? pending.attempt_id : null,
            generation: generation, shared: mode === 'self' && checked && (!sameOrigin() || phase === 'unpaired') && !bound && !identity && !pending};
    }
    function setSource(value, bootMode) {
        value = String(value || '').replace(/\/+$/, '');
        if (value !== origin && !/^https?:\/\/[A-Za-z0-9.\-:\[\]]+$/.test(value)) value = '';
        if (value === source) return;
        source = value; mode = sameOrigin() && (bootMode === 'self' || bootMode === 'managed') ? bootMode : 'unknown';
        identity = null; pending = null; phase = 'unknown'; checked = false; joining += 1; enrolling = false;
        try { bound = window.localStorage.getItem(storageKey()) === '1'; } catch (error) { bound = true; }
        clear('source', true);
    }
    function ticket(channel) { return {source: source, generation: generation, sequence: ++sequence, channel: channel, wall: wall(), mono: mono()}; }
    function current(request) { return request.source === source && request.generation === generation; }
    function finish(request) {
        if (!current(request) || request.sequence <= (handled[request.channel] || 0)) return false;
        handled[request.channel] = request.sequence;
        return true;
    }
    function checkDisplayRevision(xhr) {
        if (!sameOrigin() || !xhr || (xhr.status !== 200 && xhr.status !== 304)) return;
        var rev = header(xhr, 'X-WebClock-Display-Revision');
        if (!rev) return;
        var state = getState();
        for (var i = 0; i < listeners.length; i++) {
            try { listeners[i]({type: 'display_revision', resource: 'revision', revision: rev, state: state}); } catch (error) {}
        }
    }
    function runIdentityWaiters(waiters, error, data) {
        for (var i = 0; i < waiters.length; i++) {
            try { waiters[i](error, data); } catch (ignored) {}
        }
    }
    function request(method, path, body, channel, callback, headers) {
        var stamp = ticket(channel), xhr = new XMLHttpRequest(), done = false;
        headers = headers || {};
        if (!source || (method !== 'GET' && !sameOrigin())) { callback({code: 'same_origin_required'}); return; }
        function complete(error) {
            if (done) return;
            done = true;
            if (!finish(stamp)) return;
            if (error) { callback(error, null, xhr, stamp); return; }
            if (xhr.status === 401 || xhr.status === 403) {
                var denial = null;
                try { denial = JSON.parse(xhr.responseText); } catch (invalidDenial) {}
                callback({code: denial && denial.code || 'device_authentication_required', status: xhr.status}, null, xhr, stamp); return;
            }
            var data = null;
            if (xhr.status !== 304) {
                try { data = JSON.parse(xhr.responseText); } catch (failure) { callback({code: 'invalid_response'}, null, xhr, stamp); return; }
            }
            if (xhr.status < 200 || (xhr.status >= 300 && xhr.status !== 304)) {
                callback({code: data && data.code || 'request_failed', status: xhr.status}, data, xhr, stamp);
            } else {
                checkDisplayRevision(xhr);
                callback(null, data, xhr, stamp);
            }
        }
        try {
            xhr.open(method, source + path, true);
            xhr.withCredentials = false; // Default same-origin cookies; never credentials to another origin.
            xhr.timeout = 8000;
            if (body !== null) xhr.setRequestHeader('Content-Type', 'application/json');
            for (var key in headers) if (Object.prototype.hasOwnProperty.call(headers, key)) xhr.setRequestHeader(key, headers[key]);
            xhr.onload = function () { complete(); };
            xhr.onerror = function () { complete({code: 'network_error'}); };
            xhr.ontimeout = function () { complete({code: 'timeout'}); };
            xhr.send(body === null ? null : JSON.stringify(body));
        } catch (error) { complete({code: 'network_error'}); }
    }
    function post(path, body, channel, callback) {
        if (!sameOrigin()) { callback({code: 'same_origin_required'}); return; }
        request('GET', '/api/csrf', null, channel + '-csrf', function (error, data) {
            if (error || !data || typeof data.csrf_token !== 'string') { callback(error || {code: 'invalid_response'}); return; }
            request('POST', path, body, channel, callback, {'X-CSRF-Token': data.csrf_token});
        });
    }
    // Only an explicit paused decision can turn the last in-memory snapshot into a retained copy.
    var copies = {}, permission = null, lastAck = '', acknowledging = false, checkingRetention = false;
    var nextCheck = 0, lastPublic = 0, publicItems = [], calibrated = 0, calibratedAt = 0, storageReady = false;
    var retentionPath = '/api/v2/device/retention';
    var categories = ['display', 'memos', 'calendar', 'alarms', 'ringtones'];
    function copyKey() { return 'webclock.paused.' + source; }
    function permitted(name) { return permission && permission.keep.indexOf(name) !== -1; }
    function retainedNow() { return calibrated + Math.max(0, mono() - calibratedAt); }
    function eraseCopies(settings) {
        if (!sameOrigin()) return true;
        try {
            var store = window.localStorage;
            if (store.getItem(copyKey())) store.removeItem(copyKey());
            if (settings) {
                var prefix = 'webclock.settings.' + encodeURIComponent(source + '|');
                for (var i = store.length - 1; i >= 0; i--) {
                    var key = store.key(i);
                    if (key && key.indexOf(prefix) === 0) store.removeItem(key);
                }
            }
            return true;
        } catch (error) { return false; }
    }
    function counts() {
        var result = {display: copies.settings ? 1 : 0, memos: 0, calendar: 0, alarms: (copies.alarms || []).length,
            ringtones: window.WebClockHasRingtone && window.WebClockHasRingtone() ? 1 : 0};
        (copies.events || []).forEach(function (row) { result[row.kind === 'calendar' ? 'calendar' : 'memos'] += 1; });
        return result;
    }
    function acknowledge(state, revision) {
        if (acknowledging || !revision || !sameOrigin() || (state === 'paused' && !storageReady)) return;
        var body = {state: state, revision: revision, counts: counts()}, key = JSON.stringify(body);
        if (key === lastAck) return;
        acknowledging = true;
        post(retentionPath, body, 'retention-ack', function (error, data) {
            acknowledging = false;
            if (!error && data && data.status === 'acknowledged') {
                lastAck = key;
                if (state === 'revoked') { phase = 'revoked'; clear('revoked', true); }
            } else if (error && error.status === 409) {
                nextCheck = 0;
                if (phase === 'active') checkIdentity();
            } else if (error && error.code !== 'csrf_failed') unauthorized(error);
        });
    }
    function remember(kind, data) {
        if (!/^[a-f0-9]{64}$/.test(data.retention_revision || '')) return;
        copies.device_id = identity.device_id; copies.owner_id = identity.owner_id;
        if (kind === 'display') {
            copies.settings = data.settings;
            copies.events = data.events.filter(function (row) {
                return row.kind === 'calendar' || (row.kind === 'reminder' && row.audience === 'paired');
            });
        } else copies.alarms = data.alarms;
        copies.revision = data.retention_revision;
        if (copies.settings && copies.alarms) acknowledge('active', data.retention_revision);
    }
    function prune() {
        var now = retainedNow();
        copies.events = (copies.events || []).filter(function (row) {
            return object(row) && (row.kind === 'reminder' ? permitted('memos') : row.kind === 'calendar' && permitted('calendar')) &&
                typeof row.text === 'string' && (row.visible_until === null || (number(row.visible_until) && row.visible_until > now));
        });
        copies.alarms = (copies.alarms || []).filter(function (alarm) {
            return permitted('alarms') && object(alarm) && number(alarm.starts_at) && alarm.starts_at > now - (alarm.ring_duration_minutes || 10) * 60000;
        });
        if (!permitted('ringtones')) copies.alarms.forEach(function (alarm) { delete alarm.custom_sound; });
        if (!permitted('display')) delete copies.settings;
    }
    function saveCopies() {
        storageReady = false;
        if (!eraseCopies(!permitted('display'))) return;
        try {
            var value = JSON.stringify(copies);
            window.localStorage.setItem(copyKey(), value);
            storageReady = window.localStorage.getItem(copyKey()) === value;
        } catch (error) { /* Retry on the next permission check. */ }
    }
    function readCopies(view) {
        var copy = copies;
        if (!copy.device_id) {
            try { copy = JSON.parse(window.localStorage.getItem(copyKey())); } catch (error) { copy = null; }
        }
        if (!object(copy) || copy.device_id !== view.device_id || copy.owner_id !== view.owner_id ||
            !Array.isArray(copy.events || []) || !Array.isArray(copy.alarms || [])) copy = {};
        return {device_id: view.device_id, owner_id: view.owner_id, settings: copy.settings,
            events: copy.events || [], alarms: copy.alarms || []};
    }
    function validPermission(data) {
        return object(data) && ['active', 'paused', 'revoked'].indexOf(data.state) >= 0 &&
            typeof data.owner_id === 'string' && data.owner_id && typeof data.device_id === 'string' && data.device_id &&
            typeof data.revision === 'string' && /^[a-f0-9]{64}$/.test(data.revision) &&
            number(data.server_timestamp) && data.server_timestamp > 0 && typeof data.public_memos === 'boolean' &&
            Array.isArray(data.keep) && data.keep.every(function (key) { return categories.indexOf(key) >= 0; });
    }
    function checkRetention() {
        if (checkingRetention || !sameOrigin() || enrolling) return;
        checkingRetention = true; nextCheck = mono() + 30000;
        request('GET', retentionPath, null, 'retention', function (error, view) {
            checkingRetention = false;
            if (error) { unauthorized(error); return; }
            if (!validPermission(view)) return;
            if (view.state === 'active') {
                eraseCopies(false); checked = false; phase = 'unknown';
                clear('identity', true); checkIdentity(); return;
            }
            if (view.state === 'revoked') {
                phase = 'clearing'; clear('revoked', true); nextCheck = mono() + 15000;
                if (eraseCopies(true)) acknowledge('revoked', view.revision);
                return;
            }
            calibrated = view.server_timestamp; calibratedAt = mono();
            if (!permission || permission.revision !== view.revision) {
                var previous = readCopies(view);
                if (identity && (identity.owner_id !== view.owner_id || identity.device_id !== view.device_id)) {
                    clear('identity', true); eraseCopies(true);
                }
                phase = 'paused'; checked = true;
                identity = identity || {device_id: view.device_id, owner_id: view.owner_id, group_id: null,
                    credential_generation: 0, assignment_revision: 0, identity_revision: view.revision};
                clear('retention-change', false);
                permission = view; copies = previous; prune(); nextCheck = mono() + 30000;
                saveCopies();
                notify('paused');
            } else if (!storageReady) {
                prune(); saveCopies();
            }
            acknowledge('paused', view.revision);
        }, {'Cache-Control': 'no-cache', 'Pragma': 'no-cache'});
    }
    function retainedData(kind, accept, failure) {
        if (mono() >= nextCheck || nextCheck - mono() > 30000) checkRetention();
        if (!permission || phase !== 'paused') return;
        function deliver() {
            var n = copies.events.length + copies.alarms.length;
            prune();
            if (n !== copies.events.length + copies.alarms.length) { saveCopies(); acknowledge('paused', permission.revision); }
            var data = {retained: true, server_timestamp: retainedNow()};
            if (kind === 'alarms') {
                data.alarms = copies.alarms; data.enabled_count = data.alarms.length;
                data.enabled_ids = data.alarms.map(function (row) { return row.id; });
            } else {
                data.settings = copies.settings; data.events = publicItems.concat(copies.events);
            }
            try { if (accept(data, true, 0) === false) throw new Error('Invalid copy'); }
            catch (invalid) { failure({code: 'invalid_response'}); }
        }
        deliver();
        if (kind !== 'display' || (lastPublic && mono() - lastPublic >= 0 && mono() - lastPublic < 15000)) return;
        lastPublic = mono();
        request('GET', permission.public_memos ? '/api/time?memos=1' : '/api/time', null, 'time', function (error, data) {
            if (error || !data || !number(data.server_timestamp) || data.server_timestamp <= 0) { publicItems = []; return; }
            calibrated = data.server_timestamp; calibratedAt = mono();
            publicItems = permission.public_memos && Array.isArray(data.public_memos) ? data.public_memos : [];
            deliver();
        });
    }
    function unauthorized(error) {
        if (error && (error.status === 401 || error.status === 403)) {
            if (error.status === 403 && (error.code === 'sync_paused' || error.code === 'sync_revoked')) {
                markBound(); checked = true;
                var previous = copies;
                phase = error.code === 'sync_paused' ? 'retention' : 'clearing';
                clear(phase === 'retention' ? 'retention-check' : 'revoked', phase === 'clearing');
                if (phase === 'retention') copies = previous;
                else eraseCopies(true);
                checkRetention(); return true;
            }
            if (error.code === 'csrf_failed') { phase = 'unknown'; checked = false; clear('authorization-check', true); checkIdentity(); return true; }
            eraseCopies(true);
            if (error.code === 'device_unpaired') {
                if (phase !== 'unpaired') {
                    markBound(); phase = 'unpaired'; checked = true; clear('unpaired-by-server', true);
                }
                if (unpairAck === null) {
                    unpairAck = 'pending';
                    post('/api/v2/device/unpair/ack', {}, 'unpair-ack', function (failure, result) {
                        unpairAck = !failure && result && result.status === 'unpaired' ? 'confirmed' : null;
                    });
                }
            } else if (phase !== 'unpaired' || error.status !== 401) {
                markBound(); phase = 'revoked'; checked = true; clear('revoked', true);
            }
            return true;
        }
        return false;
    }
    function useIdentity(value, membership) {
        if (!validIdentity(value)) return false;
        var changed = identityKey(value) !== identityKey(identity);
        identity = value; pending = null; phase = 'active'; checked = true; markBound();
        group = object(membership) && membership.id === value.group_id && typeof membership.name === 'string' ?
            {id: membership.id, name: membership.name} : null;
        if (changed) { eraseCopies(true); clear('identity', false); }
        return true;
    }
    function checkIdentity(callback) {
        callback = callback || function () {};
        if (!sameOrigin()) { checked = true; callback({code: 'same_origin_required'}); return; }
        if (phase === 'paused' || phase === 'retention' || phase === 'clearing') {
            checkRetention(); callback({code: 'sync_' + phase}); return;
        }
        identityWaiters.push(callback);
        if (checking) return;
        checking = true; lastIdentityCheck = wall();
        request('GET', '/api/v2/device/identity', null, 'identity', function (error, data, xhr) {
            var waiters = identityWaiters.slice(0);
            identityWaiters = [];
            checking = false;
            if (error) {
                checked = error.status === 401 || error.status === 403 || error.status === 404;
                var observed = checked && header(xhr, 'X-WebClock-Deployment-Mode');
                var anonymous = (error.status === 401 && error.code === 'device_authentication_required' &&
                    (observed === 'self' || observed === 'managed')) ||
                    (error.status === 403 && error.code === 'https_required' && observed === 'managed');
                var legacy = !observed && mode === 'self' && (error.status === 401 || error.status === 404);
                if (!bound && !identity && (anonymous || legacy)) {
                    // Never mark a fresh anonymous clock as a previously paired device.
                    var changed = anonymous && mode !== observed;
                    var first = phase !== 'unpaired';
                    phase = 'unpaired'; pending = null;
                    if (changed) {
                        mode = observed;
                        if (document.body) document.body.setAttribute('data-deployment-mode', mode);
                        clear('mode', true);
                    } else if (first) notify('identity');
                } else unauthorized(error);
                runIdentityWaiters(waiters, error); return;
            }
            if (data && data.status === 'active' && useIdentity(data.identity, data.group)) { runIdentityWaiters(waiters, null, data); return; }
            if (data && data.status === 'pending' && typeof data.attempt_id === 'string' && number(data.expires_at) && data.expires_at > 0) {
                identity = null; group = null; pending = data; phase = 'pending'; checked = true; clear('pending', false);
                runIdentityWaiters(waiters, null, data); return;
            }
            runIdentityWaiters(waiters, {code: 'invalid_response'});
        }, {'Cache-Control': 'no-cache', 'Pragma': 'no-cache'});
    }
    function discover(callback) {
        if (mode !== 'unknown') { callback(); return; }
        request('GET', '/api/health', null, 'health', function (error, data) {
            if (!error && data && data.status === 'ok' && (data.deployment_mode === 'self' || data.deployment_mode === 'managed')) {
                mode = data.deployment_mode; if (!sameOrigin()) checked = true;
            }
            callback(error);
        });
    }
    function checkLease(kind) {
        if (phase === 'paused' && permission) return kind === 'display' || permitted('alarms');
        var item = resources[kind];
        if (!item) return false;
        var currentWall = wall(), currentMono = mono();
        var elapsed = Math.max(0, currentWall - item.wall, currentMono - item.mono);
        if (currentWall < item.lastWall || currentMono < item.lastMono || elapsed >= item.duration) {
            delete resources[kind]; notify('expired', kind); return false;
        }
        item.lastWall = currentWall; item.lastMono = currentMono;
        return true;
    }
    function expire() { checkLease('display'); checkLease('alarms'); }
    function leaseValue(data, stamp) {
        if (!data || !number(data.server_timestamp) || data.server_timestamp <= 0 || !object(data.lease) || !number(data.lease.issued_at) || !number(data.lease.expires_at)) return null;
        var duration = data.lease.expires_at - data.server_timestamp;
        if (duration <= 0 || duration > MAX_LEASE || data.lease.expires_at - data.lease.issued_at > MAX_LEASE || data.lease.issued_at > data.server_timestamp) return null;
        var elapsed = Math.max(0, wall() - stamp.wall, mono() - stamp.mono);
        if (elapsed >= duration) return null;
        return {wall: stamp.wall, mono: stamp.mono, lastWall: wall(), lastMono: mono(), duration: duration};
    }
    function header(xhr, key) { return typeof xhr.getResponseHeader === 'function' ? xhr.getResponseHeader(key) : null; }
    function fetchPrivate(kind, accept, failure) {
        expire();
        var old = resources[kind], currentIdentity = identityKey(identity);
        var headers = {'Cache-Control': 'no-cache', 'Pragma': 'no-cache', 'X-WebClock-Retention': '1', 'X-WebClock-Event-Kinds': '1'};
        if (old && old.etag) headers['If-None-Match'] = old.etag;
        request('GET', '/api/v2/device/' + (kind === 'alarms' ? 'browser-alarms' : 'display'), null, kind, function (error, data, xhr, stamp) {
            if (error) { unauthorized(error); expire(); failure(error); return; }
            if (!identity || identityKey(identity) !== currentIdentity) return;
            if (xhr.status === 304) {
                var renewalScope = header(xhr, 'X-WebClock-Identity-Revision');
                if (renewalScope && renewalScope !== identity.identity_revision) { phase = 'unknown'; checked = false; clear('identity', true); checkIdentity(); return; }
                if (!old || resources[kind] !== old || !checkLease(kind) || header(xhr, 'X-WebClock-Identity-Revision') !== identity.identity_revision) {
                    if (old && resources[kind] === old) old.etag = '';
                    failure({code: 'invalid_response'}); return;
                }
                data = {server_timestamp: Number(header(xhr, 'X-WebClock-Server-Timestamp')),
                    lease: {issued_at: Number(header(xhr, 'X-WebClock-Server-Timestamp')), expires_at: Number(header(xhr, 'X-WebClock-Lease-Expires-At'))}};
                var renewal = leaseValue(data, stamp);
                if (renewal) {
                    renewal.etag = old.etag; resources[kind] = renewal; applied[kind] += 1; report();
                    if (copies.settings && copies.alarms) acknowledge('active', copies.revision);
                }
                else { old.etag = ''; failure({code: 'invalid_response'}); }
                return;
            }
            if (!data || data.schema_version !== 3 || !validIdentity(data.identity)) { failure({code: 'invalid_response'}); return; }
            if (identityKey(data.identity) !== currentIdentity) { phase = 'unknown'; checked = false; clear('identity', true); checkIdentity(); return; }
            var lease = leaseValue(data, stamp);
            if (!lease) { failure({code: 'invalid_response'}); return; }
            try { if (accept(data, true, Math.max(0, wall() - stamp.wall, mono() - stamp.mono)) === false) throw new Error('Invalid snapshot'); }
            catch (invalid) { failure({code: 'invalid_response'}); return; }
            lease.etag = header(xhr, 'ETag'); resources[kind] = lease;
            applied[kind] += 1;
            if (kind === 'display') {
                ['config_revision', 'schedule_revision', 'holiday_revision'].forEach(function (key) { if (typeof data[key] === 'string') revisions[key] = data[key]; });
            }
            remember(kind, data);
            report();
        }, headers);
    }
    function publicTime(accept, failure) {
        request('GET', '/api/time?memos=1', null, 'time', function (error, data) {
            if (error || !data || !number(data.server_timestamp) || data.server_timestamp <= 0) { failure(error || {code: 'invalid_response'}); return; }
            try { accept({server_timestamp: data.server_timestamp, public_memos: data.public_memos, public_time_only: true}, false); }
            catch (invalid) { failure({code: 'invalid_response'}); }
        });
    }
    function fetchData(kind, accept, failure) {
        failure = failure || function () {};
        if (enrolling) { if (kind === 'display') publicTime(accept, failure); return; }
        if (phase === 'paused' || phase === 'retention' || phase === 'clearing') {
            retainedData(kind, accept, failure); return;
        }
        discover(function (error) {
            if (error) { if (kind === 'display') publicTime(accept, failure); else failure(error); return; }
            if (sameOrigin() && (!checked || (!identity && (wall() < lastIdentityCheck || wall() - lastIdentityCheck >= 15000)))) {
                checkIdentity(function () {
                    if (checked) fetchData(kind, accept, failure);
                    else if (kind === 'display') publicTime(accept, failure);
                    else failure({code: 'identity_unavailable'});
                });
                return;
            }
            if (identity && sameOrigin()) { fetchPrivate(kind, accept, failure); return; }
            if (!getState().shared) {
                if (kind === 'display') publicTime(accept, failure);
                else failure({code: 'device_authentication_required'});
                return;
            }
            request('GET', kind === 'alarms' ? '/api/v1/browser-alarms' : '/api/status?nocache=' + wall(), null, kind, function (error, data) {
                if (error) { failure(error); return; }
                try { if (accept(data, false) === false) throw new Error('Invalid snapshot'); }
                catch (invalid) { failure({code: 'invalid_response'}); }
            });
        });
    }
    function report() {
        if (!identity || !applied.display || reporting) return;
        var acknowledgements = [];
        for (var i = 0; i < commands.length; i++) if (applied.display > commands[i].display && applied.alarms > commands[i].alarms) acknowledgements.push(commands[i].id);
        if (!acknowledgements.length && wall() - lastReport < 30000) return;
        reporting = true; lastReport = wall();
        var body = {device_type: 'browser', capabilities: {display: true}};
        if (window.AlarmAudio && typeof window.AlarmAudio.isReady === 'function' && window.AlarmAudio.isReady()) body.capabilities.audio = true;
        for (var key in revisions) if (Object.prototype.hasOwnProperty.call(revisions, key)) body[key] = revisions[key];
        if (acknowledgements.length) body.acknowledged_commands = acknowledgements;
        post('/api/v2/device/status', body, 'report', function (error, data) {
            reporting = false;
            if (error) { unauthorized(error); return; }
            if (!data || !validIdentity(data.identity) || identityKey(data.identity) !== identityKey(identity)) { phase = 'unknown'; checked = false; clear('identity', true); return; }
            commands = commands.filter(function (command) { return acknowledgements.indexOf(command.id) < 0; });
            var added = false;
            if (Array.isArray(data.commands)) for (var i = 0; i < data.commands.length; i++) {
                var command = data.commands[i], known = false;
                for (var j = 0; j < commands.length; j++) if (commands[j].id === command.id) known = true;
                if (!known && command.action === 'sync' && typeof command.id === 'string') { commands.push({id: command.id, display: applied.display, alarms: applied.alarms}); added = true; }
            }
            if (added) notify('sync');
        });
    }
    function prepare(callback) {
        var attemptGeneration = ++joining, completed = callback;
        enrolling = true; checked = false; clear('prepare', true);
        callback = function (error, data) { enrolling = false; completed(error, data); };
        post('/api/v2/device/join/prepare', {}, 'prepare', function (error, data) {
            if (attemptGeneration !== joining) return;
            if (error || !data || typeof data.attempt_id !== 'string' || !number(data.expires_at)) { unauthorized(error); callback(error || {code: 'invalid_response'}); return; }
            var expected = data.attempt_id;
            checkIdentity(function (checkError, result) {
                if (attemptGeneration !== joining) return;
                if (checkError || !result || result.status !== 'pending' || result.attempt_id !== expected) { callback({code: 'cookie_unconfirmed'}); return; }
                callback(null, result);
            });
        });
    }
    function join(attemptId, code, callback) {
        var attemptGeneration = ++joining, completed = callback;
        enrolling = true;
        callback = function (error, data) { enrolling = false; completed(error, data); };
        checkIdentity(function (error, before) {
            if (attemptGeneration !== joining) return;
            if (error || !before || (before.status === 'pending' && before.attempt_id !== attemptId)) { callback({code: 'join_attempt_conflict'}); return; }
            post('/api/v2/device/join', {attempt_id: attemptId, code: code}, 'join', function (joinError, joined) {
                code = '';
                if (attemptGeneration !== joining) return;
                if (joinError || !joined || joined.schema_version !== 3 || !validIdentity(joined.identity)) { unauthorized(joinError); callback(joinError || {code: 'invalid_response'}); return; }
                checkIdentity(function (checkError, after) {
                    if (attemptGeneration !== joining) return;
                    if (checkError || !after || after.status !== 'active' || identityKey(after.identity) !== identityKey(joined.identity)) { callback({code: 'cookie_unconfirmed'}); return; }
                    try { window.localStorage.setItem('webclock.deviceChanged.' + source, String(wall()) + '.' + sequence); } catch (failure) {}
                    callback(null, after); notify('joined');
                });
            });
        });
    }
    function leave(callback) {
        if (!sameOrigin() || !identity) { callback({code: 'device_authentication_required'}); return; }
        var attemptGeneration = ++joining;
        var wasPaused = phase === 'paused';
        enrolling = true; phase = 'leaving';
        clear('leaving', false);
        post('/api/v2/device/leave', {}, 'leave', function (error, data) {
            if (attemptGeneration !== joining) return;
            enrolling = false;
            if (error || !data || data.status !== 'left') {
                phase = wasPaused ? 'retention' : 'active';
                if (!unauthorized(error) && wasPaused) checkRetention();
                callback(error || {code: 'invalid_response'}); return;
            }
            eraseCopies(true); phase = 'unpaired'; checked = true; clear('left', true);
            try { window.localStorage.setItem('webclock.deviceChanged.' + source, String(wall()) + '.' + sequence); } catch (failure) {}
            callback(null, data);
        });
    }
    function resume() { expire(); if (sameOrigin() && !enrolling && !checking) checkIdentity(); }
    window.WebClockDeviceSession = {setSource: setSource, getState: getState, checkIdentity: checkIdentity,
        prepare: prepare, join: join, leave: leave, cancelJoin: function () { joining += 1; enrolling = false; checked = false; checking = false; identityWaiters = []; generation += 1; handled = {}; reporting = false; },
        fetchDisplay: function (accept, failure) { fetchData('display', accept, failure); },
        fetchAlarms: function (accept, failure) { fetchData('alarms', accept, failure); },
        hasLease: checkLease, expire: expire, subscribe: function (callback) { listeners.push(callback); }};
    document.addEventListener('visibilitychange', function () { if (!document.hidden) resume(); });
    window.addEventListener('pageshow', resume);
    window.addEventListener('storage', function (event) {
        if (event.key === copyKey() && phase === 'paused') { checkRetention(); return; }
        if (event.key === 'webclock.deviceChanged.' + source || event.key === storageKey()) {
            phase = 'unknown'; checked = false; joining += 1; enrolling = false; clear('identity', true); checkIdentity();
        }
    });
    setInterval(expire, 1000);
}());
