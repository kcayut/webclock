(function () {
    'use strict';
    const form = document.getElementById('diagnostic-controls');
    const data = document.getElementById('diagnostic-data');
    const error = document.getElementById('diagnostic-error');
    const filter = form.querySelector('[data-diagnostic-filter]');
    const page = form.querySelector('[name="page"]');
    let timer, pending, watchId;

    function cancelRefresh() {
        clearTimeout(timer);
        if (pending) pending.abort();
        pending = null;
    }

    function isLive() {
        return filter && filter.name === 'period' && filter.value === 'live';
    }

    function stopWatching() {
        if (!watchId) return;
        const token = watchId;
        watchId = null;
        fetch(form.dataset.url, {cache: 'no-store', keepalive: true, headers: {
            'X-WebClock-Diagnostics-Watch': token, 'X-WebClock-Diagnostics-Stop': '1'
        }}).catch(() => {});
    }

    function pause() {
        cancelRefresh();
        stopWatching();
    }

    function schedule() {
        if (!document.hidden) timer = setTimeout(refresh, 15000);
    }

    async function refresh() {
        cancelRefresh();
        if (document.hidden) return;
        const controller = new AbortController();
        pending = controller;
        const url = new URL(form.dataset.url, window.location.href);
        if (filter) url.searchParams.set(filter.name, filter.value);
        if (page) url.searchParams.set('page', page.value);
        try {
            const headers = {};
            if (isLive()) {
                if (!watchId) {
                    watchId = Array.from(crypto.getRandomValues(new Uint8Array(16)),
                        byte => byte.toString(16).padStart(2, '0')).join('');
                }
                headers['X-WebClock-Diagnostics-Watch'] = watchId;
            } else {
                stopWatching();
            }
            const response = await fetch(url, {cache: 'no-store', signal: controller.signal, headers});
            if (!response.ok) throw new Error('Diagnostics refresh failed');
            const html = await response.text();
            if (pending !== controller) return;
            // The same-origin endpoint renders the escaped table fragment.
            data.innerHTML = html;
            error.hidden = true;
        } catch (failure) {
            if (pending === controller) error.hidden = false;
        } finally {
            if (pending === controller) {
                pending = null;
                schedule();
            }
        }
    }

    form.addEventListener('submit', event => { event.preventDefault(); refresh(); });
    if (filter) filter.addEventListener('change', () => {
        if (page) page.value = '1';
        refresh();
    });
    document.addEventListener('visibilitychange', () => document.hidden ? pause() : refresh());
    window.addEventListener('pagehide', pause);
    window.addEventListener('pageshow', event => { if (event.persisted) refresh(); });
    window.applyManagementLanguage = () => form.submit();
    if (isLive()) refresh();
    else schedule();
}());
