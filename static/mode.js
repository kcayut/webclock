(function () {
    'use strict';
    var labels = JSON.parse(document.getElementById('mode-i18n').textContent);
    var accounts = JSON.parse(document.getElementById('mode-accounts').textContent);
    var form = document.getElementById('mode-form'), preview = null, busy = false;
    var target = document.getElementById('mode-target'), primary = document.getElementById('mode-primary');
    var apply = document.getElementById('mode-apply'), status = document.getElementById('mode-status');
    var confirmShared = document.getElementById('mode-confirm'), decision = document.getElementById('mode-decision');
    function text(key) { return labels[document.documentElement.lang][key] || labels[document.documentElement.lang].error; }
    function setStatus(key) { status.dataset.modeText = key; status.textContent = text(key); }
    function url(path) { return window.webclockUrl ? window.webclockUrl(path) : path; }
    function request(path, method, data) {
        return fetch(url(path), {method: method, credentials: 'same-origin',
            headers: {'Content-Type': 'application/json', 'X-CSRF-Token': document.getElementById('csrf-token').content},
            body: data === undefined ? undefined : JSON.stringify(data)}).then(function (response) {
                return response.json().then(function (body) { if (!response.ok) throw new Error(body.code); return body; });
            });
    }
    function input() {
        var username = document.getElementById('mode-username');
        return {mode: target.value, primary_owner_id: primary.value, password: document.getElementById('mode-password').value,
            username: username ? username.value : undefined, confirm_shared: !!confirmShared && confirmShared.checked};
    }
    function invalidate() {
        preview = null;
        if (apply) apply.disabled = true;
        if (confirmShared) confirmShared.checked = false;
        if (status.dataset.modeText === 'ready') { delete status.dataset.modeText; status.textContent = ''; }
        renderPreview();
    }
    function counts(row, keys) {
        return keys.map(function (key) { return text(key) + ' ' + Number(row[key]); }).join(' · ');
    }
    function renderPreview() {
        var box = document.getElementById('mode-preview'); if (!box) return; box.textContent = '';
        decision.hidden = !preview;
        if (!preview) return;
        var summary = document.createElement('p');
        summary.textContent = text('public');
        box.appendChild(summary);
        preview.spaces.forEach(function (space) {
            var row = document.createElement('article'), title = document.createElement('strong'), details = document.createElement('p');
            title.textContent = space.username + ' · ' + text(space.active ? 'active' : 'dormant');
            details.textContent = counts(space, ['settings', 'sources', 'private_urls', 'reminders', 'schedules', 'events', 'groups', 'devices']);
            row.appendChild(title); row.appendChild(details);
            var broadcast = preview.public_content.find(function (item) { return item.owner_id === space.owner_id; });
            var change = document.createElement('p');
            change.textContent = text('broadcasts') + ' ' + (broadcast ? broadcast.before + ' → ' + broadcast.after : '0 → 0');
            row.appendChild(change);
            var shared = preview.shared_content;
            if (shared.owner_id === space.owner_id) {
                var note = document.createElement('p');
                note.textContent = text(preview.mode === 'self' ? 'share_start' : 'share_stop') + ' ' +
                    counts(shared, ['reminders', 'sources', 'calendar_targets', 'schedules']);
                row.appendChild(note);
            }
            box.appendChild(row);
        });
    }
    var editor = document.getElementById('account-edit'), editForm = document.getElementById('account-edit-form');
    function updateAccount(account, changes) {
        busy = true;
        return request('/api/accounts/' + encodeURIComponent(account.owner_id), changes ? 'PATCH' : 'DELETE', changes)
            .then(function (result) {
                if (result.signed_out) { window.location.replace(url('/login')); return; }
                invalidate();
                var index = accounts.indexOf(account);
                if (result.account) accounts[index] = result.account;
                else accounts.splice(index, 1);
                if (primary && primary.options) {
                    var selected = primary.value;
                    primary.options.length = 1;
                    accounts.filter(function (a) { return a.enabled; }).forEach(function (a) {
                        primary.add(new Option(a.username, a.owner_id));
                    });
                    primary.value = selected;
                }
                if (editor && editor.open) editor.close();
                renderAccounts();
                setStatus('updated');
            }).finally(function () { busy = false; });
    }
    if (editor) editor.addEventListener('close', function () {
        editForm.reset(); document.getElementById('account-edit-error').textContent = '';
    });
    function editAccount(account, action) {
        var reset = action === 'reset_password', replacement = document.getElementById('account-replacement');
        document.getElementById('account-edit-title').textContent = text(action) + ' · ' + account.username;
        document.getElementById('reset-field').hidden = !reset;
        replacement.disabled = !reset; replacement.required = reset;
        editForm.onsubmit = function (event) {
            event.preventDefault(); if (busy) return;
            var changes = {current_password: document.getElementById('edit-current').value};
            if (reset) changes.password = replacement.value;
            else changes.role = action === 'promote' ? 'admin' : 'member';
            updateAccount(account, changes).catch(function (error) {
                document.getElementById('account-edit-error').textContent = text(error.message);
            });
        };
        editor.showModal();
    }
    function renderAccounts() {
        var list = document.getElementById('accounts-list'); if (!list) return;
        list.textContent = '';
        accounts.forEach(function (account) {
            var row = document.createElement('p'), name = document.createElement('span');
            name.textContent = account.username + ' · ' + text(account.role) +
                (account.enabled ? '' : ' · ' + text('disabled')) + ' ';
            row.appendChild(name);
            function action(label, handler) {
                var button = document.createElement('button'); button.type = 'button';
                button.textContent = text(label);
                button.onclick = function () { if (!busy) handler(label); };
                row.appendChild(button);
            }
            if (editor) {
                action('reset_password', function (label) { editAccount(account, label); });
                if (account.can_change_role) action(account.role === 'admin' ? 'demote' : 'promote',
                    function (label) { editAccount(account, label); });
            }
            function modify(label) {
                if (!window.confirm(account.username + ' · ' + text(label) + '\n' + text('account_confirm'))) return;
                updateAccount(account, label === 'delete' ? undefined : {enabled: !account.enabled})
                    .catch(function (error) { setStatus(error.message); });
            }
            if (!account.enabled || account.can_disable !== false) action(account.enabled ? 'disable' : 'enable', modify);
            if (account.can_delete !== false) action('delete', modify);
            list.appendChild(row);
        });
    }
    function changed(event) {
        if (event.target.id === 'mode-confirm') {
            apply.disabled = busy || !preview || (target.value === 'self' && !event.target.checked);
        } else invalidate();
    }
    if (form) form.addEventListener('input', changed);
    if (form) form.addEventListener('change', changed);
    if (form) form.onsubmit = function (event) {
        event.preventDefault(); if (busy) return; invalidate(); busy = true;
        var sent = JSON.stringify(input());
        request('/api/mode/preview', 'POST', input()).then(function (data) {
            if (JSON.stringify(input()) !== sent) return;
            preview = data; renderPreview();
            apply.disabled = target.value === 'self' && !input().confirm_shared;
            setStatus('ready');
        }).catch(function (error) { setStatus(error.message); }).finally(function () { busy = false; });
    };
    if (apply) apply.onclick = function () {
        if (busy || !preview || apply.disabled) return;
        busy = true; apply.disabled = true;
        var data = input(); data.revision = preview.revision; data.generation = preview.generation;
        request('/api/mode/switch', 'POST', data).then(function (result) {
            document.getElementById('mode-password').value = '';
            window.location.href = url(result.mode === 'managed' ? '/login' : '/admin');
        }).catch(function (error) { busy = false; invalidate(); setStatus(error.message); });
    };
    var create = document.getElementById('account-create');
    if (create) create.onsubmit = function (event) {
        event.preventDefault(); if (busy) return; busy = true;
        request('/api/accounts', 'POST', {username: document.getElementById('account-name').value,
            password: document.getElementById('account-password').value}).then(function (result) {
            accounts.push(result.account); renderAccounts(); create.reset(); invalidate();
            if (primary) {
                var option = document.createElement('option'); option.value = result.account.owner_id;
                option.textContent = result.account.username; primary.appendChild(option);
            }
            setStatus('created');
        }).catch(function (error) { setStatus(error.message); }).finally(function () { busy = false; });
    };
    window.applyManagementLanguage = function () {
        document.querySelectorAll('[data-mode-text]').forEach(function (node) { node.textContent = text(node.dataset.modeText); });
        document.title = text('title') + ' · WebClock'; renderPreview(); renderAccounts();
    };
    renderAccounts();
}());
