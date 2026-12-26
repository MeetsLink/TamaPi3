// Encrypted record layer shared by the browser and the simulated peer.
// All crypto operations use Web Crypto. Keys live for one connection.
export async function channelKeys(pair,peerBytes,localBytes,server=false){
  const api=crypto.subtle
  const peer=await api.importKey('raw',peerBytes,{name:'ECDH',namedCurve:'P-256'},false,[])
  const secret=await api.deriveBits({name:'ECDH',public:peer},pair.privateKey,256)
  const transcript=server?new Uint8Array([...peerBytes,...localBytes]):new Uint8Array([...localBytes,...peerBytes])
  const salt=await api.digest('SHA-256',transcript)
  const input=await api.importKey('raw',secret,'HKDF',false,['deriveBits'])
  const info=new TextEncoder().encode('TamaPi3 BLE management v2')
  const material=await api.deriveBits({name:'HKDF',hash:'SHA-256',salt,info},input,544)
  const number=String(new DataView(material).getUint32(64,true)%1000000).padStart(6,'0')
  const key=(offset,usage)=>api.importKey('raw',new Uint8Array(material,offset,32),'AES-GCM',false,[usage])
  const outgoing=await key(server?32:0,'encrypt'),incoming=await key(server?0:32,'decrypt')
  new Uint8Array(secret).fill(0)
  new Uint8Array(material).fill(0)
  let send=0,receive=0
  function params(counter,header){
    if(counter>=0xffffffff)throw Error('请重新连接设备')
    const iv=new Uint8Array(12)
    new DataView(iv.buffer).setUint32(8,counter,true)
    return {name:'AES-GCM',iv,additionalData:header,tagLength:128}
  }
  return {
    number,
    async seal(data){
      const n=data.length
      if(!n||n>1036)throw Error('蓝牙分块长度错误')
      const frame=new Uint8Array(n+18)
      new DataView(frame.buffer).setUint16(0,n,true)
      const body=await api.encrypt(params(send++,frame.subarray(0,2)),outgoing,data)
      frame.set(new Uint8Array(body),2)
      return frame
    },
    async open(frame){
      const n=frame[0]+256*frame[1]
      if(!n||n>1036||frame.length!==18+n)throw Error('蓝牙分块长度错误')
      const bytes=await api.decrypt(params(receive++,frame.subarray(0,2)),incoming,frame.subarray(2))
      return new Uint8Array(bytes)
    }
  }
}
