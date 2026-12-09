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
    let state;
    let action = 'apply';
    let reconnecting = false;
    let timer;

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
        source.querySelector('[value=generate]').disabled = !!cert;
        source.querySelector('[value=existing]').disabled = !cert;
        fields();

        get('host').hidden = !next.available || (next.writable && !next.recovery_required);
        get('host-hint').textContent = next.recovery_required ? text.recovery : pending ? text.host_confirm :
            next.secure && next.self_mode ? text.self_key_missing : text.host_only;
        get('host-command').textContent = pending ? 'venv/bin/python -m scripts.security_settings confirm' :
            next.recovery_required ? '' : 'venv/bin/python -m scripts.security_settings apply --mode dual --confirm-http' +
                (cert ? '' : ' --local-https LAN_IP');
        get('revert-command').hidden = !pending && !next.recovery_required;
        get('status').textContent = !next.available ?
            (next.reason === 'unsupported' ? text.unsupported : text.unavailable) : changing ? text.testing :
                pending ? text.pending.replace('{seconds}', next.remaining) :
                    next.result ? text[next.result] || text.failure : '';
        reconnecting = changing || pending || next.will_retry;
    }

    async function refresh() {
        clearTimeout(timer);
        try {
            const response = await fetch(api, {cache: 'no-store'});
            if (!response.ok) throw Error();
            render(await response.json());
        } catch (_) {
            get('status').textContent = reconnecting ? text.reconnect : text.unavailable;
            get('fields').disabled = true;
        }
        if (reconnecting) timer = setTimeout(refresh, 2000);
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
            timer = setTimeout(refresh, 1000);
        } catch (error) {
            fail(error);
        } finally {
            get('submit').disabled = false;
        }
    });
    refresh();
}());
