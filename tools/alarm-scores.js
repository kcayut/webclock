/* Load in a browser, then call renderAlarmLoop(id) to get one mono PCM cycle at 24000 Hz. */
(function () {
    'use strict';
    var context, noiseBuffer, guitarWave;
    var loops = {
        digital: [morningPiano, 6.08], pulse: [woodlandMarimba, 6.24], sonar: [harborAtDawn, 6],
        synthwave: [neonBeat, 7.52], jazz: [cafeJazz, 8], metal: [steelTide, 6.96], school_bell: [schoolBell, 7.2]
    };

    // Each partial specifies frequency ratio, relative level and decay length.
    var voices = {
        piano: [[1, 0.69, 1], [1.003, 0.14, 0.86], [2.002, 0.22, 0.63],
                [3.011, 0.1, 0.44], [4.024, 0.055, 0.27], [6.07, 0.022, 0.12]],
        marimba: [[1, 0.9, 1], [4.01, 0.24, 0.24], [9.06, 0.035, 0.10]],
        kalimba: [[1, 0.7, 1], [2, 0.23, 0.45], [5.16, 0.13, 0.23]],
        bass: [[1, 0.55, 1], [2, 0.33, 0.64], [3, 0.16, 0.37]],
        synth: [[1, 0.74, 1, 'triangle'], [1.007, 0.22, 0.8], [3, 0.13, 0.38]],
        electricPiano: [[1, 0.76, 1], [2, 0.14, 0.58], [3.01, 0.24, 0.48], [7.05, 0.072, 0.14]]
    };

    function schedule(node, start, volume, envelope, filter) {
        var gain = context.createGain();
        gain.gain.setValueAtTime(0, start);
        for (var i = 0; i < envelope.length; i++) {
            gain.gain.linearRampToValueAtTime(envelope[i][1] * volume, start + envelope[i][0]);
        }
        if (filter) node.connect(filter);
        (filter || node).connect(gain);
        gain.connect(context.destination);
        node.start(start);
        node.stop(start + envelope[envelope.length - 1][0] + 0.01);
    }

    function oscillator(frequency, wave) {
        var node = context.createOscillator();
        node.type = wave || 'sine';
        node.frequency.value = frequency;
        return node;
    }

    function noise(frequency, width, start, volume, envelope) {
        if (!noiseBuffer) {
            noiseBuffer = context.createBuffer(1, context.sampleRate, context.sampleRate);
            var samples = noiseBuffer.getChannelData(0);
            var seed = 12345;
            for (var i = 0; i < samples.length; i++) {
                seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0;
                samples[i] = seed / 2147483648 - 1;
            }
        }
        var node = context.createBufferSource();
        var band = context.createBiquadFilter();
        band.type = 'bandpass';
        band.frequency.value = frequency;
        band.Q.value = width;
        node.buffer = noiseBuffer;
        node.loop = true;
        schedule(node, start, volume, envelope, band);
    }

    function phrase(voice, start, volume, score) {
        // Score entries contain onset, MIDI note or chord, decay time and level.
        var partials = voices[voice];
        for (var i = 0; i < score.length; i++) {
            var event = score[i], notes = [].concat(event[1]);
            for (var j = 0; j < notes.length; j++) {
                var frequency = pitch(notes[j]);
                for (var k = 0; k < partials.length; k++) {
                    var partial = partials[k];
                    var tail = event[2] * partial[2], level = event[3] * partial[1];
                    schedule(oscillator(frequency * partial[0], partial[3]), start + event[0], volume,
                             [[0.012, level], [0.012 + tail * 0.2, level * 0.28], [0.012 + tail, 0]]);
                }
            }
        }
    }

    function pitch(note) {
        return 440 * Math.pow(2, (note - 69) / 12);
    }

    function morningPiano(start, volume) {
        // Cmaj7, Am7, Fmaj7 and a suspended dominant resolving to C.
        phrase('piano', start, volume, [
            [0, [48, 55, 64, 71], 1.6, 0.052], [1.52, [45, 52, 60, 67], 1.6, 0.046],
            [3.04, [41, 53, 60, 64], 1.6, 0.049], [4.56, [43, 55, 60, 65], 1.2, 0.045],
            [0.14, 79, 0.8, 0.16], [0.54, 76, 0.65, 0.139], [0.92, 74, 0.58, 0.12],
            [1.19, 76, 0.79, 0.133], [1.65, 79, 0.76, 0.148], [2.06, 81, 0.73, 0.152],
            [2.48, 79, 0.6, 0.136], [2.81, 76, 0.78, 0.122], [3.2, 72, 0.8, 0.15],
            [3.59, 76, 0.65, 0.129], [3.98, 81, 0.74, 0.148], [4.35, 79, 0.73, 0.128],
            [4.75, 77, 0.68, 0.138], [5.07, 74, 0.65, 0.122], [5.36, 76, 0.69, 0.127],
            [5.71, 74, 0.93, 0.136]
        ]);
    }

    function woodlandMarimba(start, volume) {
        phrase('marimba', start, volume, [
            [0.05, 66, 0.55, 0.16], [0.37, 69, 0.48, 0.125], [0.64, 74, 0.70, 0.15],
            [1.28, 76, 0.60, 0.135], [1.63, 78, 0.74, 0.15], [2.25, 73, 0.52, 0.124],
            [2.58, 71, 0.69, 0.146], [3.17, 67, 0.58, 0.158], [3.48, 71, 0.53, 0.132],
            [3.80, 74, 0.67, 0.149], [4.41, 76, 0.59, 0.125], [4.78, 73, 0.67, 0.147],
            [5.18, 69, 0.6, 0.132], [5.65, [66, 74], 1.16, 0.106]
        ]);
        phrase('kalimba', start, volume, [
            [0.92, 78, 0.51, 0.098], [1.90, 81, 0.48, 0.085], [2.79, 78, 0.56, 0.099],
            [4.11, 83, 0.50, 0.092], [5.42, 76, 0.49, 0.086], [5.98, 81, 0.84, 0.09]
        ]);
        phrase('bass', start, volume, [
            [0.04, 50, 0.85, 0.12], [0.85, 57, 0.55, 0.074], [1.6, 47, 0.8, 0.12],
            [2.38, 54, 0.6, 0.075], [3.15, 43, 0.83, 0.12], [3.96, 50, 0.64, 0.08],
            [4.74, 45, 0.72, 0.099], [5.65, 50, 1.05, 0.132]
        ]);
        for (var beat = 0.25; beat < 5.65; beat += 0.52) {
            noise(2500, 0.8, start + beat, volume, [[0.035, 0.084], [0.135, 0]]);
        }
    }

    function harborAtDawn(start, volume) {
        volume *= 0.66;
        noise(370, 0.50, start, volume, [[0.55, 0.15], [5.85, 0.15], [6.55, 0]]);
        noise(470, 0.55, start, volume, [[0.65, 0.21], [1.18, 0.27], [2.35, 0.12], [3.25, 0]]);
        noise(1450, 0.72, start + 0.22, volume, [[0.86, 0.085], [1.76, 0.036], [2.71, 0]]);
        noise(550, 0.58, start + 2.7, volume, [[1.18, 0.13], [2.41, 0.24], [3.33, 0.11], [4.14, 0]]);
        noise(1620, 0.78, start + 3.55, volume, [[1.28, 0.08], [2.33, 0.032], [3.26, 0]]);
        // A low horn with two partials strong enough to carry on a small speaker.
        var horn = [[116.5, 0.15], [174.6, 0.033], [233, 0.081], [349.5, 0.044], [466, 0.022]];
        for (var i = 0; i < horn.length; i++) {
            var frequency = horn[i][0], level = horn[i][1];
            schedule(oscillator(frequency), start + 0.88, volume, [[0.29, level], [1.16, level * 0.82], [2.12, 0]]);
            schedule(oscillator(frequency), start + 3.79, volume, [[0.26, level * 0.87], [0.84, level * 0.66], [1.83, 0]]);
        }
    }

    function kick(start, volume, level) {
        var drum = oscillator(123);
        drum.frequency.setValueAtTime(123, start);
        drum.frequency.exponentialRampToValueAtTime(52, start + 0.065);
        schedule(drum, start, volume, [[0.006, level], [0.055, level * 0.43], [0.145, 0]]);
    }

    function neonBeat(start, volume) {
        // A minor, F major and C major and A minor pads beneath a syncopated pluck.
        var chords = [[57, 60, 64, 71], [53, 57, 64, 69], [55, 60, 64, 67], [57, 60, 64, 69]];
        for (var i = 0; i < chords.length; i++) {
            for (var j = 0; j < chords[i].length; j++) {
                schedule(oscillator(pitch(chords[i][j]), 'triangle'), start + i * 1.88, volume,
                         [[0.16, 0.033], [1.52, 0.026], [2.05, 0]]);
            }
        }
        phrase('synth', start, volume, [
            [0.23, 76, 0.38, 0.128], [0.70, 79, 0.34, 0.11], [0.94, 83, 0.49, 0.132],
            [1.41, 81, 0.46, 0.126], [1.76, 76, 0.27, 0.101], [2.11, 77, 0.43, 0.129],
            [2.59, 81, 0.33, 0.116], [2.94, 84, 0.57, 0.134], [3.52, 81, 0.42, 0.121],
            [3.99, 79, 0.44, 0.13], [4.34, 76, 0.32, 0.105], [4.69, 74, 0.36, 0.118],
            [5.05, 76, 0.36, 0.117], [5.41, 72, 0.32, 0.118], [5.64, 69, 0.58, 0.125],
            [6.23, 72, 0.36, 0.103], [6.58, 76, 0.44, 0.125], [7.13, 79, 0.65, 0.108]
        ]);
        phrase('bass', start, volume, [
            [0, 45, 0.48, 0.12], [0.71, 45, 0.36, 0.105], [1.18, 52, 0.6, 0.106],
            [1.88, 41, 0.48, 0.12], [2.58, 41, 0.38, 0.105], [3.06, 48, 0.6, 0.10],
            [3.76, 48, 0.53, 0.12], [4.46, 48, 0.37, 0.10], [4.94, 43, 0.53, 0.115],
            [5.64, 45, 0.5, 0.115], [6.35, 45, 0.38, 0.102], [6.82, 52, 0.72, 0.104]
        ]);
        for (var beat = 0; beat < 16; beat++) {
            var at = start + beat * 0.47;
            kick(at, volume, beat % 4 === 0 ? 0.132 : 0.105);
            noise(4100, 0.83, at + 0.235, volume, [[0.008, 0.068], [0.085, 0]]);
            if (beat % 2) noise(1800, 0.64, at, volume, [[0.013, 0.2], [0.038, 0.092], [0.16, 0]]);
        }
    }

    function cafeJazz(start, volume) {
        // Swung ii–V–I in C, then Am9–A7(b9) leads back to Dm9 on beat one.
        phrase('electricPiano', start, volume, [
            [0, [53, 60, 64, 69], 1.06, 0.062], [1.32, [53, 60, 64], 0.62, 0.054],
            [2, [53, 59, 64, 69], 1.04, 0.064], [3.33, [53, 59, 63, 68], 0.55, 0.055],
            [4, [52, 59, 62, 67], 1.16, 0.064], [5.16, [52, 59, 62], 0.55, 0.051],
            [6, [55, 60, 64, 71], 0.83, 0.058], [6.83, [55, 61, 64, 70], 1.15, 0.052],
            [0.33, 77, 0.49, 0.139], [0.82, 76, 0.43, 0.115], [1.16, 72, 0.34, 0.117],
            [1.5, 69, 0.58, 0.138], [2.32, 74, 0.46, 0.132], [2.8, 76, 0.34, 0.112],
            [3.0, 77, 0.39, 0.129], [3.48, 75, 0.55, 0.119], [4.33, 76, 0.52, 0.145],
            [4.82, 74, 0.38, 0.119], [5, 71, 0.42, 0.117], [5.49, 72, 0.39, 0.134],
            [6.16, 76, 0.43, 0.12], [6.65, 72, 0.35, 0.114], [7.15, 70, 0.32, 0.117],
            [7.51, 69, 0.3, 0.106], [7.83, 76, 0.24, 0.102]
        ]);
        phrase('bass', start, volume, [
            [0, 38, 0.55, 0.147], [0.49, 41, 0.45, 0.112], [1, 45, 0.47, 0.126], [1.48, 44, 0.46, 0.109],
            [2, 43, 0.53, 0.157], [2.5, 47, 0.44, 0.109], [3, 50, 0.46, 0.115], [3.5, 47, 0.43, 0.105],
            [4, 48, 0.57, 0.149], [4.5, 43, 0.43, 0.116], [5, 47, 0.43, 0.111], [5.49, 44, 0.43, 0.118],
            [6, 45, 0.49, 0.142], [6.49, 40, 0.45, 0.109], [7, 43, 0.44, 0.122], [7.5, 37, 0.49, 0.112]
        ]);
        for (var beat = 0; beat < 16; beat++) {
            var at = start + beat * 0.5;
            noise(3650, 0.9, at + 0.012, volume, [[0.01, 0.065], [0.15, 0]]);
            if (beat % 2) {
                noise(1500, 0.65, at, volume, [[0.045, 0.153], [0.16, 0.08], [0.34, 0]]);
                noise(3750, 1.2, at + 0.33, volume, [[0.01, 0.046], [0.096, 0]]);
            }
        }
    }

    function steelTide(start, volume) {
        volume *= 0.8;
        // Upper harmonics taper like a driven guitar through a speaker cabinet.
        if (!guitarWave) {
            var harmonics = new Float32Array([0, 0.78, 0.2, 0.44, 0.17, 0.23, 0.12, 0.15,
                0.083, 0.086, 0.061, 0.057, 0.035, 0.032, 0.022, 0.015]);
            guitarWave = context.createPeriodicWave(new Float32Array(harmonics.length), harmonics);
        }
        var riff = [
            [0, 40, 0.33], [0.43, 40, 0.14], [0.64, 40, 0.08], [0.75, 40, 0.095], [0.87, 43, 0.34],
            [1.3, 45, 0.32], [1.74, 40, 0.35], [2.17, 40, 0.14], [2.38, 40, 0.085], [2.49, 40, 0.095],
            [2.61, 46, 0.29], [2.96, 45, 0.17], [3.18, 43, 0.26], [3.48, 40, 0.36],
            [3.91, 40, 0.15], [4.11, 40, 0.085], [4.22, 40, 0.095], [4.35, 47, 0.32],
            [4.78, 45, 0.31], [5.22, 43, 0.26], [5.65, 40, 0.14], [5.87, 40, 0.08], [5.98, 40, 0.095],
            [6.09, 47, 0.26], [6.52, 42, 0.14], [6.74, 42, 0.08], [6.85, 41, 0.11]
        ];
        for (var i = 0; i < riff.length; i++) {
            var event = riff[i], at = start + event[0], tail = event[2];
            var root = pitch(event[1]);
            var low = oscillator(root * 2), high = oscillator(pitch(event[1] + 19) * 1.003);
            low.setPeriodicWave(guitarWave);
            high.setPeriodicWave(guitarWave);
            schedule(low, at, volume, [[0.016, 0.129], [tail * 0.72, 0.081], [tail, 0]]);
            schedule(high, at + 0.008, volume, [[0.014, 0.086], [tail * 0.72, 0.050], [tail, 0]]);
            schedule(oscillator(root, 'triangle'), at, volume, [[0.009, 0.085], [tail * 0.7, 0.045], [tail, 0]]);
            kick(at, volume, tail < 0.12 ? 0.071 : 0.132);
        }
        for (var beat = 0; beat < 8; beat++) {
            var snare = start + 0.43 + beat * 0.87;
            schedule(oscillator(182, 'triangle'), snare, volume, [[0.01, 0.072], [0.08, 0]]);
            noise(1790, 0.6, snare, volume, [[0.008, 0.24], [0.045, 0.10], [0.16, 0]]);
        }
        noise(4480, 0.71, start, volume, [[0.024, 0.17], [0.68, 0]]);
    }

    function schoolBell(start, volume) {
        // The second four-note phrase answers the first and resolves to C.
        var melody = [[0, 64], [0.62, 60], [1.24, 62], [1.86, 55],
                      [3.10, 55], [3.72, 62], [4.34, 64], [4.96, 60]];
        var partials = [[1, 0.15, 1.65], [2, 0.048, 1.05], [2.76, 0.056, 0.87], [4.08, 0.022, 0.53]];
        for (var i = 0; i < melody.length; i++) {
            for (var j = 0; j < partials.length; j++) {
                var partial = partials[j];
                schedule(oscillator(pitch(melody[i][1]) * partial[0]), start + melody[i][0], volume,
                         [[0.009, partial[1]], [0.23, partial[1] * 0.62], [partial[2], 0]]);
            }
        }
    }

    window.renderAlarmLoop = function (sound) {
        var pattern = loops[sound];
        var rate = 24000;
        var frames = Math.round(pattern[1] * rate);
        context = new OfflineAudioContext(1, frames * 3, rate);
        noiseBuffer = guitarWave = null;
        // Render the middle cycle with the preceding cycle's release tails in place.
        for (var i = 0; i < 3; i++) pattern[0](i * frames / rate, 1);
        return context.startRendering().then(function (buffer) {
            var samples = buffer.getChannelData(0);
            var loop = samples.slice(frames, frames * 2);
            // Carry the exact next sample across the seam, then blend back in 10 ms.
            var blend = rate / 100;
            for (var i = 0; i < blend; i++) {
                var weight = (1 + Math.cos(Math.PI * i / blend)) / 2;
                loop[i] += (samples[2 * frames + i] - loop[i]) * weight;
            }
            return loop;
        });
    };
}());
