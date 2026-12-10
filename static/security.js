(function () {
    'use strict';
    const page = document.getElementById('security');
    const get = (name) => document.getElementById('security-' + name);
    const dictionaries = JSON.parse(get('i18n').textContent);
    const text = dictionaries[document.documentElement.lang] || dictionaries['zh-TW'];
    const api = page.dataset.apiUrl;
    const credential = get('credential');
    const dialog = get('dialog');
    const mode = get('mode');
    const source = get('source');
    const activityFilter = get('activity-filter');
    const hostCommand = 'venv/bin/python -m scripts.security_settings ';
    const activityTypes = {
        connection_apply: 'connection', connection_confirm: 'connection', connection_revert: 'connection',
        certificate_import: 'connection', certificate_generate: 'connection',
        invite_create: 'pairing', invite_close: 'pairing', device_join: 'pairing', device_unpair: 'pairing',
        device_revoke: 'access', client_revoke: 'access'
    };
    let state;
    let action = 'apply';
    let reconnecting = false;
    let timer;
    let requestNumber = 0;
    const dateFormat = new Intl.DateTimeFormat(document.documentElement.lang, {
        year: 'numeric', month: '2-digit', day: '2-digit', hour: '2-digit', minute: '2-digit'
    });

    function link(node, href, management = true) {
        node.textContent = href || '—';
        if (href && management) node.href = href + '/security';
        else node.removeAttribute('href');
    }

    function httpUrl(port) {
        return 'http://' + window.location.hostname + (Number(port) === 80 ? '' : ':' + port);
    }

    function fields() {
        const usesTls = mode.value !== 'http';
        get('tls-fields').hidden = !usesTls;
        get('hostname-field').hidden = !usesTls || source.value === 'existing';
        get('hostname').required = !get('hostname-field').hidden;
        get('files').hidden = !usesTls || source.value !== 'import';
        get('cert-file').required = get('key-file').required = !get('files').hidden;
    }

    function formatDate(value) {
        const stamp = Date.parse(value);
        return Number.isFinite(stamp) ? dateFormat.format(stamp) : '—';
    }

    function row(title, details) {
        const item = document.createElement('li');
        const main = document.createElement('div');
        const heading = document.createElement('strong');
        const caption = document.createElement('small');
        heading.textContent = title;
        caption.textContent = details;
        main.append(heading, caption);
        item.append(main);
        return item;
    }

    async function cancelInvite(invite, button) {
        if (!window.confirm(text.close_invite_confirm.replace('{name}', () => invite.group_name || text.device_pairing_invite))) return;
        button.disabled = true;
        let result = text.close_invite_failed;
        try {
            const response = await fetch(invite.cancel_url, {
                method: 'DELETE', credentials: 'same-origin', cache: 'no-store',
                headers: {'If-Match': '"' + invite.revision + '"',
                          'X-CSRF-Token': document.getElementById('csrf-token').content}
            });
            if (response.ok) result = text.invite_closed;
            else if (response.status === 412) result = text.invite_changed;
        } catch (_) {
            // Reload to show the authoritative state if the response was lost.
        }
        if (await refresh()) get('invite-status').textContent = result;
        button.disabled = false;
    }

    function renderOverview(next) {
        const tls = window.location.protocol === 'https:';
        get('browser-connection').textContent = tls ? 'HTTPS' : text.browser_http;
        const httpAccess = next.http_login ? text.http_login_allowed : next.self_mode ? text.http_self : text.http_login_required;
        get('http-access').textContent = next.available && !next.http_enabled ? text.http_off :
            !next.available && tls ? '—' : [httpAccess, next.lan_http && text.lan_only].filter(Boolean).join(' · ');
        const deadline = Date.parse(next.certificate && next.certificate.expires);
        const remaining = deadline - next.server_time;
        const validity = get('cert-validity');
        validity.textContent = Number.isFinite(remaining) ?
            (remaining <= 0 ? text.certificate_expired :
                (remaining <= 30 * 86400000 ? text.certificate_due : text.certificate_remaining)
                    .replace('{days}', Math.ceil(remaining / 86400000))) :
            (next.certificate ? text.unreadable : next.available ? text.no_certificate : '—');
        validity.classList.toggle('security-attention', remaining <= 30 * 86400000);
        get('devices-online').textContent = Number.isInteger(next.https_online) ?
            text.device_summary.replace('{online}', next.https_online)
                .replace('{known}', next.https_known).replace('{unknown}', next.unknown_devices) : '—';
    }

    function renderInvites(next) {
        const invites = next.invites || [];
        get('invite-status').textContent = next.invites ? (invites.length ? '' : text.no_invites) : text.invites_failed;
        get('invite-rows').replaceChildren(...invites.map((invite) => {
            const name = invite.group_name || text.device_pairing_invite;
            const item = row(name, text.invite_details.replace('{expires}', formatDate(invite.expires_at))
                .replace('{remaining}', invite.remaining));
            const button = document.createElement('button');
            button.type = 'button';
            button.textContent = text.close_invite;
            button.setAttribute('aria-label', text.close_invite_named.replace('{name}', () => name));
            button.addEventListener('click', () => cancelInvite(invite, button));
            item.append(button);
            return item;
        }));
    }

    function renderActivity(next) {
        const events = next.activity || [];
        const category = activityFilter.value;
        const matching = category === 'all' ? events : events.filter((event) => activityTypes[event.action] === category);
        get('activity-status').textContent = !next.activity ? text.activity_failed : !events.length ? text.no_activity :
            matching.length ? '' : text.activity_filter_empty;
        get('activity-rows').replaceChildren(...matching.map((event) => {
            const target = event.target && (['http', 'https', 'dual'].includes(event.target) ?
                text[event.target] : event.target);
            const actor = event.actor === 'admin' && next.administrator ? next.administrator : text['actor_' + event.actor];
            const item = row(text['event_' + event.action] || text.activity,
                [formatDate(event.stamp), actor, event.target_name || target].filter(Boolean).join(' · '));
            const result = document.createElement('span');
            result.textContent = text['result_' + event.result] || '—';
            item.append(result);
            return item;
        }));
    }

    function renderHost(next, pending) {
        const host = get('host');
        host.hidden = !next.available || next.result === 'changing' || (next.writable && !next.recovery_required);
        if (host.hidden) return;

        const httpsEntry = !next.secure && next.https_enabled && !next.legacy_pairing && next.https_url;
        let title = text.host_https_title;
        let hint = text.host_https_hint;
        let command = '';
        let href = '';
        let canRevert = false;
        if (next.recovery_required) {
            title = text.host_recovery_title;
            hint = text.recovery;
            command = hostCommand + 'revert';
        } else if (httpsEntry) {
            title = pending ? text.host_https_confirm_title : text.host_https_title;
            hint = pending ? text.host_https_confirm : text.host_https_hint;
            href = httpsEntry + '/security';
        } else if (pending) {
            title = text.host_confirm_title;
            hint = text.host_confirm;
            command = hostCommand + 'confirm';
            canRevert = true;
        } else if (next.secure && next.self_mode) {
            title = text.self_key_title;
            hint = text.self_key_missing;
        } else if (!next.https_enabled || next.legacy_pairing) {
            title = text.host_enable_title;
            hint = next.certificate ? text.host_enable_saved : text.host_enable_new;
            command = hostCommand + 'apply --mode dual --confirm-http' +
                (next.certificate ? '' : ' --local-https LAN_IP');
        } else {
            hint = text.host_https_missing;
        }
        get('host-title').textContent = title;
        get('host-hint').textContent = hint;
        get('host-action').hidden = !href;
        if (href) get('host-link').href = href;
        else get('host-link').removeAttribute('href');
        get('host-command').textContent = command;
        get('host-command').hidden = !command;
        get('host-revert').hidden = !canRevert;
    }

    function render(next) {
        if (!state || state.revision !== next.revision) {
            mode.value = next.mode || 'http';
            get('http-port').value = next.http_port || 80;
            if (next.https_url || next.certificate) source.value = 'existing';
            else source.value = 'generate';
            if (next.https_url) get('hostname').value = new URL(next.https_url).hostname.replace(/^\[|\]$/g, '');
        }
        state = next;
        const changing = next.result === 'changing';
        const pending = next.pending && !changing;
        const canEdit = next.writable && !pending && !changing && !next.recovery_required;
        get('fields').disabled = !canEdit;
        get('pending-actions').hidden = !next.writable || !pending;
        get('legacy').hidden = !next.legacy_pairing;
        get('current').textContent = text[next.mode] || '—';
        link(get('http-url'), next.http_enabled && next.http_port ? httpUrl(next.http_port) : '');
        link(get('https-url'), next.https_enabled ? next.https_url : '', !next.legacy_pairing);
        get('certificate-title').textContent = text.certificate;
        const cert = next.certificate;
        get('cert-details').hidden = !cert || cert.unreadable;
        get('cert-empty').hidden = !!cert && !cert.unreadable;
        get('cert-empty').textContent = cert && cert.unreadable ? text.unreadable : text.no_certificate;
        ['subject', 'issuer', 'expires', 'fingerprint'].forEach((name) => {
            get(name).textContent = cert && cert[name] || '';
        });
        get('ca').hidden = !next.has_ca || !next.secure;
        renderOverview(next);
        renderInvites(next);
        renderActivity(next);
        source.querySelector('[value=generate]').disabled = !!cert;
        source.querySelector('[value=existing]').disabled = !cert;
        fields();

        renderHost(next, pending);
        get('status').textContent = !next.available ?
            (next.reason === 'unsupported' ? text.unsupported : text.unavailable) : changing ? text.testing :
                pending ? text.pending.replace('{seconds}', next.remaining) :
                    next.result ? text[next.result] || text.failure : '';
        reconnecting = changing || pending || next.will_retry;
    }

    async function refresh() {
        clearTimeout(timer);
        const sequence = ++requestNumber;
        try {
            const response = await fetch(api, {cache: 'no-store'});
            if (!response.ok) throw Error();
            const next = await response.json();
            if (sequence !== requestNumber) return false;
            render(next);
            const firstInvite = next.invites && next.invites[0];
            if (reconnecting) timer = setTimeout(refresh, 2000);
            else if (firstInvite) {
                timer = setTimeout(refresh, Math.max(1000, Date.parse(firstInvite.expires_at) - next.server_time + 200));
            }
            return true;
        } catch (_) {
            if (sequence !== requestNumber) return false;
            get('status').textContent = reconnecting ? text.reconnect : text.unavailable;
            if (!state) {
                get('invite-status').textContent = text.invites_failed;
                get('activity-status').textContent = text.activity_failed;
            }
            get('fields').disabled = true;
            if (reconnecting) timer = setTimeout(refresh, 2000);
            return false;
        }
    }

    function review(operation) {
        action = operation;
        const turningOff = action === 'apply' && mode.value === 'http';
        const changesHttp = action === 'apply' && state.http_enabled &&
            (mode.value === 'https' || Number(get('http-port').value) !== state.http_port);
        const usesHttp = action === 'apply' && mode.value !== 'https';
        const replacing = action === 'apply' && mode.value !== 'http' && source.value === 'import' && !!state.certificate;
        const warning = turningOff && (state.https_enabled || state.https_known || state.unknown_devices);
        const warningRestart = action === 'apply' && !turningOff && mode.value !== state.mode && state.https_online;
        get('warning').hidden = !warning && !warningRestart;
        get('warning').textContent = (warning ? text.warning : text.warning_restart).replace('{online}', state.https_online || 0)
            .replace('{offline}', Math.max(0, (state.https_known || 0) - (state.https_online || 0)))
            .replace('{unknown}', state.unknown_devices || 0);
        get('http-warning').hidden = !changesHttp;
        get('http-warning').textContent = text.http_warning;
        get('http-confirm-field').hidden = !usesHttp && !changesHttp;
        get('http-confirm-text').textContent = turningOff ? text.confirm_http :
            changesHttp ? text.confirm_http_change : text.confirm_plain;
        get('identity-confirm-field').hidden = !replacing;
        get('http-confirm').checked = get('identity-confirm').checked = false;
        get('http-confirm').required = usesHttp || changesHttp;
        get('identity-confirm').required = replacing;
        get('credential-label').textContent = state.self_mode ? text.credential_key : text.credential_password;
        get('submit').textContent = text[action];
        get('dialog-error').hidden = true;
        credential.value = '';
        dialog.showModal();
    }

    function fail(error) {
        get('dialog-error').textContent = text[error.message] || text.failure;
        get('dialog-error').hidden = false;
    }

    async function inputs() {
        const data = {
            revision: state.revision, mode: mode.value, http_port: Number(get('http-port').value),
            source: mode.value === 'http' ? 'existing' : source.value, hostname: get('hostname').value.trim(),
            material: null, confirm_http: get('http-confirm').checked,
            confirm_identity: get('identity-confirm').checked,
        };
        if (data.source === 'import') {
            const files = ['cert', 'key', 'ca'].map((name) => get(name + '-file').files[0]);
            if (!files[0] || !files[1] || files.reduce((size, file) => size + (file ? file.size : 0), 0) > 32000) {
                throw Error('invalid_request');
            }
            const [certificate, key, ca] = await Promise.all(files.map((file) => file ? file.text() : ''));
            data.material = {certificate, key, ca};
        }
        return data;
    }

    get('form').addEventListener('submit', async (event) => {
        event.preventDefault();
        if (!state || !state.writable) return;
        const revision = state.revision;
        await refresh();
        if (!get('fields').disabled && state.revision === revision) review('apply');
    });
    mode.addEventListener('change', fields);
    activityFilter.addEventListener('change', () => { if (state) renderActivity(state); });
    get('refresh').addEventListener('click', refresh);
    source.addEventListener('change', fields);
    get('confirm').addEventListener('click', () => review('confirm'));
    get('revert').addEventListener('click', () => review('revert'));
    get('cancel').addEventListener('click', () => dialog.close());
    dialog.addEventListener('close', () => { credential.value = ''; });
    get('dialog-form').addEventListener('submit', async (event) => {
        event.preventDefault();
        get('submit').disabled = true;
        try {
            const data = action === 'apply' ? await inputs() : {revision: state.revision};
            data.credential = credential.value;
            credential.value = '';
            const response = await fetch(api + '/' + action, {
                method: 'POST', credentials: 'same-origin', cache: 'no-store',
                headers: {'Content-Type': 'application/json',
                          'X-CSRF-Token': document.getElementById('csrf-token').content},
                body: JSON.stringify(data)
            });
            if (!response.ok) throw Error((await response.json()).code);
            dialog.close();
            get('fields').disabled = true;
            get('pending-actions').hidden = true;
            reconnecting = true;
            if (action === 'apply') {
                if (data.mode !== 'https') link(get('http-url'), httpUrl(data.http_port));
                if (data.mode !== 'http' && state.https_url) link(get('https-url'), state.https_url);
            }
            get('status').textContent = text.testing;
            clearTimeout(timer);
            timer = setTimeout(refresh, 1000);
        } catch (error) {
            fail(error);
        } finally {
            get('submit').disabled = false;
        }
    });
    refresh();
}());
