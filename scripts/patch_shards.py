# patch_shards.py GAME: puts the calls of the look natives into the translated shards (tmp/shards_GAME). buildboth.sh runs it after every
# translation; running it twice changes nothing. An entry: function, place, code to run there, declaration.
import glob,os,sys,re
g=sys.argv[1]; D=f'D:/mptrilogy/tmp/shards_{g}/base_common/'
own=g=='prime3'; PLACES='../wiicompiled/projects/prime3/include/prime3_patch_places.txt'
if own: g='mp3'
V='extern "C" void '
LB=V+'Classic_LookBegin(uint32_t, uint32_t, double);'; LY=V+'Classic_LookYaw(uint32_t);'; LI=V+'Classic_InputRecord(uint32_t);'
E={'fe':[('80278604','80278604','{ ctx->gpr[3] = 0; return; } // WiiConnect24 is gone: switched off',''),
 ('80306F74','80306F74','Movie_Step(r3, f1.d);',V+'Movie_Step(uint32_t, double);'), # movies in step with their sound
 # the menu's "connecting" popup after a slot loads (RSO_ScriptGUIScreenFrontEndUI + 0x15634); a friend voucher sent on purpose goes through
 ('81815634','81815634','if (Classic_NoWiiConnect24(r3)) return;','extern "C" bool Classic_NoWiiConnect24(uint32_t);'),
 # "Check for Update" in place of "Configure WiiConnect24": its text and what it does (fe_menu_natives.cpp)
 ('8037E50C','8037E50C','Menu_TextAsked(r3, r4);',V+'Menu_TextAsked(uint32_t, uint32_t);'),
 ('8180950C','8180950C','if (Menu_CheckForUpdate()) return;','extern "C" bool Menu_CheckForUpdate();'),
 ('802A51E0','802A51E0','ctx->gpr[3] = static_cast<uint32_t>(Menu_Language(r3)); return;','extern "C" int32_t Menu_Language(uint32_t);')],
'mp1':[('80183818','80183818','Classic_LookBegin(r3, r4, f1.d);',LB),('801941C4','80194544','Classic_LookYaw(r29);',LY),('802FB7C8','802FB9D8','Classic_InputRecord(r3);',LI)],
'mp2':[('80147D1C','80147D1C','Classic_LookBegin(r3, r4, f1.d);',LB),('8015E4B0','8015E7D8','Classic_LookYaw(r29);',LY),('803056B4','803058C4','Classic_InputRecord(r3);',LI)],
'mp3':[
 ('8014E184','8014E184','Prime3_LookBegin(r3, r4);',V+'Prime3_LookBegin(uint32_t, uint32_t);'),
 ('8014E184','8014E458','Prime3_LookPitch(r31, r30);',V+'Prime3_LookPitch(uint32_t, uint32_t);'),
 ('80175878','80175C84','Prime3_LookYaw(ctx, r29, r1);',V+'Prime3_LookYaw(CpuContext*, uint32_t, uint32_t);'),
 ('8007F7DC','8007F994','r3 = Prime3_LookCamera(r3);','extern "C" uint32_t Prime3_LookCamera(uint32_t);'),
 ('80062158','80062158','if (Prime3_Lasso(r4, 0)) { ctx->gpr[3] = 1; return; }','extern "C" bool Prime3_Lasso(uint32_t, uint32_t);'),
 ('80061ED0','80061ED0','if (Prime3_Lasso(r4, 1)) { ctx->gpr[3] = 1; return; }','extern "C" bool Prime3_Lasso(uint32_t, uint32_t);'),
 ('8017047C','80170B80','Prime3_LassoPull(&f29.d);',V+'Prime3_LassoPull(double*);'),
 ('800DDE2C','800DDE2C','Prime3_LassoRope(r3);',V+'Prime3_LassoRope(uint32_t);'),
 ('8036AF28','8036B138','Prime3_InputRecord(r3);',V+'Prime3_InputRecord(uint32_t);'),
 ('802EF390','802EF390','ctx->gpr[3] = static_cast<uint32_t>(Prime3_Language(r3)); return;','extern "C" int32_t Prime3_Language(uint32_t);')]}.get(g,[])
# THPVideoDecode, the pictures of the films (runtime/src/hle/thp_decode.cpp)
T={'fe':'8049AF30','mp1':'803CC62C','mp2':'803FF344','mp3':'804ECF84'}.get(g)
if T: E.append((T,T,'if (Film_Decode(ctx, 0x%su)) return;'%T,'extern "C" bool Film_Decode(CpuContext*, uint32_t);'))
if g=='mp2': # the films' own sound (thp_decode.cpp)
    E+=[('802EF9C4','802EF9C4','Film_Step(r3, f1.d);',V+'Film_Step(uint32_t, double);'),
        ('802F05E8','802F05E8','if (Film_Mix(ctx, 0x622Cu, 0x7248u, 0x804ABB20u)) return;','extern "C" bool Film_Mix(CpuContext*, uint32_t, uint32_t, uint32_t);')]
S={'mp1':('802AC5BC','802AC624','0xBC'),'mp2':('802A5D28','802A5D90','0xA8')}.get(g) # steps per picture (thp_decode.cpp)
if S: E.append((S[0],S[1],'f31.d = Game_StepTime(f31.d, r29 + %su);'%S[2],'extern "C" double Game_StepTime(double, uint32_t);'))
if g=='mp3': # native pieces (runtime/src/hle/prime3_fast.cpp)
    for f,n in (('804C12F8','Prime3_Reverb'),('8026944C','Prime3_Intersections'),('8026F1CC','Prime3_WalkObjects'),('8026EDC8','Prime3_TouchObjects'),('802697A4','Prime3_Near'),('80269DA0','Prime3_NearList'),('8030AEA0','Prime3_BoxMeetsBox'),('80357020','Prime3_Effect'),('804C0020','Prime3_SyncVoices'),('8034F01C','Prime3_Surface'),('80481DD4','Prime3_Room'),('80482000','Prime3_Room'),('804824C0','Prime3_Room')):
        E.append((f,f,'if (%s(ctx, 0x%su)) return;'%(n,f),'extern "C" bool %s(CpuContext*, uint32_t);'%n))
    A=V+'Prime3_Ahead(uint32_t, uint32_t);'
    E+=[('8026F1CC','8026F454','Prime3_Ahead(r1 + 8, r28);',A),('8026EDC8','8026EE20','Prime3_Ahead(r20, r17);',A)]
if g=='mp3':
    for f,l,c,e,m in (('80481DD4','80481EA8',18,30,20),('80481DD4','80481EF4',18,30,20),('80482000','804820E0',18,30,20),('80482000','8048212C',18,30,20),
        ('804824C0','804825A0',18,30,20),('804824C0','804825EC',18,30,20)):
        E.append((f,l,'Prime3_Surfaces(r%d, r%d, r%d, r28);'%(c,e,m),V+'Prime3_Surfaces(uint32_t, uint32_t, uint32_t, uint32_t);'))
if g=='mp3':
    E+=[('80357C7C','80357C7C','if (Prime3_ParticlesTest(ctx, 0x80357C7Cu)) return;','extern "C" bool Prime3_ParticlesTest(CpuContext*, uint32_t);'),
        ('80357C7C','803580F4','if (Prime3_Particles(ctx, r26, r1, r28 | r29)) goto loc_80358100;','extern "C" bool Prime3_Particles(CpuContext*, uint32_t, uint32_t, uint32_t);')]
if g=='mp3': # the rest of a list of surfaces at once; comes after Prime3_Surfaces, so that it stands before it
    for f,l,o in (('80481DD4','80481EF4','80481F48'),('80482000','8048212C','80482180'),('804824C0','804825EC','80482640')):
        E.append((f,l,'if (Prime3_SurfaceList(ctx, r1, r18, r30, r20, r23, r19, r28, r31 - 31496)) goto loc_%s;'%o,
            'extern "C" bool Prime3_SurfaceList(CpuContext*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);'))
if g=='mp3': # setting up a new material
    for f,n in (('8034AA3C','Prime3_Solid'),('80349438','Prime3_Clear'),('80349F00','Prime3_ClearGlow'),('80343898','Prime3_Leftovers'),('8036F4D0','Prime3_Flush'),('8034E3D4','Prime3_Textures'),
        ('8034B460','Prime3_Bright'),('8034B1C4','Prime3_GlowOnly'),('8034A53C','Prime3_Flat'),('8034CED4','Prime3_NewMaterial'),('8034EF44','Prime3_Arrays'),('8034F840','Prime3_Model'))+tuple((s,'Prime3_Step') for s in
        ('803447A0','80344C44','80344D3C','80345200','80346384','803481FC','803475F4','803474FC','80343F1C')):
        E.append((f,f,'if (%s(ctx, 0x%su)) return;'%(n,f),'extern "C" bool %s(CpuContext*, uint32_t);'%n))
if g=='mp3': E.append(('8004791C','8004791C','if (Prime3_FilterTest(ctx, 0x8004791Cu)) return;','extern "C" bool Prime3_FilterTest(CpuContext*, uint32_t);')) # PC test of the camera filters (PRIME_FILTER)
if g=='mp3':
    E.append(('803F225C','803F225C','if (Prime3_UnLock(ctx->gpr[3])) return;','extern "C" bool Prime3_UnLock(uint32_t);')) # a texture just filled from the screen keeps it (Gandrayda's change of shape)
    E.append(('803E99E8','803E99E8','if (Prime3_FilterTest(ctx, 0x803E99E8u)) return;','extern "C" bool Prime3_FilterTest(CpuContext*, uint32_t);')) # the same PC test
if g=='mp3': # copies of small models together (the ice spikes of the Rundas fight)
    E+=[('8036090C','80360F94','if (Prime3_RowAdd(ctx, r1, r21, r31, r28)) goto loc_80360FF8;','extern "C" bool Prime3_RowAdd(CpuContext*, uint32_t, uint32_t, uint32_t, uint32_t);'),
        ('8036090C','8036100C','Prime3_RowEnd(ctx, r1, r21, r31);','extern "C" void Prime3_RowEnd(CpuContext*, uint32_t, uint32_t, uint32_t);'),
        ('8034FB44','8034FB44','Prime3_RowBench(ctx);','extern "C" void Prime3_RowBench(CpuContext*);')]
if g=='mp3': # loads the game does not wait for (storage/dvd.cpp, LaterRead)
    E+=[('803E651C','803E6574','Prime3_ReadLater();','extern "C" void Prime3_ReadLater();'),
        ('804C9278','804C9278','Prime3_ReadAsked(r3);','extern "C" void Prime3_ReadAsked(uint32_t);'), # DVDGetCommandBlockStatus
        ('8035497C','8035497C','Prime3_ReadNeeded(r3 + 4);','extern "C" void Prime3_ReadNeeded(uint32_t);'), # CDvdRequest::WaitUntilComplete
        ('804C943C','804C943C','Prime3_ReadNeeded(r3);','extern "C" void Prime3_ReadNeeded(uint32_t);'), # DVDCancelAsync
        ('804C4D58','804C4D58','Prime3_ReadNeeded(r3);','extern "C" void Prime3_ReadNeeded(uint32_t);')] # DVDClose
if g=='mp3': # particles drawn as flat pictures: the corners
    E+=[('8035BA78','8035C828','#if !defined(__SWITCH__)\n    Prime3_SpritesEnd();\n#endif','extern "C" void Prime3_SpritesEnd();'), # PC test
        ('8035BA78','8035C00C','if (Prime3_Sprites(ctx, r16, r31, r18, r19, r20, r24, r17)) goto loc_8035C828;','extern "C" bool Prime3_Sprites(CpuContext*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);')]
if g=='mp3': # animated bodies: the pose and the matrices
    for f,n in (('80341AE4','Prime3_PoseTest'),('803EE664','Prime3_SkinPlaces'),('803F02B4','Prime3_SkinSeen'),('803EE9F8','Prime3_SkinLoad')):
        E.append((f,f,'if (%s(ctx, 0x%su)) return;'%(n,f),'extern "C" bool %s(CpuContext*, uint32_t);'%n))
    E.append(('80341AE4','80341BFC','if (Prime3_Pose(ctx, r15, r17, r28, f31.d)) goto loc_8034237C;','extern "C" bool Prime3_Pose(CpuContext*, uint32_t, uint32_t, uint32_t, double);'))
if g=='mp3': # small functions many parts share
    for f,n in (('802FEFC4','Prime3_Root'),('8036D8E4','Prime3_InView'),('80380294','Prime3_RingFind'),
      ('8049CA4C','Prime3_RayFree'),('8049D2D4','Prime3_RayHit'),('804B7C3C','Prime3_TreeChild'),('804A4430','Prime3_Triangle'), # collision
      ('8049C6BC','Prime3_RayBox'),('8030AEE4','Prime3_BoxesMeet'),('8030FBD0','Prime3_TriangleBox'),('804AF058','Prime3_TreeCollect')):
        E.append((f,f,'if (%s(ctx, 0x%su)) return;'%(n,f),'extern "C" bool %s(CpuContext*, uint32_t);'%n))
if g=='mp3' and not own: E.append(('800A28FC','800A28FC','\n#if !defined(__SWITCH__)\n    if (Prime3_MoveBody(ctx, 0x800A28FCu)) return; // PC: PRIME_KINDS\n#endif\n','extern "C" bool Prime3_MoveBody(CpuContext*, uint32_t);')) # moving one solid body
if own: # the standalone Prime 3: the same places in its own program (projects/prime3/include/prime3_patch_places.txt), and some of its own
    P=dict(l.split()[:2] for l in open(os.path.join(os.path.dirname(os.path.abspath(__file__)),PLACES)) if l[0]!='#')
    to=lambda s:re.sub(r'(?<![0-9A-Fa-f])80[0-9A-F]{6}(?![0-9A-Fa-f])',lambda m:P[m[0]],s).replace('r31 - 31496','r31 + 25688')
    E=[(to(f),to(l),to(c),d) for f,l,c,d in E]
    E+=[('802C1E70','802C1E70','if (Prime3_NoWiiConnect24(0)) { ctx->gpr[3] = 0; return; }','extern "C" bool Prime3_NoWiiConnect24(uint32_t);'), # WiiConnect24 is gone: switched off
        ('81BE0F74','81BE0F74','if (Prime3_NoWiiConnect24(r3)) { Prime3_UpdateAsk(ctx, r3); return; }','extern "C" bool Prime3_NoWiiConnect24(uint32_t); extern "C" void Prime3_UpdateAsk(CpuContext*, uint32_t);'), # the front end's "connecting" after a save slot loads: looks for an update instead (prime3_update_natives.cpp)
        ('81BE084C','81BE084C','Prime3_UpdateStep(ctx, r3);',V+'Prime3_UpdateStep(CpuContext*, uint32_t);'),
        ('81BD0BFC','81BD0BFC','Prime3_UpdateAnswer(ctx, r3);',V+'Prime3_UpdateAnswer(CpuContext*, uint32_t);'),
        ('803CDBD4','803CDBD4','Prime3_UpdateText(r3, r4);',V+'Prime3_UpdateText(uint32_t, uint32_t);')]
todo=list(E)
for p in glob.glob(D+'shard_*.cpp') if E else []:
    t=open(p,newline='').read();crlf='\r\n' in t;t=t.replace('\r\n','\n');o=t
    for e in E:
        f,l,c,d=e; a=t.find('\nMKW_TRANSLATED_ENTRY(func_%s)'%f)
        if a<0: continue
        todo.remove(e); end=t.find('\n}\n\n// RECOMP_GUEST_ABI',a); assert end>0
        body=t[a:end]
        if c in body: continue
        k='\nloc_%s:\n{\n'%l; assert body.count(k)==1,(f,l,body.count(k))
        body=body.replace(k,k+'    '+c+'\n')
        if d not in t[max(0,a-600):a+1]: body='\n'+d+body
        t=t[:a]+body+t[end:]
    if t!=o: open(p,'w',newline='').write(t.replace('\n','\r\n') if crlf else t);print('patched',p[-30:])
assert not todo,todo
