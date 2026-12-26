import test from 'node:test'
import assert from 'node:assert/strict'
import {crc32,inflateSync} from 'node:zlib'
import {createHash,randomBytes} from 'node:crypto'
import {BOARD,inspect} from '../src/firmware.js'
import {installGame} from '../src/usb-install.js'
import {models,bootCache} from '../src/packages.js'

const digest=bytes=>createHash('sha256').update(bytes).digest('hex')
const id=Object.keys(models).find(k=>models[k][1]==='tama-go')
const dir='games/'+id.slice(0,16)+'/'
const usb={'rom.dat':randomBytes(3100),'rom.dat.pages':randomBytes(80),
  'game.app.elf':Buffer.alloc(13000,12),'game.app.elf.pages':randomBytes(80),'figures.dat':randomBytes(1200)}
const files=Object.fromEntries(Object.entries(usb).map(([name,data])=>[name,{sha256:digest(data),size:data.length}]))
usb['manifest.json']=Buffer.from(JSON.stringify({rom_sha256:id,files}))
const game={id,usb,name:'Tama-Go'}
const installed=()=>new Map(Object.entries(usb).map(([name,data])=>[dir+name,data]))

// Simulate the firmware at the serial byte boundary, using Node zlib as an independent decoder.
function board(disk=new Map(),fault=''){
  const config={protocol:2,product:'TamaPi3',board:BOARD,module_abi:1,flash_bytes:16777216,partition_layout:1,
    mac:'test',sd_ready:true,sd_free_bytes:100000000,capabilities:['uploadz']}
  let rx,incoming,maintenance=false,closed=false
  const commands=[],writes=[]
  function send(s){
    const data=Buffer.from(s+'\r\n')
    rx.enqueue(data.subarray(0,2))
    rx.enqueue(data.subarray(2))
  }
  function onWrite(input){
    const bytes=Buffer.from(input)
    if(incoming){
      const {path,size,sha,body,compressed}=incoming
      const offset=bytes.readUInt32LE(0),part=bytes.subarray(12)
      assert.equal(offset,incoming.received)
      assert.equal(bytes.readUInt32LE(4),part.length)
      assert.ok(part.length>0&&part.length<=1024)
      assert.equal(bytes.readUInt32LE(8),crc32(part))
      part.copy(body,offset)
      incoming.received+=part.length
      if(fault==='ack')return send('ACK 1234567')
      if(fault==='disconnect')return rx.close()
      send('ACK '+incoming.received)
      if(incoming.received===body.length){
        const raw=compressed?inflateSync(body):body
        assert.equal(raw.length,size)
        assert.equal(digest(raw),sha)
        incoming=null
        if(fault==='write')return send('ERROR upload failed')
        disk.set(path,fault==='hash'?Buffer.from('bad'):raw)
        writes.push(path)
        send('UPLOAD SAVED')
      }
      return
    }
    const cmd=bytes.toString().trim()
    commands.push(cmd)
    const [op,path,...args]=cmd.split(' ')
    if(op==='INFO')return send('INFO '+JSON.stringify(config))
    if(op==='LIST'){
      const games=disk.has(dir+'manifest.json')&&fault!=='rescan'?[{identity:id,module_bytes:usb['game.app.elf'].length}]:[]
      return send('LIST '+JSON.stringify({games}))
    }
    if(cmd==='INSTALL BEGIN'){
      if(fault==='save')return send('ERROR save failed')
      maintenance=true
      return send('INSTALL READY')
    }
    if(cmd==='INSTALL END'){
      assert.ok(maintenance)
      maintenance=false
      return send('INSTALLED 1')
    }
    assert.ok((path.startsWith(dir)&&Object.hasOwn(usb,path.slice(dir.length)))||
      (path===dir+'boot.rgb'&&config.capabilities.includes('boot-frame')))
    if(op==='HASH'){
      const data=disk.get(path)
      return send(data?'HASH '+data.length+' '+digest(data):'HASH MISSING')
    }
    assert.ok(maintenance&&['UPLOAD','UPLOADZ'].includes(op))
    const compressed=op==='UPLOADZ'
    incoming={path,compressed,received:0,size:Number(args[0]),sha:args.at(-1),body:Buffer.alloc(Number(args.at(-2)))}
    send('UPLOAD READY')
  }
  const port={
    async open(){
      port.readable=new ReadableStream({start(controller){rx=controller}})
      port.writable=new WritableStream({write:onWrite})
    },
    async setSignals(){},
    async close(){closed=true}
  }
  async function install(confirm=()=>true,prepared=game){
    let result,prev=0
    try{
      await inspect(port,async(current,io)=>{
        result=await installGame(io,current,prepared,confirm,value=>{assert.ok(value>=prev);prev=value})
      })
      return result
    }finally{
      assert.ok(closed&&!port.readable.locked&&!port.writable.locked)
    }
  }
  return {config,commands,disk,writes,install}
}

test('Optional boot cache is checked, written before the manifest and skipped on legacy boards',async()=>{
  const pic=bootCache(id,randomBytes(128*128*2))
  const prepared={id,usb:{...usb,'boot.rgb':pic}}
  const current=board(),legacy=board()
  current.config.capabilities.push('boot-frame')
  await current.install(undefined,prepared)
  assert.deepEqual(current.writes.slice(-2),[dir+'boot.rgb',dir+'manifest.json'])
  assert.deepEqual(current.disk.get(dir+'boot.rgb'),Buffer.from(pic))
  await legacy.install(undefined,prepared)
  assert.deepEqual(legacy.disk,installed())
  pic[200]^=1
  const bad=board()
  bad.config.capabilities.push('boot-frame')
  await assert.rejects(bad.install(undefined,prepared),/开机画面/)
  assert.equal(bad.writes.length,0)
})
test('USB new install, both codecs, manifest last, read back the entire package',async()=>{
  const b=board()
  const result=await b.install(({existing,count})=>!existing&&count===6)
  assert.equal(result.games[0].identity,id)
  assert.deepEqual(b.disk,installed())
  assert.equal(b.writes.at(-1),dir+'manifest.json')
  assert.ok(b.commands.some(s=>s.startsWith('UPLOADZ ')))
  assert.ok(b.commands.some(s=>s.startsWith('UPLOAD ')))
  assert.deepEqual(b.commands.slice(-3),['INSTALL END','INFO','LIST'])
})
test('USB only transfers changed files and leaves saves alone',async()=>{
  const b=board(installed())
  b.disk.set(dir+'game.app.elf',Buffer.from('old'))
  b.disk.set(dir+'manifest.json',Buffer.from('old'))
  b.disk.set('saves/'+id+'/session-0.dat',Buffer.from('keep'))
  await b.install(({existing,count})=>existing&&count===2)
  assert.deepEqual(b.writes,[dir+'game.app.elf',dir+'manifest.json'])
  assert.equal(b.disk.get('saves/'+id+'/session-0.dat').toString(),'keep')
})
test('USB cancellation on identical content does not enter maintenance',async()=>{
  const b=board(installed())
  assert.equal(await b.install(({same})=>!same),null)
  assert.ok(!b.commands.includes('INSTALL BEGIN'))
})
test('USB stops before writing if a conflicting package occupies the directory',async()=>{
  const b=board(installed(),'rescan')
  b.disk.set(dir+'rom.dat',Buffer.from('different ROM'))
  await assert.rejects(b.install(),/目录中已有其他游戏/)
  assert.ok(!b.commands.includes('INSTALL BEGIN'))
})
test('USB interruption leaves the previous manifest and saves intact, then skips completed files on retry',async()=>{
  const disk=installed()
  const save='saves/'+id+'/session-1.dat'
  disk.set(save,Buffer.from('prior session'))
  disk.set(dir+'game.app.elf',Buffer.from('prior ELF'))
  disk.set(dir+'manifest.json',Buffer.from('prior manifest'))
  const first=board(disk,'disconnect')
  await assert.rejects(first.install(),/断开/)
  assert.equal(disk.get(dir+'manifest.json').toString(),'prior manifest')
  const next=board(disk)
  await next.install()
  assert.deepEqual(next.writes,[dir+'game.app.elf',dir+'manifest.json'])
  assert.equal(disk.get(save).toString(),'prior session')
})
test('USB incompatible launcher, missing card and low space prevent writes',async()=>{
  for(const config of [{capabilities:[]},{sd_ready:false},{sd_free_bytes:50}]){
    const b=board()
    Object.assign(b.config,config)
    await assert.rejects(b.install(),/SD 卡|启动器/)
    assert.ok(!b.commands.includes('INSTALL BEGIN'))
  }
})
test('USB abort on save failure, incorrect ACK, disconnect, write error, hash mismatch or failed rescan',async()=>{
  for(const [fault,message] of [['save',/保存失败/],['ack',/传输位置/],['disconnect',/断开/],['write',/upload failed/],['hash',/校验失败/],['rescan',/确认新安装/]]){
    const b=board(new Map(),fault)
    await assert.rejects(b.install(),message)
    assert.equal(b.commands.includes('INSTALL END'),['write','hash','rescan'].includes(fault))
    if(fault!=='rescan')assert.ok(!b.disk.has(dir+'manifest.json'))
    if(fault==='hash'){
      const retry=board(b.disk)
      await retry.install()
      assert.deepEqual(retry.disk,installed())
    }
  }
})
