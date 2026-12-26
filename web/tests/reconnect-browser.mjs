// A real versioned launcher bundle with simulated Web Serial and ESP transport.
// The shell never opens a system serial port.
import assert from 'node:assert/strict'
import {mkdirSync,readFileSync} from 'node:fs'
import {preview} from 'vite'
import {chromium} from 'playwright-core'
import {BOARD} from '../src/firmware.js'

const outDir=process.env.TP_WEB_DIST||'dist'
const folder='../build/experiments/web-reconnect'
mkdirSync(folder,{recursive:true})
const {version}=JSON.parse(readFileSync(outDir+'/release/index.json'))
const loader='export class Transport {async disconnect(){} async setDTR(d){if(d)throw Error("unexpected DTR")}'+
  'async setRTS(r){if(r)this.held=true;else if(this.held){window.connected=null;'+
  'if(window.fault==="transient"){setTimeout(()=>window.connected=window.replacement,500);throw Error("port re-enumerated")}'+
  'if(window.fault==="reset")throw Error("lost port during reset")}}}'+
  'export class ESPLoader {'+
  'constructor(options){this.transport=options.transport}'+
  'async main(){this.chip={CHIP_NAME:"ESP32-S3",readMac:async()=>window.info.mac.toUpperCase()}}'+
  'async detectFlashSize(){return "16MB"}'+
  'async flashMd5sum(){return "873deb6c9fdd85d50c8b96c20de8f597"}'+
  'async writeFlash({fileArray,reportProgress}){if(fileArray.length!==1||fileArray[0].address!==65536)throw Error("wrong image");'+
  'window.writes++;reportProgress(0,1,1);await new Promise(r=>window.verified=r);if(window.fault==="write")throw Error("verification failed")}'+
  'async writeReg(){}}'
const server=await preview({base:'/TamaPi3/',build:{outDir},preview:{host:'127.0.0.1',port:5197}})
const browser=await chromium.launch({channel:'chrome',headless:true})
try{
  const page=await browser.newPage({viewport:{width:1220,height:950}})
  page.setDefaultTimeout(12000)
  const errors=[]
  page.on('pageerror',e=>errors.push(e.message))
  await page.route('**/assets/lib-*.js',r=>r.fulfill({contentType:'text/javascript',body:loader}))
  await page.addInitScript(info=>{
    Object.assign(window,{info,requests:0,writes:0,log:[]})
    const make=(name,mac,version)=>({
      getInfo(){return {usbVendorId:0x303a,usbProductId:0x1001}},
      async open(){
        window.log.push(name+' open')
        if(this!==window.connected)throw Error('not attached')
        let rx
        this.readable=new ReadableStream({start(c){rx=c}})
        this.writable=new WritableStream({write(data){
          const cmd=new TextDecoder().decode(data).trim()
          window.log.push(name+' '+cmd)
          if(cmd!=='INFO'&&cmd!=='LIST')throw Error('Unexpected command '+cmd)
          const text=cmd==='INFO'?'INFO '+JSON.stringify({...info,version,mac}):'LIST {"games":[]}'
          rx.enqueue(new TextEncoder().encode(text+'\r\n'))
        }})
      },async setSignals(){},async close(){}
    })
    window.connected=make('old',info.mac,'0.3.22')
    window.replacement=make('new',info.mac,info.version)
    window.wrong=make('wrong','02:45:65:43:21:ab',info.version)
    window.stale=make('stale',info.mac,'0.3.22')
    const neighbor=make('neighbor','00:00:00:00:00:01',info.version)
    const serial=new EventTarget()
    serial.getPorts=async()=>window.connected&&window.authorized!==false?[neighbor,window.connected]:[neighbor]
    serial.requestPort=async()=>{
      if(!navigator.userActivation.isActive)throw Error('missing click')
      window.requests++
      if(window.cancelPrompt)throw new DOMException('Cancelled','NotFoundError')
      return window.connected
    }
    Object.defineProperty(navigator,'serial',{value:serial})
  },{version,product:'TamaPi3',board:BOARD,mac:'02:ab:cd:12:34:56',flash_bytes:16777216,module_abi:1,partition_layout:1,protocol:2,sd_ready:true,active_identity:''})
  async function start(fault=''){
    await page.goto(server.resolvedUrls.local[0])
    await page.evaluate(f=>window.fault=f,fault)
    await page.click('#connect')
    await page.locator('#connect').filter({hasText:'更新固件'}).waitFor()
    await page.click('#connect')
    await page.locator('#confirmation[open]').waitFor()
    assert.match(await page.innerText('#confirm-note'),/手动拔插 USB/)
    assert.ok(await page.isDisabled('dialog[open] [value=yes]'))
    assert.equal(await page.evaluate(()=>window.writes),0)
    await page.check('#flash-ack')
    await page.click('dialog[open] [value=yes]')
    await page.waitForFunction(()=>!!window.verified)
    assert.ok(await page.isVisible('dialog#flash-progress[open]'))
    assert.match(await page.innerText('#flash-progress #feedback'),/请勿断开/)
    assert.match(await page.innerText('#flash-stage'),/正在写入固件/)
    await page.keyboard.press('Escape')
    assert.ok(await page.isVisible('#flash-progress'))
    assert.equal(await page.isVisible('#later'),false)
    await page.evaluate(()=>{
      const stage=document.querySelector('#flash-stage')
      new MutationObserver(()=>{if(stage.textContent.includes('请拔插'))window.plugPrompt=true}).observe(stage,{childList:true})
      window.verified()
    })
  }
  const pending=()=>page.locator('#flash-progress[open] #flash-stage').filter({hasText:'请拔插 USB'}).waitFor()
  const done=()=>page.locator('#feedback output').getByText('100%').waitFor()
  async function safe(requests){
    const state=await page.evaluate(()=>[window.writes,window.requests,window.log])
    assert.deepEqual(state.slice(0,2),[1,requests])
    assert.ok(!state[2].some(c=>c.startsWith('neighbor')||c==='wrong LIST'||c==='stale LIST'))
  }
  await start('transient')
  await done()
  assert.ok(await page.evaluate(()=>!window.plugPrompt&&window.log.includes('new INFO')))
  await safe(1)
  await start()
  await pending()
  assert.match(await page.innerText('#plug-steps'),/等 3 秒/)
  assert.doesNotMatch(await page.innerText('.hero'),/拔插|拔下|手动选择|确认重启/)
  await page.locator('#flash-progress').screenshot({path:folder+'/prompt.png'})
  await page.screenshot({path:folder+'/in-progress.png'})
  await page.evaluate(()=>window.connected=window.replacement)
  await done()
  await page.click('[data-view=manage]')
  await page.locator('#reload:enabled').waitFor()
  assert.ok(await page.evaluate(()=>window.log.filter(x=>x==='new LIST').length>=2))
  await safe(1)
  await start('reset')
  await pending()
  await page.evaluate(()=>{window.connected=window.wrong})
  await page.waitForFunction(()=>window.log.includes('wrong INFO'))
  await page.evaluate(()=>{window.connected=window.stale})
  await page.waitForFunction(()=>window.log.includes('stale INFO'))
  await page.evaluate(()=>{window.connected=window.replacement;window.authorized=false;window.cancelPrompt=true})
  await page.click('#boot-select')
  await page.locator('#boot-select:enabled').waitFor()
  assert.match(await page.innerText('#boot-select'),/手动选择串口/)
  await page.evaluate(()=>{window.connected=window.wrong;window.cancelPrompt=false})
  await page.click('#boot-select')
  await page.locator('#feedback').filter({hasText:'不一致'}).waitFor()
  await page.evaluate(()=>window.connected=window.replacement)
  await page.click('#boot-select')
  await done()
  await safe(4)
  await start('write')
  await page.locator('#feedback.bad').waitFor()
  assert.equal(await page.isVisible('#later'),false)
  assert.doesNotMatch(await page.innerText('#feedback'),/拔下|已校验/)
  await start('reset')
  await pending()
  await page.setViewportSize({width:375,height:812})
  await page.locator('#flash-progress').screenshot({path:folder+'/prompt-mobile.png'})
  assert.ok(await page.evaluate(()=>{
    const d=document.querySelector('#flash-progress')
    return document.documentElement.scrollWidth<=innerWidth&&d.clientWidth>=d.scrollWidth
  }))
  await page.click('#later')
  await page.locator('#connect:enabled').waitFor()
  assert.equal(await page.innerText('#connect'),'连接设备')
  assert.ok(await page.isHidden('#flash-progress'))
  await safe(1)
  assert.deepEqual(errors,[])
  console.log('Verified automatic reboot despite disconnect, unplug timing, re-enumeration, next operation on new handle, partial reset, canceled permission, wrong device/version, no reflash, failed write, skip and mobile UI')
}finally{await browser.close();server.httpServer.close()}
