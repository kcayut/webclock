(function () {
    'use strict';
    var form = document.getElementById('alarm-effects');
    var sample = document.getElementById('effects-sample');
    var edge = document.getElementById('sample-edge');
    var flash = document.getElementById('alarm_flash');
    var vibration = document.getElementById('alarm_vibration');
    var volume = document.getElementById('preview-volume');
    var defaultForm = document.getElementById('default-alarm-tone');
    var defaultTone = document.getElementById('default-tone');
    var defaultButton = defaultForm.querySelector('[type="submit"]');
    var defaultPreview = defaultForm.querySelector('[data-preview-select]');
    var defaultResult = document.getElementById('default-tone-result');
    var defaultName = document.getElementById('default-tone-name');
    var savedTone = defaultTone.value, savingTone = false;
    var toneResult = document.getElementById('tone-result');
    var stopButton = document.getElementById('stop-tone');
    var activeTone = null, toneFeedback = toneResult, customPreview = null, repeatTimer;
    var effectResult = document.getElementById('effects-result');
    var timer, vibrating = false;

    function status(node, key) {
        if (key) node.setAttribute('data-i18n', key);
        else node.removeAttribute('data-i18n');
        node.textContent = key ? t(key) : '';
    }

    function updateDefaultActions() {
        defaultButton.setAttribute('aria-disabled', String(savingTone || defaultTone.value === savedTone));
        defaultPreview.disabled = defaultTone.value === 'silent';
    }

    function showSavedTone(sound) {
        defaultTone.value = sound;
        if (!defaultTone.value) defaultTone.value = 'webclock';
        savedTone = defaultTone.value;
        var option = defaultTone.options[defaultTone.selectedIndex];
        var key = option.getAttribute('data-i18n');
        if (key) status(defaultName, key);
        else {
            defaultName.removeAttribute('data-i18n');
            defaultName.textContent = option.textContent;
        }
        updateDefaultActions();
    }

    defaultForm.addEventListener('submit', function (event) {
        event.preventDefault();
        if (savingTone || defaultTone.value === savedTone) return;
        savingTone = true;
        defaultTone.disabled = true;
        updateDefaultActions();
        postSettings({default_alarm_sound: defaultTone.value}).then(function (result) {
            savingTone = false;
            defaultTone.disabled = false;
            if (result) showSavedTone(result.settings.default_alarm_sound);
            status(defaultResult, result ? 'sounds_default_saved' : (settingsConflict ? 'settings_conflict' : 'sounds_default_error'));
            updateDefaultActions();
        });
    });
    document.addEventListener('webclock:settings-reloaded', function (event) {
        if (activeTone && toneFeedback === defaultResult) stopTone();
        showSavedTone(event.detail.default_alarm_sound || 'webclock');
        status(defaultResult);
    });

    function endPreview() {
        clearTimeout(timer);
        sample.hidden = true;
        if (vibrating) window.AlarmAudio.vibrate(0);
        vibrating = false;
    }

    function stopTone(message) {
        clearTimeout(repeatTimer);
        var previous = customPreview;
        customPreview = null;
        if (previous && previous.cancel) previous.cancel();
        if (activeTone) {
            window.AlarmAudio.stop();
            activeTone.setAttribute('aria-pressed', 'false');
            activeTone.querySelector('.tone-icon').textContent = '▶';
            activeTone = null;
        }
        stopButton.disabled = true;
        if (message) status(toneFeedback, message);
    }

    volume.addEventListener('input', function () {
        document.getElementById('preview-volume-value').textContent = volume.value + '%';
        if (activeTone && Number(volume.value) === 0) stopTone('sound_silent');
        else if (activeTone) window.AlarmAudio.setBuiltInVolume(Number(volume.value));
    });
    stopButton.addEventListener('click', function () {
        if (activeTone) activeTone.focus();
        stopTone('sounds_stopped');
    });
    document.querySelectorAll('[data-preview-select]').forEach(function (button) {
        var select = document.getElementById(button.getAttribute('data-preview-select'));
        select.addEventListener('change', function () {
            if (activeTone === button) stopTone('sounds_stopped');
            if (select === defaultTone) {
                status(defaultResult);
                updateDefaultActions();
            }
        });
    });
    document.addEventListener('click', function (event) {
        var button = event.target.closest('[data-preview-tone], [data-preview-select]');
        if (!button || button.disabled) return;
        var source = button.getAttribute('data-preview-select');
        var sound = source ? document.getElementById(source).value : button.getAttribute('data-preview-tone');
        if (activeTone === button) {
            stopTone('sounds_stopped');
            return;
        }
        stopTone();
        toneFeedback = source === 'default-tone' ? defaultResult : toneResult;
        document.dispatchEvent(new Event('webclock:stop-trim-preview'));
        if (Number(volume.value) === 0) {
            status(toneFeedback, 'sound_silent');
            return;
        }
        var audio = window.AlarmAudio;
        var custom = audio.isRingtoneId(sound);
        if (!audio.unlock(custom ? 'silent' : sound, Number(volume.value), function () { stopTone('audio_unavailable'); })) {
            status(toneFeedback, custom ? 'ringtone_preview_unavailable' : 'audio_unavailable');
            return;
        }
        activeTone = button;
        button.setAttribute('aria-pressed', 'true');
        button.querySelector('.tone-icon').textContent = '■';
        stopButton.disabled = false;
        status(toneFeedback, custom ? 'loading' : 'sounds_playing');
        if (custom) {
            var preview = {};
            customPreview = preview;
            preview.cancel = audio.loadRingtone(sound, 'management', function (buffer) {
                function repeat() {
                    if (customPreview !== preview) return;
                    var played = audio.playRingtone(buffer, Number(volume.value), function () {
                        repeatTimer = setTimeout(repeat, 350);
                    });
                    if (!played) stopTone('ringtone_preview_unavailable');
                    else status(toneFeedback, 'sounds_playing');
                }
                repeat();
            }, function () { return customPreview === preview; });
        } else if (!audio.isBuiltInClip(sound)) {
            var delay = Math.max(2000, audio.duration(sound) + 300);
            repeatTimer = setTimeout(function repeat() {
                if (!audio.play(sound, Number(volume.value))) stopTone('audio_unavailable');
                else repeatTimer = setTimeout(repeat, delay);
            }, delay);
        }
    });
    document.getElementById('preview-effects').addEventListener('click', function () {
        endPreview();
        edge.hidden = flash.value === 'off';
        edge.setAttribute('data-alarm-flash', flash.value);
        sample.hidden = false;
        vibrating = vibration.checked && window.AlarmAudio.vibrate();
        status(effectResult, vibration.checked && !vibrating ? 'sounds_vibration_unavailable' : 'sounds_previewed');
        timer = setTimeout(endPreview, 2000);
    });
    form.addEventListener('submit', function (event) {
        event.preventDefault();
        var button = form.querySelector('[type="submit"]');
        button.disabled = true;
        postSettings({alarm_flash: flash.value, alarm_vibration: vibration.checked}).then(function (result) {
            status(effectResult, result ? 'saved' : (settingsConflict ? 'settings_conflict' : 'settings_save_error'));
            button.disabled = false;
        });
    });
    function stop() {
        endPreview();
        if (activeTone) stopTone('sounds_stopped');
    }
    window.addEventListener('hashchange', stop);
    window.addEventListener('pagehide', stop);
    document.addEventListener('webclock:stop-audio-preview', function () {
        if (activeTone) stopTone('sounds_stopped');
    });
    document.addEventListener('visibilitychange', function () { if (document.hidden) stop(); });
}());
