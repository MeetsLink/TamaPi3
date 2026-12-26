export const boardFilter={usbVendorId:0x303a,usbProductId:0x1001}

export async function authorizedPorts(serial){
  if(!serial?.getPorts)return null
  try{return new Set(await serial.getPorts())}catch{return null}
}

function matches(port){
  const info=port.getInfo?.()
  return info?.usbVendorId===boardFilter.usbVendorId&&info.usbProductId===boardFilter.usbProductId
}

// Ignore other boards already present before the reset. Web Serial exposes
// VID/PID but not the USB serial number, so a new port is only a candidate.
export function candidate(original,known,ports){
  if(!ports||ports.has(original))return original
  if(!known)return null
  const added=[...ports].filter(p=>!known.has(p)&&matches(p))
  return added.length===1?added[0]:null
}

// Polling also catches a connect event that happened during ESPTool cleanup.
// This path never requests permission. Only an explicit button can do that.
export async function waitForBoot(target,serial,probe,stop,timeout=60000,delay=650){
  const until=Date.now()+timeout
  const other=new WeakSet()
  let lastMismatch
  do{
    await new Promise(resolve=>setTimeout(resolve,delay))
    if(stop())return
    const port=candidate(target.original,target.known,await authorizedPorts(serial))
    if(stop())return
    if(!port||other.has(port))continue
    try{
      const result=await probe(port,target)
      if(result.device)return result
      lastMismatch=result
      if(result.mismatch==='board')other.add(port)
    }catch{
      // Drivers often list the port before the new launcher can answer INFO.
    }
  }while(Date.now()<until)
  return lastMismatch
}
