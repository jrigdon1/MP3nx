# patch_shards.py: puts the calls of prime3_look_natives.cpp into the translated shards (tmp/p3shards). Run it after every
# emit-build-shards; running it twice changes nothing.
import glob,sys
D='D:/mp3recomp/tmp/p3shards/base_common/'
E=[('func_801522E0','loc_801522E0','Prime3_LookBegin(r3, r4);'),
   ('func_801522E0','loc_801525F4','Prime3_LookPitch(r31, r30);'),
   ('func_801799A8','loc_80179DB0','Prime3_LookYaw(ctx, r29, r1);'),
   ('func_8007F904','loc_8007FABC','r3 = Prime3_LookCamera(r3);'),
   # WiiConnect24 is gone: the service counts as switched off in the Wii's settings ...
   ('func_802C1E70','loc_802C1E70','if (Prime3_NoWiiConnect24(0)) { ctx->gpr[3] = 0; return; }'),
   # ... and the front end (RSO_ScriptGUIScreenFrontEndUI + 0x116F4) does not open "connecting" after a save slot loads
   ('func_81BE0F74','loc_81BE0F74','if (Prime3_NoWiiConnect24(r3)) return;'),
   # the Grapple Lasso button answers the throw and yank commands
   ('func_8006244C','loc_8006244C','if (Prime3_Lasso(r4, 0)) { ctx->gpr[3] = 1; return; }'),
   ('func_800621C4','loc_800621C4','if (Prime3_Lasso(r4, 1)) { ctx->gpr[3] = 1; return; }'),
   # ... the left stick pulled back tightens its rope, and the rope's own step is watched
   ('func_801744FC','loc_80174C00','Prime3_LassoPull(&f29.d);'),
   ('func_800DF758','loc_800DF758','Prime3_LassoRope(r3);'),
   # a second step for the same picture does not see a button as just pressed again
   ('func_8036D148','loc_8036D358','Prime3_InputRecord(r3);'),
   # the language chosen on the port's options screen
   ('func_802F1378','loc_802F1378','ctx->gpr[3] = static_cast<uint32_t>(Prime3_Language(r3)); return;')]
DECL='extern "C" void Prime3_LookBegin(uint32_t, uint32_t);\nextern "C" void Prime3_LookPitch(uint32_t, uint32_t);\nextern "C" void Prime3_LookYaw(CpuContext*, uint32_t, uint32_t);\n'
DECL3='extern "C" bool Prime3_NoWiiConnect24(uint32_t);\n'
DECL4='extern "C" bool Prime3_Lasso(uint32_t, uint32_t);\n'
DECL5='extern "C" void Prime3_LassoPull(double*);\nextern "C" void Prime3_LassoRope(uint32_t);\n'
DECL7='extern "C" int32_t Prime3_Language(uint32_t);\n'
DECL6='extern "C" void Prime3_InputRecord(uint32_t);\n'
DECL2='extern "C" uint32_t Prime3_LookCamera(uint32_t);\n'
todo=list(E)
for p in glob.glob(D+'shard_*.cpp'):
    t=open(p,newline='').read();crlf='\r\n' in t;t=t.replace('\r\n','\n');o=t
    for f,l,c in E:
        a=t.find('\nMKW_TRANSLATED_ENTRY(%s)'%f)
        if a<0: continue
        todo.remove((f,l,c))
        end=t.find('\n}\n\n// RECOMP_GUEST_ABI',a); assert end>0
        body=t[a:end]
        if c in body: continue
        k='\n%s:\n{\n'%l; assert body.count(k)==1,(f,l,body.count(k))
        body=body.replace(k,k+'    '+c+'\n')
        d=DECL7 if 'Prime3_Language' in c else DECL6 if 'InputRecord' in c else DECL5 if 'LassoPull' in c or 'LassoRope' in c else DECL4 if 'Prime3_Lasso' in c else DECL2 if 'LookCamera' in c else DECL3 if 'Connect24' in c else DECL
        if d not in t[max(0,a-400):a+1]: body='\n'+d+body[1:]
        t=t[:a]+body+t[end:]
    if t!=o: open(p,'w',newline='').write(t.replace('\n','\r\n') if crlf else t);print('patched',p[-40:])
assert not todo,todo
