import {sha256} from '@noble/hashes/sha2'
import {bytesToHex,concatBytes,utf8ToBytes} from '@noble/hashes/utils'
import {inspectModule} from './experimental-elf.js'
import {zipSync} from 'fflate'
import references from './references.json' with {type:'json'}
export const hash=data=>bytesToHex(sha256(data))
export const models={
  '197d9aa7c5f0bea21b2f6f8d1ce53de5fee09cfba708731b5380c68dee255444':['Tama-Go','tama-go',52224],
  '1d6ffd9390286533320ae2d331a9a89292b736a3f3f68b214aeccec295e273ea':['iD L 日版','idl',38578498],
  'fd315af00f99b4acdf73a2b1670c9bdfdb5776c994ba7a03e853fd6688fc4d8c':['iD L 15 周年版','idl',38523274],
  'eadbfb3db63894dc5c84e7979ffb3405146a37f62836c139f865a22e8fbcc574':['iD L 公主版','idl',38540534],
  'd24de38bac50a9818123a298816c54499d669c60e5c8205f2031a26bf89be192':['4U','4u',38561802],
  '8d4ecee25e0759fcb958e81d8ed98f2457a65698c0c0a97a330b0743170b13b9':['4U+','4u-plus',38756950],
  'e3054306795f50ce653412a559a7fe5185c9ea366b23792286ae9b51736d5742':['Plus Color 中文版','plus-color',12775660]
}
// An unfamiliar dump can enter testing only when the vector table, startup
// instructions and the machine's data layout agree. Never infer from a filename.
function candidate(rom,id){
  const bytes=rom.length
  const view=new DataView(rom.buffer,rom.byteOffset,bytes)
  const u16=i=>view.getUint16(i,true),u32=i=>view.getUint32(i,true)
  // Descriptive names for two older dumps. Both still go through all tests.
  const label=title=>({
    '9069ce359789702fd12e591f785ff09b2bc287d69b955b8dc27b707102a43258':'iD L 日版（1 月）',
    'a3895b09efb862f242611429de6f14d702d9428bbd343b5127004cd41b726328':'iD L 英文版'
  })[id]||title+' · '+id.slice(0,8)
  if(bytes===655360){
    const reset=u16(0x3ffc)
    if(reset<0xc000||reset>0xffdf||hash(rom.subarray(reset-0xc000,reset-0xc000+32))!==
      '6df50f31796907fc18b377f6e4dca28d1f3cf24fa02f0aab868bc6e88f16ee2e')return
    for(let i=0x3fc0;i<0x3fe0;i+=2)if(u16(i)<0xc000)return
    return [label('Tama-Go'),'tama-go',reset]
  }
  if(bytes!==4194304&&bytes!==8388608)return
  const plus=bytes===4194304,base=plus?0xc00000:0x2000000,table=plus?0:0x400000
  const reset=u32(table),offset=reset-base
  if(offset<0||offset+32>bytes||(offset&1))return
  let vectors=0
  for(let i=table;i<table+512;i+=4){
    const pc=u32(i)
    if(!(pc&1)&&pc>=base&&pc<base+bytes)vectors++
  }
  if(vectors<64)return
  const startup=hash(rom.subarray(offset,offset+32))
  const starts=(i,tag)=>[...tag].every((c,n)=>rom[i+n]===c.charCodeAt(0))
  if(startup==='26efb3426ca7e9672d44f655e6b2d429cf0da9ee4f345881d1e8e6ecd034f000'){
    if(plus)return [label('Plus Color'),'plus-color',reset]
    if(starts(0x380000,'TAMAGO\0D\0L\0_\0i\0D\0L'))return [label('iD L'),'idl',reset]
  }
  if(!plus&&startup==='af9107374d0ec0be334d3858d31b141ce7b888057e1246b89a4a97ff5a73cc80'){
    const tag='TAMAGO\0D\0L\0_\0T\x004\0U'
    if(starts(0x340000,tag))return [label('4U+'),'4u-plus',reset]
    if(starts(0x380000,tag))return [label('4U'),'4u',reset]
  }
}
export function identify(rom) {
  const id=hash(rom)
  const match=models[id]||candidate(rom,id)
  if(!match)throw Error('未识别此 ROM。请使用受支持的原始 BIN 文件，压缩包需先解压。')
  const [name,profile,reset]=match
  return {id,name,profile,reset,...(!models[id]&&{experimental:true})}
}
function words(...values){
  const result=new Uint8Array(values.length*4)
  values.forEach((v,i)=>new DataView(result.buffer).setUint32(i*4,v,true))
  return result
}
export function pageIndex(data){
  const pages=[]
  for(let at=0;at<data.length;at+=65536)pages.push(sha256(data.subarray(at,at+65536)))
  return concatBytes(utf8ToBytes('TPGH'),words(1,65536,data.length),sha256(data),...pages)
}
export function catalog(chips){
  if(!chips.length||chips.length>24)throw Error('一次可选 1 到 24 个芯片')
  const byId=new Map()
  for(const {data,name} of chips){
    const id=data[20]
    if(!id || data.length<64 || data.length>524288 || data[1]!==170 || data[2]!==85 || data[17]!==170 || data[18]!==85)
      throw Error('无效芯片文件 '+name)
    if(byId.has(id))throw Error('芯片编号重复 '+id)
    const title=name.replace(/\.[^.]+$/,'').replace(/^\(\d+\)_Tama-Go_/,'').replace(/[^a-zA-Z0-9 -]/g,' ').trim()
    const label=new Uint8Array(24)
    label.set(utf8ToBytes((title||'Figure '+id).slice(0,23)))
    byId.set(id,{data,entry:concatBytes(words(id,data.length),label,sha256(data))})
  }
  const items=[...byId.keys()].sort((a,b)=>a-b).map(id=>byId.get(id))
  const header=concatBytes(utf8ToBytes('TPF1'),words(items.length),...items.map(x=>x.entry))
  return {digest:hash(header),data:concatBytes(header,...items.map(x=>x.data))}
}

// The preview is disposable and independent of the verified package files.
export function bootCache(id,pixels){
  if(pixels.length!==128*128*2||!/^[a-f0-9]{64}$/.test(id))throw Error('开机画面错误')
  return concatBytes(utf8ToBytes('TPB1'+id),sha256(pixels),pixels)
}

export function validBootCache(id,data){
  return data?.length===100+128*128*2&&new TextDecoder().decode(data.subarray(0,68))==='TPB1'+id&&
    hash(data.subarray(100))===bytesToHex(data.subarray(68,100))
}

export function packageGame(rom,elf,chips=[],frame,probe){
  const {id,name,profile,reset,experimental}=identify(rom)
  const digest=hash(elf)
  let ref=references[id]
  if(experimental){
    if(!frame||probe?.format!==1||probe.frame_sha256!==hash(frame)||
        (profile!=='tama-go'&&(!probe.cycles||!probe.lcd_writes||!probe.milliseconds)))
      throw Error('实验版启动检查未通过')
    if(profile==='tama-go'&&probe.module_sha256!==digest)throw Error('实验版模块校验不一致')
    const title=profile==='idl'&&name==='iD L 日版（1 月）'?'iD L v050 2011-01-14':
      profile==='idl'&&name==='iD L 英文版'?'iD L English v053':name+' (Beta)'
    ref={name:title,memory:inspectModule(elf,profile==='tama-go'?id:null)}
  }else if(!ref || digest!==ref.elf || elf.length!==ref.bytes)
    throw Error('编译结果与本地基准不一致，已禁止导出。实际 SHA-256 '+digest)
  const payload={'game.app.elf':elf,'game.app.elf.pages':pageIndex(elf),'rom.dat':rom,'rom.dat.pages':pageIndex(rom)}
  const manifest={format:experimental?3:2,name:ref.name,rom_sha256:id,target:'esp32s3',module_abi:1,profile,reset_pc:reset,
    module_memory_bytes:ref.memory,release_validated:false,files:{}}
  if(experimental)manifest.experimental=probe
  if(chips.length && profile!=='tama-go')throw Error('仅 Tama-Go 支持芯片')
  const figures=chips.length?catalog(chips):null
  if(figures)payload['figures.dat']=figures.data
  for(const [filename,data] of Object.entries(payload)) manifest.files[filename]={sha256:hash(data),size:data.length}
  if(figures)manifest.files['figures.dat'].catalog_sha256=figures.digest
  const files={'manifest.json':utf8ToBytes(JSON.stringify(manifest,null,2)+'\n'),...payload}
  if(!experimental&&profile!=='tama-go'&&hash(files['manifest.json'])!==ref.manifest)throw Error('游戏包清单与基准不一致')
  if(frame)files['boot.rgb']=bootCache(id,frame)
  const sd=zipSync(Object.fromEntries(Object.entries(files).map(([n,b])=>['games/'+id.slice(0,16)+'/'+n,b])),{level:1,mtime:new Date(2000,0,1)})
  const names=['manifest.json','rom.dat','rom.dat.pages','game.app.elf','game.app.elf.pages','figures.dat']
  const parts=names.map(n=>files[n]||new Uint8Array())
  const phone=concatBytes(utf8ToBytes('TPG1'),words(...parts.map(p=>p.length)),...parts)
  // USB views share the worker's transferred TPG1 buffer.
  let offset=4+4*parts.length
  const usb={}
  for(const filename of names){
    if(!files[filename])continue
    const end=offset+files[filename].length
    usb[filename]=phone.subarray(offset,end)
    offset=end
  }
  // TPG1 has a fixed six-file layout. Legacy/phone installs capture on device.
  if(frame)usb['boot.rgb']=files['boot.rgb']
  return {sd,phone,name,digest,usb,...(experimental&&{experimental:true})}
}

// One download per click, even when the browser blocks multiple downloads.
export function batchArchive(games,destination){
  const entries={}
  for(const {id,name,phone,usb} of games){
    if(destination==='sd'){
      for(const [file,bytes] of Object.entries(usb))entries['games/'+id.slice(0,16)+'/'+file]=bytes
    }else entries[name+'.tpgame']=phone
  }
  return zipSync(entries,{level:1,mtime:new Date(2000,0,1)})
}
