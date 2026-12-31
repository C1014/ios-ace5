"""vidc-clips.py OUT: the video chip's test clips (vidc=3, drivers/board/vidc_sm8650.c; vt_test, components/video/src/vt_test.c): FFmpeg's test picture
as H.264, HEVC and VP9 at 1280 x 720, H.264 at 1920 x 1080 and HEVC of ten bits at 3840 x 2160, with the CRC of every picture as FFmpeg's own decoder
gives it. OUT/vidc_test0.bin to 4. CLIPS=OUT for root26-darwin.sh (build-images.sh) puts them into the small image, in fw/."""
import os
import subprocess,struct,zlib,sys,json
def mk(c,i,W,H,depth):
    j=json.loads(subprocess.check_output(['ffprobe','-v','error','-show_packets','-of','json','-show_entries','packet=pos,size,pts',i]))['packets']
    d=open(i,'rb').read(); au=[]
    if c==2: au=[d[int(p['pos'])+12:int(p['pos'])+12+int(p['size'])] for p in j]
    else:
        pos=[int(p['pos']) for p in j]; pos[0]=0
        au=[d[a:b] for a,b in zip(pos,pos[1:]+[len(d)])]
    raw=subprocess.check_output(['ffmpeg','-v','error','-i',i,'-fps_mode','passthrough','-pix_fmt','nv12' if depth==8 else 'p010le','-f','rawvideo','-'])
    n=W*H*3//2*(2 if depth==10 else 1); crc=[zlib.crc32(raw[k:k+n]) for k in range(0,len(raw),n)]
    print(i,len(au),'packets',len(crc),'pictures',max(map(len,au)),'largest',hex(crc[0]))
    return struct.pack('<8I',0x43444956,c,W,H,len(au),len(crc),depth,0)+b''.join(struct.pack('<I',x) for x in crc)+b''.join(struct.pack('<I',len(a)) for a in au)+b''.join(au)

OUT=sys.argv[1]
HEVC='-c:v libx265 -preset medium -x265-params log-level=error:keyint=24:bframes=2 -f hevc '
CLIPS=[(0,1280,720,8,48,'h264','-c:v libx264 -profile:v high -preset medium -bf 2 -g 24 -b:v 3M -pix_fmt yuv420p -bsf:v h264_mp4toannexb -f h264'),
 (1,1280,720,8,48,'hevc',HEVC+'-b:v 2M -pix_fmt yuv420p'),
 (2,1280,720,8,48,'vp9','-c:v libvpx-vp9 -b:v 2M -g 24 -deadline realtime -cpu-used 5 -pix_fmt yuv420p -f ivf'),
 (0,1920,1080,8,24,'h264','-c:v libx264 -profile:v high -preset medium -bf 2 -g 24 -b:v 4M -pix_fmt yuv420p -bsf:v h264_mp4toannexb -f h264'),
 (1,3840,2160,10,24,'hevc',HEVC+'-b:v 5M -pix_fmt yuv420p10le -profile:v main10')]
for k,(c,W,H,depth,frames,n,e) in enumerate(CLIPS):
    t=os.path.join(OUT,'vidc_test.'+n)
    subprocess.run(['ffmpeg','-v','error','-y','-f','lavfi','-i','testsrc2=size=%dx%d:rate=24'%(W,H),'-frames:v',str(frames)]+e.split()+[t],check=True)
    open(os.path.join(OUT,'vidc_test%d.bin'%k),'wb').write(mk(c,t,W,H,depth)); os.remove(t)
