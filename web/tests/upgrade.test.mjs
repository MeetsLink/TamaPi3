import assert from 'node:assert/strict'
import {test} from 'node:test'
import {BOARD,backup} from '../src/firmware.js'
import {restartS3,displayLoader} from '../src/upgrade.js'
import screen from '../src/upgrade-lcd.json' with {type:'json'}
import {readFileSync} from 'node:fs'

const mac='12:34:56:78:ab:cd'
test('S3 RTC clear, release boot strap and issue both edges of the reboot pulse',async()=>{
  const events=[]
  await restartS3({chip:{CHIP_NAME:'ESP32-S3'},
    async writeReg(...xyz){events.push(xyz)},
    transport:{async setDTR(b){events.push(['DTR',b])},async setRTS(b){events.push(['RTS',b])}}})
  assert.deepEqual(events,[[0x6000812c,0,1],['DTR',false],['RTS',true],['RTS',false]])
})
test('only display on an identified matching board and pinned stub, before handing off',async()=>{
  const stub=JSON.parse(readFileSync(new URL('../node_modules/esptool-js/lib/targets/stub_flasher/esp32s3.json',import.meta.url)))
  assert.equal(stub.entry,screen.stub)
  const calls=[]
  class Loader{
    chip={CHIP_NAME:'ESP32-S3',readMac:async()=>mac}
    ESP_RAM_BLOCK=2048
    async memBegin(n,blocks,step,address){calls.push(address)}
    async memBlock(data){assert.ok(data.length<=2048);assert.equal(data.length%4,0)}
    async memFinish(entry){calls.push(entry)}
  }
  const Original=displayLoader(Loader,null)
  await new Original().memFinish(stub.entry)
  const Known=displayLoader(Loader,{mac})
  await new Known().memFinish(stub.entry)
  const Other=displayLoader(Loader,{mac:'other'})
  await assert.rejects(new Other().memFinish(stub.entry))
  await assert.rejects(new Known().memFinish(stub.entry+4))
  assert.deepEqual(calls,[stub.entry,0x4037c000,0x3fc98000,screen.entry])
})
test('both upgrade screens share one complete centered 240x240 frame',()=>{
  const source=readFileSync(new URL('../../firmware/main/upgrade_image.h',import.meta.url),'utf8')
  const packed=Buffer.from(screen.data,'base64')
  function words(name){
    const values=source.split(name+'[] = {')[1].split('}')[0].match(/0x[0-9a-f]+/g).map(Number)
    const bytes=Buffer.alloc(values.length*2)
    values.forEach((v,i)=>bytes.writeUInt16LE(v,i*2))
    assert.ok(packed.includes(bytes))
    return values
  }
  const colors=words('upgradeColors'),pixels=[]
  for(const run of words('upgradeRuns')){
    assert.ok((run>>12)<colors.length)
    for(let i=run&4095;i;i--)pixels.push(run>>12)
  }
  assert.equal(pixels.length,240*240)
  for(const [top,end] of [[0,120],[120,152],[166,182],[192,208]]){
    const xs=[]
    for(let i=top*240;i<end*240;i++)if(pixels[i])xs.push(i%240)
    assert.ok(xs.length>0&&Math.min(...xs)>16&&Math.max(...xs)<224)
    assert.ok(Math.abs(Math.min(...xs)+Math.max(...xs)-239)<=4)
  }
})
test('lock before backup even at the game selector, unlock if backup fails',async()=>{
  for(const active of [false,true]){
    const log=[]
    const info={mac,board:BOARD,product:'TamaPi3',flash_bytes:16777216,module_abi:1,
      partition_layout:1,protocol:2,active_identity:active?'a'.repeat(64):'',capabilities:['upgrade-lock'],sd_ready:true}
    let rx
    const port={open(){
      this.readable=new ReadableStream({start(c){rx=c}})
      this.writable=new WritableStream({write(data){
        const cmd=new TextDecoder().decode(data).trim()
        log.push(cmd)
        const answer={'UPDATE BEGIN':'UPDATE READY','UPDATE ABORT':'UPDATE CANCELED',INFO:'INFO '+JSON.stringify(info)}[cmd]||'ERROR read'
        rx.enqueue(new TextEncoder().encode(answer+'\n'))
      }})
    },async setSignals(){},async close(){}}
    const copy=backup(port,{mac},()=>{})
    if(active)await assert.rejects(copy)
    else await copy
    assert.deepEqual(log,['INFO','UPDATE BEGIN','INFO',...(active?['SAVEFILE 0','UPDATE ABORT']:[])])
  }
})
