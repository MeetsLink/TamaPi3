import assert from 'node:assert/strict'
import {test} from 'node:test'
import {boardFilter,candidate,waitForBoot} from '../src/reconnect.js'

const port=()=>({getInfo:()=>boardFilter})
const original=port(),neighbor=port(),replacement=port()
const known=new Set([original,neighbor])
const other={getInfo:()=>({...boardFilter,usbProductId:2})}
const target={original,known}
test('only the original or a single new matching authorized port is eligible',()=>{
  assert.equal(candidate(original,known,new Set([neighbor,original])),original)
  assert.equal(candidate(original,known,new Set([neighbor,other])),null)
  assert.equal(candidate(original,known,new Set([neighbor,other,replacement])),replacement)
  assert.equal(candidate(original,known,new Set([replacement,port()])),null)
  assert.equal(candidate(original,null,new Set([replacement])),null)
})
test('reconnect waits for re-enumeration and tolerates transient open failures',async()=>{
  let polls=0,probes=0
  const serial={getPorts:async()=>++polls<3?[]:[neighbor,replacement]}
  const result=await waitForBoot(target,serial,async p=>{
    assert.equal(p,replacement)
    if(!probes++)throw Error('not ready')
    return {device:{},port:p}
  },()=>false,2000,1)
  assert.equal(result.port,replacement)
  assert.equal(probes,2)
})
test('timeout and cancellation do not prompt or touch other connected boards',async()=>{
  const serial={getPorts:async()=>[neighbor],requestPort:()=>assert.fail('permission dialog')}
  assert.equal(await waitForBoot(target,serial,assert.fail,()=>false,4,1),undefined)
  assert.equal(await waitForBoot(target,serial,assert.fail,()=>true,1000,1),undefined)
})
