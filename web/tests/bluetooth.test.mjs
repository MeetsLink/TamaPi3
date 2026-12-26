import assert from 'node:assert/strict'
import test from 'node:test'
import {BluetoothPort,serviceId,streamId} from '../src/bluetooth.js'
import {serial} from '../src/firmware.js'

import {mockLink} from './ble-peer.mjs'
import {channelKeys} from '../src/ble-channel.js'

function fake(hello=[2,20]){
  const device=new EventTarget(),stream=new EventTarget(),blocks=[]
  let losses=0
  const port=new BluetoothPort(device,()=>{losses++})
  device.gatt={
    async connect(){this.connected=true;return this},
    async getPrimaryService(id){assert.equal(id,serviceId);return this},
    async getCharacteristic(id){assert.equal(id,streamId);return stream},
    disconnect(){this.connected=false;device.dispatchEvent(new Event('gattserverdisconnected'))}
  }
  stream.properties={writeWithoutResponse:false}
  let approve
  mockLink(stream,channelKeys,()=>{},20,(number,accept)=>{approve=async code=>{
    assert.equal(code,number)
    await accept()
  }})
  stream.readValue=async()=>new DataView(Uint8Array.from(hello).buffer)
  async function pair(){
    await port.pair(code=>approve(code))
    const send=stream.writeValueWithResponse
    stream.writeValueWithResponse=async bytes=>{blocks.push(bytes.slice());await send(bytes)}
  }
  return {pair,port,device,stream,blocks,losses:()=>losses}
}

test('BLE rejects unknown protocol and out-of-range MTU',async()=>{
  for(const hello of [[1,20],[2,1],[2,183],[]]){
    const {port}=fake(hello)
    await assert.rejects(port.pair(),/协议/)
    port.disconnect()
  }
})
test('BLE response writes split at ATT payload and require exclusive access',async()=>{
  const {port,pair,blocks,losses}=fake()
  await pair()
  await serial(port,async io=>{
    await assert.rejects(serial(port,async()=>{}),/正在使用/)
    await io.write(Uint8Array.from({length:41},(_,i)=>i))
  })
  assert.deepEqual(blocks.map(b=>b.length),[20,20,19])
  assert.equal(blocks[0][0],41)
  port.disconnect()
  assert.equal(losses(),0)
})
test('BLE disconnect during upload stops all remaining fragments and never replays data',async()=>{
  const {port,pair,device,stream,losses}=fake()
  await pair()
  let writes=0
  stream.writeValueWithResponse=async()=>{if(++writes===2)device.gatt.disconnect()}
  await assert.rejects(serial(port,io=>io.write(new Uint8Array(1036))),/断开/)
  assert.equal(writes,2)
  assert.equal(losses(),1)
  await assert.rejects(port.open(),/断开/)
})
test('BLE timed out response cannot be consumed in a new session',async()=>{
  const {port,pair,losses,device}=fake()
  await pair()
  await assert.rejects(serial(port,io=>io.command('LIST','LIST ',30)),/超时|断开/)
  assert.equal(losses(),1)
  assert.equal(device.gatt.connected,false)
})
test('BLE rejects damaged or repeated records and mismatched sessions',async()=>{
  const generate=()=>crypto.subtle.generateKey({name:'ECDH',namedCurve:'P-256'},false,['deriveBits'])
  const a=await generate(),b=await generate(),c=await generate()
  const pub=async k=>new Uint8Array(await crypto.subtle.exportKey('raw',k.publicKey))
  const client=await channelKeys(a,await pub(b),await pub(a))
  const board=await channelKeys(b,await pub(a),await pub(b),true)
  const other=await channelKeys(c,await pub(a),await pub(c),true)
  const bytes=new Uint8Array([1,2,3])
  const frame=await client.seal(bytes)
  await assert.rejects(other.open(frame))
  assert.deepEqual(await board.open(frame),bytes)
  await assert.rejects(board.open(frame))
  const damaged=await board.seal(bytes)
  damaged[3]^=1
  await assert.rejects(client.open(damaged))
})
