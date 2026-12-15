"""Small trainable keyword classifier. The int8 wire format is shared with RLCD."""
from math import exp, log2, sqrt, tanh
from struct import pack, unpack

STEPS, BANDS, HIDDEN = 12, 16, 16
INPUTS = STEPS * BANDS
PARAMS = HIDDEN * (INPUTS + 2) + 1
SIZE = PARAMS + 4
# Compare logits, not rounded probabilities.
CUTOFF = 1.4


def features(frames):
    # Average equal fractions of the word, including fractional edge frames.
    n = len(frames)
    x = []
    for t in range(STEPS):
        row = [0] * BANDS
        for i in range(t * n // STEPS, ((t + 1) * n + STEPS - 1) // STEPS):
            overlap = min((i + 1) * STEPS, (t + 1) * n) - max(i * STEPS, t * n)
            for k, v in enumerate(frames[i]):
                row[k] += overlap * v
        x.extend(row)
    # Attenuate constant microphone coloration while retaining some vowel information.
    means = [sum(x[k::BANDS]) * .75 / STEPS for k in range(BANDS)]
    x = [v - means[i % BANDS] for i, v in enumerate(x)]
    norm = sqrt(sum(v*v for v in x)) or 1
    return [v / norm for v in x]


def checksum(raw):
    value = 2166136261
    for byte in raw:
        value = ((value ^ byte) * 16777619) & 0xffffffff
    return pack('<I', value)


def decode(raw):
    if len(raw) != SIZE or checksum(raw[:-4]) != raw[-4:]:
        raise ValueError
    values = unpack(f'{PARAMS}b', raw[:-4])
    rows = [values[j*INPUTS:(j+1)*INPUTS] for j in range(HIDDEN)]
    return rows, values[-2*HIDDEN-1:-HIDDEN-1], values[-HIDDEN-1:-1], values[-1]


def score(model, x):
    rows, bias, out, offset = model
    return (offset + sum(w * tanh((b + sum(a*v for a, v in zip(row, x))) / 64)
                         for row, b, w in zip(rows, bias, out))) / 32


BACKGROUNDS = ('room', 'music', 'ring')


def mix(frames, scene, seed, strength):
    # RLCD sends centered log power. Mix in relative linear power, then center again.
    mixed, background = [], []
    for i, frame in enumerate(frames):
        tone = (seed + (i // 4 if scene == 'music' else 0)) % 7 + 2
        if scene == 'room':
            noise = [1 / (1 + k) for k in range(BANDS)]
        else:
            noise = [.05 + (k == tone) + .35 * (k == tone + 4) for k in range(BANDS)]
        power = [2 ** (v / 4) for v in frame]
        scale = strength * sum(power) / sum(noise)
        if scene == 'ring' and (i + seed) % 9 < 3:
            scale *= .1
        for dest, bands in ((background, noise), (mixed, [a + scale*b for a, b in zip(power, noise)])):
            values = [4 * log2(v) for v in bands]
            mean = (sum(values) - (sum(frame) if dest is mixed else 0)) / BANDS
            dest.append([v - mean for v in values])
    return mixed, background


def train(takes):
    """Fit both dense layers by cross-entropy SGD. Never pass the holdout here."""
    seed = 17
    def initial():
        nonlocal seed
        seed = (1664525 * seed + 1013904223) & 0xffffffff
        return ((seed >> 24) - 128) / 1024

    rows = [[initial() for _ in range(INPUTS)] for _ in range(HIDDEN)]
    bias = [0.] * HIDDEN
    out = [.25 if j % 2 else -.25 for j in range(HIDDEN)]
    offset = 0.
    examples = []
    for index, frames in enumerate(takes):
        n = len(frames)
        edge = max(1, n // 14)
        # Limit boundary jitter to preserve short syllables.
        positive = [features(seq) for seq in (frames, frames[edge:], frames[:-edge])]
        negative = [features(seq) for seq in (frames[::-1], frames[n//2:]+frames[:n//2],
                    [r[3:]+r[:3] for r in frames], frames[:2*n//3], frames[n//3:])]
        for scene in BACKGROUNDS:
            mixed, noise = mix(frames, scene, index, .05)
            positive.append(features(mixed))
            negative.append(features(noise))
        negative += [[0.] * INPUTS] * 2
        negative += [features(seq) for seq in (frames[-n//3:]+frames[n//3:],
                    frames[:2*n//3]+frames[:n//3])]
        # A band shift can leave a broad-spectrum frame unchanged.
        negative = [x if x not in positive else [0.] * INPUTS for x in negative]
        examples.append((positive, negative))
    # More takes mean more correlated updates, especially for similar-sounding words.
    # Beyond eight takes keep the total step size per epoch steady.
    base = min(8, max(3, len(takes)))
    rate = .32 * (4 / base) ** 1.5 * base / max(3, len(takes))
    # Interleave augmentations so the last updates don't all penalize the same sound.
    for epoch in range(42):
        for index, (pos, neg) in enumerate(examples):
            k = epoch + index
            for x, target in ((pos[k % len(pos)], 1), (neg[k % len(neg)], 0)):
                h = [tanh(b + sum(a*v for a, v in zip(row, x))) for row, b in zip(rows, bias)]
                logit = offset + sum(w*v for w, v in zip(out, h))
                step = rate * (target - 1 / (1 + exp(-logit)))
                for j, row in enumerate(rows):
                    delta = step * out[j] * (1 - h[j] * h[j])
                    for i, v in enumerate(x):
                        row[i] += delta * v
                    bias[j] += delta
                    out[j] += step * h[j]
                offset += step

    def quantize(values, scale):
        return bytes(max(-127, min(127, round(v * scale))) & 255 for v in values)
    raw = quantize([v for row in rows for v in row] + bias, 64) + quantize(out + [offset], 32)
    return raw + checksum(raw)


def matches(model, seq, mean):
    return mean < 2 * len(seq) <= 4 * mean and score(model, features(seq)) >= CUTOFF


def valid(model, takes):
    mean = sum(map(len, takes[:3])) // 3
    return (score(model, [0.] * INPUTS) < 0 and
            all(matches(model, seq, mean) for seq in takes))
