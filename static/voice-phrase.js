// WKW1, WKS1 and the matching rules mirror firmware/rlcd-clock/voice_phrase.h.
// Only the three templates and a compact replay of take one leave this browser.
window.VoicePhrase = (() => {
    'use strict';
    const coefficients = [1.9903695, 1.978353, 1.9615706, 1.9400625, 1.9138807, 1.8830881, 1.8477591,
        1.8079786, 1.7638425, 1.6629392, 1.5460209, 1.3431179, 1.1111405, 0.7653669, 0.1960343, -0.5805694];
    const round = x => Math.sign(x) * Math.round(Math.abs(x));

    function spectrum(frame) {
        let sum = 0, level = 0, crossings = 0, sign = 0;
        for (const v of frame) {
            sum += v;
            level += Math.abs(v);
            if (!v) continue;
            if (sign && sign !== Math.sign(v)) crossings++;
            sign = Math.sign(v);
        }
        if (level < 250 * 512 || Math.abs(sum) * 4 > level * 3 || crossings * 5 > 1024) return null;
        const energy = new Float64Array(16);
        for (let offset = 0; offset < 512; offset += 64) {
            for (let k = 0; k < 16; k++) {
                const c = coefficients[k];
                let a = 0, b = 0;
                for (let i = offset; i < offset + 64; i++) {
                    const next = frame[i] - 0.94 * (frame[i - 1] || 0) + c * a - b;
                    b = a;
                    a = next;
                }
                energy[k] += a * a + b * b - c * a * b;
            }
        }
        const floor = Math.max(1, ...energy) / 4096;
        const bands = energy.map(e => Math.log2(Math.max(e, floor)));
        const mean = bands.reduce((a, b) => a + b) / 16;
        return bands.map(v => round(4 * (v - mean)));
    }

    function cost(a, b) {
        let sum = 0;
        for (let k = 0; k < 16; k++) sum += (a[k] - b[k]) ** 2;
        return Math.trunc(sum / 16);
    }

    function sample(pcm) {
        const frames = [];
        let start = 0, active = 0, quiet = 0;
        for (let i = 0; i + 512 <= pcm.length; i += 512) {
            const frame = spectrum(pcm.subarray(i, i + 512));
            if (!frame) {
                if (active) quiet++;
                continue;
            }
            if (!active) start = i;
            if (quiet >= 6 || frames.length + quiet >= 62) throw Error('wake_long');
            while (quiet > 0) { frames.push(new Int8Array(16)); quiet--; }
            frames.push(frame);
            active++;
        }
        if (active < 9 || frames.length < 10) throw Error('wake_short');
        const bands = frames.map((f, i) => f.map((v, k) => Math.trunc(
            ((frames[i - 1] || f)[k] + 5 * v + (frames[i + 1] || f)[k]) / 7)));
        let change = 0, slope = 0;
        bands.forEach((frame, i) => {
            if (i >= 4) change += cost(frame, bands[i - 4]);
            for (let k = 0; k < 16; k++) slope += (2 * k - 15) * frame[k];
        });
        const variation = Math.trunc(change / (bands.length - 4));
        if (variation < 24) throw Error('wake_short');
        const clip = new Int8Array(bands.length * 256);
        for (let i = 0; i < clip.length; i++) {
            const v = Math.trunc((pcm[start + 2 * i] + pcm[start + 2 * i + 1]) / 2);
            clip[i] = Math.sign(v) * Math.round(Math.sqrt(Math.abs(v) / 32768) * 127);
        }
        return {bands, clip, variation, tilt: slope / (1360 * bands.length)};
    }

    function distance(ref, input, compensate = false) {
        const m = ref.bands.length, n = input.bands.length;
        if (3 * n < 2 * m || 3 * m < 2 * n) return Infinity;
        const row = new Int32Array(m + 1).fill(1000000);
        row[0] = 0;
        for (const frame of input.bands) {
            const aligned = compensate ? frame.map((v, k) =>
                v + Math.max(-8, Math.min(8, round((2 * k - 15) * (ref.tilt - input.tilt))))) : frame;
            let diagonal = row[0];
            row[0] = 1000000;
            for (let j = 1; j <= m; j++) {
                const above = row[j];
                const difference = cost(aligned, ref.bands[j - 1]);
                row[j] = difference + (compensate ? Math.max(0, difference - 24) : 0) +
                    Math.min(diagonal, Math.min(above, row[j - 1]) + 12);
                diagonal = above;
            }
        }
        return Math.trunc(2 * row[m] / (m + n));
    }

    function train(takes, pcm, kind) {
        const next = sample(pcm);
        if (takes.some(t => t.clip.length === next.clip.length && t.clip.every((v, i) => v === next.clip[i])))
            throw Error('wake_duplicate');
        if (takes.length < 3) {
            if (takes.some(t => distance(t, next) > 16)) throw Error('wake_mismatch');
            takes.push(next);
            return null;
        }
        const direct = takes.filter(t => distance(t, next) <= 11);
        if (direct.length < 2 && (kind === 'stop' || takes.filter(t =>
            distance(t, next, true) <= Math.max(10, Math.min(13, Math.trunc(t.variation / 6)))).length < 2))
            throw Error('wake_mismatch');
        const bytes = new Uint8Array(2983 + takes[0].clip.length);
        bytes.set([87, 75, kind === 'stop' ? 83 : 87, 49]); // WKS1 / WKW1
        takes.forEach((t, i) => {
            const offset = 4 + i * 993;
            t.bands.forEach((frame, j) => bytes.set(frame, offset + j * 16));
            bytes[offset + 992] = t.bands.length;
        });
        bytes.set(takes[0].clip, 2983);
        return new Blob([bytes], {type: 'application/octet-stream'});
    }
    return {train};
})();
