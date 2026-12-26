// GCC's LTO plugin is normally loaded by GNU ld via dlopen(). WebAssembly
// workers have no process loader. Parse the plugin symbol records from
// each newly built object and pass the resolution file directly to lto1.
// This ABI only has single strong definitions, one exported app_main and
// undefined callbacks into the launcher. Reject everything else.
function symbols(object){
  const view=new DataView(object.buffer,object.byteOffset,object.length)
  const u=i=>view.getUint32(i,true), h=i=>view.getUint16(i,true)
  if(u(0)!==0x464c457f||h(16)!==1||h(18)!==94||h(46)!==40)throw Error('Xtensa LTO 对象格式错误')
  const table=u(32), labels=u(table+h(50)*40+16)
  const decoder=new TextDecoder()
  const string=at=>{
    const end=object.indexOf(0,at)
    if(end<at)throw Error('无效的 LTO 符号表')
    return decoder.decode(object.subarray(at,end))
  }
  for(let i=1;i<h(48);i++){
    const sec=table+i*40, section=string(labels+u(sec))
    const match=/^\.gnu\.lto_\.symtab\.([a-f0-9]+)$/.exec(section)
    if(!match)continue
    const entries=[]
    let p=u(sec+16),end=p+u(sec+20)
    while(p<end){
      const name=string(p)
      p+=name.length+1
      if(object[p++]!==0)throw Error('不支持 COMDAT '+name)
      const kind=object[p++],visibility=object[p++]
      if(kind!==0&&kind!==2)throw Error('未识别的 LTO 定义 '+name)
      p+=8
      const slot=u(p);p+=4
      entries.push({name,kind,visibility,slot,id:match[1]})
    }
    if(p!==end)throw Error('LTO 符号表不完整')
    return entries
  }
  throw Error('缺少 LTO 符号表')
}
export function resolution(objects,internalNames=new Set()){
  const items=Object.entries(objects).map(([name,data])=>[name,symbols(data)])
  const defined=new Set()
  for(const [,entries] of items)for(const {name,kind} of entries){
    if(kind===0){
      if(defined.has(name))throw Error('重复定义 '+name)
      defined.add(name)
    }
  }
  if(!defined.has('app_main'))throw Error('缺少 app_main')
  const lines=[String(items.length)]
  for(const [file,entries] of items){
    lines.push(file+' '+entries.length)
    for(const s of entries){
      const code=s.kind===0?(s.name==='app_main'?'PREVAILING_DEF':'PREVAILING_DEF_IRONLY'):
        (defined.has(s.name)?'RESOLVED_IR':'UNDEF')
      if(code==='PREVAILING_DEF_IRONLY'||code==='RESOLVED_IR'){
        if(!/^[A-Za-z_.$][A-Za-z_.$0-9]*$/.test(s.name))throw Error('无效的内部符号')
        internalNames.add(s.name)
      }
      lines.push([s.slot,s.id,code,s.name].join(' '))
    }
  }
  return lines.join('\n')+'\n'
}
export const stripArgs=['--strip-unneeded','--strip-debug',...['.comment','.dynamic','.xt.lit','.xt.prop','.xtensa.info'].map(n=>'--remove-section='+n)]
