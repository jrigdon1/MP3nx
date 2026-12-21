# warm_split.py [copies] [skip] [seconds]: compiles the recorded shaders in several emulator copies at once, each with its
# own part of the list (without the first [skip], done already). Deletes nothing. Needs the copies tmp/edenw_N to exist.
# Three copies fit in 32 GB; six did not. Join the results with KartPadNX/builder/deko-training.py pack-dksh.
import os, re, shutil, sqlite3, subprocess, sys, time
N, SKIP, LIMIT = (list(map(int, sys.argv[1:])) + [3, 0, 100][len(sys.argv) - 1:])[:3]
T = 'D:/mp3recomp/tmp/'
S = '/user/sdmc/switch/prime3/'
DB = S + 'UserData/Cache/pipeline_cache.db'
COLS = 'type,hash,config_version,config_size,config,first_frame_used'
src = sqlite3.connect('file:%seden%s?mode=ro' % (T, DB), uri=True)
rows = src.execute('select %s from pipeline_cache order by type,first_frame_used,rowid' % COLS).fetchall()[SKIP:]
procs, caches = [], []
for i in range(N):
    w = T + 'edenw_%d' % i
    ini = w + '/user/config/sdl2-config.ini'
    text = open(ini, encoding='utf-8').read()
    open(ini, 'w', encoding='utf-8').write(re.sub(r'mp3recomp/tmp/eden(w_\d)?/user', 'mp3recomp/tmp/edenw_%d/user' % i, text))
    os.makedirs(w + S + 'Cache/deko', exist_ok=True)
    shutil.copyfile(T + 'eden' + S + 'Cache/deko/dksh_local.bin', w + S + 'Cache/deko/dksh_local.bin')
    shutil.copyfile(T + 'nxout/prime3.nro', w + S + 'prime3.nro')
    d = sqlite3.connect(w + DB)
    d.execute('delete from pipeline_cache')
    part = rows[i::N]
    d.executemany('insert into pipeline_cache values(?,?,?,?,?,?)', part)
    d.commit(); d.close()
    print('copy', i, len(part), 'pipelines')
    caches.append(w + S + 'Cache/deko/dksh_local.bin')
for i in range(N):
    w = T + 'edenw_%d' % i
    procs.append(subprocess.Popen([w + '/eden-cli.exe', 'user/sdmc/switch/prime3/prime3.nro'], cwd=w,
                                  stdout=open(w + '/run.txt', 'w'), stderr=subprocess.STDOUT))
t0, last, since = time.time(), None, time.time()
while time.time() - t0 < LIMIT:
    time.sleep(2)
    now = [os.path.getsize(c) for c in caches]
    if now != last: last, since = now, time.time()
    if time.time() - t0 > 35 and time.time() - since > 12: break
print('exit codes before stopping', [p.poll() for p in procs])
for p in procs:
    if p.poll() is None: p.terminate()
for p in procs: p.wait()
print('%.0f s; cache sizes %s' % (time.time() - t0, last))
