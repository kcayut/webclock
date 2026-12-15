(() => {
    'use strict';
    const $ = id => document.getElementById(id);
    const i18n = JSON.parse($('voice-i18n').textContent);
    let t = i18n[document.documentElement.lang] || i18n.en;
    let plan, devices = [], timer, generation = 0, pending = false;
    const word = id => id === 'wake' || id === 'stop';
    function name(id) {
        const [tool, action] = id.split('.');
        if (word(id)) return t['train_' + id];
        if (id === 'display.show_page') return t.sim_show_page.replace('{page}', t.sim_calendar);
        if (action === 'create') return t['sim_' + tool + '_create'];
        if (['display', 'clock'].includes(tool)) return t['sim_' + action];
        if (tool === 'sound') return t.sim_sound_stop;
        return (tool === 'timer' ? t.sim_timer_tool : t['sim_' + tool]) + ' · ' +
            t['sim_' + (action === 'status' ? 'status_action' : action)];
    }
    function node(tag, text) {
        const el = document.createElement(tag);
        if (text != null) el.textContent = text;
        return el;
    }
    function message(id, text) {
        $(id).textContent = text || '';
        $(id).hidden = !text;
    }
    function lessons(onlyChecked = true) {
        return Array.from($('plan').querySelectorAll('.take')).filter(row =>
            !onlyChecked || row.querySelector('input').checked).map(row => ({
                id: row.dataset.id, text: row.querySelector('.word')?.value ?? row.querySelector('small').textContent,
                repeat: Number(row.querySelector('select')?.value || 4),
                checked: row.querySelector('input').checked
            }));
    }
    function repeats(select, min, value) {
        select.replaceChildren();
        for (let i = min; i <= 8; ++i) select.add(new Option(i + ' ' + t.train_unit, i));
        select.value = Math.max(min, value);
    }
    function count() {
        const selected = lessons();
        const all = $('select-all');
        all.checked = selected.length === $('plan').querySelectorAll('.take').length;
        all.indeterminate = !!selected.length && !all.checked;
        const min = selected.some(row => word(row.id)) || !selected.length ? 4 : 2;
        if (Number($('all-reps').options[0].value) !== min) repeats($('all-reps'), min, $('all-reps').value);
        $('apply-all').disabled = !selected.length;
        const total = selected.reduce((n, row) => n + row.repeat, 0);
        $('count').textContent = total + ' ' + t.train_unit;
        $('start').disabled = !total || pending;
    }
    function showPlan(draft) {
        repeats($('all-reps'), 4, $('all-reps').value || 4);
        if (!draft) {
            $('name').value = plan.draft?.name ?? t.train_default;
            draft = plan.draft?.lessons;
        }
        message('resume', plan.resume && t.train_resume.replace('{count}', plan.resume));
        $('words').replaceChildren();
        $('commands').replaceChildren();
        const examples = $('reference').querySelector('ul');
        examples.replaceChildren();
        $('capability').textContent = plan.reported ? t.train_report : t.train_sample;
        $('stt-hint').textContent = plan.engine ? t.train_last : t.train_disabled;
        for (const {id, text, trainable} of plan.lessons) {
            if (!trainable || (!word(id) && !plan.engine)) {
                examples.append(node('li', name(id) + ' · ' + text));
                continue;
            }
            const prev = draft?.find(item => item.id === id);
            const row = node('div'), label = node('label'), check = node('input'), title = node('span', name(id));
            row.className = 'take';
            row.dataset.id = id;
            check.type = 'checkbox';
            check.checked = draft ? !!prev && prev.checked !== false :
                word(id) || ['timer.start', 'clock.speak_time'].includes(id);
            label.append(check, title);
            row.append(label);
            if (word(id)) {
                const field = node('input');
                field.type = 'text';
                field.className = 'word';
                field.value = prev?.text ?? text;
                field.maxLength = 48;
                field.required = true;
                field.setAttribute('aria-label', name(id));
                row.append(field);
                $('words').append(row);
            } else {
                const example = node('small', text);
                example.lang = 'zh-TW';
                title.append(example);
                $('commands').append(row);
            }
            const reps = node('select');
            reps.setAttribute('aria-label', name(id) + ' ' + t.train_reps);
            repeats(reps, word(id) ? 4 : 2, prev?.repeat || (word(id) ? 4 : 3));
            row.append(reps);
            check.onchange = () => {
                for (const input of row.querySelectorAll('select, .word')) input.disabled = !check.checked;
            };
            check.onchange();
        }
        $('reference').hidden = !examples.childElementCount;
        if (!plan.engine) $('reference').open = true;
        count();
    }
    function showProgress(s) {
        const current = s.lessons[s.index];
        $('name').value = s.name;
        $('step').textContent = s.done + ' / ' + s.total;
        $('progress').max = s.total;
        $('progress').value = s.done;
        $('lesson').textContent = name(current.id);
        $('prompt').textContent = current.text;
        $('repeat').textContent = (s.count + 1) + ' / ' + current.repeat +
            (s.count + 1 === current.repeat ? ' · ' + t.train_verify : '');
        $('cue').textContent = s.busy ? t.train_busy : s.listening ? t.train_listening : t.train_ready;
        message('last', s.last && t.train_heard + '「' + s.last + '」');
        message('reason', s.error && (t[s.error] || t.train_error));
    }
    function showVersions() {
        $('disable').hidden = !plan.active || !!plan.session;
        $('jump').hidden = !plan.profiles.length;
        $('versions').textContent = plan.profiles.length ? '' : t.train_empty;
        for (const p of plan.profiles) {
            const row = node('div'), info = node('div'), active = plan.active === p.id;
            row.className = 'version';
            info.append(node('strong', p.name), node('small', new Date(p.created).toLocaleString(document.documentElement.lang)
                + ' · ' + p.total + ' ' + t.train_unit + (p.engine ? ' · ' + p.engine : '')));
            const words = p.lessons.filter(l => word(l.id));
            for (const l of words) {
                const stamp = plan.confirmed[l.id];
                const state = stamp ? t.train_confirmed + ' ' + new Date(stamp).toLocaleString(document.documentElement.lang) :
                    t['train_' + (plan.transfers[l.id] || 'unknown')];
                const engine = p.word_engine === 'MLP' ? t.train_neural : t.train_legacy;
                info.append(node('small', name(l.id) + '「' + l.text + '」 · ' + engine + (active ? ' · ' + state : '')));
            }
            const commands = p.lessons.filter(l => !word(l.id));
            if (commands.length) {
                const more = node('details');
                more.append(node('summary', t.train_cmd + ' (' + commands.length + ') · ' + (p.remote ? 'VM' : 'WebClock')));
                for (const l of commands) more.append(node('small', l.text + ' × ' + l.repeat));
                info.append(more);
            }
            row.append(info);
            if (active) row.append(node('b', t.train_active));
            if (!plan.session && (!active || words.length)) {
                const apply = node('button', active ? t.train_again : t.train_apply);
                apply.onclick = () => update({op: 'activate', id: p.id});
                row.append(apply);
            }
            if (!plan.session && !active) {
                const remove = node('button', t.train_delete);
                remove.className = 'danger';
                remove.onclick = () => {
                    if (confirm(t.train_delete_q + ' ' + p.name)) update({op: 'delete', id: p.id});
                };
                row.append(remove);
            }
            $('versions').append(row);
        }
    }
    function render(draft) {
        $('workspace').hidden = false;
        $('name').disabled = !!plan.session;
        $('plan').hidden = $('start').hidden = !!plan.session;
        $('recording').hidden = !plan.session;
        $('engine').textContent = plan.engine || '';
        $('remote').hidden = !plan.remote;
        if (plan.session) showProgress(plan.session);
        else showPlan(draft);
        showVersions();
    }
    function schedule() {
        clearTimeout(timer);
        if (pending || document.hidden || !plan) return;
        if (plan.session) timer = setTimeout(() => update(null, true), 1200);
        else if (Object.values(plan.transfers).some(status => status !== 'saved')) {
            timer = setTimeout(() => update(null, true), 4000);
        }
    }
    async function request(url, options) {
        const response = await fetch(url, {cache: 'no-store', ...options});
        const data = await response.json();
        if (!response.ok) throw new Error(data.code);
        return data;
    }
    function list() {
        const current = $('device').value;
        $('device').replaceChildren(...devices.map(d => new Option(
            d.name + (d.online ? '' : ' · ' + t.train_offline), d.id)));
        if (devices.some(d => d.id === current)) $('device').value = current;
        $('device').disabled = !devices.length;
    }
    async function update(action, polling = false, refresh = false) {
        const seq = ++generation;
        clearTimeout(timer);
        pending = !!action;
        if (!polling) {
            message('notice');
            message('error');
            $('refresh').disabled = true;
            $('device').disabled = true;
            $('workspace').inert = true;
        }
        try {
            if (refresh) {
                const result = await request($('training').dataset.devices);
                if (seq !== generation) return;
                devices = result.devices;
                list();
                if (!devices.length) {
                    plan = null;
                    $('workspace').hidden = true;
                    message('notice', t.train_none);
                    return;
                }
            }
            const id = $('device').value;
            const url = $('training').dataset.plan.replace('DEVICE', encodeURIComponent(id));
            const next = await request(url, action ? {
                method: 'POST', headers: {'Content-Type': 'application/json', 'X-CSRF-Token': $('csrf-token').content,
                    'X-Voice-Revision': plan.revision}, body: JSON.stringify(action)
            } : {});
            if (seq !== generation) return;
            message('error');
            const previous = plan;
            plan = next;
            pending = false;
            if (polling && JSON.stringify(previous) === JSON.stringify(next)) return;
            if (polling && !next.session && previous.revision === next.revision) {
                showVersions();
                return;
            }
            if (polling && next.session && next.session.id === previous.session?.id) {
                showProgress(next.session);
                return;
            }
            const finished = previous?.session && !next.session && action?.op !== 'cancel';
            const saved = finished && next.profiles.some(p => p.id === previous.session.id);
            const draft = previous && !previous.session ? lessons(false) : null;
            render(draft);
            if (action?.op === 'activate' || saved || finished) {
                message('notice', saved ? t.train_saved : finished ? t.train_expired : t.train_applied);
                if (saved || action?.op === 'activate') {
                    $('profiles').prepend($('notice'));
                    $('profiles').scrollIntoView({block: 'start'});
                }
            } else if (next.session && !previous?.session) {
                $('recording').scrollIntoView({block: 'nearest'});
            }
        } catch (err) {
            if (seq === generation) message('error', t[err.message] || t.train_error);
        } finally {
            if (seq === generation) {
                pending = false;
                $('workspace').inert = false;
                $('refresh').disabled = false;
                $('device').disabled = !devices.length;
                schedule();
            }
        }
    }
    function load(refresh) {
        plan = null;
        $('workspace').hidden = $('jump').hidden = true;
        $('workspace').before($('notice'));
        update(null, false, refresh);
    }
    $('select-all').onchange = () => {
        for (const check of $('plan').querySelectorAll('.take input[type=checkbox]')) {
            check.checked = $('select-all').checked;
            check.onchange();
        }
    };
    $('apply-all').onclick = () => {
        for (const reps of $('plan').querySelectorAll('.take select:enabled')) reps.value = $('all-reps').value;
        count();
    };
    $('plan').onchange = count;
    $('plan').onsubmit = event => {
        event.preventDefault();
        if (!pending && !plan.session) update({op: 'start', name: $('name').value.trim(),
            lessons: lessons().map(({id, text, repeat}) => ({id, text, repeat}))});
    };
    $('cancel').onclick = () => {
        if (confirm(t.train_cancel_q)) update({op: 'cancel', id: plan.session.id});
    };
    $('disable').onclick = () => update({op: 'disable'});
    $('refresh').onclick = () => load(true);
    $('device').onchange = () => load(false);
    document.addEventListener('visibilitychange', schedule);
    window.applyManagementLanguage = language => {
        const defaultName = $('name').value === t.train_default;
        t = i18n[language];
        document.title = t.training + ' · WebClock';
        document.querySelectorAll('[data-training-label]').forEach(el => el.textContent = t[el.dataset.trainingLabel]);
        $('progress').setAttribute('aria-label', t.train_progress);
        if (defaultName) $('name').value = t.train_default;
        list();
        if (plan) render(lessons(false));
        else if (!devices.length) message('notice', t.train_none);
    };
    load(true);
})();
