import {unzipSync,zipSync} from 'fflate'
import {md5} from '@noble/hashes/legacy'
import {bytesToHex,hexToBytes,utf8ToBytes} from '@noble/hashes/utils'
import {hash} from './packages.js'
import {backupFlash} from './flash-backup.js'
import {validateImage} from './flash-restore.js'
import {authorizedPorts} from './reconnect.js'
import {displayLoader,restartS3} from './upgrade.js'

export const BOARD='waveshare-esp32-s3-touch-lcd-1.54'
// Only the launcher's three numeric version fields establish update order.
export function compareVersions(target,installed){
  const valid=v=>typeof v==='string'&&/^\d+\.\d+\.\d+$/.test(v)
  if(!valid(target)||!valid(installed))return null
  const a=target.split('.').map(BigInt),b=installed.split('.').map(BigInt)
  for(let i=0;i<a.length;i++)if(a[i]!==b[i])return a[i]>b[i]?1:-1
  return 0
}
const capacities={'bootloader.bin':[0,32768],'partition-table.bin':[32768,3072],
  'ota_data_initial.bin':[57344,8192],'tamapi3.bin':[65536,0x3f0000]}
const text=data=>new TextDecoder().decode(data)
const md5hex=bytes=>bytesToHex(md5(bytes))
// ESP ROM can return the MD5 of a flash region. Only allow the two
// known layouts. They differ in labels and the ESP-IDF table checksum.
const currentTable='99030e76e31cae798becd010bec68ebc'
const oldTable='873deb6c9fdd85d50c8b96c20de8f597'
export function compatibleTable(table,installed){
  return table.length===3072 && md5hex(table)===currentTable &&
    (installed===currentTable || installed===oldTable)
}
function check(value,error){if(!value)throw Error(error)}
function compatible(m){
  return m.product==='TamaPi3' && m.board===BOARD && m.flash_bytes===16777216 &&
    m.module_abi===1 && m.partition_layout===1
}
export function validateBundle(raw,digest){
  check(raw.length<=6000000 && (!digest||hash(raw)===digest),'固件包下载不完整')
  const seen=new Set()
  const files=unzipSync(raw,{filter(f){
    if(!Object.hasOwn(capacities,f.name)&&f.name!=='firmware.json')return false
    check(!seen.has(f.name)&&f.originalSize<=(capacities[f.name]?.[1]||8192),'固件文件大小或数量有误')
    seen.add(f.name)
    return true
  }})
  const m=JSON.parse(text(files['firmware.json']))
  check(compatible(m)&&m.format===1&&m.target==='esp32s3','此固件与开发板不兼容')
  const images=[]
  for(const [name,[address,max]] of Object.entries(capacities)){
    const entry=m.files[name],data=files[name]
    check(entry?.offset===address && entry?.bytes===data?.length && data.length>0 &&
      data.length<=max && hash(data)===entry.sha256,'校验失败 '+name)
    if(address===0||address===65536)check(data[0]===233&&data[12]===9&&data[13]===0,'芯片型号不匹配')
    else check(data.length===max,'分区大小有误')
    images.push({data,address})
  }
  const app=files['tamapi3.bin']
  check(text(app.slice(48,80)).split('\0')[0]===m.version &&
    text(app.slice(80,112)).split('\0')[0]==='tamapi3','启动器版本或名称错误')
  return {version:m.version,images}
}
const pause=ms=>new Promise(r=>setTimeout(r,ms))

// A line reader with a single outstanding read. Always release both locks
// before handing this port to the ESP ROM bootloader.
export async function serial(port,action){
  await port.open({baudRate:115200,bufferSize:65536})
  const reader=port.readable.getReader(),writer=port.writable.getWriter()
  const decoder=new TextDecoder()
  let pending='',read
  async function line(timeout=8000){
    const until=Date.now()+timeout
    while(!pending.includes('\n')){
      check(pending.length<65536,'设备响应过长')
      let timer
      try{
        read??=reader.read()
        const msg=await Promise.race([read,new Promise((_,reject)=>{
          timer=setTimeout(()=>{
            // A late BLE notification could otherwise satisfy the next request.
            if(port.bluetooth)port.lost()
            reject(Error(port.bluetooth?'蓝牙响应超时，请重新连接。':'设备没有响应，请检查连接'))
          },Math.max(1,until-Date.now()))
        })])
        read=null
        check(!msg.done,port.bluetooth?'蓝牙已断开':'USB 已断开')
        pending+=decoder.decode(msg.value,{stream:true})
      }finally{clearTimeout(timer)}
    }
    const i=pending.indexOf('\n'),result=pending.slice(0,i).trim()
    pending=pending.slice(i+1)
    if(result.startsWith('ERROR'))throw Error(result)
    return result
  }
  async function expect(prefix,timeout=8000){
    const end=Date.now()+timeout
    while(Date.now()<end){
      const result=await line(end-Date.now())
      if(result.startsWith(prefix))return result
    }
    throw Error('设备响应超时')
  }
  async function command(cmd,prefix=cmd,timeout=8000){
    await writer.write(utf8ToBytes(cmd+'\n'))
    return expect(prefix,timeout)
  }
  try{
    if(!port.bluetooth){
      await port.setSignals({dataTerminalReady:true,requestToSend:false})
      await pause(100)
    }
    return await action({line,command,expect,write:bytes=>writer.write(bytes),bluetooth:!!port.bluetooth})
  }finally{
    await reader.cancel().catch(()=>{})
    reader.releaseLock()
    writer.releaseLock()
    await port.close().catch(()=>{})
  }
}
async function info(command,attempts=3,timeout=1800){
  let response
  for(let i=0;i<attempts;i++){
    try{response=await command('INFO','INFO ',timeout);break}
    catch(e){if(i===attempts-1)throw e}
  }
  const device=JSON.parse(response.slice(5))
  check(compatible(device)&&device.protocol===2,'设备型号或协议不匹配')
  return device
}
export async function readDevice({command,bluetooth},device){
  device??=await info(command,bluetooth?1:3,bluetooth?12000:1800)
  const {games}=JSON.parse((await command('LIST','LIST ',bluetooth?30000:8000)).slice(5))
  return {...device,games}
}
// A replacement port can belong to another ESP32-S3. Query its identity
// before reading the catalog. Never enter download mode during confirmation.
export function confirmBoot(port,target){
  return serial(port,async({command})=>{
    const device=await info(command,1)
    if(device.mac?.toLowerCase()!==target.mac.toLowerCase())return {mismatch:'board'}
    if(device.version!==target.version)return {mismatch:'version',version:device.version}
    return {port,device:await readDevice({command},device)}
  })
}
export function inspect(port,onCatalog){
  return serial(port,async io=>{
    const current=await readDevice(io)
    if(onCatalog)await onCatalog(current,io)
    return current
  })
}
export function crc32(data){
  let sum=-1
  for(const b of data){
    sum^=b
    for(let i=0;i<8;i++)sum=(sum>>>1)^((sum&1)?0xedb88320:0)
  }
  return (~sum)>>>0
}
export async function backup(port,expected,progress){
  return serial(port,async io=>{
    const {command}=io
    const device=await info(command)
    check(device.mac===expected.mac,'设备已更换，请重新连接')
    const id=device.active_identity
    if(id)check(device.sd_ready && /^[a-f0-9]{64}$/.test(id),'无法安全备份当前游戏')
    const lock=device.capabilities?.includes('upgrade-lock')
    try{
      if(lock){
        await command('UPDATE BEGIN','UPDATE READY',30000)
        // The player may have changed games while the confirmation was open.
        const frozen=await info(command)
        check(frozen.mac===expected.mac&&frozen.active_identity===id,'游戏状态发生变化，请重新确认升级')
      }else if(id){
        await command('MENU','MENU OPEN')
        await command('SAVE','SAVED',30000)
      }
      if(id)return await backupSlots(io,id,progress)
    }catch(error){
      if(lock)await command('UPDATE ABORT','UPDATE CANCELED',3000).catch(()=>{})
      throw error
    }
  })
}
async function backupSlots({line,command},id,progress){
    const files={}
    for(let slot=0;slot<2;slot++){
      let header
      try{header=await command('SAVEFILE '+slot,'SAVEFILE '+slot+' ')}
      catch(e){if(e.message==='ERROR original save missing')continue;throw e}
      const size=Number(header.split(' ')[2])
      check(Number.isInteger(size)&&size>=92&&size<=9437184,'存档长度无效')
      const data=new Uint8Array(size)
      for(let i=0;i<size;){
        const bytes=hexToBytes(await line())
        check(bytes.length>0&&bytes.length<=128,'存档传输错误')
        data.set(bytes,i);i+=bytes.length
        if(!(i%8192))progress(2+Math.round((slot+i/size)*8),'备份当前游戏存档')
      }
      const end=await line()
      check(end==='END-SAVEFILE '+crc32(data).toString(16).padStart(8,'0'),'存档校验失败，升级已停止')
      files['saves/'+id+'/session-'+slot+'.dat']=data
    }
    check(Object.keys(files).length,'未读到存档，升级已停止')
    return zipSync(files)
}

export async function flash(port,bundle,device,progress,save,restore=null){
  if(restore){
    validateImage(restore.bytes,restore)
    check(!device||device.mac.toLowerCase()===restore.mac.toLowerCase(),'备份属于另一块开发板。')
  }
  const known=await authorizedPorts(navigator.serial)
  const {ESPLoader,Transport}=await import('esptool-js')
  const Loader=displayLoader(ESPLoader,device)
  if(device){
    const copy=await backup(port,device,progress)
    if(copy)try{await save('TamaPi3-saves-'+Date.now()+'.zip',copy)}catch(error){
      if(device.capabilities?.includes('upgrade-lock'))
        await serial(port,io=>io.command('UPDATE ABORT','UPDATE CANCELED')).catch(()=>{})
      throw error
    }
  }
  const transport=new Transport(port)
  const loader=new Loader({transport,baudrate:115200,romBaudrate:115200,serialOptions:{bufferSize:65536},
    terminal:{clean(){},write(){},writeLine(){}}})
  const selected=restore?[{address:0,data:restore.bytes}]:
    device?bundle.images.filter(i=>i.address===65536):bundle.images
  let mac,writing=false
  try {
    progress(device&&!restore?19:3,'正在进入下载模式')
    await loader.main()
    check(loader.chip.CHIP_NAME==='ESP32-S3'&&!loader.secureDownloadMode,'仅支持标准 ESP32-S3')
    mac=await loader.chip.readMac(loader)
    check(!device||mac.toLowerCase()===device.mac.toLowerCase(),'设备已更换，停止写入')
    check(await loader.detectFlashSize()==='16MB','需要 16 MB 闪存')
    if(restore){
      check(mac.toLowerCase()===restore.mac.toLowerCase(),'备份属于另一块开发板，未写入。')
      await backupFlash(loader,mac,progress,save,'restore')
      check(await loader.chip.readMac(loader)===mac,'设备已更换，未写入备份')
    }else if(device){
      const table=bundle.images.find(i=>i.address===32768)
      check(compatibleTable(table.data,await loader.flashMd5sum(table.address,table.data.length)),'分区表不同，已停止升级')
    }else{
      await backupFlash(loader,mac,progress,save)
      check(await loader.chip.readMac(loader)===mac,'设备已更换，未写入固件')
    }
    const start=device&&!restore?22:56
    progress(start,restore?'已备份当前系统，正在恢复原系统':device?'正在写入启动器':'备份已保存并请求下载，正在写入固件')
    writing=true
    await loader.writeFlash({fileArray:selected,flashMode:'keep',flashFreq:'keep',flashSize:'keep',
      eraseAll:false,compress:true,calculateMD5Hash:md5hex,
      reportProgress:(i,n,total)=>progress(start+Math.floor((93-start)*(i+n/total)/selected.length),'正在写入并校验固件，请勿断开 USB')})
    if(restore)check(await loader.flashMd5sum(0,restore.bytes.length)===md5hex(restore.bytes),'整片写入校验失败')
    progress(95,'固件已校验，正在重启，请先保持 USB 连接')
    // The USB controller can disappear while the final reset signals are
    // in flight. The flash verification above already succeeded.
    let resetFailed=false
    try{await restartS3(loader)}catch{resetFailed=true}
    if(restore)return {mac,resetFailed}
    return {original:port,known,mac,version:bundle.version,first:!device,resetFailed}
  }catch(error){
    if(restore&&writing)throw Error('恢复未完成。请按「刷机救援」进入下载模式，重新恢复同一份备份。'+error.message)
    // Before writing it is safe to reboot the untouched original application.
    if(!writing&&mac&&(!device||mac.toLowerCase()===device.mac.toLowerCase()))
      await restartS3(loader).catch(()=>{})
    throw error
  }finally{await transport.disconnect().catch(()=>{})}
}
