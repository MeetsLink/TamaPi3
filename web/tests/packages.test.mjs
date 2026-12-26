import {releaseVersion,versionLabel} from '../src/version.js'
import test from 'node:test'
import assert from 'node:assert/strict'
import fs from 'node:fs'
import {unzipSync} from 'fflate'
import {hash,models,pageIndex,packageGame,catalog,identify} from '../src/packages.js'
import references from '../src/references.json' with {type:'json'}
import {compareVersions,compatibleTable,validateBundle} from '../src/firmware.js'
import {resolution} from '../src/lto.js'

test('public version does not change update order or mask future releases',()=>{
  assert.equal(releaseVersion('1.0.3'),'1.0')
  assert.equal(versionLabel('1.0.3'),'1.0')
  for(const old of ['0.3.30','1.0.0','1.0.1','1.0.2']){
    assert.equal(versionLabel(old),'内测版')
    assert.equal(compareVersions('1.0.3',old),1)
    assert.equal(compareVersions(old,'1.0.3'),-1)
  }
  assert.equal(versionLabel('1.0.4'),'1.0.4')
  assert.equal(compareVersions('1.0','1.0.3'),null)
})

test('only a known newer launcher version is an update',()=>{
  assert.equal(compareVersions('0.3.20','0.3.9'),1)
  assert.equal(compareVersions('0.3.20','0.3.20'),0)
  assert.equal(compareVersions('0.3.20','0.3.21'),-1)
  assert.equal(compareVersions('0.10.0','0.9.99'),1)
  assert.equal(compareVersions('1.0.0','0.99.99'),1)
  for(const invalid of [undefined,null,'','0.3','0.3.21-beta','0.x.3',10]){
    assert.equal(compareVersions(invalid,'0.3.20'),null)
    assert.equal(compareVersions('0.3.20',invalid),null)
  }
})

test('Reject unrecognized inputs and non-LTO objects',()=>{
  assert.throws(()=>identify(new Uint8Array(655360)))
  assert.throws(()=>resolution({'x.o':new Uint8Array(80)}))
  assert.throws(()=>catalog([{name:'bad',data:new Uint8Array(64)}]))
})
test('Validate firmware images before touching USB',()=>{
  const data=fs.readFileSync('public/release/launcher.tpfw')
  const index=JSON.parse(fs.readFileSync('public/release/index.json'))
  const checked=validateBundle(data,index.sha256)
  assert.equal(checked.version,index.version)
  assert.deepEqual(checked.images.map(x=>x.address),[0,32768,57344,65536])
  const partition=checked.images[1].data
  assert.ok(compatibleTable(partition,'99030e76e31cae798becd010bec68ebc'))
  assert.ok(compatibleTable(partition,'873deb6c9fdd85d50c8b96c20de8f597'))
  assert.ok(!compatibleTable(partition,'0'.repeat(32)))
  partition[70]^=1
  assert.ok(!compatibleTable(partition,'873deb6c9fdd85d50c8b96c20de8f597'))
  data[0]^=1
  assert.throws(()=>validateBundle(data,index.sha256))
})
for(const [id,ref] of Object.entries(references)){
  const prefix=id.slice(0,16)
  const newer='../build/experiments/web-installer/current/'+prefix+'/'
  const dir=process.env.TP_NATIVE?process.env.TP_NATIVE+'/'+prefix+'/':fs.existsSync(newer)?newer:'../sd/games/'+prefix+'/'
  test('Package bytes · '+ref.name,{skip:!fs.existsSync(dir+'game.app.elf')},()=>{
    const read=name=>new Uint8Array(fs.readFileSync(dir+name))
    const rom=read('rom.dat'),elf=read('game.app.elf')
    assert.equal(identify(rom).id,id)
    assert.equal(hash(elf),ref.elf)
    assert.deepEqual(pageIndex(rom),read('rom.dat.pages'))
    assert.deepEqual(pageIndex(elf),read('game.app.elf.pages'))
    const figures='../roms/tama_go/figures rom/'
    const chips=models[id][1]!=='tama-go'?[]:fs.readdirSync(figures).filter(n=>/\.(bin|rom)$/i.test(n)).map(name=>({name,data:fs.readFileSync(figures+name)}))
    const {phone,sd,usb}=packageGame(rom,elf,chips)
    const files=unzipSync(sd)
    assert.equal(new TextDecoder().decode(phone.slice(0,4)),'TPG1')
    const view=new DataView(phone.buffer,phone.byteOffset,phone.byteLength)
    let offset=28
    const order=['manifest.json','rom.dat','rom.dat.pages','game.app.elf','game.app.elf.pages','figures.dat']
    for(const [i,name] of order.entries()){
      const len=view.getUint32(4+i*4,true)
      if(!len){assert.equal(name,'figures.dat');continue}
      const expected=read(name)
      assert.equal(hash(files['games/'+prefix+'/'+name]),hash(expected),name)
      assert.equal(hash(phone.subarray(offset,offset+len)),hash(expected),name)
      assert.equal(hash(usb[name]),hash(expected),name)
      assert.equal(usb[name].buffer,phone.buffer)
      offset+=len
    }
    assert.equal(offset,phone.length)
    elf[100]^=1
    assert.throws(()=>packageGame(rom,elf,chips),/禁止导出/)
  })
}
