import screen from './upgrade-lcd.json' with {type:'json'}

// The launcher stops running when USB Serial/JTAG resets into the ROM.
// Paint the same static notice from RAM, then enter the normal esptool stub.
// Restrict the display pins to positively identified TamaPi boards.
export function displayLoader(ESPLoader,expected){
  return class extends ESPLoader {
    async memFinish(entry){
      if(expected&&this.chip.CHIP_NAME==='ESP32-S3'&&!this.secureDownloadMode&&!this.IS_STUB){
        const mac=await this.chip.readMac(this)
        if(mac.toLowerCase()!==expected.mac.toLowerCase())throw Error('设备已更换，停止升级')
        if(entry!==screen.stub)throw Error('刷写工具版本不匹配，请更新网页')
        for(const [address,encoded] of [[0x4037c000,screen.text],[0x3fc98000,screen.data]]){
          const bytes=Uint8Array.from(atob(encoded),c=>c.charCodeAt(0))
          const n=Math.min(this.ESP_RAM_BLOCK,0x800)
          await this.memBegin(bytes.length,Math.ceil(bytes.length/n),n,address)
          for(let i=0;i<bytes.length;i+=n)await this.memBlock(bytes.subarray(i,i+n),i/n)
        }
        entry=screen.entry
      }
      return super.memFinish(entry)
    }
  }
}

const wait=ms=>new Promise(resolve=>setTimeout(resolve,ms))

// esptool-js 0.7.1 HardReset only releases RTS. Follow esptool's S3
// hard_reset: clear FORCE_DOWNLOAD_BOOT (volatile RTC, never eFuse), then
// issue the complete pulse with DTR deasserted so GPIO0 is not held low.
export async function restartS3(loader){
  if(loader.chip.CHIP_NAME!=='ESP32-S3'||loader.secureDownloadMode)throw Error('无法确认设备型号')
  await loader.writeReg(0x6000812c,0,1).catch(()=>{})
  const transport=loader.transport
  await transport.setDTR(false)
  try{
    await transport.setRTS(true)
    await wait(150)
  }finally{
    await transport.setRTS(false)
    await wait(250)
  }
}
