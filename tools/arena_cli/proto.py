"""The lines, codes and locks of SSBU Arena's hand-off contract (docs_for_opensmash/ARENA.md, protocol 2), for tools/arena_cli."""
import fcntl
import json
import os
import sys
import threading
import time

PROTOCOL, MIN_PROTOCOL = 2, 1
COMMANDS = ['setup-from-opensmash', 'os-status', 'play', 'settings-get', 'settings-set', 'action', 'uninstall']
# (tools/launcher/arena/OsProtocol.cs has the same numbers and names)
CODES = {0: 'ok', 2: 'bad_arguments', 3: 'busy', 4: 'game_running', 10: 'opensmash_not_found', 11: 'game_files_invalid',
         12: 'game_version_unsupported', 13: 'disk_space', 14: 'install_dir_invalid', 15: 'opensmash_data_damaged',
         20: 'download_failed', 21: 'tools_failed', 30: 'install_failed', 31: 'build_failed', 40: 'not_installed',
         41: 'launch_failed', 50: 'online_settings', 51: 'game_files', 52: 'codecs', 53: 'arena_menu', 54: 'game_code',
         55: 'shared_data', 56: 'no_pass',
         57: 'update_needed', 60: 'not_supported', 70: 'internal_error'}
ACTIONS = {15: 'opensmash_files', 50: 'settings', 51: 'repair-files', 53: 'repair-files', 54: 'repair-code', 55: 'setup', 56: 'ticket'}


class Stop(Exception):
    """the run ends here with this code; kv: more fields of the error line"""
    def __init__(self, code, msg, **kv):
        super().__init__(msg)
        self.code, self.kv = code, kv


class Out:
    """the JSON lines: standard output, the status file (whole, then renamed over the old one) and the log"""
    def __init__(self, v, status_file=None):
        self.v, self.status, self.log, self.gate = v, status_file, None, threading.Lock()
        self.percent = 0.0

    def emit(self, ev, **kv):
        line = json.dumps(dict(v=self.v, ev=ev, **kv))
        with self.gate:
            try:
                sys.stdout.write(line + '\n')
                sys.stdout.flush()
            except (OSError, ValueError):               # the reader went away: the run goes on, the status file tells it
                pass
            if self.status:
                try:
                    os.makedirs(os.path.dirname(os.path.abspath(self.status)), exist_ok=True)
                    with open(self.status + '.tmp', 'w', encoding='ascii') as f:
                        f.write(line + '\n')
                    os.replace(self.status + '.tmp', self.status)
                except OSError:
                    pass
            self._log(line)

    def _log(self, line):
        if self.log:
            try:
                self.log.write(time.strftime('%H:%M:%S ') + line + '\n')
                self.log.flush()
            except (OSError, ValueError):
                pass

    def note(self, line):
        """a line for the log only"""
        with self.gate:
            self._log(line)

    def open_log(self, path):
        self.close()
        try:
            os.makedirs(os.path.dirname(path), exist_ok=True)
            self.log = open(path, 'w', encoding='utf-8', errors='replace')
        except OSError:
            self.log = None

    def close(self):
        if self.log:
            self.log.close()
            self.log = None

    def info(self, msg, **kv):
        self.emit('info', msg=msg, **kv)

    def progress(self, phase, title, percent=None, eta=None, detail=None, step=None):
        """percent never goes back within a run"""
        if percent is not None:
            percent = self.percent = round(max(self.percent, min(100.0, percent)), 1)
        self.emit('progress', phase=phase, step=step, title=title, percent=percent, eta_s=eta, detail=detail)

    def error(self, code, msg, **kv):
        kv = dict({'action': ACTIONS.get(code)}, **kv) if self.v >= 2 or code == 15 else kv
        self.emit('error', ok=False, code=code, error=CODES[code], msg=msg, **kv)
        return code


class Lock:
    """one file per name, held with flock as long as the process lives (Windows: the named mutexes of OsLocks)"""
    def __init__(self, folder, name):
        self.path, self.fd = os.path.join(folder, name + '.lock'), None

    def take(self):
        os.makedirs(os.path.dirname(self.path), exist_ok=True)
        fd = os.open(self.path, os.O_RDWR | os.O_CREAT | os.O_CLOEXEC, 0o600)
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            os.close(fd)
            return False
        self.fd = fd
        return True

    def drop(self):
        if self.fd is not None:
            os.close(self.fd)
            self.fd = None

    __del__ = drop

    def held(self):
        """somebody else holds it"""
        if self.fd is not None or not os.path.exists(self.path):
            return False
        if self.take():
            self.drop()
            return False
        return True
