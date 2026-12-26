import {deflateRawSync} from 'node:zlib'
import {test} from 'node:test'
import assert from 'node:assert/strict'
import {crc32} from '../src/firmware.js'
import {readPreview,rgba565,supportsPreviews} from '../src/previews.js'

const game={identity:'a'.repeat(64),active:true}
const cmd='PREVIEW '+game.identity
const io=(head,row,end)=>{
  let y=0
  return {
    command:async text=>{assert.equal(text,head.startsWith('FRAME ')?'FRAME':cmd);return head},
    line:async()=>y++<128?row:end
  }
}

test('RGB565 data, color order and CRC validation',async()=>{
  assert.equal(supportsPreviews({capabilities:['preview-rgb565']}),true)
  const bytes=Buffer.from('00f8e0071f00ffff'.repeat(128*32),'hex')
  const row=bytes.subarray(0,256).toString('hex')
  const end='END-PREVIEW '+crc32(bytes).toString(16).padStart(8,'0')
  for(const source of ['save','active']){
    const frame=await readPreview(io(cmd+' '+source,row,end),game)
    assert.equal(frame.source,source)
    assert.deepEqual([...frame.pixels.slice(0,16)],[255,0,0,255,0,255,0,255,0,0,255,255,255,255,255,255])
  }
  await assert.rejects(readPreview(io(cmd+' active',row,'END-PREVIEW 00000000'),game),/校验失败/)
  await assert.rejects(readPreview(io(cmd+' save',row.slice(2),end),game),/传输不完整/)
  await assert.rejects(readPreview(io('PREVIEW '+'b'.repeat(64)+' active',row,end),game),/不匹配/)
  await assert.rejects(readPreview(io(''),{identity:game.identity+'\nSAVE'}),/无效/)
  assert.equal(await readPreview(io(cmd+' none'),game),null)
  assert.equal(rgba565(new Uint8Array(32768)),null)
})

test('Older firmware can read active GRAM without switching games',async()=>{
  assert.equal(supportsPreviews({capabilities:['list']}),false)
  assert.equal(await readPreview({}, {...game,active:false},true),null)
  const frame=await readPreview(io('FRAME 128 128 1 1 1','ffe0'.repeat(128),'END-FRAME'),game,true)
  assert.deepEqual([...frame.pixels.slice(-4)],[255,0,0,255])
  assert.equal(await readPreview(io('FRAME 128 128 0 1 0','ffff'.repeat(128),'END-FRAME'),game,true),null)
  await assert.rejects(readPreview(io('FRAME 240 240 1 0 0'),game,true),/屏幕参数/)
})

test('PREVIEWZ preserves RGB565, bounds both lengths and rejects mismatched frames',async()=>{
  const request='PREVIEWZ '+game.identity
  const bytes=Buffer.alloc(32768)
  for(let i=0;i<bytes.length;i++)bytes[i]=((i>>2)^(i>>6))&255
  const encoded=deflateRawSync(bytes,{level:1})
  assert.ok(encoded.length>384&&encoded.length<bytes.length)
  const header=request+' save deflate '+encoded.length
  const crc='END-PREVIEW '+crc32(bytes).toString(16).padStart(8,'0')
  function read(head,payload=encoded,end=crc){
    const rows=payload.toString('base64').match(/.{1,512}/g)
    return readPreview({
      command:async (cmd,prefix)=>{assert.equal(cmd,request);assert.equal(prefix,'PREVIEWZ ');return head},
      line:async()=>rows.shift()??end
    },game,false,true)
  }
  const frame=await read(header)
  assert.equal(frame.source,'save')
  assert.deepEqual(frame.pixels,rgba565(bytes))
  assert.deepEqual((await read(request+' active raw 32768',bytes)).pixels,frame.pixels)
  assert.equal(await read(request+' none'),null)
  await assert.rejects(read(header.replace(game.identity,'b'.repeat(64))),/不匹配/)
  await assert.rejects(read(request+' save deflate 32769'),/长度/)
  await assert.rejects(read(request+' save raw 1'),/长度/)
  await assert.rejects(read(header,encoded.subarray(0,100)),/不完整/)
  await assert.rejects(read(header,encoded,'END-PREVIEW 00000000'),/校验失败/)
  for(const length of [32767,32769,100000]){
    const wrong=deflateRawSync(Buffer.alloc(length))
    await assert.rejects(read(request+' save deflate '+wrong.length,wrong),/长度/)
  }
})

