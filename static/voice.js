(function () {
    'use strict';
    const byId = id => document.getElementById(id);
    const translations = JSON.parse(byId('voice-i18n').textContent);
    let labels = translations[document.documentElement.lang];
    const configForm = byId('voice-config');
    const modelForm = byId('voice-models');
    const stages = modelForm.querySelectorAll('[data-voice-role]');
    const preset = byId('voice-preset');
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
                options.body = JSON.stringify(body);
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
        if (role === 'stt') field(fields.language, service === 'wyoming', config.language || 'device');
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
            if (service === 'wyoming') config.language = fields.language.value;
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
        activate.disabled = configuring || !saved || modelsDirty || (configured && saved.models.stt.status !== 'configured');
        preset.disabled = configuring || !saved || saved.model_config_invalid;
        byId('voice-model-save').disabled = preset.disabled || !modelsDirty;
        byId('voice-model-result').textContent = modelsDirty ? labels.models_pending : modelsSaved ? labels.models_saved : '';
        for (const stage of stages) {
            stage.disabled = preset.disabled;
            const service = stage.elements.provider.value;
            const key = service === 'openai' ? 'OPENAI_API_KEY' : service === 'deepseek' ? 'DEEPSEEK_API_KEY' : '';
            const auto = service === 'deepseek' && stage.dataset.voiceRole !== 'llm';
            stage.querySelector('[data-voice-details]').textContent = key ?
                (auto ? labels.auto_model + ' ' : '') + labels.key_hint + ' ' + key : endpoints[service] ? labels.lan_hint : '';
        }
        deactivate.disabled = configuring;
        deactivate.hidden = !saved || saved.provider === 'off';
        transcribe.disabled = busy;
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
        testForm.hidden = !saved || !['ready', 'external', 'configured_ready'].includes(saved.status);
        byId('voice-test-unavailable').hidden = !testForm.hidden;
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

    async function refresh() {
        const generation = configGeneration;
        try {
            const data = await request(configForm.action);
            if (generation !== configGeneration) return;
            if (!saved) {
                for (const stage of stages) populateStage(stage, data.selection?.[stage.dataset.voiceRole]);
                if (data.provider !== 'off') provider.value = data.provider;
                else if (data.models.stt.status === 'configured' || data.selection?.stt) provider.value = 'configured';
                address.value = data.url || '';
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
                modelsDirty = false;
                modelsSaved = true;
                if (saved.selection?.stt || saved.models.stt.status === 'configured') provider.value = 'configured';
            }
            if (saved.provider === 'off') refreshHistory();
        } catch (error) {
            errorBox.textContent = labels[error.message] || labels.failed;
        } finally {
            busy = false;
            render();
            if (saved && saved.status === 'preparing') timer = setTimeout(refresh, 2500);
        }
    }

    modelForm.addEventListener('input', event => {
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
        modelsDirty = true;
        byId('voice-model-error').textContent = '';
        render();
    });
    modelForm.addEventListener('submit', event => {
        event.preventDefault();
        if (!byId('voice-model-save').disabled) configure(selection(), modelForm);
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
    testForm.addEventListener('submit', async event => {
        event.preventDefault();
        busy = true;
        render();
        result.hidden = true;
        transcript.textContent = '';
        byId('voice-test-error').textContent = '';
        byId('voice-test-status').textContent = labels.recognizing;
        try {
            const language = byId('voice-language').value;
            const data = await request(testForm.action + '?language=' + encodeURIComponent(language), byId('voice-audio').files[0]);
            transcript.textContent = data.text || labels.no_speech;
            result.hidden = false;
        } catch (error) {
            byId('voice-test-error').textContent = labels[error.message] || labels.failed;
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
    document.addEventListener('visibilitychange', refreshHistory);
    new MutationObserver(refreshHistory).observe(testPanel, {attributeFilter: ['hidden']});
    refresh();
})();
