# Puts the pipelines recorded while playing on the PC into the emulator's pipeline cache, so a start there compiles their shaders.
import sqlite3,sys
R='D:/mp3recomp/tmp/'
ro=lambda f:sqlite3.connect('file:%s?mode=ro'%(R+f),uri=True)
seed={r for r in ro('p3build/initial_pipeline_cache.db').execute('select type,hash from pipeline_cache')}
q='select type,hash,config_version,config_size,config,first_frame_used from pipeline_cache'
rows={r[:2]:r for f in ('p3build','autotest') for r in ro(f+'/UserData/Cache/pipeline_cache.db').execute(q) if r[:2] not in seed}
d=sqlite3.connect(R+'eden/user/sdmc/switch/prime3/UserData/Cache/pipeline_cache.db')
print(d.execute('pragma integrity_check').fetchone())
d.executemany('insert or ignore into pipeline_cache values(?,?,?,?,?,?)',rows.values());d.commit()
print(len(rows),'recorded;',d.execute('select count(*) from pipeline_cache').fetchone()[0],'now in the emulator cache')
