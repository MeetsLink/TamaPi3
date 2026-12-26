import {channelKeys} from '../src/ble-channel.js'

// Simulate only the peripheral, with a fresh ECDH key for each session.
// The caller feeds plaintext frames to an existing simulated SD card.
export function mockLink(ch,keysFor,exchange,chunk,confirm){
  let pair,commit,pub,keys,raw=[],active=false
  const emit=bytes=>{
    for(let i=0;i<bytes.length;i+=17){
      ch.value=new DataView(bytes.buffer,bytes.byteOffset+i,Math.min(17,bytes.length-i))
      ch.dispatchEvent(new Event('characteristicvaluechanged'))
    }
  }
  async function respond(bytes){
    for(let i=0;i<bytes.length;i+=1036)emit(await keys.seal(bytes.subarray(i,i+1036)))
  }
  ch.readValue=async()=>new DataView(Uint8Array.of(2,chunk).buffer)
  ch.startNotifications=async()=>{
    raw=[];commit=keys=null;active=false
    pair=await crypto.subtle.generateKey({name:'ECDH',namedCurve:'P-256'},false,['deriveBits'])
    pub=new Uint8Array(await crypto.subtle.exportKey('raw',pair.publicKey))
  }
  ch.writeValueWithoutResponse=ch.writeValueWithResponse=async part=>{
    if(part.length>chunk)throw Error('oversized write')
    raw.push(...part)
    const need=!commit?32:!keys?65:raw.length<2?2:raw[0]+256*raw[1]+18
    if(raw.length<need)return
    if(raw.length!==need)throw Error('Invalid framing')
    const frame=Uint8Array.from(raw)
    raw=[]
    if(!commit){
      commit=frame
      emit(pub)
    }else if(!keys){
      const check=new Uint8Array(await crypto.subtle.digest('SHA-256',frame))
      if(check.some((b,i)=>b!==commit[i]))throw Error('Invalid commitment')
      keys=await keysFor(pair,frame,pub,true)
      confirm(keys.number,async()=>{
        active=true
        await respond(new TextEncoder().encode('READY\n'))
      })
    }else{
      if(!active)throw Error('Not confirmed')
      await exchange(await keys.open(frame),respond)
    }
  }
}

export const peerScript='window.attachPeer=(ch,exchange,size,confirm)=>('+mockLink.toString()+')(ch,('+channelKeys.toString()+'),exchange,size,confirm)'
