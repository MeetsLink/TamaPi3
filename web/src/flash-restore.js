import {hash} from './packages.js'
import {bytesToHex} from '@noble/hashes/utils'

const size=16*1024*1024
const invalid=()=>{throw Error('备份缺少有效的 ESP32-S3 引导程序。请检查原始文件。')}

// The S3 bootloader lives at offset zero. The factory partition table need
// not match TamaPi's, so check the image segments, checksum and optional SHA.
function checkBoot(bytes){
  if(bytes[0]!==0xe9||!bytes[1]||bytes[1]>16||bytes[12]!==9||bytes[13]!==0||bytes[23]>1)invalid()
  const view=new DataView(bytes.buffer,bytes.byteOffset,bytes.length)
  let pos=24,xor=0xef
  for(let i=0;i<bytes[1];i++){
    if(pos+8>size)invalid()
    const length=view.getUint32(pos+4,true)
    pos+=8
    if(length>size-pos)invalid()
    const end=pos+length
    while(pos<end)xor^=bytes[pos++]
  }
  const end=(pos|15)+1
  if(bytes[end-1]!==xor)invalid()
  if(bytes[23]===1&&hash(bytes.subarray(0,end))!==bytesToHex(bytes.subarray(end,end+32)))invalid()
}

export function validateImage(bytes,entry){
  if(!(bytes instanceof Uint8Array)||bytes.length!==size)throw Error('请选择首次安装时下载的 16 MiB 整片备份。')
  if(!/^([0-9a-f]{2}:){5}[0-9a-f]{2}$/i.test(entry.mac)||hash(bytes)!==entry.sha256)
    throw Error('设备编号或备份校验失败，未写入。')
  checkBoot(bytes)
  return {...entry,bytes}
}

export async function importImage(file,entries){
  const m=/^TamaPi3-flash-([\da-f]{12})-(\d{4}-\d\d-\d\dT\d\d-\d\d-\d\dZ)(?:-([\da-f]{64}))?(?: \(\d+\))?\.bin$/i.exec(file.name)
  if(!m||file.size!==size)throw Error('请保留下载时的原文件名，选择 TamaPi3-flash- 开头的 16 MiB .bin 备份。')
  const mac=m[1].toLowerCase().match(/../g).join(':')
  const bytes=new Uint8Array(await file.arrayBuffer())
  const known=entries.find(e=>e.name===file.name||e.name.startsWith('TamaPi3-flash-'+m[1]+'-'+m[2]+'.'))
  const sha256=known?.sha256||m[3]?.toLowerCase()
  if(!sha256)throw Error('旧备份没有整片校验值，请在首次安装时使用的浏览器中选择原副本恢复。')
  return validateImage(bytes,{name:file.name,mac,sha256})
}
