// Fit both layers locally. Only model parameters, three feature sequences and the first clip leave the browser.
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
        let change = 0;
        bands.forEach((frame, i) => {
            if (i >= 4) change += cost(frame, bands[i - 4]);
        });
        const variation = Math.trunc(change / (bands.length - 4));
        if (variation < 24) throw Error('wake_short');
        const clip = new Int8Array(bands.length * 256);
        for (let i = 0; i < clip.length; i++) {
            const v = Math.trunc((pcm[start + 2 * i] + pcm[start + 2 * i + 1]) / 2);
            clip[i] = Math.sign(v) * Math.round(Math.sqrt(Math.abs(v) / 32768) * 127);
        }
        return {bands, clip};
    }

    // Keep inference and SGD in sync with voice_neural.py and voice_neural.h.
    const inputs = 192, hidden = 16, cutoff = 1.4;
    function features(frames) {
        const x = new Float64Array(inputs);
        const n = frames.length;
        for (let t = 0; t < 12; t++) {
            for (let i = Math.floor(t*n/12); i < Math.ceil((t+1)*n/12); i++) {
                const w = Math.min((i+1)*12, (t+1)*n) - Math.max(i*12, t*n);
                for (let k = 0; k < 16; k++) x[t*16+k] += w * frames[i][k];
            }
        }
        for (let k = 0; k < 16; k++) {
            let mean = 0;
            for (let j = k; j < inputs; j += 16) mean += x[j];
            for (let j = k; j < inputs; j += 16) x[j] -= mean * .75 / 12;
        }
        const norm = Math.hypot(...x) || 1;
        return x.map(v => v / norm);
    }

    function fit(takes, check) {
        let seed = 17;
        const random = () => {
            seed = (Math.imul(1664525, seed) + 1013904223) >>> 0;
            return ((seed >>> 24) - 128) / 1024;
        };
        const rows = Array.from({length: hidden}, () => new Float64Array(inputs).map(random));
        const b = new Float64Array(hidden);
        const out = b.map((v, j) => j % 2 ? .25 : -.25);
        let offset = 0;
        const examples = takes.map(({bands: f}) => {
            const n = f.length, edge = Math.max(1, Math.floor(n/10));
            const split = i => f.slice(i).concat(f.slice(0, i));
            const a = Math.floor(n/3), z = Math.floor(2*n/3);
            return {
                pos: [f, f.slice(edge), f.slice(0, -edge)].map(features),
                neg: [f.slice().reverse(), split(n>>1), f.slice(0,z), f.slice(a),
                    f.map(row => [...row.slice(3), ...row.slice(0,3)]),
                    f.slice(-Math.ceil(n/3)).concat(f.slice(a)), f.slice(0,z).concat(f.slice(0,a))].map(features)
            };
        });
        function forward(x) {
            const h = rows.map((row, j) => Math.tanh(row.reduce((s, a, i) => s + a * x[i], b[j])));
            return {h, score: h.reduce((s, v, j) => s + v * out[j], offset)};
        }
        const rate = .32 * (4 / takes.length) ** 1.5;
        for (let epoch = 0; epoch < 21; epoch++) {
            for (const {pos, neg} of examples) {
                for (const [x, target] of [[pos[epoch%3], 1], [neg[epoch%7], 0]]) {
                    const {h, score} = forward(x);
                    const step = rate * (target - 1 / (1 + Math.exp(-score)));
                    rows.forEach((row, j) => {
                        const delta = step * out[j] * (1 - h[j]*h[j]);
                        for (let i = 0; i < inputs; i++) row[i] += delta * x[i];
                        b[j] += delta;
                        out[j] += step * h[j];
                    });
                    offset += step;
                }
            }
        }
        const bytes = new Uint8Array(hidden * (inputs + 2) + 5);
        let hash = 2166136261, index = 0;
        const encode = (v, scale) => {
            const q = Math.max(-127, Math.min(127, round(v * scale)));
            bytes[index++] = q;
            hash = Math.imul(hash ^ (q & 255), 16777619);
            return q / scale;
        };
        for (const row of rows) for (let i = 0; i < inputs; i++) row[i] = encode(row[i], 64);
        for (let j = 0; j < hidden; j++) b[j] = encode(b[j], 64);
        for (let j = 0; j < hidden; j++) out[j] = encode(out[j], 32);
        offset = encode(offset, 32);
        new DataView(bytes.buffer).setUint32(index, hash, true);
        const mean = Math.floor(takes.reduce((s, t) => s + t.bands.length, 0) / 3);
        if (forward(new Float64Array(inputs)).score >= 0 || [...takes, check].some(({bands}) =>
            bands.length * 2 <= mean || bands.length > 2 * mean || forward(features(bands)).score < cutoff))
            throw Error('wake_mismatch');
        return bytes;
    }

    function train(takes, pcm, kind) {
        const next = sample(pcm);
        if (takes.some(t => t.clip.length === next.clip.length && t.clip.every((v, i) => v === next.clip[i])))
            throw Error('wake_duplicate');
        if (takes.length < 3) {
            const x = features(next.bands);
            if (takes.some(t => features(t.bands).reduce((s, a, i) => s + a * x[i], 0) < .25))
                throw Error('wake_mismatch');
            takes.push(next);
            return null;
        }
        const model = fit(takes, next);
        const bytes = new Uint8Array(2983 + takes[0].clip.length);
        bytes.set([87, 75, kind === 'stop' ? 83 : 87, 50]); // WKS2 / WKW2
        takes.forEach((t, i) => {
            const offset = 4 + i * 993;
            t.bands.forEach((frame, j) => bytes.set(frame, offset + j * 16));
            bytes[offset + 992] = t.bands.length;
        });
        bytes.set(takes[0].clip, 2983);
        return new Blob([bytes, model], {type: 'application/octet-stream'});
    }
    return {train};
})();
