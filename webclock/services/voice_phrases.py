"""RLCD keyword training. The binary layout matches voice_phrase.h."""
from math import isqrt
from struct import pack

from webclock.services import voice_neural as neural


TAGS = {'wake': b'WKW', 'stop': b'WKS'}
MAX_SAMPLE = 4 + 3 * 993 + 62 * 256 + neural.SIZE
TAKE_SIZE = 993 + 62 * 256
MAX_TRAINING = 4 + 4 * TAKE_SIZE


def _cost(a, b):
    return sum((x - y) ** 2 for x, y in zip(a, b)) // 16


def _unpack(data, kind, training, *, count=4, minimum=10):
    count = count if training else 3
    start = 4 + 993 * count
    if (kind not in TAGS or not start < len(data) <= (4 + count * TAKE_SIZE if training else MAX_SAMPLE)
            or data[:4] != TAGS[kind] + (b'T' if training else b'1')):
        raise ValueError
    takes, clips = [], []
    for offset in range(4, start, 993):
        n = data[offset + 992]
        if not minimum <= n <= 62 or any(data[offset + n * 16:offset + 992]):
            raise ValueError
        bands = memoryview(data)[offset:offset + n * 16].cast('b')
        if min(bands) < -48 or max(bands) > 48:
            raise ValueError
        frames = [tuple(bands[i:i + 16]) for i in range(0, len(bands), 16)]
        if sum(map(_cost, frames, frames[4:])) < 24 * (n - 4):
            raise ValueError
        takes.append(frames)
        if training or not clips:
            clip = data[start:start + 256 * n]
            if len(clip) != 256 * n or not any(clip) or b'\x80' in clip:
                raise ValueError
            clips.append(clip)
            start += len(clip)
    if start != len(data):
        raise ValueError
    return takes, clips


def validate_take(data, kind):
    return _unpack(TAGS[kind] + b'T' + data, kind, True, count=1, minimum=6)[0][0]


def fit_recordings(kind, recordings):
    """Evaluate unseen recordings in four groups, then train the installed model on all of them."""
    takes = [validate_take(raw, kind) for raw in recordings]
    missed = []
    background = dict.fromkeys(neural.BACKGROUNDS, 0)
    for fold in range(min(4, len(takes))):
        train_set = [t for i, t in enumerate(takes) if i % 4 != fold]
        candidate = neural.decode(neural.train(train_set))
        mean = sum(map(len, train_set[:3])) // min(3, len(train_set))
        for i in range(fold, len(takes), 4):
            if not neural.matches(candidate, takes[i], mean):
                missed.append(i + 1)
            for scene in background:
                mixed, _ = neural.mix(takes[i], scene, i + 3, .1)
                background[scene] += neural.matches(candidate, mixed, mean)

    weights = neural.train(takes)
    model = neural.decode(weights)
    # RLCD checks three reference inputs at load time. A missed example still participates in fitting.
    median = sorted(map(len, takes))[len(takes) // 2]
    refs = [i for i, t in enumerate(takes) if neural.matches(model, t, median)]
    refs.sort(key=lambda i: abs(len(takes[i]) - median))
    refs = sorted(refs[:3])
    # The fixed packet has three slots. Reuse a load check only, never a training or validation take.
    if len(takes) == 2 and len(refs) == 2:
        refs.append(refs[0])
    ready = len(refs) == 3 and neural.valid(model, [takes[i] for i in refs])
    if not ready:
        refs = [0, 1, 2 % len(takes)]
    packet = (TAGS[kind] + b'2' + b''.join(recordings[i][:993] for i in refs) +
              recordings[refs[0]][993:] + weights)
    return packet, dict(count=len(takes), hits=len(takes)-len(missed), missed=sorted(missed), ready=ready,
                        background=background)


def _profile(data, kind):
    model = None
    if data[:4] == TAGS[kind] + b'2':
        model = neural.decode(data[-neural.SIZE:])
        data = TAGS[kind] + b'1' + data[4:-neural.SIZE]
    return _unpack(data, kind, False, minimum=6 if model else 10)[0], model


def conflicts(packet, kind, recordings):
    # The three on-device references need not contain the mislabeled take.
    refs, model = _profile(packet, kind)
    if not model:
        return []
    mean = sum(map(len, refs)) // 3
    return [i for i, raw in enumerate(recordings, 1) if neural.matches(model, validate_take(raw, kind), mean)]


def similar_words(wake, stop):
    wake_frames, wake_model = _profile(wake, 'wake')
    stop_frames, stop_model = _profile(stop, 'stop')
    if wake_model and stop_model:
        return any(neural.score(model, neural.features(t)) >= 0
                   for model, other in ((wake_model, stop_frames), (stop_model, wake_frames))
                   for t in other)
    # Match the clock's two-vote rejection in either installation order.
    return any(sum(_align(take, other)[0] <= 18 for other in existing) >= 2
               for incoming, existing in ((wake_frames, stop_frames), (stop_frames, wake_frames))
               for take in incoming)


def valid_sample(data, kind):
    try:
        if kind not in TAGS:
            return False
        frames, model = _profile(data, kind)
        return not model or neural.valid(model, frames)
    except ValueError:
        return False


def _align(a, b):
    """DTW with the same time stretch limit and gap penalty as the clock."""
    m, n = len(a), len(b)
    if 3 * min(m, n) < 2 * max(m, n):
        return 10000, []
    scores = [[10**6] * (n + 1) for _ in range(m + 1)]
    scores[0][0] = 0
    for i, first in enumerate(a, 1):
        prev, row = scores[i - 1], scores[i]
        for j, second in enumerate(b, 1):
            row[j] = _cost(first, second) + min(prev[j - 1], 12 + min(row[j - 1], prev[j]))
    i, j = m, n
    path = []
    while i and j:
        path.append((i - 1, j - 1))
        _, i, j = min((scores[i - 1][j - 1], i - 1, j - 1),
                      (scores[i - 1][j] + 12, i - 1, j), (scores[i][j - 1] + 12, i, j - 1))
    return 2 * scores[m][n] // (m + n), path


def _levels(clip):
    pcm = memoryview(clip).cast('b')
    return [isqrt(sum(x ** 4 for x in pcm[i:i + 256]) // 256) for i in range(0, len(clip), 256)]


def quiet(clip):
    return max(_levels(clip)) < 125


def _weights(clip):
    levels = _levels(clip)
    peak = max(levels)
    if peak < 125:
        raise ValueError
    return [1 + 3 * value // peak for value in levels]


def legacy_train(data, kind, *, count=4):
    """Keep three timings for the device, fitting all but the last verification take."""
    if not 4 <= count <= 8:
        raise ValueError
    takes, clips = _unpack(data, kind, True, count=count)
    if len(set(clips)) != count:
        raise ValueError
    weights = [_weights(clip) for clip in clips[:-1]]
    models = []
    for i, reference in enumerate(takes[:3]):
        sources = [[(frame, 3 * weight)] for frame, weight in zip(reference, weights[i])]
        for j, other in enumerate(takes[:-1]):
            if i == j:
                continue
            distance, path = _align(reference, other)
            if distance > 16:
                raise ValueError
            for left, right in path:
                # Keep distinct consonants rather than smoothing across a poor alignment.
                if _cost(reference[left], other[right]) <= 24:
                    sources[left].append((other[right], weights[j][right]))
        model = []
        for frames in sources:
            total = sum(w for _, w in frames)
            model.append(tuple(round(sum(f[k] * w for f, w in frames) / total) for k in range(16)))
        if any(_align(other, model)[0] > 16 for other in models):
            raise ValueError
        models.append(model)
    if sum(_align(m, takes[-1])[0] <= 11 for m in models) < 2:
        raise ValueError
    payload = TAGS[kind] + b'1' + b''.join(
        b''.join(pack('16b', *f) for f in model).ljust(992, b'\0') + bytes([len(model)])
        for model in models) + clips[0]
    if not valid_sample(payload, kind):
        raise ValueError
    return payload


def train(data, kind, *, count=4):
    """Fit the new classifier from distinct takes and verify its quantized output."""
    if not 4 <= count <= 8:
        raise ValueError
    takes, clips = _unpack(data, kind, True, count=count, minimum=6)
    if len(set(clips)) != count:
        raise ValueError
    for clip in clips:
        _weights(clip)  # Keep the low-signal rejection used by the recorder.
    weights = neural.train(takes[:-1])
    model = neural.decode(weights)
    if not neural.valid(model, takes):
        raise ValueError
    # Keep three inputs for cross-word checks and a single original clip for replay.
    return TAGS[kind] + b'2' + data[4:4+3*993] + clips[0] + weights
