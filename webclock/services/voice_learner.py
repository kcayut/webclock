"""Small, standalone Chinese command language model. Also runs on a CPU-only speech host."""
from collections import Counter
import json
import sys


def grams(value):
    padded = '^' + value + '$'
    return Counter(padded[i:i+n] for n in (2, 3) for i in range(len(padded)-n+1))


def fit(samples):
    # Each label gets a character n-gram centroid. Keep the last utterance out of training.
    return {key: dict(sum((grams(row) for row in rows[:-1]), Counter())) for key, rows in samples.items()}


def score(model, text):
    features = grams(text)
    dot = sum(value * model.get(k, 0) for k, value in features.items())
    return dot / max(1, (sum(v*v for v in features.values()) * sum(v*v for v in model.values())) ** 0.5)


if __name__ == '__main__':
    data = json.loads(sys.stdin.buffer.read(65537))
    if not isinstance(data, dict) or not 1 <= len(data) <= 32 or any(
        not isinstance(rows, list) or not 2 <= len(rows) <= 8 or
        any(not isinstance(s, str) or not 1 <= len(s) <= 96 for s in rows) for rows in data.values()
    ):
        raise SystemExit(2)
    print(json.dumps(fit(data), ensure_ascii=False))
