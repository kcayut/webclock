"""Discover complete, published WebClock releases without a maintained version feed."""
from email.utils import parsedate_to_datetime
import errno
import http.client
import json
import math
import re
import socket
import ssl
import time
import urllib.error
import urllib.request


REPOSITORY = 'https://github.com/kcayut/webclock'
API_URL = 'https://api.github.com/repos/kcayut/webclock/releases'
VERSION_PATTERN = r'(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(?:-([0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*))?'


def parse_version(value):
    """Return SemVer precedence; build metadata does not change precedence."""
    if not isinstance(value, str) or len(value) > 128:
        raise ValueError('Invalid semantic version')
    match = re.fullmatch(VERSION_PATTERN + r'(?:\+[0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*)?', value)
    if match is None:
        raise ValueError('Invalid semantic version: ' + value)
    major, minor, patch, prerelease = match.groups()
    identifiers = []
    for part in prerelease.split('.') if prerelease else ():
        if part.isdigit():
            if len(part) > 1 and part.startswith('0'):
                raise ValueError('Numeric prerelease identifiers cannot have leading zeros')
            identifiers.append((0, int(part)))
        else:
            identifiers.append((1, part))
    return int(major), int(minor), int(patch), prerelease is None, tuple(identifiers)


def release_version(value):
    """Release versions must also be valid container tags and asset filenames."""
    result = parse_version(value)
    if '+' in value:
        raise ValueError('Release versions cannot contain build metadata')
    return result


class ReleaseCheckError(RuntimeError):
    """Safe failure metadata. None forbids retries, zero allows ordinary backoff."""
    def __init__(self, message, code, *, status=None, retry_after=None, rate_remaining=None):
        super().__init__(message)
        self.code = code
        self.status = status
        self.retry_after = retry_after
        self.rate_remaining = rate_remaining
        self.page = None


def _http_problem(status, headers):
    headers = {key.lower(): value.strip() for key, value in (headers or {}).items()}
    value = headers.get('x-ratelimit-remaining', '')
    remaining = int(value) if re.fullmatch(r'[0-9]{1,12}', value) else None
    exhausted = remaining == 0
    if status == 200 and not exhausted:
        return None
    limited = status in (200, 429) or (status == 403 and (exhausted or 'retry-after' in headers))
    delay = None
    if limited or status in (408, 500, 502, 503, 504):
        # Never shorten a server-specified wait to fit a caller's retry budget.
        now = time.time()
        waits = []
        if 'retry-after' in headers:
            value = headers['retry-after']
            if re.fullmatch(r'[0-9]{1,12}', value):
                waits.append(int(value))
            else:
                try:
                    waits.append(math.ceil(parsedate_to_datetime(value).timestamp() - now))
                except (ValueError, TypeError, OverflowError, OSError):
                    # An unreadable delay is not permission for an immediate retry.
                    waits.append(60)
        reset = headers.get('x-ratelimit-reset', '')
        if exhausted and re.fullmatch(r'[0-9]{1,12}', reset):
            waits.append(math.ceil(int(reset) - now))
        delay = max(0, max(waits, default=60 if limited or exhausted else 0))
    if limited:
        return ReleaseCheckError('GitHub release checks are rate limited; try again later',
                                 'github_rate_limited', status=status, retry_after=delay, rate_remaining=remaining)
    return ReleaseCheckError('GitHub release check failed (HTTP ' + str(status) + ')',
                             'github_http_error', status=status, retry_after=delay, rate_remaining=remaining)


def _read_page(request, open_url):
    status = None
    try:
        with open_url(request, timeout=20) as response:
            status = getattr(response, 'status', None)
            raw = response.read(4 * 1024 * 1024 + 1)
            if len(raw) > 4 * 1024 * 1024:
                raise ReleaseCheckError('GitHub release response is too large', 'github_response_too_large',
                                        status=status)
            releases = json.loads(raw)
            if not isinstance(releases, list):
                raise ReleaseCheckError('GitHub returned an invalid release list', 'github_invalid_response',
                                        status=status)
            headers = getattr(response, 'headers', {})
            more = 'rel="next"' in headers.get('Link', '')
            return releases, more, _http_problem(200, headers) if more else None
    except urllib.error.HTTPError as error:
        with error:
            raise _http_problem(error.code, error.headers) from error
    except (OSError, http.client.HTTPException) as error:
        reason = error.reason if isinstance(error, urllib.error.URLError) else error
        if isinstance(reason, ssl.SSLError):
            raise ReleaseCheckError('GitHub TLS check failed', 'github_tls_error', status=status) from error
        transient = (isinstance(reason, (TimeoutError, ConnectionError, http.client.IncompleteRead))
                     or isinstance(reason, socket.gaierror) and reason.errno == socket.EAI_AGAIN
                     or isinstance(reason, OSError) and reason.errno in (errno.ENETUNREACH, errno.EHOSTUNREACH))
        raise ReleaseCheckError('Could not read GitHub releases; try again later', 'github_network_error',
                                status=status, retry_after=0 if transient else None) from error
    except (ValueError, RecursionError) as error:
        # SSLCertVerificationError is also a ValueError; handle I/O first.
        raise ReleaseCheckError('Could not parse GitHub releases', 'github_invalid_response',
                                status=status) from error


def discover_release(channel, current_version, opener=None, *, retry=None):
    if channel not in ('stable', 'beta'):
        raise ValueError('Release channel must be stable or beta')
    current = parse_version(current_version)
    result = {
        'channel': channel, 'current_version': current_version,
        'latest_version': None, 'tag_name': None, 'html_url': None,
        'body': '', 'published_at': None, 'update_available': False,
        'prerelease': False, 'asset_name': None, 'download_url': None,
        'checksums_url': None,
    }
    latest = None
    open_url = opener or urllib.request.urlopen
    for page in range(1, 101):
        request = urllib.request.Request(API_URL + '?per_page=100&page=' + str(page), headers={
            'Accept': 'application/vnd.github+json',
            'X-GitHub-Api-Version': '2022-11-28',
            'User-Agent': 'WebClock-Updater',
        })
        while True:
            try:
                releases, next_page, limit = _read_page(request, open_url)
                break
            except ReleaseCheckError as error:
                error.page = page
                if retry is None or not retry(error):
                    raise
        # A successful page can consume the last request. Wait before the
        # next page, without downloading this page twice or using partial data.
        if limit is not None and retry is not None:
            limit.page = page
            if not retry(limit):
                raise limit
        for release in releases:
            if not isinstance(release, dict) or release.get('draft') is not False:
                continue
            if (not isinstance(release.get('prerelease'), bool)
                    or not isinstance(release.get('published_at'), str) or not release['published_at']):
                continue
            tag = release.get('tag_name')
            if not isinstance(tag, str) or not tag.startswith('v'):
                continue
            version = tag[1:]
            try:
                precedence = release_version(version)
            except ValueError:
                continue
            prerelease = release['prerelease'] or not precedence[3]
            if channel == 'stable' and prerelease:
                continue
            if latest is not None and precedence <= latest:
                continue
            asset_name = 'webclock-' + version + '.tar.gz'
            base = REPOSITORY + '/releases/download/' + tag + '/'
            assets = release.get('assets')
            if not isinstance(assets, list):
                continue
            ready = {asset.get('name') for asset in assets if isinstance(asset, dict)
                     and asset.get('state') == 'uploaded'
                     and type(asset.get('size')) is int and asset['size'] > 0
                     and isinstance(asset.get('name'), str)
                     and asset.get('browser_download_url') == base + asset['name']}
            if not {asset_name, 'SHA256SUMS'} <= ready:
                continue
            latest = precedence
            result.update({
                'latest_version': version, 'tag_name': tag,
                'html_url': REPOSITORY + '/releases/tag/' + tag,
                'body': release.get('body', '') if isinstance(release.get('body', ''), str) else '',
                'published_at': release['published_at'], 'update_available': precedence > current,
                'prerelease': prerelease, 'asset_name': asset_name,
                'download_url': base + asset_name, 'checksums_url': base + 'SHA256SUMS',
            })
        if not next_page:
            return result
    raise ReleaseCheckError('GitHub release list exceeds the supported pagination limit', 'github_page_limit')
