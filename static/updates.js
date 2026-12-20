(function () {
    'use strict';
    var labels = JSON.parse(document.getElementById('update-i18n').textContent);
    var base = document.getElementById('updates').getAttribute('data-api-url');
    var status = document.getElementById('update-status');
    var channel = document.getElementById('update-channel');
    var automatic = document.getElementById('update-auto');
    var check = document.getElementById('update-check');
    var install = document.getElementById('update-install');
    var projectPath = document.getElementById('update-project-path');
    var snapshot = null, pending = false, disconnected = false, disconnectedSince = 0, stopped = false, timer = null, notice = '';
    function text(key) { return labels[document.documentElement.lang][key] || labels.en[key] || key; }
    function localized(node, key) {
        node.setAttribute('data-update-text', key); node.textContent = text(key);
    }
    function date(value) {
        if (!value) return text('never');
        var parsed = new Date(typeof value === 'number' ? value * 1000 : value);
        return isNaN(parsed.getTime()) ? text('never') : parsed.toLocaleString(document.documentElement.lang);
    }
    function busy() { return snapshot && (snapshot.state === 'updating' || snapshot.state === 'checking'); }
    var retryAt = 0, checkRetryAt = 0;
    function setSnapshot(data) {
        snapshot = data;
        retryAt = checkRetryAt = 0;
        if (data.supported && data.self_updates && Number.isFinite(data.self_check_in))
            checkRetryAt = Date.now() + data.self_check_in * 1000;
        if (data.supported && data.installation_type === 'docker') {
            if (Number.isFinite(data.github_retry_in)) retryAt = Date.now() + data.github_retry_in * 1000;
            else if (Number.isFinite(data.github_retry_at)) retryAt = data.github_retry_at * 1000;
        }
    }
    function waitingForGitHub() { return retryAt > Date.now(); }
    function shellQuote(value) { return "'" + value.replace(/'/g, "'\\''") + "'"; }
    function maintenanceCommand() {
        var project = projectPath.value || '', version = snapshot && snapshot.current_version || '';
        if (project.charAt(0) !== '/' || /[\x00-\x1f\x7f]/.test(project) ||
            !/^[0-9]+\.[0-9]+\.[0-9]+(?:-[0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*)?$/.test(version)) return '';
        var url = 'https://github.com/kcayut/webclock/releases/download/v' + version + '/portable_docker_update.sh';
        return 'webclock_tool="$(mktemp)" &&\n' +
            'curl --proto \'=https\' --proto-redir \'=https\' -fsSL ' + shellQuote(url) + ' -o "$webclock_tool" &&\n' +
            'sudo bash "$webclock_tool" --project ' + shellQuote(project) + ' --version ' + shellQuote(version) + ' --refresh-worker';
    }
    function waitMessage() {
        if (waitingForGitHub()) return snapshot.error === 'github_rate_limited' ? 'github_limit' : 'github_wait';
        return checkRetryAt > Date.now() ? 'self_check_wait' : '';
    }
    function message(wait) {
        if (disconnected && Date.now() - disconnectedSince >= 120000) return 'reconnect_long';
        if (disconnected) return snapshot && snapshot.state === 'updating' ? 'reconnecting' : 'connection_lost';
        if (pending) return 'saving';
        if (notice) return notice;
        if (!snapshot) return 'loading';
        if (snapshot.installation_type === 'ha_app') return 'ha_managed_hint';
        if (!snapshot.supported) return snapshot.reason === 'not_configured' ? 'not_configured' : 'unsupported';
        if (!snapshot.writable && !snapshot.self_updates) return 'self_update_unavailable';
        if (snapshot.state === 'checking') return 'checking';
        if (snapshot.state === 'updating') return labels.en['phase_' + snapshot.phase] ? 'phase_' + snapshot.phase : 'updating';
        if (snapshot.result === 'manual_recovery') return 'manual_recovery';
        if (snapshot.result === 'rolled_back') return 'rolled_back';
        if (snapshot.state === 'interrupted') return 'interrupted';
        if (wait && wait !== 'self_check_wait') return wait;
        if (snapshot.error === 'github_rate_limited') return wait || 'github_retry';
        if (snapshot.state === 'failed' || snapshot.error) return 'failed';
        if (snapshot.update_available) return 'available';
        if (snapshot.result === 'updated' || snapshot.result === 'success') return 'updated';
        if (snapshot.channel === 'stable' && String(snapshot.current_version).indexOf('-') !== -1) return 'waiting_stable';
        return snapshot.last_checked ? 'up_to_date' : 'not_checked';
    }
    function render() {
        var wait = waitMessage(), key = message(wait);
        localized(status, key);
        // Keep the last check result and recovery instructions visible during a cooldown.
        if (wait && !pending && !busy() && !disconnected && !notice) {
            var deadline = wait === 'self_check_wait' ? checkRetryAt : retryAt;
            var hint = text(wait).replace('{time}', date(deadline / 1000));
            if (wait !== 'self_check_wait' && checkRetryAt > retryAt)
                hint += ' ' + text('self_check_wait').replace('{time}', date(checkRetryAt / 1000));
            status.textContent = key === wait ? hint : text(key) + ' ' + hint;
        }
        status.classList.toggle('error', ['failed', 'manual_recovery', 'rolled_back', 'request_failed', 'update_key_invalid', 'reload_page', 'sign_in'].indexOf(key) !== -1);
        var ready = !!(!stopped && snapshot && snapshot.supported && !pending && !busy() && !disconnected);
        var enabled = ready && snapshot.writable;
        var selfUpdates = !!(snapshot && snapshot.self_updates);
        document.getElementById('update-key-field').hidden = !selfUpdates || !snapshot.writable;
        document.getElementById('update-key-setup').hidden = !selfUpdates || !snapshot.supported || snapshot.writable;
        check.disabled = !!wait || !(ready && (selfUpdates || snapshot.writable));
        channel.disabled = automatic.disabled = !enabled || selfUpdates;
        install.disabled = waitingForGitHub() || !enabled || !snapshot.update_available;
        var isDocker = snapshot && snapshot.installation_type === 'docker';
        var isHa = snapshot && snapshot.installation_type === 'ha_app';
        if (!projectPath.value && snapshot && typeof snapshot.project_path === 'string') projectPath.value = snapshot.project_path;
        var maintenance = isDocker ? maintenanceCommand() : '';
        document.getElementById('update-worker-cmd').textContent = maintenance;
        document.getElementById('update-worker').hidden = !isDocker;
        document.getElementById('update-worker-version').textContent = snapshot && snapshot.worker_version || '—';
        document.getElementById('update-worker-hint').hidden = !isDocker ||
            (snapshot.worker_version && snapshot.worker_version === snapshot.current_version);
        document.getElementById('update-host-settings').hidden = !snapshot || isHa || !selfUpdates || !snapshot.supported;
        document.getElementById('update-host-settings-cmd').textContent =
            'sudo python3 ' + (isDocker ? '/usr/local/lib/webclock-docker-updater/update_settings.py --kind docker' : 'scripts/update_settings.py') + ' --auto-update off';
        var enablePanel = document.getElementById('update-enable');
        enablePanel.hidden = !snapshot || snapshot.reason !== 'not_configured' || isHa;
        var enableTitle = document.getElementById('update-enable-title');
        var enableHint = document.getElementById('update-enable-hint');
        var enableCmd = document.getElementById('update-enable-cmd');
        if (enableTitle) localized(enableTitle, isDocker ? 'docker_enable_title' : 'enable_title');
        if (enableHint) localized(enableHint, isDocker ? 'docker_enable_hint' : 'enable_hint');
        if (enableCmd) {
            enableCmd.textContent = isDocker ? maintenance : 'sudo bash scripts/enable_updates.sh';
            enableCmd.style && (enableCmd.style.whiteSpace = 'pre-wrap');
        }

        var haPanel = document.getElementById('update-ha-app');
        if (haPanel) {
            haPanel.hidden = !isHa;
            var haLink = document.getElementById('update-ha-link');
            if (haLink && snapshot) {
                haLink.href = '/config/updates';
            }
        }

        var reconnectHelp = document.getElementById('update-reconnect-help');
        reconnectHelp.hidden = !(disconnected && Date.now() - disconnectedSince >= 120000);
        var reconnectText = document.getElementById('update-reconnect-text');
        var reconnectCmd = document.getElementById('update-reconnect-cmd');
        if (reconnectText) localized(reconnectText, isDocker ? 'docker_reconnect_help' : 'reconnect_help');
        if (reconnectCmd) reconnectCmd.textContent = isDocker ? 'docker compose logs --tail 50 && systemctl status webclock-docker-updater' : 'systemctl status webclock webclock-updater';

        document.getElementById('update-auto-paused').hidden = !snapshot || !snapshot.auto_update_paused;
        if (!snapshot) return;
        document.getElementById('update-current').textContent = snapshot.current_version || '—';
        document.getElementById('update-latest').textContent = snapshot.latest_version || '—';
        document.getElementById('update-last-checked').textContent = date(snapshot.last_checked);
        document.getElementById('update-next-check').textContent = date(snapshot.next_check);
        channel.value = snapshot.channel || 'stable'; automatic.checked = !!snapshot.auto_update;
        localized(document.getElementById('update-channel-hint'), channel.value === 'beta' ? 'beta_hint' : 'stable_hint');
        var link = document.getElementById('update-release-link');
        var safeUrl = /^https:\/\/github\.com\/kcayut\/webclock\/releases\/tag\/v[0-9A-Za-z.+-]+$/.test(snapshot.release_url || '');
        document.getElementById('update-release').hidden = !snapshot.latest_version;
        link.hidden = !safeUrl;
        if (safeUrl) link.href = snapshot.release_url;
        else link.removeAttribute('href');
        document.getElementById('update-notes').textContent = snapshot.release_notes || text('no_notes');
    }
    function schedule() {
        window.clearTimeout(timer);
        var delay = busy() || disconnected ? 3000 : 30000;
        if (!disconnected) {
            var now = Date.now();
            if (retryAt > now) delay = Math.min(delay, retryAt - now);
            if (checkRetryAt > now) delay = Math.min(delay, checkRetryAt - now);
        }
        if (!stopped) timer = window.setTimeout(refresh, delay);
    }
    function request(path, data) {
        var headers = {'Content-Type': 'application/json', 'X-CSRF-Token': document.getElementById('csrf-token').content};
        if (path === '/install' && snapshot && snapshot.self_updates) {
            var field = document.getElementById('update-key');
            headers['X-WebClock-Update-Key'] = field.value.trim();
            field.value = '';
        }
        return fetch(base + path, {method: data === undefined ? 'GET' : 'POST', credentials: 'same-origin',
            headers: headers,
            body: data === undefined ? undefined : JSON.stringify(data)}).then(function (response) {
            if (response.redirected || response.status === 401) throw new Error('sign_in');
            if (response.status === 403) {
                return response.json().then(function (result) {
                    if (result && result.code === 'update_key_invalid') throw new Error('update_key_invalid');
                    if (result && result.code === 'csrf_failed') throw new Error('reload_page');
                    if (result && result.code === 'self_update_unavailable') throw new Error('request_failed');
                    throw new Error('sign_in');
                }, function () { throw new Error('sign_in'); });
            }
            if (response.status === 409) {
                return response.json().then(function (result) {
                    if (result && result.code === 'github_retry_later' && result.status) return result.status;
                    throw new Error('request_failed');
                }, function () { throw new Error('request_failed'); });
            }
            if (!response.ok) throw new Error('request_failed');
            return response.json();
        });
    }
    var queuedChange = null;
    function refresh() {
        if (pending || stopped) return;
        pending = true; render();
        return request('').then(function (data) {
            setSnapshot(data); disconnected = false; disconnectedSince = 0; notice = '';
        }).catch(function (error) {
            if (error.message === 'sign_in') { notice = 'sign_in'; disconnected = false; stopped = true; }
            else { if (!disconnected) disconnectedSince = Date.now(); disconnected = true; }
        }).then(function () {
            pending = false;
            if (queuedChange) {
                var next = queuedChange;
                queuedChange = null;
                change(next.path, next.data);
            } else {
                render();
                schedule();
            }
        });
    }
    function change(path, data) {
        // A poll can discover a cooldown while an action is queued.
        if ((path === '/install' && waitingForGitHub()) || (path === '/check' && waitMessage())) {
            render(); schedule(); return;
        }
        if (busy() || disconnected) { render(); schedule(); return; }
        if (pending) {
            queuedChange = {path: path, data: data};
            return;
        }
        window.clearTimeout(timer); pending = true; notice = ''; render();
        return request(path, data).then(function (result) {
            setSnapshot(result); disconnected = false; disconnectedSince = 0;
        }).catch(function (error) {
            if (error.message === 'sign_in' || error.message === 'reload_page') { notice = error.message; stopped = true; }
            else if (error.message === 'request_failed' || error.message === 'update_key_invalid') notice = error.message;
            else {
                if (!disconnected) disconnectedSince = Date.now(); disconnected = true;
                // The server may have accepted the install before restarting. Only poll; never resubmit it.
                if (path === '/install') snapshot.state = 'updating';
            }
        }).then(function () {
            pending = false;
            if (queuedChange) {
                var next = queuedChange;
                queuedChange = null;
                change(next.path, next.data);
            } else {
                render();
                schedule();
            }
        });
    }
    check.addEventListener('click', function () { change('/check', {}); });
    projectPath.addEventListener('input', render);
    install.addEventListener('click', function () {
        if (snapshot && snapshot.self_updates && !document.getElementById('update-key').value.trim()) {
            notice = 'update_key_invalid'; render(); document.getElementById('update-key').focus(); return;
        }
        if (snapshot && snapshot.update_available) change('/install', {expected_version: snapshot.latest_version});
    });
    function saveSettings() {
        if (!snapshot) return;
        var selected = channel.value;
        if (selected === 'beta' && snapshot.channel !== 'beta' && !window.confirm(text('beta_confirm'))) {
            render(); return;
        }
        change('/settings', {channel: selected, auto_update: automatic.checked});
    }
    channel.addEventListener('change', saveSettings); automatic.addEventListener('change', saveSettings);
    window.applyManagementLanguage = function (language) {
        document.querySelectorAll('[data-update-text]').forEach(function (node) {
            node.textContent = labels[language][node.getAttribute('data-update-text')];
        });
        document.title = text('title') + ' · WebClock'; render();
    };
    window.addEventListener('pagehide', function () { document.getElementById('update-key').value = ''; stopped = true; window.clearTimeout(timer); });
    window.addEventListener('pageshow', function () {
        if (stopped && notice !== 'sign_in' && notice !== 'reload_page') {
            stopped = false;
            schedule();
            refresh();
        }
    });
    if (typeof document.addEventListener === 'function') {
        document.addEventListener('visibilitychange', function () {
            if (document.visibilityState === 'visible' && stopped && notice !== 'sign_in' && notice !== 'reload_page') {
                stopped = false;
                schedule();
                refresh();
            }
        });
    }
    refresh();
}());
