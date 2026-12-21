"""Prepare a separate, stopped Server state copy for pre-1.9.9 alarm readers."""
import argparse
from pathlib import Path
import sys
import tempfile

if __package__ in (None, ''):
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from scripts.backup_clock import copy_data, inventory, separate
from webclock.services.control_service import read_control_requests
from webclock.services.storage import load_json, revision, save_json


def prepare(state, destination):
    if state.is_symlink() or not state.is_dir():
        raise ValueError('Expected the stopped WebClock state directory')
    state = state.resolve()
    destination = separate(destination, [state])
    if destination.exists():
        raise FileExistsError(destination)
    before = inventory(state)
    names = {Path(name).name for name in before}
    if not {'settings.json', 'schedules.json', 'auth.json'} & names:
        raise ValueError('Not a WebClock state directory')
    if 'desk-operations-pending.json' in names:
        raise ValueError('Finish pending device operations on the current server first')
    if '.portable-restore-pending' in names:
        raise ValueError('Finish the pending restore first')
    count = 0
    with tempfile.TemporaryDirectory(dir=destination.parent) as folder:
        copy = Path(folder) / 'state'
        copy_data(state, copy)
        if inventory(copy) != before:
            raise ValueError('Source changed while copying')
        for directory in [copy, *(copy / 'owners').glob('*')]:
            # Verify originals before converting both halves of a mobile/API receipt.
            records = read_control_requests(directory)
            converted = False
            for record in records.values():
                candidate = record['candidate']
                if record['kind'] == 'schedules' and candidate.get('browser_sound') == 'webclock':
                    candidate['browser_sound'] = 'bell'
                    response = record['response']
                    if response is not None:
                        response['schedule']['browser_sound'] = 'bell'
                        response['revision'] = revision(candidate)
                    converted = True
            if converted:
                save_json(directory / 'control-requests.json', records)
                read_control_requests(directory)
            for name, field in [('schedules.json', 'browser_sound'), ('settings.json', 'default_alarm_sound')]:
                path = directory / name
                if not path.exists():
                    continue
                data = load_json(path, None)
                rows = data if name == 'schedules.json' else [data]
                if not isinstance(rows, list) or not all(isinstance(row, dict) for row in rows):
                    raise ValueError('Invalid stored alarms or preferences')
                changed = False
                for row in rows:
                    if row.get(field) == 'webclock':
                        row[field] = 'bell'
                        changed = True
                        count += 1
                if changed:
                    save_json(path, data)
        if inventory(state) != before:
            raise ValueError('Stop the server before copying')
        copy.rename(destination)
    return count


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('state', type=Path)
    parser.add_argument('destination', type=Path)
    args = parser.parse_args()
    print(f'Prepared offline copy. Sound selections changed to bell: {prepare(args.state, args.destination)}')
