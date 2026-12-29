"""The cloud save, checked without Google: a stand-in for it on this PC, and the launcher's
code (mhfu_cloudcheck.exe) and the phone's (CloudSave.java) taking turns with one save.

    python tools/cloud_check.py WORKDIR MHFU_CLOUDCHECK.EXE "JAVA COMMAND"

The Java command ends with the class: java -Dkeep=cloudkeep.dll -cp classes;json.jar com.pateeerq.mhfu.CloudCheck
(cloudkeep.dll: host/cloud_jni.c and host/savekeep.c).
"""
import hashlib, http.server, io, json, os, re, shutil, subprocess, sys, threading, time, traceback, urllib.parse, zipfile
from concurrent.futures import ThreadPoolExecutor

WORK, EXE, JAVA = sys.argv[1], sys.argv[2], sys.argv[3].split(' ')
SAVE = 'ULUS10391'


class Google:
    """Just enough of Google's sign-in and Drive, and strict about it."""

    def __init__(self):
        self.files, self.n, self.refresh, self.access = {}, 0, set(), set()
        self.device, self.scope, self.pending, self.before = 'ok', 'https://www.googleapis.com/auth/drive.file', 1, None
        self.log, self.lock = [], threading.RLock()
        g = self

        class H(http.server.BaseHTTPRequestHandler):
            protocol_version = 'HTTP/1.1'
            def log_message(self, *a): pass
            def do(self):
                g.handle(self, self.rfile.read(int(self.headers.get('Content-Length') or 0)))
            do_GET = do_POST = do_PATCH = do
        class S(http.server.ThreadingHTTPServer):
            daemon_threads = True
            def handle_error(self, *a): pass
        self.srv = S(('127.0.0.1', 0), H)
        self.url = 'http://127.0.0.1:%d' % self.srv.server_port
        threading.Thread(target=self.srv.serve_forever, daemon=True).start()

    def close(self): self.srv.shutdown(); self.srv.server_close()

    def reply(self, h, status, body, cut=0):
        if not isinstance(body, bytes): body = json.dumps(body).encode()
        h.send_response(status); h.send_header('Content-Length', str(len(body))); h.end_headers()
        h.wfile.write(body[:len(body) - cut])
        if cut: h.wfile.flush(); h.close_connection = True; h.connection.shutdown(2)

    def add(self, props, content=b'', name='x', mime='application/zip'):
        self.n += 1; i = 'file%d' % self.n
        self.files[i] = dict(id=i, name=name, mimeType=mime, appProperties=props, content=content, trashed=False, at=self.n)
        return i

    def save(self, tag='FUC'):
        l = [f for f in self.files.values() if f['appProperties'].get('mhfu') == tag and not f['trashed']]
        return min(l, key=lambda f: f['at']) if l else None

    def handle(self, h, body):
        with self.lock:
            u = urllib.parse.urlsplit(h.path); q = dict(urllib.parse.parse_qsl(u.query))
            method = h.headers.get('X-HTTP-Method-Override') or h.command
            self.log.append((method, u.path, q.get('q', '')))
            if self.before and self.before(h, method, u.path, q): return
            if u.path in ('/device/code', '/token', '/revoke'):
                f = dict(urllib.parse.parse_qsl(body.decode()))
                if u.path == '/revoke': self.refresh.discard(f['token']); return self.reply(h, 200, {})
                assert f['client_id'] == 'test-id'
                if u.path == '/device/code':
                    assert f['scope'] == self.scope or self.scope == ''
                    return self.reply(h, 200, dict(device_code='dev', user_code='ABCD-EFGH', verification_url='https://www.google.com/device', expires_in=20, interval=1))
                assert f['client_secret'] == 'test-secret'
                if f['grant_type'] == 'refresh_token':
                    if f['refresh_token'] not in self.refresh: return self.reply(h, 400, dict(error='invalid_grant'))
                    self.n += 1; self.access.add('acc%d' % self.n)
                    return self.reply(h, 200, dict(access_token='acc%d' % self.n, expires_in=3599))
                if self.pending: self.pending -= 1; return self.reply(h, 428, dict(error='authorization_pending'))
                if self.device != 'ok': return self.reply(h, 403 if self.device == 'access_denied' else 400, dict(error=self.device))
                self.n += 1; self.refresh.add('ref%d' % self.n); self.access.add('acc%d' % self.n)
                return self.reply(h, 200, dict(access_token='acc%d' % self.n, refresh_token='ref%d' % self.n, expires_in=3599, scope=self.scope))
            if (h.headers.get('Authorization') or '')[7:] not in self.access: return self.reply(h, 401, dict(error=dict(code=401)))
            m = re.fullmatch(r'(/upload)?/drive/v3/files(?:/(\w+))?', u.path); assert m, u.path
            i = m[2]
            if h.command == 'GET' and not i:
                kind = re.fullmatch(r"appProperties has \{ key='mhfu' and value='(\w+)' \} and trashed = false", q['q'])[1]
                assert q['orderBy'] == 'createdTime'
                l = sorted((f for f in self.files.values() if f['appProperties'].get('mhfu') == kind and not f['trashed']), key=lambda f: f['at'])
                return self.reply(h, 200, dict(files=[dict(id=f['id'], appProperties=f['appProperties']) for f in l]))
            if h.command == 'GET': return self.reply(h, 200, self.files[i]['content'])
            content = b''
            if m[1]:
                line = re.fullmatch(r'multipart/related; boundary=(\S+)', h.headers['Content-Type'])[1].encode()
                parts = body.split(b'--' + line); assert len(parts) == 4 and parts[3] == b'--\r\n' and q['uploadType'] == 'multipart'
                meta = json.loads(parts[1].split(b'\r\n\r\n', 1)[1]); content = parts[2].split(b'\r\n\r\n', 1)[1][:-2]
            else: meta = json.loads(body)
            for k, v in meta['appProperties'].items(): assert len(k) + len(v) <= 124
            if i:
                assert method == 'PATCH'
                self.files[i]['appProperties'].update(meta['appProperties']); self.files[i]['content'] = content
            else: i = self.add(meta['appProperties'], content, meta['name'], meta['mimeType'])
            return self.reply(h, 200, dict(id=i, size=str(len(content)), appProperties=self.files[i]['appProperties']))


def save(n): return {'MHP2NDG.BIN': (b'save %d ' % n) + bytes([n % 251]) * 1483000, 'PARAM.SFO': b'sfo %d' % n, 'ICON0.PNG': b'icon', 'PIC1.PNG': b'pic' * 500}


class Dev:
    def __init__(self, g, kind, name):
        self.g, self.kind, self.dir = g, kind, os.path.join(WORK, name)
        shutil.rmtree(self.dir, ignore_errors=True); os.makedirs(self.dir)
        self.live = os.path.join(self.dir, 'root', 'ms', 'PSP', 'SAVEDATA', SAVE)
        self.kept = os.path.join(self.dir, 'root', 'save-backups', SAVE)
    def play(self, n):
        os.makedirs(self.live, exist_ok=True)
        for k, v in save(n).items():
            p = os.path.join(self.live, k); open(p, 'wb').write(v); os.utime(p, (time.time() - 60 + n / 100,) * 2)
    def start(self, *cmds):
        return subprocess.Popen(([EXE] if self.kind == 'pc' else JAVA) + [self.dir, *cmds], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                env=dict(os.environ, MHFU_CLOUD_TEST=self.g.url), text=True, encoding='utf-8', errors='replace')
    def run(self, *cmds):
        o = self.start(*cmds).communicate(timeout=90)[0]; self.out = o
        r = re.findall(r'^(\w+): (\d) .*?ask (\d)', o, re.M)
        assert len(r) == len(cmds), o
        return int(r[-1][1])
    def has(self):
        try: f = {k: open(os.path.join(self.live, k), 'rb').read() for k in os.listdir(self.live)}
        except OSError: return None
        n = int(f['MHP2NDG.BIN'].split()[1]); assert f == save(n), 'the save here is not whole'
        return n
    def backups(self):
        if not os.path.isdir(self.kept): return []
        o = []
        for d in sorted(os.listdir(self.kept), reverse=True):
            f = {k: open(os.path.join(self.kept, d, k), 'rb').read() for k in os.listdir(os.path.join(self.kept, d))}
            n = int(f['MHP2NDG.BIN'].split()[1]); assert f == save(n), 'a backup is not whole'; o.append(n)
        return o


def eq(a, b, what): assert a == b, '%s: %r, not %r' % (what, a, b)
def cloud_has(g):
    f = g.save(); z = zipfile.ZipFile(io.BytesIO(f['content'])); assert z.testzip() is None
    c = {n.split('/')[1]: z.read(n) for n in z.namelist()}; n = int(c['MHP2NDG.BIN'].split()[1]); assert c == save(n) and all(x.startswith(SAVE + '/') for x in z.namelist())
    return n


# ---- the checks: each with a Google and two devices of its own ----
def there_and_back(g, a, b):
    a.play(1); eq(a.run('signin', 'sync'), 0, 'send the first'); eq(cloud_has(g), 1, 'in Drive')
    eq(sorted(f['name'] for f in g.files.values()), ['Freedom Unite saves', 'save FUC.zip'], 'the files in Drive')
    eq(b.run('signin', 'sync'), 0, 'fetch it'); eq(b.has(), 1, 'the other has it')
    b.play(2); eq(b.run('sync'), 0, 'send'); eq(a.run('sync'), 0, 'fetch'); eq(a.has(), 2, 'back'); eq(a.backups(), [1], 'the one before is kept')
    eq(a.run('sync'), 0, 'again'); eq(a.run('send'), 0, 'again'); eq((a.has(), a.backups()), (2, [1]), 'nothing new: nothing done')
    eq(len(g.files), 2, 'one save, one folder')
def ask_here(g, a, b):
    a.play(1); a.run('signin', 'sync'); b.run('signin', 'sync'); a.play(2); a.run('sync'); b.play(3)
    eq(b.run('sync'), 1, 'both new: asks'); eq((b.has(), cloud_has(g)), (3, 2), 'and touches nothing')
    eq(b.run('send'), 1, 'while playing too'); eq((b.has(), cloud_has(g)), (3, 2), 'nothing')
    eq(b.run('sync', 'here'), 0, 'keep this one'); eq((b.has(), cloud_has(g)), (3, 3), 'sent'); eq(b.backups()[0], 2, "the cloud's is a backup")
    eq(a.run('sync'), 0, 'the other fetches'); eq((a.has(), a.backups()[0]), (3, 2), 'it')
def ask_cloud(g, a, b):
    a.play(1); a.run('signin', 'sync'); b.play(5); eq(b.run('signin', 'sync'), 1, 'the first time, two saves: asks')
    assert 'here ' in b.out and ('(PC)' if a.kind == 'pc' else '(phone)') in b.out, b.out
    eq(b.run('sync', 'cloud'), 0, "keep the cloud's"); eq((b.has(), b.backups(), cloud_has(g)), (1, [5], 1), 'fetched, the other a backup')
def ask_moved(g, a, b):
    a.play(1); a.run('signin', 'sync'); b.play(5); seen = []
    def moved(h, m, p, q):
        if "'FUC'" in q.get('q', ''):
            seen.append(1)
            if len(seen) == 2: g.save()['appProperties']['sha'] = 'f' * 64
    g.before = moved; eq(b.run('signin', 'sync', 'here'), 1, 'an answer about another save asks again'); eq((b.has(), cloud_has(g), b.backups()), (5, 1, []), 'nothing')
def playing(g, a, b):
    a.play(1); a.run('signin', 'sync'); b.run('signin', 'sync'); a.play(2); a.run('sync')
    eq(b.run('send'), 0, 'newer in Drive while playing'); eq((b.has(), b.backups()), (1, []), 'nothing is fetched')
def damaged(g, a, b):
    a.play(1); a.run('signin', 'sync'); b.play(1); b.run('signin', 'sync'); a.play(2); a.run('sync'); f = g.save(); good = f['content']
    f['content'] = good[:900000] + b'\1' + good[900001:]; eq(b.run('sync'), 4, 'a changed byte'); eq((b.has(), b.backups()), (1, []), 'nothing')
    f['content'] = good[:1000000]; eq(b.run('sync'), 4, 'half a zip'); eq(b.has(), 1, 'nothing')
    f['content'] = good.replace(b'ULUS10391/PARAM.SFO', b'ULUS10391/../../SFO'); eq(b.run('sync'), 4, 'a path in it'); eq(b.has(), 1, 'nothing')
    f['content'] = b''; eq(b.run('sync'), 4, 'empty'); f['content'] = good; eq(b.run('sync'), 0, 'whole again'); eq(b.has(), 2, 'fetched')
def lines(g, a, b):
    a.play(1); a.run('signin', 'sync'); b.play(1); b.run('signin', 'sync'); a.play(2); a.run('sync')
    def cut(h, m, p, q):
        if q.get('alt'): g.reply(h, 200, g.save()['content'], cut=700000); return True
    g.before = cut; eq(b.run('sync'), 2, 'cut off'); eq((b.has(), b.backups()), (1, []), 'nothing')
    g.before = lambda h, m, p, q: g.reply(h, 503, {}) or True; eq(b.run('sync'), 2, 'Google is down'); eq(b.has(), 1, 'nothing')
    g.before = lambda h, m, p, q: '/drive/' in p and (g.reply(h, 200, b'<html>log in to this Wi-Fi') or True); eq(b.run('sync'), 2, 'a Wi-Fi page'); eq(b.has(), 1, 'nothing')
    g.before = None; eq(b.run('sync'), 0, 'back'); eq(b.has(), 2, 'fetched')
def slow(g, a, b):
    a.play(1); g.before = lambda h, m, p, q: time.sleep(1.5); eq(a.run('signin', 'sync'), 0, 'slow'); eq(cloud_has(g), 1, 'sent')
    g.before = None; g.close(); a.play(2); t = time.time(); eq(a.run('sync'), 2, 'nobody there'); assert time.time() - t < 25; eq(a.has(), 2, 'nothing')
def skipped(g, a, b):
    a.play(1); a.run('signin', 'sync'); b.run('signin', 'sync'); a.play(2); a.run('sync')
    g.before = lambda h, m, p, q: time.sleep(.5); eq(b.run('skip'), 0, 'not waited for'); eq((b.has(), b.backups()), (1, []), 'nothing came after that')
    g.before = None; eq(b.run('sync'), 0, 'the next time'); eq(b.has(), 2, 'fetched')
def sign_ins(g, a, b):
    for how, ask in (('access_denied', 'not allow'), ('expired_token', 'ran out')):
        g.device = how; eq(a.run('signin'), 4, how); assert ask in a.out, a.out
    g.device, keep, g.scope = 'ok', g.scope, ''; eq(a.run('signin'), 4, 'not ticked'); assert 'not ticked' in a.out; g.scope = keep
    a.play(1); eq(a.run('sync'), 3, 'not signed in'); eq(a.run('signin', 'sync'), 0, 'then yes')
    g.access.clear(); a.play(2); eq(a.run('sync'), 0, 'the pass ran out: renewed'); eq(cloud_has(g), 2, 'sent')
    p = a.start('sync'); p.wait(60); g.refresh.clear(); g.access.clear(); a.play(3); eq(a.run('sync'), 3, 'cancelled at Google'); eq((a.has(), cloud_has(g)), (3, 2), 'nothing')
    eq(a.run('sync'), 3, 'and stays out'); eq(a.run('signin', 'sync'), 1, 'signed in again: asks'); eq(a.run('sync', 'here'), 0, 'keep'); eq(a.run('out'), 0, 'out'); time.sleep(.3)
    eq(a.run('sync'), 3, 'signed out')
def full(g, a, b):
    a.play(1); a.run('signin', 'sync'); b.play(1); b.run('signin', 'sync'); a.play(2); a.run('sync')
    p = os.path.join(b.live, 'PARAM.SFO.part'); os.mkdir(p); eq(b.run('sync'), 4, 'it cannot be written'); os.rmdir(p); eq(b.has(), 1, 'nothing')
    open(os.path.join(b.dir, 'root', 'x'), 'w'); shutil.rmtree(b.kept); shutil.rmtree(os.path.dirname(b.kept)); open(os.path.dirname(b.kept), 'w').close()
    eq(b.run('sync'), 4, 'no backup can be made'); eq(b.has(), 1, 'nothing'); os.remove(os.path.dirname(b.kept)); eq(b.run('sync'), 0, 'room again'); eq((b.has(), b.backups()), (2, [1]), 'fetched')
    b.play(4); g.before = lambda h, m, p, q: p.startswith('/upload') and (g.reply(h, 403, dict(error=dict(errors=[dict(reason='storageQuotaExceeded')]))) or True)
    eq(b.run('sync'), 4, 'Drive is full'); assert 'is full' in b.out; eq(cloud_has(g), 2, 'nothing')
def race(g, a, b):
    a.play(1); a.run('signin', 'sync'); b.run('signin', 'sync'); a.play(2); b.play(3); seen = []
    def other(h, m, p, q):
        if "'FUC'" in q.get('q', ''):
            seen.append(1)
            if len(seen) == 2: g.before = None; eq(a.run('sync'), 0, 'the other sends in between');
    lock, g.lock = g.lock, threading.RLock()
    class Free:                                        # the other device has to get in while this one waits
        def __enter__(s): pass
        def __exit__(s, *x): pass
    g.lock = Free(); g.before = other; eq(b.run('sync'), 1, 'sent in between: asks'); eq((cloud_has(g), b.has(), len(seen)), (2, 3, 2), 'nothing overwritten')
def gone(g, a, b):
    a.play(1); a.run('signin', 'sync'); g.save()['trashed'] = True; eq(a.run('sync'), 0, 'deleted in Drive: sent again'); eq(cloud_has(g), 1, 'there')
    a.play(2); eq(a.run('send'), 0, 'and on'); eq(cloud_has(g), 2, 'there'); shutil.rmtree(a.live); eq(a.run('sync'), 0, 'no save here'); eq(a.has(), 2, 'fetched')
def killed(g, a, b):
    a.play(1); a.run('signin', 'sync'); b.play(1); b.run('signin', 'sync'); a.play(2); a.run('sync'); whole = 0
    for i in range(12):
        g.before = lambda h, m, p, q: q.get('alt') and time.sleep(.05)
        p = b.start('sync'); t = time.time()
        while p.poll() is None and not any(x[1].endswith(g.save()['id']) and x[0] == 'GET' for x in g.log[-1:]) and time.time() - t < 10: time.sleep(.002)
        time.sleep(.05 + i * .012); p.kill(); p.wait(); time.sleep(.05)
        for f in [f for f in os.listdir(b.live) if f.endswith('.part')]: os.remove(os.path.join(b.live, f))
        n = b.has(); whole += 1
        if n == 2: b.play(1); b.run('sync'); b.play(1)
    eq(whole, 12, 'whole each time'); eq(b.run('sync') in (0, 1), True, 'then on')


CHECKS = [there_and_back, ask_here, ask_cloud, ask_moved, playing, damaged, lines, slow, skipped, sign_ins, full, race, gone, killed]

def one(job):
    f, x, y = job; g = Google(); t = time.time()
    try: f(g, Dev(g, x, '%s-%s-%s-a' % (f.__name__, x, y)), Dev(g, y, '%s-%s-%s-b' % (f.__name__, x, y))); return True, '%s %s>%s (%.0f s)' % (f.__name__, x, y, time.time() - t)
    except Exception as e: return False, '%s %s>%s: %s' % (f.__name__, x, y, ''.join(traceback.format_exception_only(type(e), e)).strip()[:600] + ' @' + str([l.lineno for l in traceback.extract_tb(e.__traceback__) if 'cloud_check' in l.filename][:2]))
    finally: g.close()

if __name__ == '__main__':
    sys.stdout.reconfigure(errors='replace')
    os.makedirs(WORK, exist_ok=True); jobs = [(f, x, y) for f in CHECKS for x, y in (('pc', 'phone'), ('phone', 'pc')) if not sys.argv[4:] or f.__name__ in sys.argv[4:]]
    with ThreadPoolExecutor(6) as p: r = list(p.map(one, jobs))
    for ok, what in r: print('ok  ' if ok else 'FAIL', what)
    print('PASS' if all(x[0] for x in r) else 'FAILED'); sys.exit(not all(x[0] for x in r))
