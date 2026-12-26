import test from 'node:test'
import assert from 'node:assert/strict'
import {existsSync,readFileSync} from 'node:fs'
import {identify,models,packageGame,hash} from '../src/packages.js'
import {inspectModule} from '../src/experimental-elf.js'
import {checkDestination,installGame} from '../src/usb-install.js'
import references from '../src/references.json' with {type:'json'}

const disk=id=>{
  const key=id.slice(0,16)+'/'
  const current=(process.env.TP_NATIVE||'../build/experiments/web-installer/current')+'/'+key
  return existsSync(current)?current:'../sd/games/'+key
}
const read=path=>new Uint8Array(readFileSync(path))
for(const [id,[name,profile,reset]] of Object.entries(models)){
  test('unfamiliar dump retains profile but never inherits approval · '+name,
    {skip:!existsSync(disk(id)+'rom.dat')},()=>{
      const rom=read(disk(id)+'rom.dat')
      assert.equal(identify(rom).experimental,undefined)
      rom[rom.length-1]^=1
      const other=identify(rom)
      assert.ok(other.experimental)
      assert.equal(other.profile,profile)
      assert.equal(other.reset,reset)
      assert.notEqual(other.id,id)
      assert.ok(!models[other.id])
      const table=rom.length===8388608?0x400000:rom.length===655360?0x3ffc:0
      rom[table]^=1
      assert.throws(()=>identify(rom))
    })
}
for(const [file,reset] of [['fw_id2_v050_2011-01-14.bin',0x24ca8fe],['fw_id2_v053_2012-04-30_english.bin',0x24caa72]]){
  test('old dump uses actual reset vector · '+file,{skip:!existsSync('../roms/'+file)},()=>{
    const rom=read('../roms/'+file),model=identify(rom)
    assert.ok(model.experimental)
    assert.equal(model.profile,'idl')
    assert.equal(model.reset,reset)
    for(const at of [reset-0x2000000,0x380000]){
      rom[at]^=1
      assert.throws(()=>identify(rom))
      rom[at]^=1
    }
    rom.fill(0,0x400004,0x400200)
    assert.throws(()=>identify(rom))
  })
}
test('unrecognized blank data and random modules fail closed',()=>{
  for(const size of [0,655360,4194304,8388608])assert.throws(()=>identify(new Uint8Array(size)))
  assert.throws(()=>inspectModule(new Uint8Array(4096)))
})
const known=Object.keys(models).find(id=>models[id][1]==='tama-go')
test('experimental transfer requires a matching report, correct original ELF and a compatible launcher',
  {skip:!existsSync(disk(known)+'game.app.elf')},async()=>{
    const rom=read(disk(known)+'rom.dat'),elf=read(disk(known)+'game.app.elf')
    rom[rom.length-1]^=1
    const {id}=identify(rom)
    const frame=new Uint8Array(32768)
    frame[0]=1
    const probe={format:1,frame_sha256:hash(frame),module_sha256:hash(elf)}
    assert.throws(()=>packageGame(rom,elf,[],frame,probe),/不一致/)
    // Exercise package binding with a synthetic tag. Real recompilation is
    // covered separately in experimental-browser.mjs.
    const start=Buffer.from(elf).indexOf('TPGO-INT')
    assert.ok(start>0)
    elf.set(Buffer.from(id,'hex'),start+8)
    probe.module_sha256=hash(elf)
    assert.throws(()=>packageGame(rom,elf,[],frame))
    assert.throws(()=>packageGame(rom,elf,[],frame,{...probe,frame_sha256:known}))
    const game={id,...packageGame(rom,elf,[],frame,probe)}
    const m=JSON.parse(new TextDecoder().decode(game.usb['manifest.json']))
    assert.equal(m.format,3)
    assert.equal(m.release_validated,false)
    assert.equal(m.module_memory_bytes,references[known].memory)
    assert.equal(m.experimental.frame_sha256,probe.frame_sha256)
    const old={sd_ready:true,games:[],capabilities:['uploadz','boot-frame']}
  assert.throws(()=>checkDestination(old,id),/安装实验版游戏需要先在「刷固件」中更新启动器/)
    assert.equal(checkDestination(old,known),false)
    old.capabilities.push('experimental-rom-v1')
    assert.equal(checkDestination(old,id),false)
    game.usb['boot.rgb'][120]^=1
    await assert.rejects(installGame({},old,game),/校验/)
    elf[52]^=1
    assert.throws(()=>packageGame(rom,elf,[],frame,probe),/不一致/)
  })
