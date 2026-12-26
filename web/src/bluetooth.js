import {channelKeys} from './ble-channel.js'
// Management v2 shares the launcher's framed transfer protocol. The IR
// emulation services (4910/4912) are deliberately excluded from discovery.
export const serviceId='c8304930-bfe4-4cac-9122-b05127c85fa1'
export const streamId='c8304931-bfe4-4cac-9122-b05127c85fa1'

const lost='蓝牙已断开，请在开发板上重新打开「蓝牙管理」后连接。'
function limited(promise,ms,message){
  let timer
  return Promise.race([promise,new Promise((_,reject)=>{
    timer=setTimeout(()=>reject(Error(message)),ms)
  })]).finally(()=>clearTimeout(timer))
}

// Keep one GATT connection across catalog, conversion and installation.
// Only one serial() transaction owns the notification stream at a time.
export class BluetoothPort {
  bluetooth=true
  constructor(device,disconnected){
    this.device=device
    this.closed=false
    this.lost=()=>{
      if(this.closed)return
      this.disconnect()
      disconnected(this)
    }
    this.raw=[]
    this.buffered=0
    this.notify=event=>{
      if(this.closed)return
      const view=event.target.value
      if(this.buffered+view.byteLength>1024*1024||!view.byteLength){this.lost();return}
      this.raw.push(new Uint8Array(view.buffer,view.byteOffset,view.byteLength).slice())
      this.buffered+=view.byteLength
      this.wake?.()
    }
    device.addEventListener('gattserverdisconnected',this.lost)
  }
  async read(count){
    while(!this.closed&&this.buffered<count)await new Promise(resolve=>{this.wake=resolve})
    this.wake=null
    if(this.closed)throw Error(lost)
    const part=new Uint8Array(count)
    let offset=0
    while(offset<count){
      const chunk=this.raw[0]
      const n=Math.min(chunk.length,count-offset)
      part.set(chunk.subarray(0,n),offset)
      if(n===chunk.length)this.raw.shift()
      else this.raw[0]=chunk.subarray(n)
      offset+=n
    }
    this.buffered-=count
    return part
  }
  async receive(){
    const header=await this.read(2)
    const length=header[0]+256*header[1]
    if(!length||length>1036)throw Error('蓝牙数据长度错误')
    const frame=new Uint8Array(length+18)
    frame.set(header)
    frame.set(await this.read(length+16),2)
    return this.keys.open(frame)
  }
  async pump(){
    while(!this.closed){
      const message=await this.receive()
      if(!this.sink||this.sink.desiredSize<0)throw Error('蓝牙响应顺序错误')
      this.sink.enqueue(message)
    }
  }
  async pair(compare){
    const gatt=await this.device.gatt.connect()
    if(this.closed){gatt.disconnect();throw Error(lost)}
    const service=await gatt.getPrimaryService(serviceId)
    const stream=await service.getCharacteristic(streamId)
    if(this.closed)throw Error(lost)
    this.stream=stream
    const hello=await stream.readValue()
    if(hello.byteLength!==2||hello.getUint8(0)!==2||hello.getUint8(1)<20||hello.getUint8(1)>182)
      throw Error('蓝牙协议版本不兼容，请用 USB 更新启动器。')
    this.chunk=hello.getUint8(1)
    stream.addEventListener('characteristicvaluechanged',this.notify)
    await stream.startNotifications()
    if(this.closed)throw Error(lost)
    const pair=await crypto.subtle.generateKey({name:'ECDH',namedCurve:'P-256'},false,['deriveBits'])
    const pub=new Uint8Array(await crypto.subtle.exportKey('raw',pair.publicKey))
    // Commit first so neither endpoint can choose a key after seeing its peer's key.
    await this.transmit(new Uint8Array(await crypto.subtle.digest('SHA-256',pub)),true)
    const peer=await limited(this.read(65),12000,'未收到开发板的握手响应')
    this.keys=await channelKeys(pair,peer,pub)
    await this.transmit(pub,true)
    compare(this.keys.number)
    const ready=await limited(this.receive(),95000,'等待板上确认超时')
    if(new TextDecoder().decode(ready)!=='READY\n')throw Error('设备确认失败')
    this.pump().catch(()=>this.lost())
  }
  disconnect(){
    if(this.closed)return
    this.closed=true
    this.wake?.()
    this.keys=null
    this.raw=[]
    this.buffered=0
    this.device.removeEventListener('gattserverdisconnected',this.lost)
    this.stream?.removeEventListener('characteristicvaluechanged',this.notify)
    this.sink?.error(Error(lost))
    this.sink=null
    this.device.gatt.disconnect()
  }
  async open(){
    if(this.closed||!this.device.gatt.connected){this.lost();throw Error(lost)}
    if(this.sink)throw Error('蓝牙连接正在使用中')
    this.readable=new ReadableStream({
      start:controller=>{this.sink=controller},cancel:()=>{this.sink=null}
    },new ByteLengthQueuingStrategy({highWaterMark:1024*1024}))
    this.writable=new WritableStream({write:bytes=>this.send(bytes)})
  }
  async send(bytes){
    if(this.closed)throw Error(lost)
    return this.transmit(await this.keys.seal(bytes))
  }
  async transmit(bytes,handshake=false){
    // Each binary block is bounded by the device ACK before the next one
    // starts. Use write commands for throughput, never retry a partial block.
    const ch=this.stream
    const fast=(!handshake||!ch.writeValueWithResponse)&&ch.properties.writeWithoutResponse&&ch.writeValueWithoutResponse
    try{
      for(let i=0;i<bytes.length;i+=this.chunk){
        if(this.closed)throw Error(lost)
        const part=bytes.subarray(i,i+this.chunk)
        await limited(fast?ch.writeValueWithoutResponse(part):ch.writeValueWithResponse(part),12000,lost)
      }
    }catch{
      this.lost()
      throw Error(lost)
    }
  }
  async close(){this.sink=null}
}

export async function selectBluetooth(disconnected,onPairing,onCompare){
  if(!navigator.bluetooth?.requestDevice)throw Error('此浏览器无法使用网页蓝牙。请改用 USB 连接。')
  const device=await navigator.bluetooth.requestDevice({filters:[{services:[serviceId]}]})
  const port=new BluetoothPort(device,disconnected)
  const signal=onPairing()
  const cancel=()=>port.disconnect()
  signal?.addEventListener('abort',cancel,{once:true})
  let comparing=false
  try{
    const work=port.pair(code=>{
      comparing=true
      if(!port.closed)onCompare(code)
    })
    await Promise.race([limited(work,125000,'连接超时'),new Promise((_,reject)=>{
      signal?.addEventListener('abort',()=>reject(Error('已取消')),{once:true})
    })])
    return port
  }catch(e){
    port.disconnect()
    if(signal?.aborted)throw Error('已取消连接')
    if(comparing)throw Error('未完成板上确认。请在开发板上重新进入「蓝牙管理」后重试。')
    throw Error('无法建立蓝牙连接。请确认已通过 USB 更新启动器，并重新打开「蓝牙管理」。')
  }finally{signal?.removeEventListener('abort',cancel)}
}
