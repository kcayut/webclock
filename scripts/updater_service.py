#!/usr/bin/env python3
"""Independent, fixed-installation update worker and local control socket."""

import argparse
import json
import os
from pathlib import Path
import pwd
import shutil
import socketserver
import subprocess
import tempfile
import threading
import time

try:
    from scripts import docker_update, release_versions, update_clock
except ModuleNotFoundError as error:
    if error.name != 'scripts':
        raise
    import release_versions
    import update_clock
    try:
        import docker_update
    except ModuleNotFoundError:
        docker_update = None


CHECK_INTERVAL = 24 * 60 * 60
RETRY_INTERVAL = 60 * 60
STARTUP_DELAY = 60
SECURITY_CONFIRM_SECONDS = 120
MAX_CONTROL_REQUEST = 65536
SOCKET_PATH = Path('/run/webclock-updater/control.sock')
STATE_PATH = Path('/var/lib/webclock-updater/state.json')


class Updater:
    def __init__(self, project, state_path=STATE_PATH, *, channel='stable', auto_update=None, on_updated=None, kind='systemd'):
        self.project = Path(project).resolve(strict=True)
        self.state_path = Path(state_path)
        self.on_updated = on_updated
        self.kind = kind
        if kind not in ('systemd', 'docker'):
            raise ValueError('Unsupported updater kind.')
        self.current_version = None
        if auto_update is None:
            auto_update = False
        self.lock = threading.RLock()
        self.worker = None
        self.security_deadline = None
        self.security_result = None
        self.security_rollbacks = 0
        self.security_journal = self.project / update_clock.SECURITY_ROLLBACK
        self.stopped = threading.Event()
        self.data = {
            'supported': True, 'state': 'idle', 'channel': channel,
            'auto_update': auto_update, 'auto_update_paused': False,
            'latest_version': None, 'update_available': False,
            'release_url': '', 'release_notes': '', 'phase': '', 'error': None,
            'result': None, 'last_checked': None, 'next_check': time.time() + STARTUP_DELAY,
        }
        if self.kind == 'docker':
            # Server-requested cooldown is distinct from the daily check schedule.
            self.data['github_retry_at'] = 0
        if self.state_path.is_symlink():
            raise RuntimeError('Updater state must not be a symlink.')
        if self.state_path.exists():
            saved = json.loads(self.state_path.read_text())
            if not isinstance(saved, dict):
                raise ValueError('Invalid updater state.')
            self.data.update({key: value for key, value in saved.items() if key in self.data})
        recorded = self._git_channel() if kind == 'systemd' else ''
        if recorded in ('stable', 'beta') and recorded != self.data['channel']:
            self.data.update(channel=recorded, latest_version=None, update_available=False,
                             release_url='', release_notes='', last_checked=None)
        self._validate_settings(self.data['channel'], self.data['auto_update'])
        if self.data['state'] == 'updating':
            # Never guess whether an interrupted process reached its rollback.
            self.data.update(state='interrupted', phase='', error='update_interrupted',
                             result='manual_recovery', auto_update_paused=True)
        elif self.data['state'] == 'checking':
            self.data.update(state='idle', phase='')
        self.data['next_check'] = max(float(self.data['next_check'] or 0), time.time() + STARTUP_DELAY,
                                      self.data.get('github_retry_at', 0))
        try:
            self._save()
        except OSError:
            pass

    @staticmethod
    def _validate_settings(channel, auto_update):
        if channel not in ('stable', 'beta') or type(auto_update) is not bool:
            raise ValueError('invalid_settings')

    def _save(self):
        self.state_path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
        descriptor, temporary = tempfile.mkstemp(prefix='.state-', dir=self.state_path.parent)
        try:
            with os.fdopen(descriptor, 'w') as output:
                json.dump(self.data, output, ensure_ascii=False)
                output.write('\n')
                output.flush()
                os.fsync(output.fileno())
            os.replace(temporary, self.state_path)
        finally:
            if os.path.exists(temporary):
                os.unlink(temporary)

    def _change(self, allow_failure=False, **values):
        with self.lock:
            previous = {key: self.data[key] for key in values if key in self.data}
            self.data.update(values)
            try:
                self._save()
            except OSError as error:
                if not allow_failure:
                    self.data.update(previous)
                    for key in values:
                        if key not in previous:
                            self.data.pop(key, None)
                    raise
                print('WebClock updater could not persist state: ' + type(error).__name__, flush=True)

    def status(self):
        with self.lock:
            result = dict(self.data)
            version_file = Path(__file__).with_name('VERSION')
            if not version_file.exists():
                version_file = Path(__file__).resolve().parents[1] / 'VERSION'
            result['worker_version'] = version_file.read_text().strip() if version_file.is_file() else None
            result['project_path'] = str(self.project)
            if self.kind == 'docker':
                result['current_version'] = self.current_version
                result['installation_type'] = 'docker'
                result['update_provider'] = 'docker'
            else:
                result['current_version'] = (self.project / 'VERSION').read_text().strip()
                result['installation_type'] = 'bare_metal'
                result['update_provider'] = 'systemd'
            return result

    def _busy(self):
        return self.worker is not None and self.worker.is_alive()

    def dispatch(self, request):
        if not isinstance(request, dict):
            return {'ok': False, 'error': 'invalid_request', 'status': self.status()}
        action = request.get('action')
        if isinstance(action, str) and action.startswith('security_'):
            return self.security_dispatch(action.removeprefix('security_'), request)
        allowed = {
            'status': {'action'}, 'check': {'action'},
            'configure': {'action', 'channel', 'auto_update'},
            'install': {'action', 'expected_version'},
        }
        with self.lock:
            if action not in allowed or set(request) - allowed[action]:
                return {'ok': False, 'error': 'invalid_request', 'status': self.status()}
            if action == 'status':
                return {'ok': True, 'status': self.status()}
            if self._busy():
                return {'ok': False, 'error': 'update_busy', 'status': self.status()}
            if self.security_journal.exists():
                return {'ok': False, 'error': 'security_change_pending', 'status': self.status()}
            if action in ('check', 'install') and self.data.get('github_retry_at', 0) > time.time():
                return {'ok': False, 'error': 'github_retry_later', 'status': self.status()}
            if action == 'configure':
                try:
                    self._validate_settings(request.get('channel'), request.get('auto_update'))
                except ValueError:
                    return {'ok': False, 'error': 'invalid_settings', 'status': self.status()}
                changed_channel = request['channel'] != self.data['channel']
                updates = {'channel': request['channel'], 'auto_update': request['auto_update']}
                if changed_channel:
                    updates.update(latest_version=None, update_available=False,
                                   release_url='', release_notes='', last_checked=None,
                                   next_check=max(time.time() + STARTUP_DELAY, self.data.get('github_retry_at', 0)))
                try:
                    self._change(**updates)
                except OSError:
                    return {'ok': False, 'error': 'state_save_failed', 'status': self.status()}
                if changed_channel and self.kind == 'systemd':
                    self._sync_channel(request['channel'])
            elif action == 'check':
                try:
                    self._start(self._check, False)
                except OSError:
                    return {'ok': False, 'error': 'state_save_failed', 'status': self.status()}
            elif action == 'install':
                expected = request.get('expected_version')
                if not isinstance(expected, str) or not self.data['update_available'] or expected != self.data['latest_version']:
                    return {'ok': False, 'error': 'release_changed', 'status': self.status()}
                try:
                    self._start(self._install, expected)
                except OSError:
                    return {'ok': False, 'error': 'state_save_failed', 'status': self.status()}
            return {'ok': True, 'status': self.status()}

    def _start(self, target, *args):
        self._change(state='updating' if target == self._install else 'checking', phase='checking')
        self.worker = threading.Thread(target=target, args=args, daemon=True, name='webclock-update')
        self.worker.start()

    def security_command(self, action, payload):
        command = [str(self.project / 'venv/bin/python3'), '-m', 'scripts.security_settings',
                   action, '--worker', str(self.project), str(self.security_journal)]
        timeout = 2 if action in ('status', 'ca') or payload.get('_interrupted') else 145
        result = subprocess.run(command, cwd=self.project, input=json.dumps(payload), text=True,
                                capture_output=True, timeout=timeout)
        response = json.loads(result.stdout)
        if result.returncode != 0:
            raise ValueError(response.get('error', 'security_change_failed'))
        return response

    def security_change(self, action, payload):
        audit_scope = payload.get('activity_scope')
        if action != 'apply' and self.security_journal.is_file():
            try:
                audit_scope, _ = update_clock.security_journal_snapshot(self.security_journal)
            except OSError:
                pass
        try:
            self.security_command(action, payload)
            with self.lock:
                self.security_result = {'apply': 'awaiting_confirmation', 'confirm': 'saved', 'revert': 'reverted'}[action]
                self.security_deadline = time.monotonic() + SECURITY_CONFIRM_SECONDS if action == 'apply' else None
        except (OSError, ValueError, subprocess.SubprocessError) as error:
            if isinstance(error, (OSError, json.JSONDecodeError, subprocess.SubprocessError)):
                try:
                    interrupted = dict(payload, _interrupted=True)
                    if audit_scope:
                        interrupted['activity_scope'] = audit_scope
                    self.security_command(action, interrupted)
                except (OSError, ValueError, subprocess.SubprocessError):
                    print('WebClock could not record an interrupted security operation.', flush=True)
            with self.lock:
                self.security_result = str(error) if type(error) is ValueError and str(error).isidentifier() else 'security_change_failed'
                self.security_deadline = time.monotonic() + 5 if self.security_journal.exists() and self.security_rollbacks < 3 else None

    def start_security_change(self, action, payload):
        if action == 'apply':
            self.security_rollbacks = 0
        elif action == 'revert':
            self.security_rollbacks += 1
        self.security_result = 'changing'
        self.worker = threading.Thread(target=self.security_change, args=(action, payload),
                                       daemon=True, name='webclock-security')
        self.worker.start()

    def security_dispatch(self, action, request):
        allowed = {'status': set(), 'ca': set(), 'confirm': {'revision'}, 'revert': {'revision'},
                   'apply': {'mode', 'revision', 'http_port', 'hostname', 'source', 'material',
                             'confirm_http', 'confirm_identity'}}
        fields = set(request) - ({'activity_scope'} if action == 'apply' else set())
        if self.kind != 'systemd' or action not in allowed or fields != allowed[action] | {'action'}:
            return {'ok': False, 'error': 'unsupported', 'status': {}}
        if 'activity_scope' in request and not isinstance(request['activity_scope'], str):
            return {'ok': False, 'error': 'invalid_request', 'status': {}}
        with self.lock:
            if action in ('ca', 'status'):
                try:
                    state = self.security_command(action, {})
                except (ValueError, OSError, subprocess.SubprocessError):
                    return {'ok': False, 'error': 'ca_unavailable' if action == 'ca' else 'security_change_failed', 'status': {}}
                if action == 'status':
                    state.update(result=self.security_result, pending=self.security_result == 'awaiting_confirmation',
                                 remaining=max(0, round(self.security_deadline - time.monotonic())) if self.security_deadline else 0,
                                 will_retry=self.security_deadline is not None and self.security_result != 'awaiting_confirmation',
                                 recovery_required=self.security_result != 'awaiting_confirmation' and self.security_journal.exists()
                                                   and self.security_result != 'changing')
                return {'ok': True, 'status': state}
            if self._busy():
                return {'ok': False, 'error': 'update_busy', 'status': {}}
            if (action == 'apply') == self.security_journal.exists():
                return {'ok': False, 'error': 'change_pending' if action == 'apply' else 'no_pending_change', 'status': {}}
            if action == 'confirm' and (self.security_result != 'awaiting_confirmation'
                                        or not self.security_deadline or self.security_deadline <= time.monotonic()):
                return {'ok': False, 'error': 'confirmation_expired', 'status': {}}
            if action == 'confirm' or (action == 'revert' and request['revision'] is not None):
                current = self.security_command('status', {})
                if request['revision'] != current['revision']:
                    return {'ok': False, 'error': 'configuration_changed', 'status': {}}
            self.start_security_change(action, {key: value for key, value in request.items() if key != 'action'})
            return {'ok': True, 'status': {'result': 'changing'}}

    def _discover(self):
        if self.kind == 'docker':
            observed = docker_update.DockerUpdater(self.project).preflight()
            self.current_version = observed['source_version']
            return docker_update.check_release(self.data['channel'], self.current_version)
        return release_versions.discover_release(self.data['channel'], self.status()['current_version'])

    def _record_failure(self, error, fallback, **changes):
        # Only updater-defined codes can be exposed to the web client.
        code, now = fallback, time.time()
        next_check = now + RETRY_INTERVAL
        if self.kind == 'docker':
            if isinstance(error, release_versions.ReleaseCheckError):
                code = error.code
                if error.retry_after:
                    changes['github_retry_at'] = now + error.retry_after
                    next_check = max(next_check, changes['github_retry_at'])
            elif docker_update is not None and isinstance(error, docker_update.DockerUpdateError):
                code = error.code
        self._change(allow_failure=True, state='failed', phase='', error=code,
                     next_check=next_check, **changes)

    def _record_release(self, release):
        self._change(latest_version=release['latest_version'],
                     update_available=release['update_available'],
                     release_url=release.get('html_url') or '',
                     release_notes=(release.get('body') or '')[:16000],
                     last_checked=time.time(), next_check=time.time() + CHECK_INTERVAL)

    def _check(self, automatic=False):
        try:
            self._change(state='checking', phase='checking', error=None)
            release = self._discover()
            self._record_release(release)
            self._change(state='available' if release['update_available'] else 'idle', phase='')
            if automatic and self.data['auto_update'] and not self.data['auto_update_paused'] and release['update_available']:
                self._install(release['latest_version'])
        except Exception as error:
            # Command output may contain private URLs; web-visible status uses fixed codes.
            print('WebClock release check failed: ' + type(error).__name__, flush=True)
            self._record_failure(error, 'release_check_failed')

    def _install(self, expected):
        started = False
        try:
            self._change(state='updating', phase='checking', error=None, result=None)
            release = self._discover()
            self._record_release(release)
            if not release['update_available'] or release['latest_version'] != expected:
                self._change(state='available' if release['update_available'] else 'idle',
                             phase='', error='release_changed')
                return
            started = True
            if self.kind == 'docker':
                if docker_update is None:
                    raise RuntimeError('docker_update module is not available.')
                result = docker_update.update(self.project, channel=self.data['channel'],
                                             expected_version=expected,
                                             progress=lambda phase: self._change(allow_failure=True, phase=phase))
                self.current_version = docker_update.DockerUpdater(self.project).preflight()['source_version']
            else:
                result = update_clock.update(self.project, channel=self.data['channel'],
                                            expected_version=expected,
                                            progress=lambda phase: self._change(allow_failure=True, phase=phase))
            self._change(state='idle', phase='', error=None, result=result or 'updated',
                         update_available=False, auto_update_paused=False)
            if result == 'updated' and self.on_updated is not None and self.kind == 'systemd':
                # The project now contains the released updater; reload it instead of keeping old code.
                self.on_updated()
        except Exception as error:
            print('WebClock update failed: ' + type(error).__name__, flush=True)
            recovered = getattr(error, 'rollback_succeeded', None)
            result = 'rolled_back' if recovered is True else ('manual_recovery' if recovered is False else 'failed')
            self._record_failure(error, 'update_failed' if started else 'release_check_failed',
                                 result=result, auto_update_paused=True)

    def _git_channel(self):
        try:
            return subprocess.run(['git', '-c', 'safe.directory=' + str(self.project), '-C', str(self.project),
                                   'config', '--local', '--get', 'webclock.releaseChannel'],
                                  stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True,
                                  timeout=15).stdout.strip()
        except (OSError, subprocess.SubprocessError):
            return ''

    def _sync_channel(self, channel):
        """Keep the host updater on the channel chosen in the web page."""
        repository = self.project / '.git'
        try:
            if repository.is_symlink() or not repository.is_dir():
                return
            owner_uid = repository.stat().st_uid
            if os.geteuid() not in (0, owner_uid):
                return
            owner = pwd.getpwuid(owner_uid).pw_name
            prefix = []
            if os.geteuid() == 0 and owner != 'root' and shutil.which('runuser'):
                prefix = ['runuser', '-u', owner, '--']
            cmd = prefix + ['git', '-c', 'safe.directory=' + str(self.project), '-C', str(self.project),
                           'config', '--local', 'webclock.releaseChannel', channel]
            subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=15)
        except (OSError, subprocess.SubprocessError):
            print('WebClock could not record the release channel in Git.', flush=True)

    def scheduler(self):
        while not self.stopped.is_set():
            with self.lock:
                if not self._busy() and self.security_deadline is not None and time.monotonic() >= self.security_deadline:
                    self.start_security_change('revert', {})
                elif not self._busy() and not self.security_journal.exists() and time.time() >= self.data['next_check']:
                    try:
                        self._start(self._check, True)
                    except Exception as error:
                        print('WebClock scheduled check failed to start: ' + type(error).__name__, flush=True)
                        self.data['next_check'] = time.time() + RETRY_INTERVAL
                        try:
                            self._save()
                        except OSError:
                            pass
            if self.stopped.wait(1):
                break


class ControlHandler(socketserver.StreamRequestHandler):
    def handle(self):
        self.connection.settimeout(5)
        try:
            line = self.rfile.readline(MAX_CONTROL_REQUEST + 1)
            if len(line) > MAX_CONTROL_REQUEST or not line.endswith(b'\n'):
                raise ValueError('invalid_request')
            request = json.loads(line)
            result = self.server.updater.dispatch(request)
        except (ValueError, UnicodeError):
            result = {'ok': False, 'error': 'invalid_request'}
        except Exception:
            result = {'ok': False, 'error': 'updater_unavailable'}
        self.wfile.write(json.dumps(result, ensure_ascii=False).encode() + b'\n')


class ControlServer(socketserver.ThreadingUnixStreamServer):
    daemon_threads = True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--config', default='/etc/webclock-updater.json')
    args = parser.parse_args()
    config_path = Path(args.config)
    info = config_path.lstat()
    if config_path.is_symlink() or info.st_uid != 0 or info.st_mode & 0o022:
        raise RuntimeError('Updater configuration must be owned and writable only by root.')
    config = json.loads(config_path.read_text())
    restart = threading.Event()
    server = None

    def reload_after_update():
        # serve_forever() returns and systemd restarts this unit from the updated project.
        restart.set()
        if server is not None:
            threading.Thread(target=server.shutdown, daemon=True).start()

    kind = config.get('kind', 'systemd')
    socket_path = Path(config.get('socket_path', SOCKET_PATH))
    state_path = Path(config.get('state_path', STATE_PATH))
    if kind == 'docker':
        docker_update.root_owned(Path(config['project']))
        for path in (Path(config['project']) / 'docker-compose.yml', Path(config['project']) / '.env',
                     Path(__file__).resolve(), socket_path.parent):
            docker_update.root_owned(path)

    updater = Updater(config['project'], state_path=state_path, channel=config.get('channel', 'stable'),
                      auto_update=config.get('auto_update', False), on_updated=reload_after_update,
                      kind=kind)
    os.umask(0o077)
    if kind == 'systemd' and updater.security_journal.exists():
        # After a host or worker restart there is no confirmed browser transaction.
        updater.security_change('revert', {})
    socket_path.parent.mkdir(mode=0o700, exist_ok=True)
    if socket_path.is_symlink():
        raise RuntimeError('Updater socket must not be a symlink.')
    socket_path.unlink(missing_ok=True)
    with ControlServer(str(socket_path), ControlHandler) as server:
        if kind == 'docker':
            os.chmod(socket_path, 0o600)
        server.updater = updater
        scheduler = threading.Thread(target=updater.scheduler, daemon=True)
        scheduler.start()
        try:
            server.serve_forever()
        finally:
            updater.stopped.set()
            socket_path.unlink(missing_ok=True)
    if restart.is_set():
        print('WebClock updater reloading the released updater code.', flush=True)


if __name__ == '__main__':
    main()
