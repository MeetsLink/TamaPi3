// Mirror converter/elf.py for new ROMs that have no reference ELF yet.
const host=new Set(['mem_read8','mem_read16','mem_read32','mem_write8','mem_write16','mem_write32',
  'tp_prepare','tp_fail','tc_ovl_evict','tc_big_erase','memcpy','memset','memcmp'])
export function inspectModule(data,goId=null){
  const v=new DataView(data.buffer,data.byteOffset,data.byteLength)
  const u=i=>v.getUint32(i,true),h=i=>v.getUint16(i,true)
  function check(ok){if(!ok)throw Error('实验版原生模块不兼容')}
  check(data.length>=52&&u(0)===0x464c457f&&h(4)===0x101&&data[6]===1&&h(16)===3&&h(18)===94)
  const table=u(32),count=h(48),entry=u(24)
  check(h(46)===40&&count>0&&count<=4096&&table+40*count<=data.length&&h(50)<count)
  let bound=false
  const tag=new TextEncoder().encode('TPGO-INT')
  let memory=0,executable=false,dynamic=false
  for(let i=0;i<count;i++){
    const sec=table+40*i,type=u(sec+4),flags=u(sec+8),address=u(sec+12)
    const off=u(sec+16),size=u(sec+20),link=u(sec+24),stride=u(sec+36)
    if(type!==8)check(off+size<=data.length)
    if(flags&2){
      memory+=size
      if(goId&&type===1&&!(flags&5)&&size>=40){
        const stop=off+size-40
        for(let at=data.indexOf(tag[0],off);at!==-1&&at<=stop;at=data.indexOf(tag[0],at+1)){
          if(!tag.every((v,i)=>data[at+i]===v))continue
          if(data.subarray(at+8,at+40).every((v,i)=>v===parseInt(goId.slice(2*i,2*i+2),16))){
            bound=true
            break
          }
        }
      }
      if(type===1&&(flags&4)&&entry>=address&&entry<address+size)executable=true
    }
    if(type===2||type===11){
      if(type===11)dynamic=true
      check(link<count&&stride===16&&size%16===0)
      const strings=table+link*40,base=u(strings+16),end=base+u(strings+20)
      check(u(strings+4)===3&&end<=data.length)
      for(let pos=off;pos<off+size;pos+=16){
        if(!u(pos)||h(pos+14))continue
        const at=base+u(pos),stop=data.indexOf(0,at)
        check(at<end&&stop>=at&&stop<end&&host.has(new TextDecoder().decode(data.subarray(at,stop))))
      }
    }
    if(type===4||type===9){
      check(stride===(type===4?12:8)&&size%stride===0)
      for(let pos=off;pos<off+size;pos+=stride)check([2,3,4,5].includes(data[pos+4]))
    }
  }
  check(executable&&dynamic&&memory>0&&memory<=8*1024*1024)
  if(goId&&!bound)throw Error('实验版模块与游戏文件不一致')
  return memory
}
