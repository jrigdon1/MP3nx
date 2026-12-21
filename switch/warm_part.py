import sqlite3,sys
i,n,skip=map(int,sys.argv[1:]);T='D:/mp3recomp/tmp/';P='/user/sdmc/switch/prime3/UserData/Cache/pipeline_cache.db'
s=sqlite3.connect('file:%s?mode=ro'%(T+'eden'+P),uri=True)
c='type,hash,config_version,config_size,config,first_frame_used'
rows=s.execute('select '+c+' from pipeline_cache order by type,first_frame_used,rowid').fetchall()[skip:][i::n]
d=sqlite3.connect(T+'edenw_%d'%i+P);d.execute('delete from pipeline_cache')
d.executemany('insert into pipeline_cache values(?,?,?,?,?,?)',rows);d.commit();print('part',i,len(rows))
