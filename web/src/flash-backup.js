import {md5} from '@noble/hashes/legacy'
import {bytesToHex} from '@noble/hashes/utils'
import {hash} from './packages.js'

const size=16*1024*1024, region=1024*1024, packet=1024
const md5hex=bytes=>bytesToHex(md5(bytes))

// Match tools/backup-device.py. The stock readFlash queues up to 1024 packets,
// repeatedly copies the growing buffer and leaves the stub's final MD5 unread.
// Acknowledge one packet at a time and verify each region before continuing.
export async function readFlashImage(loader,progress){
  if(!loader.IS_STUB)throw Error('无法启动闪存读取程序')
  const bytes=new Uint8Array(size)
  const request=new DataView(new ArrayBuffer(16)),ack=new DataView(new ArrayBuffer(4))
  request.setUint32(4,region,true)
  request.setUint32(8,packet,true)
  request.setUint32(12,1,true)
  const transport=loader.transport
  for(let start=0;start<size;start+=region){
    request.setUint32(0,start,true)
    const status=await loader.checkCommand('read flash',loader.ESP_READ_FLASH,new Uint8Array(request.buffer))
    if(status!==0)throw Error('开发板拒绝读取闪存')
    for(let offset=0;offset<region;offset+=packet){
      const part=await transport.read(10000)
      if(part?.length!==packet)throw Error('闪存数据不完整')
      bytes.set(part,start+offset)
      ack.setUint32(0,offset+packet,true)
      await transport.write(new Uint8Array(ack.buffer))
      if((offset+packet)%65536===0)progress(start+offset+packet,size)
    }
    const digest=await transport.read(10000)
    if(digest?.length!==16||bytesToHex(digest)!==md5hex(bytes.subarray(start,start+region)))
      throw Error('闪存分段校验失败')
  }
  if(await loader.flashMd5sum(0,size)!==md5hex(bytes))throw Error('整片闪存校验失败')
  return bytes
}

// Keep the small index separate so opening the assistant never loads 16 MiB
// per backup. Commit the metadata and image in a single transaction.
export function backupTransaction(database,mode,action){
  return new Promise((resolve,reject)=>{
    const open=indexedDB.open(database,1)
    open.onupgradeneeded=()=>{
      open.result.createObjectStore('catalog')
      open.result.createObjectStore('images')
    }
    open.onerror=()=>reject(open.error)
    open.onsuccess=()=>{
      const db=open.result
      let tx
      try{
        tx=db.transaction(['catalog','images'],mode,{durability:'strict'})
        tx.onabort=()=>reject(tx.error||Error('备份存储已中断'))
        const request=action(tx.objectStore('catalog'),tx.objectStore('images'))
        tx.oncomplete=()=>resolve(request.result)
      }catch(e){reject(e);tx?.abort()}
      finally{db.close()}
    }
  })
}
const transaction=(...args)=>backupTransaction('tamapi3-flash-backups',...args)
export async function listBackups(){
  const entries=await transaction('readonly',catalog=>catalog.getAll())
  return entries.sort((a,b)=>b.created-a.created)
}
export function deleteBackup(id){
  return transaction('readwrite',(catalog,images)=>{
    images.delete(id)
    return catalog.delete(id)
  })
}
function matches(bytes,entry){
  return bytes instanceof Uint8Array && bytes.length===size && hash(bytes)===entry.sha256
}
export async function loadBackup(entry){
  const bytes=await transaction('readonly',(_,images)=>images.get(entry.id))
  if(!matches(bytes,entry))throw Error('备份已丢失或校验失败，请使用之前下载的文件')
  return bytes
}

export async function backupFlash(loader,mac,progress,download,reason='install'){
  let bytes
  try{
    progress(5,'正在备份开发板，请保持 USB 连接')
    bytes=await readFlashImage(loader,(done,total)=>{
      progress(5+Math.floor(48*done/total),done===total?'正在校验完整备份':
        '正在备份开发板 · '+(done/1048576).toFixed(1)+' / 16 MiB')
    })
  }catch(e){
    throw Error('备份失败，未写入固件。'+e.message+'。请检查 USB 连接后重试。')
  }
  const sha256=hash(bytes),created=Date.now()
  const key=mac.toLowerCase().replaceAll(':','')
  const stamp=new Date(created).toISOString().slice(0,19).replaceAll(':','-')
  const name='TamaPi3-flash-'+key+'-'+stamp+'Z-'+sha256+'.bin'
  const entry={id:key+'-'+sha256,mac,created,name,sha256,reason}
  progress(54,'正在保存并核对浏览器中的备份')
  try{
    await transaction('readwrite',(catalog,images)=>{
      images.put(bytes,entry.id)
      // Verify the structured clone before committing either store. Aborting
      // rolls back a bad replacement even when this device was backed up before.
      const read=images.get(entry.id)
      read.onsuccess=()=>{
        if(!matches(read.result,entry))images.transaction.abort()
      }
      return catalog.put(entry,entry.id)
    })
  }catch(e){
    // The verified in-memory copy is still worth downloading on a full disk.
    try{await download(name,bytes)}
    catch{throw Error('浏览器保存和下载均失败，未写入固件。请检查存储空间和下载设置。')}
    throw Error('浏览器未能保存或校验备份，已请求下载文件，未写入固件。请允许站点存储或释放空间后重试。')
  }
  try{await download(name,bytes)}
  catch{throw Error('未能开始下载，未写入固件。请在「首次安装备份」中重新下载。')}
  return entry
}
