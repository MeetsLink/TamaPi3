import {test} from 'node:test'
import assert from 'node:assert/strict'
import {zipSync} from 'fflate'
import {mockSaves,id,slot} from './save-device.mjs'
import {packSave,unpackSave,manageSave} from '../src/saves.js'

const run=(io,action,preserve=async()=>{},archive)=>manageSave(io,io.device,{id,action,archive,mac:'board'},preserve,()=>{})
test('save archive restores exact slot bytes, rejects damaged, duplicate-path and cross-game files',()=>{
  const data=packSave(id,[slot(0),slot(1)])
  assert.deepEqual(unpackSave(id,data).slice(0,2),[slot(0),slot(1)])
  assert.throws(()=>unpackSave('b'.repeat(64),data))
  assert.throws(()=>unpackSave(id,zipSync({'../session-0.dat':slot(0)})))
  const bad=slot(0);bad[111]^=1
  assert.throws(()=>packSave(id,[bad]))
  assert.throws(()=>packSave(id,[slot(1)]))
  assert.throws(()=>packSave(id,[]))
  assert.throws(()=>unpackSave(id,zipSync({['saves/'+id+'/session-0.dat']:slot(0),extra:slot(1)})))
})
test('backup before reset, ZIP restore, wrap without exporting or resetting, optional plain reset',async()=>{
  const io=mockSaves()
  let zip
  await run(io,'wrap')
  assert.deepEqual(io.source(),[slot(0),slot(1)])
  assert.ok(!io.log.some(c=>c.startsWith('SAVES GET')))
  await run(io,'gift',async(g,m,data)=>{
    assert.ok(!io.log.includes('SAVES RESET GIFT'))
    zip=data
  })
  assert.equal(io.game.has_save,false)
  assert.equal(io.game.wrapped,true)
  await run(io,'restore',()=>assert.fail('no previous progress'),zip)
  assert.equal(io.game.has_save,true)
  assert.equal(io.game.wrapped,false)
  await run(io,'reset')
  assert.equal(io.game.wrapped,false)
  assert.equal(io.game.has_save,false)
})
test('incomplete export, unavailable local storage or incompatible device never modify progress',async()=>{
  for(const fault of ['crc','storage','other','legacy','no-card','missing']){
    const io=mockSaves()
    io.corrupt=fault==='crc'
    if(fault==='other')io.device.mac='other'
    if(fault==='legacy')io.device.capabilities=[]
    if(fault==='no-card')io.device.sd_ready=false
    if(fault==='missing')io.device.games=[]
    await assert.rejects(run(io,'gift',async()=>{if(fault==='storage')throw Error('full')}))
    assert.ok(!io.log.includes('SAVES RESET GIFT'))
    if(io.log.length)assert.equal(io.log.at(-1),'SAVES END')
  }
})
test('unconfirmed binary transfer must not send text or commit',async()=>{
  const io=mockSaves()
  io.write=async()=>{throw Error('timeout')}
  await assert.rejects(run(io,'restore',()=>{},packSave(id,[slot(0),slot(1)])))
  assert.match(io.log.at(-1),/^SAVES PUT /)
})
