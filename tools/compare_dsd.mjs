// Run after dsd_tests --fixtures <directory>. No Node or FFmpeg runtime dependency.
import {spawnSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync} from 'node:fs';
import {join} from 'node:path';
import {tmpdir} from 'node:os';
import {performance} from 'node:perf_hooks';
import {strict as assert} from 'node:assert';

const [fixtures='build/dsd-ref', ffmpeg='ffmpeg', decoder='build/Release/dsd_tests.exe']=process.argv.slice(2);
const rate=88200;
function run(exe,args) {
    const start=performance.now();
    const result=spawnSync(exe,args,{windowsHide:true,encoding:'utf8'});
    if (result.error) throw result.error;
    if (result.status!==0) throw new Error(exe+' '+result.status+' '+result.stderr);
    return {ms:performance.now()-start, text:result.stdout};
}
const version=run(ffmpeg,['-version']).text.split(/\r?\n/)[0];
const raw=/^dsd\s/m.test(run(ffmpeg,['-sample_fmts']).text)?['-request_sample_fmt','dsd']:[];
const temp=mkdtempSync(join(tmpdir(),'MyMusic-dsd-'));
const db=ratio=>20*Math.log10(ratio);
function tone(data,c,hz) {
    // Integer number of periods, away from transitions and filter boundaries.
    let sin=0,cos=0;
    for (let i=0;i<rate*4;++i) {
        const t=2*Math.PI*i*hz/rate;
        const v=data[2*(i+rate*3)+c];
        sin+=v*Math.sin(t);
        cos+=v*Math.cos(t);
    }
    return {amp:Math.hypot(sin,cos)/(2*rate),phase:Math.atan2(cos,sin)};
}
function analyze(bytes) {
    assert.equal(bytes.length,8*rate*2*4,'8 s of stereo float32');
    const x=new Float32Array(bytes.buffer,bytes.byteOffset,bytes.length/4);
    assert.ok(x.every(Number.isFinite),'nonfinite PCM');
    return {
        levels:[20,100,1000,5000,10000,15000,19000,20000].map(hz=>tone(x,0,hz).amp),
        delay:-tone(x,0,1000).phase*rate/(2*Math.PI*1000),
        ultrasonic:db(tone(x,1,35000).amp/.1)
    };
}
function median(a) {return a.sort((x,y)=>x-y)[Math.floor(a.length/2)];}
try {
    console.log(version);
    console.log('Input   frames   max |delta| dB   delay FF-MM (frames)   35k MM/FF (dB)   median MM/FF (ms)');
    for (const scale of [64,128,256]) {
        const previous=[];
        for (const ext of ['dsf','dff']) {
            const name='DSD'+scale+'.'+ext;
            const input=join(fixtures,name);
            const commands=[
                output=>run(decoder,['--decode',input,output]),
                output=>run(ffmpeg,['-nostdin','-v','error',...raw,'-i',input,'-map','0:a:0',
                    '-ar','88200','-c:a','pcm_f32le','-f','f32le','-y',output])
            ];
            const stats=commands.map((decode,i)=>{
                const file=join(temp,'pcm'+i+'.raw');
                decode(file);
                const bytes=readFileSync(file);
                if (previous[i]) assert.ok(previous[i].equals(bytes),'DSF/DFF PCM differs in '+(i?'FFmpeg':'MyMusic'));
                previous[i]=bytes;
                return analyze(bytes);
            });
            const diff=Math.max(...stats[0].levels.map((x,i)=>Math.abs(db(x/stats[1].levels[i]))));
            const times=[[],[]];
            // Both write identical PCM byte counts to NUL. Alternate the order.
            for (let j=0;j<5;++j) for (const i of [j%2,1-j%2]) times[i].push(commands[i]('NUL').ms);
            console.log(name, rate*8, diff.toFixed(6), (stats[1].delay-stats[0].delay).toFixed(5),
                stats.map(s=>s.ultrasonic.toFixed(1)).join('/'), times.map(a=>median(a).toFixed(1)).join('/'));
            assert.ok(diff<.01 && stats[0].levels.every(v=>v>.059 && v<.061),'passband level');
            assert.ok(Math.abs(stats[0].delay)<.01,'unexpected delay');
        }
    }
} finally {
    rmSync(temp,{recursive:true,force:true});
}
