"""Explicit owner-space switching; one protected auth commit after a cold snapshot."""
import os
from pathlib import Path
from uuid import uuid4

from flask import Blueprint, g, jsonify, render_template, request, session

from webclock.auth import management_transport_allowed
from webclock.services.auth_service import AuthError, AuthStateError
from webclock.services.control_access_service import ControlAccessService, ControlAccessStateError
from webclock.services.mode_inventory import inventory, plan
from webclock.services.event_service import read_events
from webclock.services.schedule_service import legacy_schedules
from webclock.services.storage import load_json, revision, storage_lock


def register_mode(app, auth, root, notes_file, content_directory, context, clear_cache, legacy_calendar=None):
    api = Blueprint('mode', __name__)

    def admin():
        service = auth()
        owner = getattr(g, 'owner_id', None)
        if service.mode() != 'managed' or not service.is_admin(owner):
            raise AuthError('admin_required', 'Administrator sign in is required.', 403)
        return owner

    def values():
        data = request.get_json()
        if not isinstance(data, dict):
            raise AuthError('invalid_request', 'Expected an object.')
        return data

    def reauthenticate(data):
        if not management_transport_allowed():
            raise AuthError('https_required', 'HTTPS is required.', 403)
        if 'setup_code' in data:
            if request.endpoint not in ('mode.mode_preview', 'mode.switch') or data.get('mode') != 'managed':
                raise AuthError('invalid_mode', 'Setup requires managed mode.')
            return auth().verify_setup_code(data.get('setup_code'), request.remote_addr)
        if auth().mode() == 'managed':
            owner = admin()
            account = next(row for row in auth().list_accounts() if row['owner_id'] == owner)
            username = account['username']
        else:
            username = data.get('username')
        return auth().verify_admin(username, data.get('password'), request.remote_addr)

    def backup_roots():
        state, notes = auth().path.parent.resolve(), Path(notes_file()).resolve()
        from scripts.backup_clock import data_roots
        roots = data_roots(Path(root()), {'WEBCLOCK_STATE_DIR': str(state), 'NOTES_FILE': str(notes)})
        return roots, (state, notes)

    def preview(data, review=False):
        service = auth()
        state = service.state()
        if 'setup_code' in data:
            if review or state['accounts'] or data.get('primary_owner_id') != state['owner_id']:
                raise AuthError('invalid_mode', 'Setup requires the original space.', 409)
            owner = state['owner_id']
            account = dict(owner_id=owner, username=service._username(data.get('username')), enabled=True, role='admin')
            state = dict(state, accounts={owner: account})
        if review:
            data = dict(data, mode=state['mode'], primary_owner_id=state['owner_id'])
        if data.get('mode') not in ('self', 'managed'):
            raise AuthError('invalid_mode', 'Select a mode.')
        if not review and data['mode'] == state['mode']:
            raise AuthError('mode_unchanged', 'Select a different mode.', 409)
        primary = data.get('primary_owner_id')
        account = state['accounts'].get(primary) if isinstance(primary, str) else None
        if not account or not account['enabled']:
            raise AuthError('invalid_primary_owner', 'Select an enabled primary user.', 409)
        target = dict(state, mode=data['mode'], owner_id=primary)
        before, after = service.public_publishers(state), service.public_publishers(target)
        shared_owner = state['owner_id'] if state['mode'] == 'self' else primary
        devices = app.extensions['webclock_mode_access']()
        access = devices._load()
        clients = ControlAccessService(service.path.parent / 'control-clients.json', service)._load()['clients']
        policies = {key: item['revision'] for key, item in state.get('mode_policy', {}).items()}
        contents = {}
        # Compare the underlying content and permissions, even for same-count edits.
        # Heartbeats, login sessions and usage logs belong only in the full backup.
        scope = [state['mode'], state['owner_id'], data['mode'], primary, service.list_accounts(),
                 access['groups'], access['devices'], access['invites'], clients, policies, account['username']]
        spaces, public_content = [], []
        for owner, account in state['accounts'].items():
            directory = content_directory(owner)
            notes_file_path = Path(notes_file()) if directory == service.path.parent else directory / 'manual_notes.json'
            notes = load_json(notes_file_path, [])
            schedules = load_json(directory / 'schedules.json', [])
            contents[owner] = (notes, schedules)
            events = read_events(directory)
            inherited_url = legacy_calendar() if legacy_calendar and owner == state['data_owner_id'] else ''
            calendar = load_json(directory / 'calendar.json', {'url': inherited_url})
            sources = calendar.get('sources', [])
            scope.append([owner, notes, schedules, events, calendar, load_json(directory / 'settings.json', None)])
            broadcasts = sum(row.get('audience') == 'public' and row.get('enabled', True) for row in notes)
            if broadcasts and (owner in before or owner in after):
                public_content.append(dict(owner_id=owner, before=broadcasts if owner in before else 0,
                                           after=broadcasts if owner in after else 0))
            if owner == shared_owner:
                shared = dict(owner_id=owner,
                    reminders=sum('targets' not in row and 'announcement_targets' not in row
                                  and row.get('enabled', True) for row in notes)
                        if calendar.get('local_display_enabled', True) else 0,
                    sources=sum(row.get('display_enabled', True) for row in sources) + int(bool(calendar.get('url'))),
                    calendar_targets=len(calendar.get('calendar_targets', [])),
                    schedules=sum(row.get('enabled', True) for row in legacy_schedules(directory, schedules)))
            spaces.append(dict(owner_id=owner, username=account['username'], enabled=account['enabled'],
                active=account['enabled'] and (data['mode'] == 'managed' or owner == primary),
                settings=(directory / 'settings.json').exists(),
                sources=len({row['id'] for row in sources}) + int(bool(calendar.get('url'))),
                private_urls=sum(bool(row.get('url')) for row in sources) + int(bool(calendar.get('url'))),
                reminders=len(notes), schedules=len(schedules), events=len(events),
                groups=sum(row['owner_id'] == owner for row in access['groups'].values()),
                devices=sum(row['owner_id'] == owner for row in access['devices'].values())))
        entries, subjects = inventory(service.path.parent, state, target, devices, access, clients, contents)
        return dict(mode=data['mode'], primary_owner_id=primary, generation=state['generation'], spaces=spaces,
                    public_content=public_content, shared_content=shared, inventory=entries,
                    history=state.get('mode_history', []), revision=revision([scope, shared])), subjects

    @api.route('/mode')
    def page(initial_setup=False):
        service = auth()
        state = service.state()
        accounts = []
        if state['mode'] == 'managed':
            admin()
            accounts = [dict(row, **service.account_actions(state, row['owner_id']))
                        for row in service.list_accounts()]
        from webclock.translations.mode import MODE_TEXT
        view = context()
        return render_template('mode.html', **view, mode_text=MODE_TEXT[view['language']], mode_languages=MODE_TEXT,
            mode=state['mode'], primary_owner_id=state['owner_id'],
            initialized=bool(state['accounts']), initial_setup=initial_setup, accounts=accounts)

    app.extensions['webclock_first_mode_review'] = lambda: page(initial_setup=True)

    @api.after_request
    def private_response(response):
        response.headers['Cache-Control'] = 'no-store'
        return response

    @api.post('/api/mode/review', defaults={'review': True})
    @api.route('/api/mode/preview', methods=['POST'])
    def mode_preview(review=False):
        with storage_lock:
            data = values()
            reauthenticate(data)
            return jsonify(preview(data, review)[0])

    @api.post('/api/mode/review/apply', defaults={'review': True})
    @api.route('/api/mode/switch', methods=['POST'])
    def switch(review=False):
        with storage_lock:
            data = values()
            identity = reauthenticate(data)
            current, subjects = preview(data, review)
            if data.get('revision') != current['revision'] or data.get('generation') != current['generation']:
                raise AuthError('preview_changed', 'Data changed; preview again.', 409)
            if not review and data['mode'] == 'self' and data.get('confirm_shared') is not True:
                raise AuthError('shared_confirmation_required', 'Confirm shared management access.', 409)
            policy, totals = plan(auth().state(), current['inventory'], subjects,
                                  data.get('decisions', {}), data.get('confirm_clear'))
            if review and not data.get('decisions'):
                raise AuthError('invalid_decisions', 'Select at least one connection.')
            from scripts.backup_clock import create_backup
            roots, layout = backup_roots()
            parent = Path(os.environ.get('WEBCLOCK_MODE_BACKUP_DIR') or
                          layout[0].parent / ('.webclock-mode-backups-' + layout[0].name))
            if parent.is_symlink():
                raise OSError('Backup directory cannot be a symlink')
            parent.mkdir(mode=0o700, exist_ok=True)
            if parent.stat().st_mode & 0o077:
                raise OSError('Backup directory must be private (chmod 700)')
            backup = create_backup(parent / uuid4().hex, roots, layout)
            audit = dict(totals, backup_id=backup.name)
            if 'setup_code' in data:
                result = auth().complete_setup(data['setup_code'], data.get('username'), data.get('password'),
                                               request.remote_addr, policy=policy, audit=audit)
            else:
                result = auth().switch_mode(current['mode'], current['primary_owner_id'], admin_owner_id=identity,
                    password=data.get('password'), expected_generation=current['generation'],
                    confirm_shared=data.get('confirm_shared') is True, policy=policy, review=review, audit=audit)
            clear_cache()
            if not review:
                session.clear()
            return jsonify(**result, backup_id=backup.name, totals=totals)

    @api.post('/api/account/password')
    def password():
        data = values()
        if set(data) != {'current_password', 'new_password'}:
            raise AuthError('invalid_request', 'Provide the current and new password.')
        auth().change_password(g.owner_id, data['current_password'], data['new_password'], request.remote_addr)
        session.clear()
        return jsonify(status='changed', signed_out=True)

    @api.route('/api/accounts', methods=['GET', 'POST'])
    def accounts():
        admin()
        if request.method == 'GET':
            return jsonify(accounts=auth().list_accounts())
        data = values()
        if data.get('role') == 'admin':
            reauthenticate(dict(password=data.pop('current_password', None)))
        if set(data) - {'username', 'password', 'role'}:
            raise AuthError('invalid_request', 'Unknown account fields.')
        created = auth().create_account(data.get('username'), data.get('password'), role=data.get('role', 'member'))
        return jsonify(account=dict(created, **auth().account_actions(auth().state(), created['owner_id']))), 201

    @api.route('/api/accounts/<owner_id>', methods=['PATCH', 'DELETE'])
    def account(owner_id):
        actor = admin()
        if request.method == 'DELETE':
            auth().delete_account(owner_id)
            result = dict(status='deleted')
        else:
            data = values()
            if 'password' in data or 'role' in data:
                reauthenticate(dict(password=data.pop('current_password', None)))
            if not data or set(data) - {'enabled', 'role', 'password'} or None in data.values():
                raise AuthError('invalid_request', 'Unknown account fields.')
            updated = auth().update_account(owner_id, **data)
            result = dict(account=dict(updated, **auth().account_actions(auth().state(), owner_id)))
        if actor == owner_id:
            session.clear()
        return jsonify(**result, signed_out=actor == owner_id)

    def failure(error):
        if isinstance(error, (AuthStateError, ControlAccessStateError)):
            return jsonify(code='auth_recovery_required'), 503
        if isinstance(error, OSError):
            return jsonify(code='storage_failure'), 500
        response = jsonify(code=getattr(error, 'code', 'invalid_request'))
        response.status_code = getattr(error, 'status', 400)
        if getattr(error, 'retry_after', None):
            response.headers['Retry-After'] = str(error.retry_after)
        return response

    for error in (AuthError, AuthStateError, ControlAccessStateError, OSError, ValueError, KeyError, TypeError):
        api.register_error_handler(error, failure)
    app.register_blueprint(api)
