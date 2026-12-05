(function () {
    'use strict';
    const byId = id => document.getElementById(id);
    const translations = JSON.parse(byId('voice-i18n').textContent);
    let labels = translations[document.documentElement.lang];
    const configForm = byId('voice-config');
    const testForm = byId('voice-test');
    const provider = byId('voice-provider');
    const address = byId('voice-address');
    const activate = byId('voice-enable');
    const deactivate = byId('voice-disable');
    const transcribe = byId('voice-transcribe');
    const result = byId('voice-result');
    const transcript = byId('voice-transcript');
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
                options.body = JSON.stringify(body);
            }
        }
        const response = await fetch(url, options);
        const data = await response.json();
        if (!response.ok) throw new Error(data.code);
        return data;
    }

    function render() {
        const external = provider.value === 'external';
        const configuring = busy || saved?.status === 'preparing';
        byId('voice-external').hidden = !external;
        byId('voice-local-hint').hidden = external;
        address.required = external;
        address.disabled = !external || configuring;
        provider.disabled = configuring;
        activate.textContent = labels[external ? 'enable_external' : 'enable_local'];
        activate.disabled = configuring || !saved;
        deactivate.disabled = configuring;
        deactivate.hidden = !saved || saved.provider === 'off';
        transcribe.disabled = busy;
        if (saved) {
            byId('voice-status').textContent = labels[saved.status === 'external' ? 'external_ready' : saved.status];
        }
        const matches = saved && saved.provider === provider.value && (!external || saved.url === address.value.trim());
        testForm.hidden = !matches || !['ready', 'external'].includes(saved.status);
    }

    async function refresh() {
        const generation = configGeneration;
        try {
            const data = await request(configForm.action);
            if (generation !== configGeneration) return;
            if (!saved && data.provider !== 'off') {
                provider.value = data.provider;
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

    async function configure(config) {
        clearTimeout(timer);
        configGeneration += 1;
        busy = true;
        result.hidden = true;
        transcript.textContent = '';
        byId('voice-test-error').textContent = '';
        byId('voice-config-error').textContent = '';
        render();
        byId('voice-status').textContent = labels.saving;
        try {
            saved = await request(configForm.action, config);
        } catch (error) {
            byId('voice-config-error').textContent = labels[error.message] || labels.failed;
        } finally {
            busy = false;
            render();
            if (saved && saved.status === 'preparing') timer = setTimeout(refresh, 2500);
        }
    }

    configForm.addEventListener('submit', event => {
        event.preventDefault();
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
    };
    refresh();
})();
