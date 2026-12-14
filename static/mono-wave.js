'use strict';

window.encodeMonoWave = function (buffer) {
    const sampleRate = buffer.sampleRate;
    const samples = buffer.getChannelData(0);
    const bytes = new ArrayBuffer(44 + samples.length * 2);
    const view = new DataView(bytes);
    function tag(offset, value) {
        for (let index = 0; index < value.length; index++) {
            view.setUint8(offset + index, value.charCodeAt(index));
        }
    }
    tag(0, 'RIFF');
    view.setUint32(4, bytes.byteLength - 8, true);
    tag(8, 'WAVE');
    tag(12, 'fmt ');
    view.setUint32(16, 16, true);
    view.setUint16(20, 1, true);
    view.setUint16(22, 1, true);
    view.setUint32(24, sampleRate, true);
    view.setUint32(28, sampleRate * 2, true);
    view.setUint16(32, 2, true);
    view.setUint16(34, 16, true);
    tag(36, 'data');
    view.setUint32(40, samples.length * 2, true);
    for (let index = 0; index < samples.length; index++) {
        const value = Math.max(-1, Math.min(1, samples[index]));
        view.setInt16(44 + index * 2, Math.round(value * (value < 0 ? 32768 : 32767)), true);
    }
    return bytes;
};

window.readAudioDuration = function (file, format) {
    // shortcut: the browser estimates MP3 metadata duration; enforce the decoded length too.
    return new Promise(function (resolve, reject) {
        const media = document.createElement('video');
        const url = URL.createObjectURL(file.slice(0, file.size, format));
        const timer = setTimeout(function () { finish(NaN); }, 10000);
        function finish(duration) {
            clearTimeout(timer);
            media.onloadedmetadata = media.onerror = null;
            media.removeAttribute('src');
            media.load();
            URL.revokeObjectURL(url);
            if (Number.isFinite(duration) && duration > 0) resolve(duration);
            else reject(new Error('Audio metadata unavailable'));
        }
        media.onloadedmetadata = function () { finish(media.videoWidth || media.videoHeight ? NaN : media.duration); };
        media.onerror = function () { finish(NaN); };
        media.preload = 'metadata';
        media.src = url;
    });
};
