(function () {
    'use strict';
    const byId = id => document.getElementById(id);
    const translations = JSON.parse(byId('voice-i18n').textContent);
    let labels = translations[document.documentElement.lang];
    const configForm = byId('voice-config');
    const modelForm = byId('voice-models');
    const stages = modelForm.querySelectorAll('[data-voice-role]');
    const preset = byId('voice-preset');
    const jsonToggle = byId('voice-json-toggle');
    const jsonPanel = byId('voice-json-panel');
    const editor = byId('voice-json');
    const jsonFile = byId('voice-json-file');
    const modelError = byId('voice-model-error');
    let jsonDirty = false;
    const models = {
        openai: {stt: ['gpt-transcribe', 'whisper-1'], llm: ['gpt-4.1-mini', 'gpt-4o-mini'], tts: ['gpt-4o-mini-tts', 'tts-1']},
        deepseek: {llm: ['deepseek-flash']},
        ollama: {llm: ['qwen2.5:0.5b-instruct', 'qwen2.5:1.5b-instruct']}
    };
    const endpoints = {wyoming: 'tcp://127.0.0.1:10300', ollama: 'http://127.0.0.1:11434',
        'openai-compatible': 'http://127.0.0.1:8080/v1'};
    const languages = ['zh', 'en', 'ja'];
    let modelsDirty = false;
    let modelsSaved = false;
    const testForm = byId('voice-test');
    const simulator = byId('voice-simulator');
    const simText = byId('voice-input');
    const simTarget = byId('voice-target');
    const simSound = byId('voice-sound');
    const simModel = byId('voice-use-model');
    const simResult = byId('voice-sim-result');
    let simulation = null;
    let testClip = null;
    let sourceMs = null;
    let targetGeneration = 0;
    const provider = byId('voice-provider');
    const address = byId('voice-address');
    const activate = byId('voice-enable');
    const deactivate = byId('voice-disable');
    const transcribe = byId('voice-transcribe');
    const record = byId('voice-record');
    const audioFile = byId('voice-audio');
    const preview = byId('voice-preview');
    const clear = byId('voice-clear');
    const OfflineContext = window.OfflineAudioContext || window.webkitOfflineAudioContext;
    const micAvailable = !!(OfflineContext && window.MediaRecorder && navigator.mediaDevices?.getUserMedia);
    let take = null;
    let audio = null;
    const result = byId('voice-result');
    const transcript = byId('voice-transcript');
    const history = byId('voice-history');
    const testPanel = byId('voice-panel-test');
    const wakePanel = byId('voice-panel-wake');
    const recorderBox = byId('voice-recorder');
    const accept = byId('voice-wake-accept');
    const device = byId('voice-wake-device');
    const wakeSend = byId('voice-wake-send');
    const kinds = byId('voice-phrase-kind').querySelectorAll('button');
    const phrases = {wake: {takes: []}, stop: {takes: []}};
    let kind = 'wake';
    let phrase = phrases.wake;
    let targets = [];
    let wakeTimer;
    let wakeGeneration = 0;
    let wakeError = '';
    let sending = false;
    let clips = [];
    let historyTimer;
    let readingHistory = false;
    let saved = null;
    let busy = false;
    let timer;
    let configGeneration = 0;

    async function request(url, body, phraseRevision) {
        const options = {cache: 'no-store'};
        if (body) {
            options.method = 'POST';
            options.headers = {'X-CSRF-Token': byId('csrf-token').content};
            if (phraseRevision) {
                options.headers['Content-Type'] = 'application/octet-stream';
                options.headers['X-Phrase-Revision'] = phraseRevision;
                options.body = body;
            } else if (body instanceof Blob) {
                options.headers['Content-Type'] = 'audio/wav';
                options.headers['X-Voice-Revision'] = saved.revision;
                options.body = body;
            } else {
                options.headers['Content-Type'] = 'application/json';
                options.headers['X-Voice-Revision'] = saved.revision;
                options.body = typeof body === 'string' ? body : JSON.stringify(body);
            }
        }
        const response = await fetch(url, options);
        const data = await response.json();
        if (!response.ok) throw new Error(data.code);
        return data;
    }

    function populateStage(stage, config = {}) {
        const role = stage.dataset.voiceRole;
        const fields = stage.elements;
        const service = config.provider || 'inherit';
        fields.provider.value = service;
        const choices = models[service]?.[role] || [];
        const usesModel = choices.length > 0 || service === 'openai-compatible';
        function field(input, visible, value) {
            input.parentElement.hidden = !visible;
            input.disabled = !visible;
            input.value = visible ? value : '';
        }
        field(fields.model, usesModel, config.model || choices[0] || '');
        byId('voice-ids-' + role).replaceChildren(...choices.map(value => new Option(value, value)));
        field(fields.endpoint, !!endpoints[service], config.url || config.base_url || endpoints[service]);
        if (role === 'stt') field(fields.language, service === 'wyoming', config.language || (config.url ? '' : 'device'));
        if (role === 'tts') {
            const tones = service === 'deepseek' ? ['stella', 'tide'] : ['alloy', 'nova', 'echo'];
            byId('voice-tones').replaceChildren(...tones.map(value => new Option(value, value)));
            for (const lang of languages) {
                field(fields[lang], usesModel || service === 'deepseek', config.voices?.[lang] || '');
                fields[lang].placeholder = tones[0];
                fields[lang].pattern = service === 'deepseek' ? 'stella|tide' : '.*';
            }
        }
    }

    function selection() {
        const values = {};
        for (const stage of stages) {
            const fields = stage.elements;
            const service = fields.provider.value;
            if (service === 'inherit') continue;
            const config = {provider: service};
            if (!fields.model.disabled) config.model = fields.model.value.trim();
            if (!fields.endpoint.disabled) config[service === 'wyoming' ? 'url' : 'base_url'] = fields.endpoint.value.trim();
            if (service === 'wyoming' && fields.language.value) config.language = fields.language.value;
            if (stage.dataset.voiceRole === 'tts' && !fields.zh.disabled) {
                config.voices = {};
                for (const lang of languages) {
                    if (fields[lang].value.trim()) config.voices[lang] = fields[lang].value.trim();
                }
            }
            values[stage.dataset.voiceRole] = config;
        }
        return values;
    }

    function describeModel(model) {
        if (!model) return labels.loading;
        const name = model.provider !== 'off' && labels['provider_' + model.provider];
        return [name, model.model, labels['model_' + model.status]].filter(Boolean).join(' · ');
    }

    function render() {
        const external = provider.value === 'external';
        const configured = provider.value === 'configured';
        const configuring = busy || saved?.status === 'preparing';
        byId('voice-external').hidden = !external;
        byId('voice-local-hint').hidden = provider.value !== 'local';
        byId('voice-configured-hint').hidden = !configured;
        address.required = external;
        address.disabled = !external || configuring;
        provider.disabled = configuring;
        activate.textContent = labels[configured ? 'enable_configured' : external ? 'enable_external' : 'enable_local'];
        const pending = modelsDirty || jsonDirty;
        activate.disabled = configuring || !saved || pending || (configured && saved.models.stt.status !== 'configured');
        preset.disabled = configuring || !saved;
        preset.hidden = !jsonPanel.hidden;
        jsonToggle.disabled = byId('voice-json-open').disabled = preset.disabled;
        jsonToggle.textContent = labels[jsonPanel.hidden ? 'json_edit' : 'json_back'];
        jsonToggle.setAttribute('aria-expanded', String(!jsonPanel.hidden));
        editor.disabled = jsonPanel.hidden || preset.disabled;
        byId('voice-model-save').disabled = preset.disabled || !pending;
        byId('voice-model-save').textContent = labels[jsonPanel.hidden ? 'save_models' : 'json_save'];
        byId('voice-model-result').textContent = pending ? labels.models_pending : modelsSaved ? labels.models_saved : '';
        for (const stage of stages) {
            stage.hidden = !jsonPanel.hidden;
            stage.disabled = preset.disabled || stage.hidden;
            const role = stage.dataset.voiceRole;
            const service = stage.elements.provider.value;
            const fallback = saved?.defaults?.[role];
            const defaultName = !fallback ? labels.loading :
                fallback.status === 'unset' ? labels['fallback_' + role] :
                labels['provider_' + fallback.provider] || labels['model_' + fallback.status];
            stage.elements.provider.options[0].textContent = labels.inherit + ' · ' + defaultName;
            const key = service === 'openai' ? 'OPENAI_API_KEY' : service === 'deepseek' ? 'DEEPSEEK_API_KEY' : '';
            const auto = service === 'deepseek' && role !== 'llm';
            const help = stage.querySelector('[data-voice-details]');
            if (service === 'inherit' && fallback) {
                const hint = fallback.status === 'configured' ? labels.inherit_hint :
                    fallback.status === 'invalid' ? labels.json_invalid :
                    fallback.status === 'missing_key' ? labels.inherit_key : labels['unset_' + role];
                const preview = saved.selection?.[role] && fallback.provider && fallback.provider !== 'off';
                help.textContent = preview ? describeModel(fallback) + ' · ' + hint : hint;
            } else {
                help.textContent = key ? (auto ? labels.auto_model + ' ' : '') + labels.key_hint + ' ' + key :
                    endpoints[service] ? labels.lan_hint : '';
            }
        }
        deactivate.disabled = configuring;
        deactivate.hidden = !saved || saved.provider === 'off';
        if (saved) {
            byId('voice-status').textContent = labels[saved.status === 'external' ? 'external_ready' : saved.status];
            byId('voice-file-error').hidden = !saved.model_config_invalid;
            for (const [role, model] of Object.entries(saved.models))
                byId('voice-model-' + role).textContent = describeModel(model);
            const active = byId('voice-active-stt');
            active.hidden = saved.provider === 'configured';
            active.textContent = active.hidden ? '' : labels['active_' + saved.provider];
        } else {
            for (const role of ['stt', 'llm', 'tts']) byId('voice-model-' + role).textContent = labels.loading;
        }
        const ready = ['ready', 'external', 'configured_ready'].includes(saved?.status);
        byId('voice-test-unavailable').hidden = ready;
        byId('voice-mic-hint').hidden = micAvailable;
        const recording = take?.state === 'recording';
        record.textContent = labels[recording ? 'stop' : 'record'];
        record.setAttribute('aria-pressed', String(recording));
        record.disabled = !micAvailable || busy || (!!take && !recording);
        byId('voice-open').disabled = busy || !!take;
        preview.hidden = !!take || !audio;
        clear.hidden = !take && !audio;
        clear.disabled = busy;
        clear.textContent = labels[take ? 'cancel' : 'clear'];
        byId('voice-audio-status').textContent = take ? labels[take.state] : audio?.name || '';
        transcribe.disabled = busy || !!take || !ready || !audio || testPanel.hidden || audio.wake;
        byId('voice-language').disabled = busy;
        const hasModel = saved?.models.llm.status === 'configured';
        if (!hasModel) simModel.checked = false;
        simModel.disabled = !hasModel || busy;
        simModel.parentElement.hidden = !hasModel;
        byId('voice-sim-status').textContent = hasModel ? '' : labels.sim_no_model;
        simText.disabled = simSound.disabled = simTarget.disabled = busy;
        for (const button of simulator.querySelectorAll('button')) button.disabled = busy || !saved || !!take;
        byId('voice-simulate').disabled ||= !simText.value.trim();
        byId('voice-use-text').disabled = busy || !!take || !testClip?.text;
        for (const button of history.querySelectorAll('button')) button.disabled = busy || !!take;
        if (!wakePanel.hidden) renderWake();
    }

    function clearSimulation() {
        simulation = null;
        simResult.hidden = true;
        simResult.replaceChildren();
        byId('voice-sim-error').textContent = '';
    }

    async function loadTargets() {
        if (testPanel.hidden || document.hidden) return;
        const generation = ++targetGeneration;
        try {
            const {devices} = await request(simulator.action);
            if (generation !== targetGeneration) return;
            const selected = simTarget.value;
            simTarget.replaceChildren(new Option(labels.sim_demo, ''));
            for (const t of devices)
                simTarget.add(new Option(t.name + ' · ' + t.id.slice(-6) + ' · ' +
                    (t.online ? labels.sim_paired : labels.wake_offline), t.id));
            simTarget.value = devices.some(t => t.id === selected) ? selected : '';
            if (selected !== simTarget.value) clearSimulation();
            byId('voice-target-error').textContent = '';
        } catch {
            if (generation === targetGeneration) byId('voice-target-error').textContent = labels.failed;
        }
    }

    function useText(text, sound = '', ms = null, deviceId) {
        if (busy || take) return;
        clearSimulation();
        simText.value = text;
        sourceMs = ms;
        simModel.checked = false;
        simSound.value = sound;
        if (deviceId) {
            simTarget.value = deviceId;
            if (!simTarget.value) simTarget.value = '';
        }
        render();
        simText.focus();
    }

    function actionSummary(action, args = {}) {
        const [tool, verb] = action.split('.');
        const name = key => labels['sim_' + (key === 'timer' ? 'timer_tool' : key)];
        if (action === 'display.show_page') return labels.sim_show_page.replace('{page}', name(args.page));
        if (tool === 'timer' || tool === 'pomodoro' || tool === 'stopwatch') {
            const duration = args.duration_seconds || 0;
            const value = (amount, unit) => amount && new Intl.NumberFormat(document.documentElement.lang,
                {style: 'unit', unit, unitDisplay: 'long'}).format(amount);
            const time = [value(Math.floor(duration / 60), 'minute'), value(duration % 60, 'second')].filter(Boolean).join(' ');
            const target = args.label ? name(args.label) : args.slot ? labels.sim_slot.replace('{n}', args.slot) :
                args.additional ? labels.sim_extra : '';
            const operation = time ? '' : verb === 'status' ? labels.sim_status_action : name(verb);
            return [operation, target, !args.slot && !args.additional && name(tool), time].filter(Boolean).join(' ');
        }
        return name(action.replace('.', '_')) || name(verb) || action;
    }

    function details(args) {
        const box = document.createElement('details');
        const title = document.createElement('summary');
        title.textContent = labels.sim_parameters;
        const pre = document.createElement('pre');
        pre.textContent = JSON.stringify(args, null, 2);
        box.append(title, pre);
        return box;
    }

    function formatTimings({stt_ms, parse_ms}) {
        return [stt_ms != null && labels.sim_timing + ' ' + stt_ms + ' ms',
            parse_ms != null && labels.sim_parse + ' ' + parse_ms + ' ms'].filter(Boolean).join(' · ');
    }

    function renderSimulation() {
        if (!simulation) return;
        const {data, target, selected} = simulation;
        const heading = document.createElement('strong');
        const matched = data.intent === 'call';
        heading.textContent = matched ? actionSummary(data.action, data.arguments) :
            labels['command_' + data.intent] || labels.failed;
        heading.classList.toggle('error', !matched);
        const rows = document.createElement('dl');
        function row(label, value) {
            const key = document.createElement('dt');
            const content = document.createElement('dd');
            key.textContent = label;
            content.textContent = value;
            rows.append(key, content);
        }
        row(labels.sim_target, selected ? target : labels.sim_demo);
        row(labels.sim_normalized, data.normalized);
        if (data.action) row(labels.sim_action, data.action);
        if (data.schedule) {
            const {starts_at, ends_at, due_date} = data.schedule;
            row(labels.sim_time, [starts_at || due_date, ends_at].filter(Boolean)
                .map(stamp => stamp.replace('T', ' ').replace(/:00\+08:00$/, '')).join(' – '));
        }
        row(labels.sim_status, [labels['parser_' + data.parser] || labels.sim_unmatched,
            formatTimings({stt_ms: sourceMs, parse_ms: data.elapsed_ms})].filter(Boolean).join(' · '));
        const note = document.createElement('p');
        note.className = 'help';
        note.textContent = data.capabilities === 'reported' ? labels.sim_reported :
            selected ? labels.sim_no_report : labels.sim_example;
        const title = document.createElement('div');
        const badge = document.createElement('span');
        badge.textContent = labels.sim_only;
        title.append(heading, badge);
        simResult.replaceChildren(title, rows);
        if (data.arguments && Object.keys(data.arguments).length) simResult.append(details(data.arguments));
        simResult.append(note);
        simResult.hidden = false;
    }

    simulator.addEventListener('input', event => {
        clearSimulation();
        if (event.target === simText) sourceMs = null;
        byId('voice-simulate').disabled = busy || !saved || !!take || !simText.value.trim();
    });
    for (const example of simulator.querySelectorAll('.voice-examples button'))
        example.addEventListener('click', () => useText(example.textContent,
            example.dataset.voiceText === 'sim_stop' ? 'alarm' : ''));
    byId('voice-use-text').addEventListener('click', () => useText(testClip.text, '', testClip.elapsed_ms));
    simulator.addEventListener('submit', async event => {
        event.preventDefault();
        if (byId('voice-simulate').disabled || testPanel.hidden) return;
        const selected = simTarget.value;
        const target = simTarget.selectedOptions[0].textContent;
        const requestBody = {text: simText.value, device_id: selected, sound: simSound.value, use_model: simModel.checked};
        clearSimulation();
        busy = true;
        render();
        byId('voice-sim-status').textContent = labels.sim_running;
        try {
            const data = await request(simulator.action, requestBody);
            if (simTarget.value !== selected) return;
            simulation = {data, target, selected};
            renderSimulation();
            simResult.scrollIntoView({block: 'nearest'});
        } catch (error) {
            reportError(byId('voice-sim-error'), error);
        } finally {
            busy = false;
            render();
        }
    });

    function renderWake() {
        const {packet, takes, transfer} = phrase;
        const step = packet ? 4 : takes.length;
        for (const button of kinds) {
            button.setAttribute('aria-pressed', String(button.value === kind));
            button.disabled = !!take || sending;
        }
        byId('voice-kind-hint').textContent = labels[kind + '_usage'];
        Array.from(byId('voice-wake-steps').children).forEach((item, i) => {
            item.classList.toggle('done', i < step);
            if (i === step) item.setAttribute('aria-current', 'step');
            else item.removeAttribute('aria-current');
        });
        byId('voice-wake-guide').textContent = labels[packet ? 'wake_ready' : step === 3 ? 'wake_try' : 'wake_record'];
        byId('voice-wake-slot').hidden = accept.hidden = !!packet;
        accept.textContent = labels[step === 3 ? 'wake_validate' : 'wake_accept'];
        accept.disabled = !!take || !audio?.wake || busy;
        byId('voice-wake-reset').hidden = !step;
        byId('voice-wake-reset').disabled = !!take || sending;
        device.disabled = !targets.length || sending;
        byId('voice-wake-refresh').disabled = sending;
        wakeSend.disabled = !packet || !device.value || sending ||
            (transfer?.device === device.value && transfer.state === 'wake_wait');
        byId('voice-wake-status').textContent = sending ? labels.saving :
            transfer && transfer.device === device.value ? labels[transfer.state === 'wake_wait' ? kind + '_wait' : transfer.state] : '';
        byId('voice-wake-error').textContent = wakeError ? labels[wakeError] || labels.failed : '';
    }

    async function refreshDevices() {
        clearTimeout(wakeTimer);
        if (document.hidden || wakePanel.hidden || sending) return;
        const generation = ++wakeGeneration;
        const {transfer} = phrase;
        try {
            const data = await request(device.dataset.url + '?kind=' + kind);
            if (generation !== wakeGeneration) return;
            const selected = device.value;
            targets = data.devices;
            device.replaceChildren(new Option(labels.wake_choose, ''));
            for (const t of targets) {
                device.add(new Option(t.name + ' · ' + t.id.slice(-6) + (t.online ? '' : ' · ' + labels.wake_offline), t.id));
            }
            device.value = targets.some(t => t.id === selected) ? selected : '';
            wakeError = targets.length ? '' : 'wake_none';
            if (transfer?.state === 'wake_wait') {
                const target = targets.find(t => t.id === transfer.device);
                if (target?.transfer !== transfer.id) transfer.state = 'wake_expired';
                else if (target.fetched) transfer.state = 'wake_received';
            }
        } catch (error) {
            if (generation !== wakeGeneration) return;
            targets = [];
            device.replaceChildren();
            wakeError = error.message;
            if (transfer?.state === 'wake_wait' && Date.now() >= transfer.until) transfer.state = 'wake_expired';
        }
        renderWake();
        if (transfer?.state === 'wake_wait' && !document.hidden && !wakePanel.hidden)
            wakeTimer = setTimeout(refreshDevices, 5000);
    }

    for (const button of kinds) button.addEventListener('click', () => {
        if (button.value === kind || take || sending) return;
        kind = button.value;
        phrase = phrases[kind];
        targets = [];
        resetAudio(null, true);
        refreshDevices();
    });
    accept.addEventListener('click', async () => {
        if (accept.disabled || phrase.packet || wakePanel.hidden) return;
        const clip = audio;
        const bytes = await clip.wav.arrayBuffer();
        if (clip !== audio || take || wakePanel.hidden) return;
        try {
            phrase.packet = window.VoicePhrase.train(phrase.takes, new Int16Array(bytes, 44), kind);
            resetAudio(null, true);
            (phrase.packet ? device : record).focus();
        } catch (error) {
            byId('voice-test-error').textContent = labels[error.message] || labels.failed;
        }
    });
    byId('voice-wake-reset').addEventListener('click', () => {
        clearTimeout(wakeTimer);
        phrase = phrases[kind] = {takes: []};
        resetAudio(null, true);
    });
    byId('voice-wake-refresh').addEventListener('click', refreshDevices);
    device.addEventListener('change', renderWake);
    wakeSend.addEventListener('click', async () => {
        const target = targets.find(t => t.id === device.value);
        if (!target || !phrase.packet || sending || wakePanel.hidden) return;
        wakeGeneration++;
        sending = true;
        wakeError = '';
        renderWake();
        try {
            const url = device.dataset.url + '/' + kind + '/' + encodeURIComponent(target.id);
            const data = await request(url, phrase.packet, target.revision);
            phrase.transfer = {device: target.id, id: data.transfer, state: 'wake_wait', until: Date.now() + 300000};
            clearTimeout(wakeTimer);
            wakeTimer = setTimeout(refreshDevices, 5000);
        } catch (error) {
            wakeError = error.message;
        } finally {
            sending = false;
            renderWake();
        }
    });

    function renderCommand(item, clip) {
        const output = item.querySelector('[data-voice-command]');
        const command = clip.command;
        const saved = clip.item;
        output.hidden = !command && !clip.intent && !clip.timings;
        const state = command ? command.status : clip.intent;
        const status = state && (labels['command_' + state] || labels.failed);
        const seconds = command?.seconds;
        const when = saved?.starts_at || saved?.due_date;
        const parser = labels['parser_' + clip.parser];
        const action = command?.action || clip.action;
        const hint = state === 'invalid_state' && action?.startsWith('timer.') ? labels.sim_timer_hint : '';
        output.textContent = [parser, action && actionSummary(action, clip.arguments), action, status, saved?.text, when,
            Number.isInteger(seconds) ? seconds + ' s' : '', formatTimings(clip.timings || {}), hint]
            .filter(Boolean).join(' · ');
    }

    function renderHistory() {
        byId('voice-history-status').textContent = clips.length ? '' : labels.history_empty;
        const existing = new Map(Array.from(history.children, item => [item.dataset.clipId, item]));
        const visible = new Set(clips.map(clip => clip.id));
        for (const [id, item] of existing) {
            if (!visible.has(id)) item.remove();
        }
        for (const clip of clips.slice().reverse()) {
            if (existing.has(clip.id)) {
                renderCommand(existing.get(clip.id), clip);
                continue;
            }
            const item = document.createElement('li');
            item.dataset.clipId = clip.id;
            const heading = document.createElement('p');
            const device = document.createElement('strong');
            device.textContent = clip.device_name;
            const time = document.createElement('time');
            time.dateTime = clip.received_at;
            time.textContent = new Date(clip.received_at).toLocaleString(document.documentElement.lang);
            const seconds = (clip.duration_ms / 1000).toFixed(1);
            heading.append(device, ' · ', time, ' · ' + seconds + ' s');
            const text = document.createElement('p');
            text.textContent = clip.code ? labels[clip.code] || labels.failed : clip.text || labels.no_speech;
            text.style.overflowWrap = 'anywhere';
            const command = document.createElement('p');
            command.dataset.voiceCommand = '';
            const audio = document.createElement('audio');
            audio.controls = true;
            audio.preload = 'none';
            audio.src = history.dataset.url + '/' + encodeURIComponent(clip.id);
            audio.setAttribute('aria-label', labels.history_play);
            audio.style.maxWidth = '100%';
            const actions = document.createElement('div');
            actions.className = 'actions';
            actions.append(audio);
            if (clip.text && !clip.code) {
                const reuse = document.createElement('button');
                reuse.type = 'button';
                reuse.disabled = busy || !!take;
                reuse.textContent = labels.sim_use;
                reuse.addEventListener('click', () => useText(clip.text, clip.sounds?.[0], clip.timings?.stt_ms, clip.device_id));
                actions.append(reuse);
            }
            item.append(heading, text, command);
            if (clip.arguments && Object.keys(clip.arguments).length) item.append(details(clip.arguments));
            item.append(actions);
            renderCommand(item, clip);
            history.prepend(item);
        }
    }

    async function refreshHistory() {
        clearTimeout(historyTimer);
        if (document.hidden || testPanel.hidden || readingHistory) return;
        readingHistory = true;
        try {
            const data = await request(history.dataset.url);
            clips = data.recordings;
            renderHistory();
            byId('voice-history-status').textContent = clips.length ? '' : labels.history_empty;
        } catch (error) {
            clips = [];
            history.replaceChildren();
            byId('voice-history-status').textContent = labels[error.message] || labels.failed;
        } finally {
            readingHistory = false;
            if (!document.hidden && !testPanel.hidden) historyTimer = setTimeout(refreshHistory, 3000);
        }
    }

    function reportError(box, error) {
        box.textContent = labels[error.message] || labels.failed;
        if (error.message !== 'settings_changed') return;
        const reload = document.createElement('button');
        reload.type = 'button';
        reload.textContent = labels.reload;
        reload.onclick = async () => {
            if (busy) return;
            busy = true;
            render();
            clearTimeout(timer);
            configGeneration++;
            await refresh(true);
            busy = false;
            render();
        };
        box.append(' ', reload);
    }

    async function refresh(reload = false) {
        const generation = configGeneration;
        try {
            const data = await request(configForm.action);
            if (generation !== configGeneration) return;
            if (!saved || reload) {
                if (!modelsDirty) {
                    for (const stage of stages) populateStage(stage, data.selection?.[stage.dataset.voiceRole]);
                    if (!jsonDirty) editor.value = JSON.stringify(data.selection || {}, null, 2);
                }
                provider.value = data.provider !== 'off' ? data.provider :
                    data.models.stt.status === 'configured' || data.selection?.stt ? 'configured' : 'local';
                address.value = data.url || '';
                if (reload) {
                    modelError.textContent = byId('voice-test-error').textContent = '';
                    modelsSaved = false;
                    byId('voice-tab-models').click();
                    const latest = byId('voice-latest');
                    latest.hidden = false;
                    latest.querySelector('pre').textContent = JSON.stringify(data.selection || {}, null, 2);
                    latest.scrollIntoView({block: 'nearest'});
                }
            }
            saved = data;
            byId('voice-config-error').textContent = '';
        } catch (error) {
            if (generation !== configGeneration) return;
            byId('voice-config-error').textContent = labels[error.message] || labels.failed;
        }
        if (!saved || saved.status === 'preparing') timer = setTimeout(refresh, 2500);
        render();
    }

    async function configure(config, form = configForm) {
        clearTimeout(timer);
        configGeneration += 1;
        busy = true;
        clearSimulation();
        result.hidden = true;
        transcript.textContent = '';
        byId('voice-test-error').textContent = '';
        const editingModels = form === modelForm;
        const errorBox = byId(editingModels ? 'voice-model-error' : 'voice-config-error');
        errorBox.textContent = '';
        render();
        byId('voice-status').textContent = labels.saving;
        try {
            saved = await request(form.action, config);
            if (editingModels) {
                for (const stage of stages) populateStage(stage, saved.selection?.[stage.dataset.voiceRole]);
                modelsDirty = jsonDirty = false;
                jsonPanel.hidden = true;
                byId('voice-latest').hidden = true;
                modelsSaved = true;
                if (saved.provider === 'off' && saved.selection?.stt) provider.value = 'configured';
            }
            if (saved.provider === 'off') refreshHistory();
        } catch (error) {
            reportError(errorBox, error);
        } finally {
            busy = false;
            render();
            if (saved && saved.status === 'preparing') timer = setTimeout(refresh, 2500);
        }
    }

    jsonToggle.addEventListener('click', () => {
        if (jsonDirty && !window.confirm(labels.json_discard)) return;
        if (jsonPanel.hidden) editor.value = JSON.stringify(modelsDirty ? selection() : saved.selection || {}, null, 2);
        jsonPanel.hidden = !jsonPanel.hidden;
        jsonDirty = false;
        modelError.textContent = '';
        render();
        if (!jsonPanel.hidden) editor.focus();
    });
    byId('voice-json-open').addEventListener('click', () => jsonFile.click());
    jsonFile.addEventListener('change', async () => {
        const file = jsonFile.files[0];
        jsonFile.value = '';
        if (!file || (jsonDirty && !window.confirm(labels.json_discard))) return;
        if (file.size > 8192) {
            modelError.textContent = labels.json_size;
            return;
        }
        busy = true;
        render();
        try {
            editor.value = new TextDecoder('utf-8', {fatal: true}).decode(await file.arrayBuffer());
            jsonDirty = true;
            modelError.textContent = '';
        } catch {
            modelError.textContent = labels.json_size;
        } finally {
            busy = false;
            render();
            editor.focus();
        }
    });
    modelForm.addEventListener('input', event => {
        if (event.target === jsonFile) return;
        if (event.target === editor) jsonDirty = true;
        else modelsDirty = true;
        if (event.target === preset) {
            const local = {stt: 'wyoming', llm: 'ollama', tts: 'off'};
            if (!preset.value) return;
            for (const stage of stages) {
                populateStage(stage, {provider: preset.value === 'local' ? local[stage.dataset.voiceRole] : preset.value});
            }
            preset.value = '';
        } else if (event.target.name === 'provider') {
            const stage = event.target.closest('fieldset');
            const previous = saved.selection?.[stage.dataset.voiceRole];
            populateStage(stage, previous?.provider === event.target.value ? previous : {provider: event.target.value});
        }
        modelError.textContent = '';
        render();
    });
    modelForm.addEventListener('submit', event => {
        event.preventDefault();
        if (byId('voice-model-save').disabled) return;
        if (jsonPanel.hidden) return configure(selection(), modelForm);
        if (new Blob([editor.value]).size > 8192) {
            modelError.textContent = labels.json_size;
            return;
        }
        try {
            JSON.parse(editor.value);
        } catch (error) {
            modelError.textContent = labels.json_syntax + ' ' + error.message;
            editor.focus();
            return;
        }
        // Preserve duplicate fields for the server's strict validation.
        configure(editor.value, modelForm);
    });
    configForm.addEventListener('submit', event => {
        event.preventDefault();
        if (activate.disabled) return;
        const config = {provider: provider.value};
        if (config.provider === 'external') config.url = address.value.trim();
        configure(config);
    });
    deactivate.addEventListener('click', () => configure({provider: 'off'}));
    provider.addEventListener('change', render);
    address.addEventListener('input', render);

    function stopMic() {
        clearInterval(take.timer);
        byId('voice-record-time').textContent = '';
        if (take.recorder?.state === 'recording') take.recorder.stop();
        take.stream?.getTracks().forEach(track => track.stop());
        take.state = 'reading_audio';
    }

    function resetAudio(error, discard = false) {
        if (take) stopMic();
        take = null;
        testClip = null;
        preview.pause();
        if (discard && audio) {
            audio = null;
            URL.revokeObjectURL(preview.src);
            preview.removeAttribute('src');
            preview.load();
        }
        result.hidden = true;
        transcript.textContent = '';
        byId('voice-test-error').textContent = error ? labels[error] : '';
        render();
    }

    async function prepareAudio(file, session) {
        session.state = 'reading_audio';
        render();
        try {
            const rate = 16000;
            const seconds = session.wake ? 4 : 30;
            const limit = seconds * rate;
            const tooLong = session.wake ? 'wake_limits' : 'audio_limits';
            if (!file.size || file.size > 8 * 1024 * 1024 ||
                (file.name && await window.readAudioDuration(file, file.type) > seconds + 0.1)) {
                if (take === session) resetAudio(tooLong);
                return;
            }
            if (take !== session) return;
            const decoder = new OfflineContext(1, 1, rate);
            const decoded = await decoder.decodeAudioData(await file.arrayBuffer());
            if (take !== session) return;
            if (file.name && decoded.length > limit) return resetAudio(tooLong);
            // Recorder codecs may pad the last packet beyond the cutoff.
            const renderer = new OfflineContext(1, Math.min(decoded.length, limit), rate);
            const source = renderer.createBufferSource();
            source.buffer = decoded;
            source.connect(renderer.destination);
            source.start();
            const mono = await renderer.startRendering();
            if (take !== session) return;
            const wav = new Blob([window.encodeMonoWave(mono)], {type: 'audio/wav'});
            if (audio) URL.revokeObjectURL(preview.src);
            preview.src = URL.createObjectURL(wav);
            audio = {wav, wake: session.wake, name: (file.name || labels.mic) + ' · ' + mono.duration.toFixed(1) + ' s'};
            take = null;
            render();
        } catch {
            if (take === session) resetAudio('decode_failed');
        }
    }

    record.addEventListener('click', async () => {
        if (take) {
            stopMic();
            render();
            return;
        }
        resetAudio();
        const session = take = {state: 'asking_mic', wake: !wakePanel.hidden};
        render();
        try {
            const stream = await navigator.mediaDevices.getUserMedia({audio: true});
            if (take !== session) {
                stream.getTracks().forEach(track => track.stop());
                return;
            }
            session.stream = stream;
            const recorder = session.recorder = new MediaRecorder(stream);
            const chunks = [];
            recorder.ondataavailable = event => chunks.push(event.data);
            recorder.onerror = () => {
                if (take === session) resetAudio('mic_failed');
            };
            recorder.onstop = () => {
                if (take !== session) return;
                stopMic();
                prepareAudio(new Blob(chunks, {type: recorder.mimeType}), session);
            };
            recorder.start();
            session.state = 'recording';
            const start = performance.now();
            session.timer = setInterval(() => {
                const seconds = Math.floor((performance.now() - start) / 1000);
                const limit = session.wake ? 4 : 30;
                byId('voice-record-time').textContent = seconds + ' / ' + limit + ' s';
                if (seconds >= limit) {
                    stopMic();
                    render();
                }
            }, 250);
            render();
        } catch {
            if (take === session) resetAudio('mic_failed');
        }
    });
    clear.addEventListener('click', () => resetAudio(null, !take));
    byId('voice-open').addEventListener('click', () => audioFile.click());
    audioFile.addEventListener('change', () => {
        const file = audioFile.files[0];
        audioFile.value = '';
        if (!file || take || busy) return;
        resetAudio();
        take = {wake: !wakePanel.hidden};
        prepareAudio(file, take);
    });
    testForm.addEventListener('submit', async event => {
        event.preventDefault();
        if (transcribe.disabled) return;
        preview.pause();
        busy = true;
        render();
        result.hidden = true;
        testClip = null;
        transcript.textContent = '';
        byId('voice-test-error').textContent = '';
        byId('voice-test-status').textContent = labels.recognizing;
        try {
            const language = byId('voice-language').value;
            const data = await request(testForm.action + '?language=' + encodeURIComponent(language), audio.wav);
            testClip = data;
            transcript.textContent = data.text || labels.no_speech;
            if (data.text) transcript.textContent += ' · ' + formatTimings({stt_ms: data.elapsed_ms});
            result.hidden = false;
        } catch (error) {
            reportError(byId('voice-test-error'), error);
        } finally {
            byId('voice-test-status').textContent = '';
            busy = false;
            render();
        }
    });

    window.applyManagementLanguage = language => {
        labels = translations[language];
        document.title = labels.title + ' · WebClock';
        document.querySelectorAll('[data-voice-text]').forEach(element => {
            element.textContent = labels[element.dataset.voiceText];
        });
        render();
        simTarget.options[0].textContent = labels.sim_demo;
        renderSimulation();
        history.replaceChildren();
        renderHistory();
        loadTargets();
        if (!wakePanel.hidden) refreshDevices();
    };
    function visibilityChanged() {
        const slot = byId(wakePanel.hidden ? 'voice-test-slot' : 'voice-wake-slot');
        if (recorderBox.parentElement !== slot) {
            resetAudio(null, true);
            slot.append(recorderBox);
        }
        if (document.hidden || (testPanel.hidden && wakePanel.hidden)) {
            if (take) resetAudio();
            preview.pause();
        }
        render();
        refreshDevices();
        refreshHistory();
        loadTargets();
    }
    window.addEventListener('pagehide', () => {
        for (const key of Object.keys(phrases)) phrases[key] = {takes: []};
        phrase = phrases[kind];
        clearTimeout(wakeTimer);
        resetAudio(null, true);
    });
    document.addEventListener('visibilitychange', visibilityChanged);
    const tabs = new MutationObserver(visibilityChanged);
    for (const panel of [testPanel, wakePanel]) tabs.observe(panel, {attributeFilter: ['hidden']});
    refresh();
})();
