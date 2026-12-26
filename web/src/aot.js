import {gunzipSync,unzipSync} from 'fflate'
import {hash} from './packages.js'

export async function get(root,name){
  const res=await fetch(root+name)
  if(!res.ok)throw Error('无法加载编译组件 '+name)
  return new Uint8Array(await res.arrayBuffer())
}
export async function loadTool(root,name,digest){
  const [{default:create},body]=await Promise.all([
    import(/* @vite-ignore */ root+name+'.mjs'),get(root,name+'.wasm.gz')
  ])
  const raw=body[0]===31&&body[1]===139?gunzipSync(body):body
  if(hash(raw)!==digest)throw Error('组件校验失败 '+name)
  const compiled=await WebAssembly.compile(raw)
  return async function run(args,inputs,results){
    const log=[]
    const mod=await create({noInitialRun:true,print:v=>log.push(v),printErr:v=>log.push(v),
      instantiateWasm(imports,success){
        const inst=new WebAssembly.Instance(compiled,imports)
        success(inst,compiled)
        return inst.exports
      }})
    const fs=mod.FS
    for(const [path,data] of Object.entries(inputs)){
      if(path.includes('/')) fs.mkdirTree(path.slice(0,path.lastIndexOf('/'))||'/')
      fs.writeFile(path,data)
    }
    const rc=mod.callMain(args)
    if(rc)throw Error(name+' ('+rc+') '+log.join('\n').slice(-1800))
    const paths=typeof results==='function'?results(fs,log):results
    return Object.fromEntries(paths.map(path=>[path,fs.readFile(path)]))
  }
}

// Cold boot in the worker's private filesystem. This never reads a player save.
export async function openingScreen(root,rom,{id,profile},digest){
  const run=await loadTool(root,'boot',digest)
  const inputs={'rom.dat':rom}
  const output=await run(['rom.dat',id,profile,'frame.rgb'],inputs,['frame.rgb'])
  return output['frame.rgb']
}

export async function discover(root,rom,{id,profile},digest){
  if(profile==='tama-go')return new Uint8Array()
  const trace=await loadTool(root,'trace',digest)
  const output=await trace(['rom.dat','10000','trace.jsonl','trace','0',id,'-','-',profile],
    {'rom.dat':rom},['trace.jsonl'])
  return output['trace.jsonl']
}

export async function translate(root,rom,trace){
  const indexURL=root+'python/'
  const {loadPyodide}=await import(/* @vite-ignore */ indexURL+'pyodide.mjs')
  const py=await loadPyodide({indexURL})
  py.unpackArchive(await get(root,'translate.zip'),'zip')
  py.FS.writeFile('rom.dat',rom)
  py.FS.writeFile('trace.jsonl',trace)
  const plan=JSON.parse(py.runPython('from translate import prepare\nprepare()'))
  const sources=Object.fromEntries(plan.sources.map(name=>[name,py.FS.readFile(name)]))
  return {plan,sources}
}
export async function sysroot(root){
  return unzipSync(await get(root,'sysroot.zip'))
}

// The trace runner advances instructions with its own memory and LCD, while
// boot.mjs runs a real session with the same profile and no player saves.
export async function checkBoot(root,rom,model,digests,frame){
  if(!frame||frame.length!==32768)throw Error('实验版未能启动')
  const bytes=new DataView(frame.buffer,frame.byteOffset,frame.length)
  let different=false
  for(let i=2;i<frame.length;i+=2)if(bytes.getUint16(i,true)!==bytes.getUint16(0,true)){different=true;break}
  if(!different)throw Error('实验版开机画面为空')
  const result={format:1,frame_sha256:hash(frame)}
  if(model.profile==='tama-go')return result
  const run=await loadTool(root,'trace',digests.trace)
  const ms=({'plus-color':320,idl:380,'4u':310,'4u-plus':310})[model.profile]
  const args=['rom.dat',String(ms),'probe','trace','0',model.id,'-','-',model.profile]
  let summary
  const output=await run(args,{'rom.dat':rom},(_,log)=>{
    summary=JSON.parse(log.find(v=>v.startsWith('{"mode":"trace"')))
    return ['probe.frame.txt']
  })
  const [header,...rows]=new TextDecoder().decode(output['probe.frame.txt']).trim().split('\n')
  const flags=/^FRAME 128 128 1 ([01]) ([01])$/.exec(header)
  if(!flags||rows.length!==128||rows.some(v=>!/^[a-f0-9]{512}$/.test(v)))
    throw Error('实验版屏幕状态异常')
  let offset=0
  for(const row of rows)for(let i=0;i<512;i+=4){
    let pixel=parseInt(row.slice(i,i+4),16)
    if(flags[1]==='1')pixel^=65535
    if(flags[2]==='1')pixel=(pixel&2016)|((pixel&31)<<11)|(pixel>>>11)
    if(pixel!==bytes.getUint16(offset,true))throw Error('实验版启动画面与参考结果不一致')
    offset+=2
  }
  for(const field of ['milliseconds','cycles','pc','gram_hash','pcm_hash','lcd_writes']){
    const n=summary[field]
    if(!Number.isInteger(n)||n<0||n>0xffffffff)throw Error('实验版启动记录损坏')
    result[field]=n
  }
  if(result.milliseconds!==ms||!result.cycles||!result.lcd_writes)throw Error('实验版启动检查未完成')
  return result
}
