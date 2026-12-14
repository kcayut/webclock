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
    let clips = [];
    let historyTimer;
    let readingHistory = false;
    let saved = null;
    let busy = false;
    let timer;
    let configGeneration = 0;

    async function request(url, body) {
        const options = {cache: 'no-store'};
        if (body) {
            options.method = 'POST';
            options.headers = {'X-CSRF-Token': byId('csrf-token').content};
            if (body instanceof Blob) {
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
            const service = stage.elements.provider.value;
            const key = service === 'openai' ? 'OPENAI_API_KEY' : service === 'deepseek' ? 'DEEPSEEK_API_KEY' : '';
            const auto = service === 'deepseek' && stage.dataset.voiceRole !== 'llm';
            stage.querySelector('[data-voice-details]').textContent = key ?
                (auto ? labels.auto_model + ' ' : '') + labels.key_hint + ' ' + key : endpoints[service] ? labels.lan_hint : '';
        }
        deactivate.disabled = configuring;
        deactivate.hidden = !saved || saved.provider === 'off';
        if (saved) {
            byId('voice-status').textContent = labels[saved.status === 'external' ? 'external_ready' : saved.status];
            byId('voice-file-error').hidden = !saved.model_config_invalid;
            for (const [role, model] of Object.entries(saved.models)) {
                const backend = labels['provider_' + model.provider];
                const config = [backend, model.model, labels['model_' + model.status]].filter(Boolean).join(' · ');
                const active = role === 'stt' && saved.provider !== 'configured' ? labels['active_' + saved.provider] : '';
                byId('voice-model-' + role).textContent = active ? active + ' ｜ ' + config : config;
            }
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
        transcribe.disabled = busy || !!take || !ready || !audio;
        byId('voice-language').disabled = busy;
    }

    function renderCommand(item, clip) {
        const output = item.querySelector('[data-voice-command]');
        const command = clip.command;
        const saved = clip.item;
        output.hidden = !command && !clip.intent;
        const state = command ? command.status : clip.intent;
        const status = state && (labels['command_' + state] || labels.failed);
        const seconds = command?.seconds;
        const when = saved?.starts_at || saved?.due_date;
        const parser = labels['parser_' + clip.parser];
        output.textContent = [parser, command?.action, status, saved?.text, when, Number.isInteger(seconds) ? seconds + ' s' : '']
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
            item.append(heading, text, command, audio);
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
            const limit = 30 * rate;
            if (!file.size || file.size > 8 * 1024 * 1024 ||
                (file.name && await window.readAudioDuration(file, file.type) > 30.1)) {
                if (take === session) resetAudio('audio_limits');
                return;
            }
            if (take !== session) return;
            const decoder = new OfflineContext(1, 1, rate);
            const decoded = await decoder.decodeAudioData(await file.arrayBuffer());
            if (take !== session) return;
            if (file.name && decoded.length > limit) return resetAudio('audio_limits');
            // Recorder codecs may pad the last packet beyond the 30 second cutoff.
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
            audio = {wav, name: (file.name || labels.mic) + ' · ' + mono.duration.toFixed(1) + ' s'};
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
        const session = take = {state: 'asking_mic'};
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
                byId('voice-record-time').textContent = seconds + ' / 30 s';
                if (seconds >= 30) {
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
        take = {};
        prepareAudio(file, take);
    });
    testForm.addEventListener('submit', async event => {
        event.preventDefault();
        if (transcribe.disabled) return;
        preview.pause();
        busy = true;
        render();
        result.hidden = true;
        transcript.textContent = '';
        byId('voice-test-error').textContent = '';
        byId('voice-test-status').textContent = labels.recognizing;
        try {
            const language = byId('voice-language').value;
            const data = await request(testForm.action + '?language=' + encodeURIComponent(language), audio.wav);
            transcript.textContent = data.text || labels.no_speech;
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
        renderHistory();
    };
    function visibilityChanged() {
        if (document.hidden || testPanel.hidden) {
            if (take) resetAudio();
            preview.pause();
        }
        refreshHistory();
    }
    window.addEventListener('pagehide', () => resetAudio(null, true));
    document.addEventListener('visibilitychange', visibilityChanged);
    new MutationObserver(visibilityChanged).observe(testPanel, {attributeFilter: ['hidden']});
    refresh();
})();
