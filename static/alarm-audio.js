/* Native audio only: keep this file parseable by iOS 9 Safari. */
(function () {
    'use strict';
    var context = null, unlocked = false, nodes = [], clipPlayback = null, builtInCache = null;
    var script = typeof document !== 'undefined' && document.currentScript;
    var ringtoneRoutes = {management: '/api/ringtones/', self: '/api/v1/ringtones/', device: '/api/v2/device/ringtones/'};
    var tones = {
        bell: {notes: [880, 1320], duration: 0.45},
        beep: {notes: [880], duration: 0.16},
        chime: {notes: [523.25, 659.25, 783.99], duration: 0.35},
        melody: {notes: [523.25, 659.25, 783.99, 659.25, 1046.5], duration: 0.18, wave: 'triangle'}
    };
    var clips = {
        webclock: 'webclock', digital: 'morning-piano', pulse: 'woodland-marimba', sonar: 'harbor-at-dawn',
        synthwave: 'neon-beat', jazz: 'cafe-jazz', metal: 'steel-tide',
        birds: 'birdsong', rooster: 'rooster', school_bell: 'school-bell',
        wake_zh: 'wake-zh', wake_en: 'wake-en', wake_ja: 'wake-ja'
    };

    function stop() {
        if (clipPlayback) releaseClip(clipPlayback);
        for (var i = 0; i < nodes.length; i++) {
            try { nodes[i].stop(); } catch (error) {}
            try { nodes[i].disconnect(); } catch (error) {}
        }
        nodes = [];
    }

    function isReady() {
        return !!(context && unlocked && (!context.state || context.state === 'running'));
    }

    function normalizedVolume(volume) {
        return typeof volume === 'number' && isFinite(volume) ? Math.max(0, Math.min(100, volume)) / 100 : 1;
    }

    function schedule(node, start, volume, envelope) {
        var gain = context.createGain();
        gain.gain.setValueAtTime(0, start);
        for (var i = 0; i < envelope.length; i++) {
            gain.gain.linearRampToValueAtTime(envelope[i][1] * volume, start + envelope[i][0]);
        }
        node.connect(gain);
        gain.connect(context.destination);
        node.onended = function () {
            node.disconnect();
            gain.disconnect();
        };
        nodes.push(node);
        node.start(start);
        node.stop(start + envelope[envelope.length - 1][0] + 0.01);
    }

    function oscillator(frequency, wave) {
        var node = context.createOscillator();
        node.type = wave || 'sine';
        node.frequency.value = frequency;
        return node;
    }

    function duration(sound) {
        if (sound === 'silent') return 0;
        var pattern = tones[sound] || tones.bell;
        return 1000 * pattern.notes.length * (pattern.duration + 0.08);
    }

    function isBuiltInClip(sound) {
        return Object.prototype.hasOwnProperty.call(clips, sound);
    }

    function tone(sound, fromGesture, volume, onError) {
        stop();
        volume = normalizedVolume(volume);
        if (sound === 'silent' || volume === 0) return true;
        if (!context || (!fromGesture && !isReady())) return false;
        var pattern = tones[sound] || tones.bell;
        try {
            if (isBuiltInClip(sound)) return playBuiltIn(sound, volume, fromGesture, onError);
            for (var i = 0; i < pattern.notes.length; i++) {
                var start = context.currentTime + i * (pattern.duration + 0.08);
                schedule(oscillator(pattern.notes[i], pattern.wave), start, volume,
                         [[0.01, 0.14], [pattern.duration, 0]]);
            }
            return true;
        } catch (error) {
            stop();
            unlocked = false;
            return false;
        }
    }

    function unlock(sound, volume, onError) {
        try {
            var Constructor = window.AudioContext || window.webkitAudioContext;
            if (!Constructor) return false;
            if (!context) context = new Constructor();
            if (typeof context.resume === 'function' && context.state !== 'running') {
                var resumed = context.resume();
                if (resumed && typeof resumed.catch === 'function') {
                    resumed.catch(function () { unlocked = false; });
                }
            }
            unlocked = true;
            return tone(sound || 'bell', true, volume, onError);
        } catch (error) {
            unlocked = false;
            return false;
        }
    }

    function isRingtoneId(id) {
        return typeof id === 'string' && id.length === 32 && /^[a-f0-9]+$/.test(id);
    }

    function loadClip(url, maxSeconds, maxBytes, revalidate, callback, allowed) {
        var xhr, finished = false;
        function complete(buffer) {
            if (finished) return;
            finished = true;
            xhr = null;
            if (!allowed || allowed()) callback(buffer);
        }
        function cancel() {
            finished = true;
            if (xhr) {
                xhr.abort();
                xhr = null;
            }
        }
        try {
            if (!context || typeof context.decodeAudioData !== 'function' || (allowed && !allowed())) {
                complete(null);
                return cancel;
            }
            xhr = new XMLHttpRequest();
            xhr.open('GET', url, true);
            xhr.withCredentials = false;
            xhr.responseType = 'arraybuffer';
            xhr.timeout = revalidate ? 30000 : 3000;
            if (revalidate) xhr.setRequestHeader('Cache-Control', 'no-cache');
            xhr.onprogress = function (event) {
                if (event.loaded > maxBytes) {
                    var request = xhr;
                    complete(null);
                    if (request) request.abort();
                }
            };
            xhr.onerror = xhr.ontimeout = function () { complete(null); };
            xhr.onload = function () {
                if (finished || (allowed && !allowed())) return;
                var request = xhr;
                if (request.status !== 200 || (request.responseURL && request.responseURL !== url) ||
                        !request.response || !request.response.byteLength || request.response.byteLength > maxBytes) {
                    complete(null);
                    return;
                }
                try {
                    var decoded = context.decodeAudioData(request.response, function (buffer) {
                        complete(buffer && buffer.duration > 0 && buffer.duration <= maxSeconds ? buffer : null);
                    }, request.onerror);
                    if (decoded && typeof decoded.catch === 'function') decoded.catch(request.onerror);
                } catch (error) { complete(null); }
            };
            xhr.send();
        } catch (error) { complete(null); }
        return cancel;
    }

    function loadRingtone(id, audience, callback, allowed) {
        if (!isRingtoneId(id) || !Object.prototype.hasOwnProperty.call(ringtoneRoutes, audience)) {
            if (!allowed || allowed()) callback(null);
            return function () {};
        }
        var url = (window.webclockBase || window.location.origin) + ringtoneRoutes[audience] + id;
        return loadClip(url, 300, 44 + 2 * 16000 * 300, true, callback, allowed);
    }

    function releaseClip(playback) {
        if (clipPlayback !== playback) return false;
        clipPlayback = null;
        if (playback.cancel) playback.cancel();
        if (playback.source) {
            try { playback.source.stop(); } catch (error) {}
            try { playback.source.disconnect(); } catch (error) {}
        }
        if (playback.gain) {
            try { playback.gain.disconnect(); } catch (error) {}
        }
        return true;
    }

    function startClip(playback, buffer, loop, onEnded) {
        try {
            var clip = playback.source = context.createBufferSource();
            var gain = playback.gain = context.createGain();
            clip.buffer = buffer;
            clip.loop = loop;
            gain.gain.value = playback.volume;
            clip.connect(gain);
            gain.connect(context.destination);
            clip.onended = function () { if (releaseClip(playback) && onEnded) onEnded(); };
            clip.start();
            return true;
        } catch (error) { releaseClip(playback); return false; }
    }

    function playRingtone(buffer, volume, onEnded) {
        volume = normalizedVolume(volume);
        if (!buffer || !isReady() || !volume) return false;
        stop();
        return startClip(clipPlayback = {volume: volume}, buffer, false, onEnded);
    }

    function playBuiltIn(sound, volume, fromGesture, onError) {
        var playback = clipPlayback = {builtIn: true, volume: volume};
        function failed() {
            releaseClip(playback);
            if (onError) { onError(); return false; }
            return tone('bell', fromGesture, playback.volume * 100);
        }
        if (builtInCache && builtInCache.sound === sound) {
            if (builtInCache.buffer) return startClip(playback, builtInCache.buffer, true) || failed();
            if (!onError && Date.now() < builtInCache.retryAt) return failed();
        }
        // Activate older WebKit within the tap even when the clip still needs decoding.
        if (fromGesture) schedule(oscillator(440), context.currentTime, 0, [[0.02, 0]]);
        var file = 'sounds/' + clips[sound] + '.wav';
        var url = script && script.src ? script.src.replace(/alarm-audio\.js(?=\?|$)/, file) :
            (window.webclockBase || window.location.origin) + '/static/' + file;
        var theme = sound === 'webclock';
        playback.cancel = loadClip(url, theme ? 29 : 10, 44 + 2 * (theme ? 16000 * 28 : 24000 * 10), false, function (buffer) {
            if (clipPlayback !== playback) return;
            builtInCache = {sound: sound, buffer: buffer, retryAt: Date.now() + 15000};
            if (!buffer || !isReady() || !startClip(playback, buffer, true)) failed();
        });
        return clipPlayback === playback || !onError;
    }

    function setBuiltInVolume(volume) {
        if (!clipPlayback || !clipPlayback.builtIn) return;
        clipPlayback.volume = normalizedVolume(volume);
        if (clipPlayback.gain) clipPlayback.gain.gain.value = clipPlayback.volume;
    }

    function vibrate(duration) {
        if (!window.navigator || typeof window.navigator.vibrate !== 'function') return false;
        try {
            return window.navigator.vibrate(duration === 0 ? 0 : [160, 100, 160]);
        } catch (error) {
            return false;
        }
    }

    window.AlarmAudio = {unlock: unlock, play: function (sound, volume) { return tone(sound, false, volume); },
                         stop: stop, duration: duration, isReady: isReady, vibrate: vibrate, isRingtoneId: isRingtoneId,
                         loadRingtone: loadRingtone, playRingtone: playRingtone,
                         isBuiltInClip: isBuiltInClip, setBuiltInVolume: setBuiltInVolume,
                         isBuiltInPlaying: function () { return !!(clipPlayback && clipPlayback.builtIn); },
                         isRingtonePlaying: function () { return !!(clipPlayback && !clipPlayback.builtIn); }};
}());
