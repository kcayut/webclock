(() => {
    'use strict';
    const $ = id => document.getElementById(id);
    const i18n = JSON.parse($('voice-i18n').textContent);
    let t = i18n[document.documentElement.lang] || i18n.en;
    let plan, devices = [], timer, generation = 0, pending = false;
    const expanded = new Map();
    function rememberGroup(group, key, initial = false) {
        group.open = expanded.get(key) ?? initial;
        group.ontoggle = () => {
            if (group.isConnected) expanded.set(key, group.open);
        };
    }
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
                id: row.dataset.id, text: row.querySelector('.word')?.value ?? row.querySelector('.example').textContent,
                repeat: Number(row.querySelector('select')?.value || 4),
                checked: row.querySelector('input').checked
            }));
    }
    const inherited = () => plan.paused && plan.draft?.parent;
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
        const min = inherited() ? 1 : selected.some(row => word(row.id)) || !selected.length ? 4 : 2;
        if (Number($('all-reps').options[0].value) !== min) repeats($('all-reps'), min, $('all-reps').value);
        $('apply-all').disabled = !selected.length;
        const total = selected.reduce((n, row) => n + row.repeat, 0);
        const remaining = inherited() ? total - plan.resume : total;
        $('count').textContent = (inherited() ? '+' : '') + remaining + ' ' + t.train_unit;
        $('start').disabled = !remaining || pending;
    }
    function showPlan(draft) {
        repeats($('all-reps'), 4, $('all-reps').value || 4);
        if (!draft) {
            $('name').value = plan.draft?.name ?? t.train_default;
            draft = plan.draft?.lessons;
        }
        const parent = inherited();
        message('resume', plan.paused && (parent ? t.train_branch.replace('{version}', parent) :
            t.train_resume).replace('{count}', plan.resume));
        $('discard').hidden = !plan.paused;
        $('start').textContent = parent ? t.train_append : plan.paused ? t.train_continue : t.train_begin;
        if (parent) $('commands').after($('paused-clips'));
        else $('resume').after($('paused-clips'));
        showClips($('paused-clips'), {...plan, lessons: plan.draft?.lessons}, true);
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
            const keep = parent && !!plan.clips?.[id]?.length;
            const kept = plan.clips?.[id]?.filter(c => !c.issue).length || 0;
            const row = node('div'), label = node('label'), check = node('input'), title = node('span', name(id));
            row.className = 'take';
            row.dataset.id = id;
            check.type = 'checkbox';
            check.checked = draft ? !!prev && prev.checked !== false :
                word(id) || ['timer.start', 'clock.speak_time'].includes(id);
            if (keep) {
                check.checked = check.disabled = true;
                title.append(node('small', t.train_kept.replace('{count}', kept)));
            }
            label.append(check, title);
            row.append(label);
            if (word(id)) {
                const field = node('input');
                field.type = 'text';
                field.className = 'word';
                field.value = prev?.text ?? text;
                field.maxLength = 48;
                field.required = true;
                field.readOnly = !!keep;
                field.setAttribute('aria-label', name(id));
                row.append(field);
                $('words').append(row);
            } else {
                const example = node('small', text);
                example.lang = 'zh-TW';
                example.className = 'example';
                title.append(example);
                $('commands').append(row);
            }
            const reps = node('select');
            reps.setAttribute('aria-label', name(id) + ' ' + t.train_reps);
            if (keep) {
                const limit = !word(id) && plan.remote ? 8 : 32;
                reps.dataset.kept = kept;
                for (let i = Math.max(kept, 2); i <= limit; i++)
                    reps.add(new Option('+' + (i - kept) + ' ' + t.train_unit, i));
                reps.value = Math.max(2, kept, prev.repeat);
            } else {
                repeats(reps, word(id) ? 4 : 2, prev?.repeat || (word(id) ? 4 : 3));
            }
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
    function resultText(check) {
        if (!check) return '';
        return t.train_result.replaceAll('{count}', check.count).replace('{hits}', check.hits) +
            (check.ready ? '' : ' · ' + t.train_not_ready) +
            (check.background ? ' · ' + t.train_simulated.replaceAll('{n}', check.count)
                .replace('{room}', check.background.room).replace('{music}', check.background.music)
                .replace('{ring}', check.background.ring) : '');
    }
    function showClips(container, record, editable = false) {
        const locked = !!(record.busy || record.listening);
        for (const button of container.querySelectorAll('button')) button.disabled = locked;
        const key = JSON.stringify([record.clips, record.checks, record.error, $('device').value, document.documentElement.lang]);
        if (container.clipKey === key) return;
        container.clipKey = key;
        const previous = new Map(Array.from(container.querySelectorAll('audio'), a => [a.src, a]));
        const groups = [];
        if (editable && Object.keys(record.clips || {}).length) {
            const ready = Object.entries(record.clips).map(([kind, rows]) =>
                [kind, rows.filter(c => !c.issue).length]).filter(([, count]) => count >= 2);
            if (record.paused && record.error) groups.push(node('p', t[record.error] || t.train_error));
            const hint = node('p', t.need_takes);
            hint.className = 'help';
            groups.push(hint);
            if (ready.length) {
                const fit = node('button', t.train_now);
                fit.type = 'button';
                fit.className = 'primary';
                fit.disabled = locked;
                fit.onclick = () => update({op: 'fit_now', name: $('name').value.trim()});
                groups.push(fit, node('p', ready.map(([k, n]) => name(k) + ' × ' + n).join(' · ')));
            }
        }
        for (const {id: kind} of record.lessons || plan.draft?.lessons || []) {
            const clips = record.clips?.[kind];
            if (!clips?.length) continue;
            const group = node('details'), check = record.checks?.[kind];
            group.className = 'training-audio';
            rememberGroup(group, (editable ? 'draft' : record.id) + '/' + kind,
                editable && (!plan.draft?.parent || !!record.error));
            const result = resultText(check);
            group.append(node('summary', name(kind) + ' · ' + t.train_play + ' (' + clips.length + ')' +
                (result ? ' · ' + result : '')));
            let used = 0;
            clips.forEach((clip, i) => {
                const title = clip.id.includes('-') ? t.train_reminder : '#' + (i + 1);
                const row = node('div'), label = node('span', title + ' · ' + (clip.ms / 1000).toFixed(2) + ' s');
                row.className = 'clip-row';
                if (clip.text) label.append(node('small', clip.text));
                if (clip.quiet) label.append(node('small', t.train_quiet));
                if (clip.issue) label.append(node('small', t[clip.issue] || t.train_error));
                else if (check && ++used <= check.count && !clip.id.includes('-')) {
                    label.append(node('small', check.missed.includes(used) ? t.train_missed : t.train_hit));
                    if (check.conflicts?.includes(used)) label.append(node('strong', t.train_conflict));
                }
                const url = new URL($('training').dataset.audio.replace('DEVICE', encodeURIComponent($('device').value))
                    .replace('CLIP', encodeURIComponent(clip.id)), location.href).href;
                const player = previous.get(url) || node('audio');
                if (!player.src) {
                    player.controls = true;
                    player.preload = 'none';
                    player.src = url;
                    player.onplay = () => document.querySelectorAll('#training audio').forEach(other => {
                        if (other !== player) other.pause();
                    });
                }
                player.setAttribute('aria-label', name(kind) + ' ' + (i + 1));
                row.append(label, player);
                if (editable) {
                    const remove = node('button', t.train_remove_take);
                    const description = name(kind) + ' ' + title;
                    remove.type = 'button';
                    remove.className = 'danger';
                    remove.disabled = locked;
                    remove.setAttribute('aria-label', t.train_remove_take + ' ' + description);
                    remove.onclick = async () => {
                        if (confirm(t.train_remove_q.replace('{take}', description))) {
                            // Keep the next take in the deleted row's place, or the preceding take where it was.
                            const next = row.nextElementSibling;
                            const anchor = (next || row.previousElementSibling).querySelector('audio');
                            const top = (next ? row : row.previousElementSibling).getBoundingClientRect().top;
                            const scroll = window.scrollY, index = Array.from(container.querySelectorAll('details')).indexOf(group);
                            player.pause();
                            await update({op: 'remove_take', kind, clip_id: clip.id});
                            if (row.isConnected) return;
                            if (anchor?.isConnected) {
                                const target = anchor.closest('.clip-row');
                                target.querySelector('button').focus({preventScroll: true});
                                window.scrollBy({top: target.getBoundingClientRect().top - top, behavior: 'instant'});
                            } else {
                                const titles = container.querySelectorAll('summary');
                                (titles[index] || titles[index - 1] || $(plan.session ? 'cancel' : 'discard'))
                                    .focus({preventScroll: true});
                                window.scrollTo({top: scroll, behavior: 'instant'});
                            }
                        }
                    };
                    row.append(remove);
                }
                group.append(row);
            });
            groups.push(group);
        }
        container.replaceChildren(...groups);
    }
    function showProgress(s) {
        const current = s.lessons[s.index];
        $('name').value = s.name;
        $('step').textContent = s.done + ' / ' + s.total;
        $('progress').max = s.total;
        $('progress').value = s.done;
        $('lesson').textContent = name(current.id);
        $('prompt').textContent = current.text;
        const review = s.phase === 'review', fitting = s.phase === 'fit';
        const extra = s.count >= current.repeat;
        $('repeat').textContent = review ? t.train_review : fitting ? t.train_fit :
            (s.count + 1) + ' / ' + (extra ? s.count + 1 : current.repeat) +
            (extra ? ' · ' + t.train_extra : !word(current.id) && s.count + 1 === current.repeat ? ' · ' + t.train_verify : '');
        $('cue').textContent = s.busy ? t.train_busy : review || fitting ? '' : s.listening ? t.train_listening : t.train_ready;
        const repairs = $('repairs');
        repairs.replaceChildren();
        if (review) {
            for (const kind of Object.keys(s.checks)) {
                const button = node('button', t.train_add + ' · ' + name(kind));
                button.type = 'button';
                button.onclick = () => update({op: 'extend', id: s.id, kind});
                repairs.append(button);
            }
        } else if (fitting && !s.busy) {
            const retry = node('button', t.train_retry);
            retry.type = 'button';
            retry.onclick = () => update({op: 'retry', id: s.id});
            repairs.append(retry);
        }
        repairs.hidden = !repairs.childElementCount;
        showClips($('session-clips'), s, true);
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
            const title = 'v' + p.version + ' - ' + p.name;
            info.append(node('strong', title), node('small', new Date(p.created).toLocaleString(document.documentElement.lang)
                + ' · ' + p.total + ' ' + t.train_unit + (p.engine ? ' · ' + p.engine : '')));
            if (p.parent) info.append(node('small', t.train_parent.replace('{version}', p.parent)));
            const words = p.lessons.filter(l => word(l.id));
            for (const l of words) {
                const stamp = plan.confirmed[l.id];
                const state = stamp ? t.train_confirmed + ' ' + new Date(stamp).toLocaleString(document.documentElement.lang) :
                    t['train_' + (plan.transfers[l.id] || 'unknown')];
                if (p.checks?.[l.id]) info.append(node('small', name(l.id) + ' · ' + resultText(p.checks[l.id])));
                const engine = p.word_engine === 'MLP' ? t.train_neural : t.train_legacy;
                info.append(node('small', name(l.id) + '「' + l.text + '」 · ' + engine + (active ? ' · ' + state : '')));
            }
            const commands = p.lessons.filter(l => !word(l.id));
            if (commands.length) {
                const more = node('details');
                rememberGroup(more, p.id + '/commands');
                more.append(node('summary', t.train_cmd + ' (' + commands.length + ') · ' + (p.remote ? 'VM' : 'WebClock')));
                for (const l of commands) more.append(node('small', l.text + ' × ' + l.repeat));
                info.append(more);
            }
            row.append(info);
            if (active) row.append(node('b', t.train_active));
            if (!p.removable) info.append(node('small', t.no_training_audio));
            else if (!plan.session && !plan.paused) {
                const reload = node('button', t.train_reload);
                reload.setAttribute('aria-label', t.train_reload + ' v' + p.version);
                reload.onclick = () => update({op: 'reload', id: p.id});
                row.append(reload);
            }
            if (!plan.session && (!active || words.length)) {
                const apply = node('button', active ? t.train_again : t.train_apply);
                apply.onclick = () => update({op: 'activate', id: p.id});
                row.append(apply);
            }
            if (!plan.session && !active) {
                const remove = node('button', t.train_delete);
                remove.className = 'danger';
                remove.onclick = () => {
                    if (confirm(t.train_delete_q + ' ' + title)) update({op: 'delete', id: p.id});
                };
                row.append(remove);
            }
            const recordings = node('div');
            recordings.className = 'recording-list';
            showClips(recordings, p);
            if (p.removable) {
                const purge = node('button', t.train_purge);
                purge.className = 'danger';
                purge.onclick = () => update({op: 'purge', id: p.id});
                recordings.append(node('p', t.train_purge_hint), purge);
            }
            if (recordings.childElementCount) row.append(recordings);
            $('versions').append(row);
        }
    }
    function render(draft) {
        $('workspace').hidden = false;
        $('name').disabled = !!plan.session;
        $('plan').hidden = $('start').hidden = !!plan.session;
        $('recording').hidden = !plan.session;
        const inactive = $(plan.session ? 'paused-clips' : 'session-clips');
        inactive.replaceChildren();
        inactive.clipKey = null;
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
            message('notice', action?.op === 'fit_now' && t.train_busy);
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
            if (action?.op === 'reload' || action?.op === 'discard' || (!next.paused && !next.session)) {
                for (const key of expanded.keys()) if (key.startsWith('draft/')) expanded.delete(key);
            }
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
            const saved = action?.op === 'fit_now' ? next.profiles.length > previous.profiles.length :
                finished && next.profiles.some(p => p.id === previous.session.id);
            if (action?.op === 'fit_now') message('notice');
            const draft = previous && !previous.session && !saved && !['reload', 'discard'].includes(action?.op) ?
                lessons(false) : null;
            render(draft);
            if (action?.op === 'reload') {
                $('plan').scrollIntoView({block: 'start'});
                $('name').focus({preventScroll: true});
            } else if (action?.op === 'purge') {
                message('notice', t.train_purged);
                $('profiles').prepend($('notice'));
            } else if (action?.op === 'activate' || saved || finished) {
                message('notice', saved ? t.train_saved : finished ? t.train_expired : t.train_applied);
                if (saved || action?.op === 'activate') {
                    $('profiles').prepend($('notice'));
                    $('profiles').scrollIntoView({block: 'start'});
                }
            } else if (next.session && !previous?.session) {
                $('recording').scrollIntoView({block: 'nearest'});
            }
        } catch (err) {
            if (seq === generation) {
                message('notice');
                message('error', t[err.message] || t.train_error);
            }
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
        expanded.clear();
        for (const player of document.querySelectorAll('#training audio')) player.pause();
        plan = null;
        $('workspace').hidden = $('jump').hidden = true;
        $('workspace').before($('notice'));
        update(null, false, refresh);
    }
    $('select-all').onchange = () => {
        for (const check of $('plan').querySelectorAll('.take input[type=checkbox]:enabled')) {
            check.checked = $('select-all').checked;
            check.onchange();
        }
    };
    $('apply-all').onclick = () => {
        for (const reps of $('plan').querySelectorAll('.take select:enabled')) {
            const target = Number(reps.dataset.kept || 0) + Number($('all-reps').value);
            reps.value = Math.min(Number(reps.lastElementChild.value), Math.max(Number(reps.firstElementChild.value), target));
        }
        count();
    };
    $('plan').onchange = count;
    $('plan').onsubmit = event => {
        event.preventDefault();
        if (!pending && !plan.session) update({op: 'start', name: $('name').value.trim(),
            lessons: lessons().map(({id, text, repeat}) => ({id, text, repeat}))});
    };
    $('cancel').onclick = () => update({op: 'cancel', id: plan.session.id});
    $('discard').onclick = () => {
        if (confirm(t.train_discard_q)) update({op: 'discard'});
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
