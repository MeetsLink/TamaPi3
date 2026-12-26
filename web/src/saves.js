import {zipSync,unzipSync} from 'fflate'
import {hexToBytes} from '@noble/hashes/utils'
import {crc32,readDevice} from './firmware.js'
import {hash} from './packages.js'
import {sendPackets} from './usb-install.js'
import {backupTransaction} from './flash-backup.js'

const names=['session-0.dat','session-1.dat','preview-0.rgb','preview-1.rgb']
const max=9*1024*1024+92,thumb=32788
export const zipLimit=20*1024*1024
export const supportsSaves=device=>device?.capabilities?.includes('save-manager-v1')===true
const valid=id=>typeof id==='string'&&/^[a-f0-9]{64}$/.test(id)
const view=data=>new DataView(data.buffer,data.byteOffset,data.length)
const limit=i=>i<2?max:thumb
function check(ok,message){if(!ok)throw Error(message)}

// Header offsets and CRC follow save_header() in runtime/session.c. The two
// generations and optional dark-screen previews stay separate in the ZIP.
function verify(id,parts){
  check(valid(id),'游戏标识无效')
  check(parts[0]||parts[1],'没有可恢复的存档')
  for(const slot of [0,1]){
    const data=parts[slot]
    if(data){
      check(data.length>92&&data.length<=max,'存档长度错误')
      const v=view(data),gen=v.getBigUint64(72,true)
      check(new TextDecoder().decode(data.subarray(8,72))===id,'这份存档属于其他游戏或版本')
      check(v.getUint32(0,true)===0x54414d41&&v.getUint32(88,true)===1&&
        v.getUint32(4,true)>=2&&v.getUint32(4,true)<=5&&gen>0n&&gen<0xffffffffffffffffn&&
        Number(gen&1n)===slot&&v.getUint32(80,true)===data.length-92&&
        v.getUint32(84,true)===crc32(data.subarray(92)),'存档校验失败，请检查文件')
    }
    const image=parts[slot+2]
    // Stale thumbnails are normal when a newer save had its LCD on.
    if(image){
      check(image.length===thumb&&view(image).getUint32(0,true)===0x31525054&&
        view(image).getUint32(16,true)===crc32(image.subarray(20)),'存档缩略图校验失败')
      if(!data||view(image).getBigUint64(4,true)!==view(data).getBigUint64(72,true)||
        view(image).getUint32(12,true)!==view(data).getUint32(84,true))parts[slot+2]=null
    }
  }
  return parts
}
export function packSave(id,parts){
  const files={}
  verify(id,parts).forEach((data,i)=>{if(data)files['saves/'+id+'/'+names[i]]=data})
  return zipSync(files,{level:3})
}
export function unpackSave(id,bytes){
  check(valid(id)&&bytes.length<=zipLimit,'请选择 20 MiB 以内的存档 ZIP')
  const prefix='saves/'+id+'/',seen=new Set()
  let files
  try{
    files=unzipSync(bytes,{filter(entry){
      const i=names.indexOf(entry.name.slice(prefix.length))
      if(!entry.name.startsWith(prefix)||i<0||seen.has(i)||entry.originalSize>limit(i))
        throw Error()
      seen.add(i)
      return true
    }})
  }catch{throw Error('请选择这款游戏的存档 ZIP，检查游戏版本和文件是否正确')}
  return verify(id,names.map(name=>files[prefix+name]))
}

const db=(...args)=>backupTransaction('tamapi3-save-backups',...args)
export async function historyFor(id){
  const list=await db('readonly',c=>c.getAll())
  return list.filter(e=>e.identity===id).sort((a,b)=>b.created-a.created)
}
export async function loadSave(entry){
  const bytes=await db('readonly',(_,files)=>files.get(entry.id))
  check(bytes instanceof Uint8Array&&hash(bytes)===entry.sha256,'本机副本校验失败，请选择下载的 ZIP')
  return bytes
}
export const forgetSave=id=>db('readwrite',(c,files)=>{files.delete(id);return c.delete(id)})
export async function preserveSave(game,mac,bytes,download){
  const created=Date.now(),sha256=hash(bytes)
  const name='TamaPi3-'+game.name.replace(/[\\/:*?"<>|\x00-\x1f]/g,'-')+'-'+
    new Date(created).toISOString().slice(0,19).replaceAll(':','-')+'Z.zip'
  const entry={id:mac+'-'+sha256,identity:game.identity,mac,sha256,created,name,size:bytes.length}
  try{
    await db('readwrite',(catalog,files)=>{
      files.put(bytes,entry.id)
      return catalog.put(entry,entry.id)
    })
    await loadSave(entry)
  }catch{
    download(name,bytes)
    throw Error('已请求下载 ZIP，浏览器未能留存副本。请检查站点存储空间，未覆盖进度。')
  }
  download(name,bytes)
}

async function readPart(io,i,progress){
  const header=await io.command('SAVES GET '+i,'SAVEFILE ',15000)
  if(header==='SAVEFILE '+i+' none')return null
  const length=Number(header.split(' ')[2])
  check(header==='SAVEFILE '+i+' '+length&&Number.isInteger(length)&&length>0&&length<=limit(i),'存档长度错误')
  const data=new Uint8Array(length)
  for(let offset=0;offset<length;offset+=256){
    const row=await io.line(15000)
    check(row.length===Math.min(256,length-offset)*2,'存档传输中断')
    data.set(hexToBytes(row),offset)
    if(!(offset%16384))progress(offset/length)
  }
  check(await io.line()==='END-SAVEFILE '+crc32(data).toString(16).padStart(8,'0'),'USB 存档校验失败')
  return data
}

// Run only after confirmation, on a freshly inspected port. Replacement is
// deliberately separate from staging, and the backup must be durable first.
export async function manageSave(io,current,{mac,id,action,archive},preserve,report){
  check(current.mac===mac,'设备已更换，请重新连接')
  check(current.sd_ready&&supportsSaves(current),'请确认开发板已插入 SD 卡并更新启动器')
  const game=current.games.find(g=>g.identity===id)
  check(valid(id)&&game,'未找到这款游戏，请刷新列表')
  check(['backup','restore','reset','gift','wrap'].includes(action),'未知操作')
  const incoming=action==='restore'?unpackSave(id,archive):null
  const total=incoming?.reduce((n,d)=>n+(d?.length||0),0)
  if(incoming)check(current.sd_free_bytes>=total+65536,'开发板 SD 卡空间不足')
  let started=false,binary=false,copied=false
  try{
    report('正在连接开发板',0)
    const ready=await io.command('SAVES BEGIN '+id,'SAVES READY ',30000)
    started=true
    check(ready==='SAVES READY '+id,'游戏标识不匹配')
    if(action==='wrap'){
      await io.command('SAVES WRAP','SAVES WRAPPED')
    }else{
      const parts=[]
      for(let i=0;i<4;i++)parts.push(await readPart(io,i,f=>
        report('正在备份存档',Math.floor((i+f)*(incoming?12:22)))))
      if(parts[0]||parts[1]){
        report('正在校验并保存备份',incoming?49:90)
        const bytes=packSave(id,parts)
        unpackSave(id,bytes)
        await preserve(game,mac,bytes)
        copied=true
      }else check(!game.has_save&&!game.active&&action!=='backup','未能读到存档，操作已停止')
      if(incoming){
        let mask=0,done=0
        for(const [i,data] of incoming.entries()){
          if(!data)continue
          await io.command('SAVES PUT '+i+' '+data.length+' '+hash(data),'UPLOAD READY',15000)
          binary=true
          await sendPackets(io,data,n=>report('正在传送存档',50+Math.floor(45*(done+n)/total)))
          binary=false
          done+=data.length
          mask|=1<<i
        }
        report('正在核对存档',96)
        await io.command('SAVES RESTORE '+mask,'SAVES RESTORED',30000)
      }else if(action!=='backup'){
        await io.command('SAVES RESET '+(action==='gift'?'GIFT':'PLAIN'),'SAVES RESET',15000)
      }
    }
    started=false
    await io.command('SAVES END','SAVES CLOSED',30000)
    const after=await readDevice(io),updated=after.games.find(g=>g.identity===id)
    check(after.mac===mac&&updated&&updated.has_save===(action==='restore'||action==='backup'||(action==='wrap'&&!!(game.has_save||game.active)))&&
      (action==='backup'||updated.wrapped===(action==='gift'||action==='wrap')),'无法确认存档状态，请刷新列表')
    return {after,copied}
  }catch(e){
    if(started&&(!binary||e.message.startsWith('ERROR')))await io.command('SAVES END','SAVES CLOSED',10000).catch(()=>{})
    if(e.message.includes('finish phone setup'))throw Error('请先关闭开发板的手机设置热点')
    if(e.message.includes('save failed'))throw Error('当前游戏保存失败，操作已停止')
    if(e.message.startsWith('ERROR'))throw Error('开发板未能完成操作，请检查 SD 卡后刷新列表。'+e.message)
    throw e
  }
}
