"""Generate a fixed IPB regression clip, AVCC packets and display-order references."""
import json, plistlib, subprocess, sys
from pathlib import Path

out = Path(sys.argv[1])
clip = out / 'ipb.mp4'
def run(*args):
    return subprocess.check_output([str(a) for a in args])

run('ffmpeg','-v','error','-y','-f','lavfi','-i','testsrc2=size=64x64:rate=30',
    '-frames:v',24,'-c:v','libx264','-threads',1,'-g',12,'-bf',2,
    '-x264-params','repeat-headers=1:b-adapt=0:scenecut=0','-video_track_timescale',30000,clip)
def probe(entries):
    return json.loads(run('ffprobe','-v','error','-show_entries',entries,'-of','json',clip))

raw = clip.read_bytes()
packets, params = [], {}
for p in probe('packet=pos,size,pts,dts,duration')['packets']:
    pos, size = int(p['pos']), int(p['size'])
    data = raw[pos:pos+size]
    assert int(p['duration']) == 1000 and len(data)==size
    i = 0
    while i < size:
        n = int.from_bytes(data[i:i+4],'big')
        assert n and i+4+n<=size
        typ = data[i+4]&31
        if typ in (7,8):
            nal=data[i+4:i+4+n]
            assert params.setdefault(typ,nal)==nal
        i+=4+n
    packets.append(dict(data=data,pts=int(p['pts']),dts=int(p['dts'])))
types=''.join(f['pict_type'] for f in probe('frame=pict_type')['frames'])
pts=[p['pts'] for p in packets]
assert sorted(pts)==list(range(0,24000,1000)) and pts!=sorted(pts) and set(types)==set('IPB')
ref=run('ffmpeg','-v','error','-i',clip,'-pix_fmt','yuv420p','-f','rawvideo','-')
assert len(ref)==24*6144
(out/'ipb.plist').write_bytes(plistlib.dumps(dict(sps=params[7],pps=params[8],packets=packets,ref=ref),fmt=plistlib.FMT_BINARY))
print(types,pts)
