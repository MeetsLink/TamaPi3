import {resolution,stripArgs} from './lto.js'
import {loadTool} from './aot.js'

const core=['runtime/module_entry.c','runtime/native_bus.c','runtime/native_wait.c','runtime/device.c']
export function options(profile,plan={}){
  const mono=profile==='tama-go'
  const automatic=!plan.tuned
  const asm=['--traditional-format','--text-section-literals','--longcalls',automatic?'--auto-litpools':'--no-auto-litpools']
  const machine=['-mlongcalls','-mtext-section-literals',automatic?'-mauto-litpools':'-mno-auto-litpools']
  const common=['-fPIC','-fvisibility=hidden',...(mono?['-fno-jump-tables']:[]),'-ffunction-sections','-fdata-sections']
  const opt=mono?'-O3':'-Os'
  const lto=[...machine,opt,opt,'-fno-openmp','-fno-openacc','-fcf-protection=none',...common]
  const defs=mono?['TP_TAMAGO_ELF','tp_go_gray=gray']:['TP_IMPORT_STORAGE_CALLBACKS=1']
  if(['idl','plus-color'].includes(profile))defs.push('NO_PN=1')
  const sources=mono?['runtime/tamago_module.c',...plan.sources]:[...plan.sources,...core]
  const compile=sources.map((path,i)=>{
    const name=path.split('/').at(-1)
    const macros=defs.slice()
    const optimization=[opt]
    if(name.startsWith('page_')){
      const page=parseInt(name.slice(5),16)
      if(page<plan.ram_limit&&(plan.tuned||profile==='plus-color'))macros.push('TP_FORCE_INLINE_OPS=1')
      if(plan.hot.includes(page))macros.push('TP_HOT_NATIVE=1')
    }
    const extra=[]
    if(name==='device.c'&&(plan.tuned||profile==='4u'||profile==='plus-color')){
      macros.push('TC_TAMAPI_PERIPH=1')
      if(plan.tuned||profile==='plus-color')optimization.push('-O3')
      if(plan.tuned)extra.push('-fno-tree-loop-distribute-patterns')
    }
    return {path,out:'u'+i+'.o',args:['-quiet','-nostdinc','-I','include','-I','third_party/paramix/core',
      '-isystem','system/0','-isystem','system/1','-isystem','system/2',
      ...macros.flatMap(m=>['-D',m]),path,'-quiet','-dumpbase',name,'-dumpbase-ext','.c',...machine,
      ...optimization,mono?'-std=gnu17':'-std=c17',...common,mono?'-flto':'-flto=3',...extra,'-o','out.s']}
  })
  // WPA's numeric option controls fork() while serializing the partitions.
  // Workers parallelize the subsequent LTRANS jobs in partition order.
  return {asm,lto,compile,wpa:'-fwpa'}
}

export function makeTools(root,digests){
  const cache=new Map()
  return async name=>{
    if(!cache.has(name))cache.set(name,loadTool(root,name,digests[name]))
    return cache.get(name)
  }
}
export async function compileUnit(tool,inputs,job,asm){
  const compile=await tool('cc1')
  const as=await tool('as-new')
  const source=await compile(job.args,inputs,['out.s'])
  return (await as([...asm,'-o',job.out,'out.s'],source,[job.out]))[job.out]
}
export async function analyze(tool,objects,opts){
  const lto=await tool('lto1')
  const args=['-quiet','-dumpbase','game.wpa',...opts.lto,'-fltrans-output-list=game.ltrans.out',opts.wpa,
    '-fresolution=game.res','-flinker-output=dyn',...Object.keys(objects)]
  const internalNames=new Set()
  const inputs={...objects,'game.res':new TextEncoder().encode(resolution(objects,internalNames))}
  const files=await lto(args,inputs,fs=>{
    const listing=fs.readFile('game.ltrans.out',{encoding:'utf8'}).trim().split('\n')
    if(!listing.length||listing.length%2)throw Error('LTO 分区索引不完整')
    return listing.filter((_,i)=>i%2)
  })
  return {parts:Object.entries(files),internalNames}
}
export async function compilePartition(tool,part,opts){
  const [path,data]=part
  const lto=await tool('lto1')
  const as=await tool('as-new')
  const base=path.replace(/\.o$/,'.ltrans')
  const source=await lto(['-quiet','-dumpbase',base,...opts.lto,'-fltrans',path,'-o',base+'.s'],
    {[path]:data},[base+'.s'])
  const out=base+'.o'
  return (await as([...opts.asm,'-o',out,base+'.s'],source,[out]))[out]
}
export async function link(tool,objects,libgcc,internalNames){
  // The native LTO plugin registers IR symbols before passing LTRANS
  // objects to ld. Recreate that insertion order for BFD hash collisions
  // with a zero-code object. Dynamic imports and app_main are left to ld.
  const as=await tool('as-new')
  const declarations=Array.from(internalNames,n=>'.global '+n+'\n').join('')
  const order=await as(['-o','order.o','order.s'],
    {'order.s':new TextEncoder().encode(declarations)},['order.o'])
  const ld=await tool('ld-new')
  const strip=await tool('strip-new')
  const debug=await ld(['-shared','-o','game.debug.elf','-e','app_main','--gc-sections','order.o',...Object.keys(objects),'libgcc.a'],
    {...order,...objects,'libgcc.a':libgcc},['game.debug.elf'])
  const raw=await strip([...stripArgs,'-o','game.app.elf','game.debug.elf'],debug,['game.app.elf'])
  return raw['game.app.elf']
}
