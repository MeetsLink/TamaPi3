import {sysroot,openingScreen,checkBoot} from './aot.js'
import {options,makeTools,analyze,link} from './gnu.js'
import {identify,packageGame,hash} from './packages.js'

const report=(value,message)=>postMessage({value,message})
function frontend(root,rom,model,digests){
  return new Promise((resolve,reject)=>{
    const worker=new Worker(new URL('./translate.worker.js',import.meta.url),{type:'module'})
    worker.onmessage=({data})=>{
      if(data.stage){report(6,data.stage);return}
      worker.terminate()
      if(data.error)reject(Error(data.error))
      else resolve(data)
    }
    worker.onerror=e=>{worker.terminate();reject(Error(e.message||'代码分析失败'))}
    worker.postMessage({root,rom,model,digests})
  })
}

// Run each translation unit in a fresh GNU instance. Indexed output order
// matters for LTO partitioning and final symbol addresses.
async function parallel(root,digests,opts,inputs,items,start,end,label){
  const amount=Math.min(items.length,Math.max(1,Math.min(4,Math.floor((navigator.hardwareConcurrency||4)/2))),
    (navigator.deviceMemory||4)<4?1:4)
  let next=0,done=0
  const results=new Array(items.length)
  const pool=[]
  report(start,label+' · 0 / '+items.length)
  try{
    await Promise.all(Array.from({length:amount},async()=>{
      const worker=new Worker(new URL('./compile.worker.js',import.meta.url),{type:'module'})
      pool.push(worker)
      worker.postMessage({init:true,root,digests,defaults:inputs,opts:{asm:opts.asm,lto:opts.lto}})
      while(next<items.length){
        const i=next++
        const item=items[i]
        results[i]=await new Promise((resolve,reject)=>{
          worker.onerror=e=>reject(Error(e.message||'编译线程异常退出'))
          worker.onmessage=({data})=>data.error?reject(Error((item.job?.path||item.part[0])+' '+data.error)):resolve(data.result)
          const buf=item.source||item.part?.[1]
          worker.postMessage(item,buf?[buf.buffer]:[])
        })
        done++
        report(start+Math.floor((end-start)*done/items.length),label+' · '+done+' / '+items.length)
      }
    }))
    return results
  }finally{for(const w of pool)w.terminate()}
}

onmessage=async({data:{root,rom,chips}})=>{
  try{
    const model=identify(rom)
    const digests=await (await fetch(root+'tools.json')).json()
    report(2,'正在读取游戏')
    const {plan,sources}=await frontend(root,rom,model,digests)
    let frame,probe
    if(model.experimental){
      if(plan?.profile!==model.profile)throw Error('实验版机型检查不一致')
      report(10,'正在检查实验版启动画面')
      frame=await openingScreen(root,rom,model,digests.boot)
      probe=await checkBoot(root,rom,model,digests,frame)
    }
    const opts=options(model.profile,plan)
    const tools=makeTools(root,digests)
    const {'libgcc.a':libgcc,...inputs}=await sysroot(root)
    const units=opts.compile.map(job=>({job,source:sources[job.path]}))
    const compiled=await parallel(root,digests,opts,inputs,units,13,40,'GCC 编译')
    const objects=Object.fromEntries(opts.compile.map((j,i)=>[j.out,compiled[i]]))
    report(41,'正在分析整个程序并划分 LTO 分区')
    const {parts,internalNames}=await analyze(tools,objects,opts)
    for(const name of Object.keys(objects))delete objects[name]
    compiled.length=0
    const native=await parallel(root,digests,opts,{},parts.map(part=>({part})),48,94,'优化并生成 Xtensa 代码')
    report(95,'正在链接并精简 ELF')
    const elf=await link(tools,Object.fromEntries(parts.map(([n],i)=>[n,native[i]])),libgcc,internalNames)
    report(98,model.experimental?'正在校验实验版模块':'正在校验本地构建指纹')
    // Optional artwork must never prevent installation on a partially cached site.
    if(!model.experimental&&digests.boot)try{frame=await openingScreen(root,rom,model,digests.boot)}
    catch(e){console.warn('开机画面将由设备生成',e.message)}
    if(probe&&model.profile==='tama-go')probe.module_sha256=hash(elf)
    const result=packageGame(rom,elf,chips,frame,probe)
    postMessage({result},[result.sd.buffer,result.phone.buffer])
  }catch(e){console.error(e.message);postMessage({error:String(e.message||e)})}
}
