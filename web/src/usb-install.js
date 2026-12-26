import {zlibSync} from 'fflate'
import {hash,models,validBootCache,identify} from './packages.js'
import {crc32,readDevice} from './firmware.js'

const order=['rom.dat','rom.dat.pages','game.app.elf','game.app.elf.pages','figures.dat','boot.rgb','manifest.json']
const fileTimeout=60000

// Only a verified build result is accepted, never a path supplied by the user or device.
function plan({id,usb,experimental},supportsBoot){
  if(!usb||(!Object.hasOwn(models,id)&&!experimental))throw Error('请重新制作游戏包')
  const manifest=JSON.parse(new TextDecoder().decode(usb['manifest.json']))
  if(manifest.rom_sha256!==id)throw Error('游戏包与所选 ROM 不一致')
  if(!Object.hasOwn(models,id)){
    const model=identify(usb['rom.dat'])
    const probe=manifest.experimental
    if(!model.experimental||model.id!==id||manifest.profile!==model.profile||manifest.reset_pc!==model.reset||
        manifest.format!==3||probe?.format!==1||manifest.release_validated!==false||!validBootCache(id,usb['boot.rgb'])||
        hash(usb['boot.rgb'].subarray(100))!==probe.frame_sha256)throw Error('实验版校验信息不完整')
  }
  const files=[]
  for(const name of order){
    const data=usb[name]
    if(name==='figures.dat'&&!data&&!manifest.files[name])continue
    if(name==='boot.rgb'){
      if(!supportsBoot||!data)continue
      if(!validBootCache(id,data))throw Error('开机画面校验失败')
    }
    if(!data?.length)throw Error('游戏包文件不完整')
    const digest=hash(data)
    if(name!=='manifest.json'&&name!=='boot.rgb'&&(digest!==manifest.files[name]?.sha256||manifest.files[name].size!==data.length))
      throw Error('游戏包校验失败，请重新制作')
    files.push({path:'games/'+id.slice(0,16)+'/'+name,name,data,digest})
  }
  return files
}

async function readHash(io,file){
  const result=await io.command('HASH '+file.path,'HASH ',fileTimeout)
  if(result==='HASH MISSING')return null
  if(!/^HASH \d+ [0-9a-f]{64}$/.test(result))throw Error('读取设备文件校验值失败')
  return result
}
function matches(file,result){
  return result==='HASH '+file.data.length+' '+file.digest
}

async function upload(io,file,onBytes){
  const {path,data,digest}=file
  const compressed=zlibSync(data,{level:3})
  const useZ=compressed.length<data.length
  const body=useZ?compressed:data
  const command=useZ?'UPLOADZ '+path+' '+data.length+' ':'UPLOAD '+path+' '
  await io.command(command+body.length+' '+digest,'UPLOAD READY',15000)
  await sendPackets(io,body,bytes=>onBytes(Math.floor(data.length*bytes/body.length)))
}

export async function sendPackets(io,body,onBytes){
  // Until the final ACK the board consumes binary input, including any text commands.
  const packet=new Uint8Array(12+1024)
  const header=new DataView(packet.buffer)
  for(let offset=0;offset<body.length;){
    const bytes=body.subarray(offset,offset+1024)
    header.setUint32(0,offset,true)
    header.setUint32(4,bytes.length,true)
    header.setUint32(8,crc32(bytes),true)
    packet.set(bytes,12)
    await io.write(packet.subarray(0,12+bytes.length))
    offset+=bytes.length
    const ack=await io.expect('ACK ',25000)
    if(ack!=='ACK '+offset)throw Error('开发板确认的传输位置不正确')
    onBytes(offset)
  }
  await io.expect('UPLOAD SAVED',25000)
}

export function checkDestination(current,id){
  if(!Object.hasOwn(models,id)&&!current.capabilities?.includes('experimental-rom-v1'))
    throw Error('安装实验版游戏需要先在「刷固件」中更新启动器')
  if(!current.sd_ready)throw Error('开发板未检测到 SD 卡，请插卡后重试')
  if(!current.capabilities?.includes('uploadz'))throw Error('请先在「刷固件」中更新启动器')
  const existing=current.games.some(g=>g.identity===id)
  if(!existing&&current.games.length>=64)throw Error('游戏列表已满，请先移除不再使用的游戏')
  return existing
}

// Called inside inspect() so confirmation, writes and readback share one open port.
export async function installGame(io,current,game,confirm,progress){
  const existing=checkDestination(current,game.id)
  const files=plan(game,current.capabilities.includes('boot-frame'))
  const changed=[],present=new Set()
  for(const [i,file] of files.entries()){
    progress(Math.round(15*i/files.length))
    const result=await readHash(io,file)
    if(result)present.add(file.name)
    if(!matches(file,result))changed.push(file)
  }
  // An interrupted first install can leave incomplete data without a manifest.
  // Don't overwrite a conflicting package or silently duplicate a custom folder.
  const hasManifest=present.has('manifest.json')
  if(!existing&&hasManifest&&changed.some(file=>file.name==='rom.dat'))
    throw Error('目标目录中已有其他游戏，请检查 SD 卡')
  if(existing&&!hasManifest&&!present.has('rom.dat'))
    throw Error('未找到已有游戏的标准目录，请检查 SD 卡')
  const same=existing&&!changed.length
  const pending=same?files:changed
  const total=pending.reduce((n,f)=>n+f.data.length,0)
  if(!Number.isSafeInteger(current.sd_free_bytes)||current.sd_free_bytes<total+65536)
    throw Error('SD 卡空间不足，请先腾出空间')
  const accepted=await confirm({existing,same,total,count:pending.length,partial:!existing&&present.size>0})
  if(!accepted)return null

  let begun=false,binary=false
  try{
    progress(15)
    await io.command('INSTALL BEGIN','INSTALL READY',30000)
    begun=true
    let sent=0,last=-1
    for(const file of pending){
      const update=bytes=>{
        const percent=16+Math.floor(79*(sent+bytes)/total)
        if(last!==percent){last=percent;progress(percent)}
      }
      update(0)
      binary=true
      await upload(io,file,update)
      binary=false
      sent+=file.data.length
      if(!matches(file,await readHash(io,file)))throw Error('设备文件校验失败 · '+file.name)
    }
    progress(97)
    begun=false
    await io.command('INSTALL END','INSTALLED ',30000)
    const after=await readDevice(io)
    if(after.mac!==current.mac||!after.games.some(g=>g.identity===game.id&&g.module_bytes===game.usb['game.app.elf'].length))
      throw Error('未能在设备上确认新安装的游戏')
    return after
  }catch(error){
    // Explicit ERROR replies return to line mode. After an uncertain binary timeout
    // let the launcher's 30 s watchdog close the session instead of writing text.
    const lineMode=!binary||error.message.startsWith('ERROR')
    if(begun&&lineMode)await io.command('INSTALL END','INSTALLED ',10000).catch(()=>{})
    const detail=error.message.includes('finish phone setup')?'请先关闭设备上的手机设置热点':
      error.message.includes('save failed')?'当前游戏保存失败，已停止安装':error.message
    throw Error(detail+(lineMode?'。可直接重试安装。':'。请等待 30 秒，重新连接后重试安装。'))
  }
}
