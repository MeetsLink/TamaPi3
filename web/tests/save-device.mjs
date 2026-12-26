import assert from 'node:assert/strict'
import {BOARD,crc32} from '../src/firmware.js'
import {hash} from '../src/packages.js'

export const id='a'.repeat(64)
export function slot(n){
  const data=new Uint8Array(3400+n),v=new DataView(data.buffer)
  v.setUint32(0,0x54414d41,true)
  v.setUint32(4,4,true)
  data.set(new TextEncoder().encode(id),8)
  v.setBigUint64(72,BigInt(2+n),true)
  v.setUint32(80,data.length-92,true)
  data.fill(n+42,92)
  v.setUint32(84,crc32(data.subarray(92)),true)
  v.setUint32(88,1,true)
  return data
}
const crc=d=>crc32(d).toString(16).padStart(8,'0')
const rows=d=>Buffer.from(d).toString('hex').match(/.{1,512}/g)
export function mockSaves(){
  const game={identity:id,name:'iD L 15 周年版',index:0,active:false,has_save:true,wrapped:false}
  const device={mac:'board',product:'TamaPi3',board:BOARD,module_abi:1,protocol:2,partition_layout:1,version:'0.3.28',
    sd_ready:true,flash_bytes:16777216,sd_free_bytes:10000000,capabilities:['save-manager-v1','preview-rgb565'],games:[game]}
  const pixels=new Uint8Array(32768).fill(0x9f)
  let source=[slot(0),slot(1)],staged=[],upload,pending=[]
  const log=[]
  const io={
    device,game,log,source:()=>source,
    async command(cmd,prefix){
      log.push(cmd)
      const part=+cmd.split(' ')[2]
      function dispatch(){
        if(cmd==='INFO')return 'INFO '+JSON.stringify(device)
        if(cmd==='LIST')return 'LIST '+JSON.stringify({games:[game]})
        if(cmd==='PREVIEW '+id){pending=[...rows(pixels),'END-PREVIEW '+crc(pixels)];return cmd+' save'}
        if(cmd==='SAVES BEGIN '+id){staged=[];return 'SAVES READY '+id}
        if(cmd==='SAVES END')return 'SAVES CLOSED'
        if(cmd.startsWith('SAVES GET ')){
          const data=source[part]
          if(!data)return 'SAVEFILE '+part+' none'
          pending=[...rows(data),'END-SAVEFILE '+(io.corrupt?'deadbeef':crc(data))]
          return 'SAVEFILE '+part+' '+data.length
        }
        if(cmd==='SAVES WRAP'){game.wrapped=true;return 'SAVES WRAPPED'}
        if(cmd.startsWith('SAVES RESET ')){
          source=[];game.has_save=false;game.wrapped=cmd.endsWith('GIFT')
          return 'SAVES RESET'
        }
        if(cmd.startsWith('SAVES PUT ')){
          const p=cmd.split(' ')
          upload={part,data:new Uint8Array(+p[3]),offset:0,sha:p[4]}
          return 'UPLOAD READY'
        }
        if(cmd==='SAVES RESTORE 3'){
          assert.deepEqual(staged,[slot(0),slot(1)])
          source=staged;game.has_save=true;game.wrapped=false
          return 'SAVES RESTORED'
        }
        throw Error('Unknown serial command '+cmd)
      }
      const response=dispatch()
      assert.ok(response.startsWith(prefix))
      return response
    },
    async write(data){
      const header=new DataView(data.buffer,data.byteOffset)
      assert.equal(header.getUint32(0,true),upload.offset)
      assert.equal(header.getUint32(4,true),data.length-12)
      assert.equal(header.getUint32(8,true),crc32(data.subarray(12)))
      upload.data.set(data.subarray(12),upload.offset)
      upload.offset+=data.length-12
      pending=['ACK '+upload.offset]
      if(upload.offset===upload.data.length){
        assert.equal(hash(upload.data),upload.sha)
        staged[upload.part]=upload.data
        upload=null
        pending.push('UPLOAD SAVED')
      }
    },
    async line(){return pending.shift()},
    async expect(){return pending.shift()},
    async exchange(data){
      const first=upload?(await io.write(new Uint8Array(data)),[]):[await io.command(Buffer.from(data).toString().trim(),'')]
      const response=[...first,...pending].join('\r\n')+'\r\n'
      pending=[]
      return response
    }
  }
  return io
}
