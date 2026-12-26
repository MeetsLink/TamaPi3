// Exercise the production page and real IndexedDB / downloads. Replace only
// the ESP loader chunk and the serial port; no physical port is ever opened.
import assert from 'node:assert/strict'
import {createHash} from 'node:crypto'
import {mkdirSync,readFileSync} from 'node:fs'
import {preview} from 'vite'
import {chromium} from 'playwright-core'
import {unzipSync} from 'fflate'
import {BOARD} from '../src/firmware.js'

const folder='../build/experiments/web-installer'
mkdirSync(folder,{recursive:true})
const outDir=process.env.TP_WEB_DIST||'dist'
const release=JSON.parse(readFileSync(outDir+'/release/index.json'))
const image=Buffer.alloc(16*1048576,0xdb)
const boot=unzipSync(readFileSync(outDir+'/release/launcher.tpfw'))['bootloader.bin']
image.set(boot)
const changed=Buffer.alloc(image.length,0xc0)
const md5=b=>createHash('md5').update(b).digest('hex')
const blockDigest=md5(image.subarray(0,1048576))
const loader=`
export class Transport {
  async setDTR(on){if(on)throw Error('unexpected boot mode')}
  async setRTS(on){
    if(on)this.asserted=true
    else if(this.asserted)window.events.push('reset')
  }
  async read(){
    if(window.fault==='short')return new Uint8Array(42)
    const digest=window.fault==='changed'?'${md5(changed.subarray(0,1048576))}':this.start?'${md5(image.subarray(1048576,2097152))}':'${blockDigest}'
    if(this.done===this.length)return Uint8Array.from(digest.match(/../g),b=>parseInt(b,16))
    const part=new Uint8Array(this.packet).fill(window.fault==='changed'?0xc0:0xdb)
    if(!this.start&&window.fault!=='changed'&&this.done<window.boot.length)
      part.set(window.boot.slice(this.done,this.done+this.packet))
    return part
  }
  async write(ack){this.done=new DataView(ack.buffer).getUint32(0,true)}
  async disconnect(){}
}
export class ESPLoader {
  constructor({transport}){this.transport=transport}
  async main(){
    this.IS_STUB=true
    this.chip={CHIP_NAME:'ESP32-S3',readMac:async()=>window.info.mac}
  }
  async detectFlashSize(){return '16MB'}
  async checkCommand(name,op,p){
    if(name!=='read flash')throw Error('Unexpected command')
    const view=new DataView(p.buffer)
    Object.assign(this.transport,{start:view.getUint32(0,true),packet:view.getUint32(8,true),length:view.getUint32(4,true),done:0})
    return 0
  }
  async flashMd5sum(){return this.restored?(window.fault==='badwrite'?'bad':'${md5(image)}'):window.fault==='digest'?'bad':window.fault==='changed'?'${md5(changed)}':'${md5(image)}'}
  async writeFlash({fileArray,calculateMD5Hash,eraseAll}){
    if(fileArray.length===1){
      const {address,data}=fileArray[0]
      if(address!==0||eraseAll||calculateMD5Hash(data)!=='${md5(image)}')throw Error('wrong restore')
      window.events.push('restore')
      this.restored=true
      return
    }
    window.events.push('write')
    if(fileArray.length!==4)throw Error('Invalid images')
    window.installed=true
  }
  async writeReg(address,value,mask){
    if(address!==0x6000812c||value!==0||mask!==1)throw Error('unexpected S3 register')
  }
}`
const server=await preview({base:'/TamaPi3/',build:{outDir},preview:{host:'127.0.0.1',port:5196}})
const browser=await chromium.launch({channel:'chrome',headless:true})
try{
  const page=await browser.newPage({viewport:{width:1220,height:1140},acceptDownloads:true})
  page.setDefaultTimeout(15000)
  const errors=[]
  page.on('pageerror',e=>errors.push(e.message))
  page.on('request',r=>{
    if(r.method()!=='GET'||!r.url().startsWith(server.resolvedUrls.local[0]))errors.push('non-local request')
  })
  await page.route('**/assets/lib-*.js',route=>route.fulfill({contentType:'text/javascript',body:loader}))
  await page.addInitScript(boot=>window.boot=boot,Array.from(boot))
  await page.addInitScript(info=>{
    window.info=info
    window.events=[]
    const click=HTMLAnchorElement.prototype.click
    HTMLAnchorElement.prototype.click=function(){
      if(this.download)window.events.push('download')
      return click.call(this)
    }
    const put=IDBObjectStore.prototype.put
    IDBObjectStore.prototype.put=function(...args){
      if(this.name==='images'){
        this.transaction.addEventListener('complete',()=>window.events.push('commit'))
        if(window.fault==='quota')throw new DOMException('Full','QuotaExceededError')
        if(window.fault==='corrupt')args[0]=new Uint8Array(3)
      }
      return put.apply(this,args)
    }
    const port={
      getInfo(){return {usbVendorId:0x303a,usbProductId:0x1001}},
      open(){
        if(window.installed&&this===port)throw Error('Old port disconnected')
        let rx
        this.readable=new ReadableStream({start(c){rx=c}})
        this.writable=new WritableStream({write(data){
          const cmd=new TextDecoder().decode(data).trim()
          const reply=cmd==='INFO'?(window.installed?'INFO '+JSON.stringify(info):'ERROR factory'):'LIST {"games":[]}'
          rx.enqueue(new TextEncoder().encode(reply+'\n'))
        }})
      },
      async setSignals(){},async close(){}
    }
    const serial=new EventTarget()
    const replacement={...port}
    window.requests=0
    serial.getPorts=async()=>window.installed?(window.unplugged?[]:[replacement]):[port]
    serial.requestPort=async()=>{window.requests++;return port}
    Object.defineProperty(navigator,'serial',{value:serial})
  },{product:'TamaPi3',board:BOARD,flash_bytes:16777216,module_abi:1,partition_layout:1,
      protocol:2,version:release.version,mac:'02:ab:cd:12:34:56'})
  const open=async (fault,guided=false)=>{
    await page.goto(server.resolvedUrls.local[0],{waitUntil:'networkidle'})
    await page.evaluate(f=>window.fault=f,fault)
    if(guided){
      await page.click('.hero-links [data-guide=start]')
      await page.click('[data-begin=new]')
      await page.click('#walk-next')
      await page.click('#walk-next')
      await page.locator('#first.walk-target').waitFor()
    }
    await page.click('#first')
    await page.getByText('备份并安装',{exact:true}).waitFor()
    assert.match(await page.innerText('#confirm-note'),/手动拔插 USB/)
    assert.match(await page.innerText('#confirm-note'),/清除浏览器的站点数据.*自动备份.*下载到电脑/)
  }
  const accept='dialog[open] button[value=yes]'
  const trace=()=>page.evaluate(()=>window.events)
  async function acknowledge(){
    await page.locator('#flash-consent').waitFor()
    assert.match(await page.innerText('#flash-disclaimer'),/刷机风险与免责声明.*无法启动.*数据丢失.*法定权利/s)
    assert.ok(!await page.isChecked('#flash-ack'))
    assert.ok(await page.isDisabled(accept))
    await page.check('#flash-ack')
    assert.ok(await page.isEnabled(accept))
  }
  async function confirmClear(){
    await page.locator('#confirmation[open]').waitFor()
    assert.match(await page.innerText('#confirm-title'),/清除/)
    assert.ok(await page.isHidden('#flash-consent'))
    assert.ok(await page.isDisabled('#flash-ack'))
    assert.ok(await page.isEnabled(accept))
    await page.click(accept)
  }
  async function downloaded(selector,expected=image){
    if(selector===accept)await acknowledge()
    const event=page.waitForEvent('download')
    await page.click(selector)
    const file=await event
    assert.match(file.suggestedFilename(),/^TamaPi3-flash-[0-9a-f]{12}-.*\.bin$/)
    assert.ok(expected.equals(readFileSync(await file.path())))
    await file.delete()
  }
  await open('',true)
  await page.locator('dialog[open]').screenshot({path:folder+'/first-install-confirm.png'})
  await page.setViewportSize({width:360,height:640})
  assert.ok(await page.evaluate(()=>{
    const modal=document.querySelector('#confirmation')
    return modal.scrollWidth<=modal.clientWidth&&modal.scrollTop===0
  }))
  await page.screenshot({path:folder+'/first-install-mobile.png'})
  await page.locator(accept).evaluate(button=>button.form.requestSubmit(button))
  assert.ok(await page.isVisible('#confirmation[open]'))
  assert.deepEqual(await trace(),[])
  await acknowledge()
  await page.locator(accept).scrollIntoViewIfNeeded()
  await page.screenshot({path:folder+'/first-install-mobile-checked.png'})
  await page.uncheck('#flash-ack')
  assert.ok(await page.isDisabled(accept))
  await page.click('dialog[open] button[value=cancel]')
  await page.setViewportSize({width:1220,height:1140})
  await page.locator('#first.walk-target:enabled').waitFor()
  assert.match(await page.innerText('#walk-step'),/首次安装/)
  assert.deepEqual(await trace(),[])
  for(const fault of ['short','digest']){
    await open(fault)
    await acknowledge()
    await page.click(accept)
    await page.locator('#feedback.bad').waitFor()
    assert.match(await page.innerText('#feedback'),/未写入固件/)
    assert.deepEqual(await trace(),['reset'])
    assert.ok(await page.isHidden('#backups'))
  }
  await open('quota')
  await downloaded(accept)
  await page.locator('#feedback.bad').waitFor()
  assert.deepEqual(await trace(),['download','reset'])
  assert.ok(await page.isHidden('#backups'))
  await open('corrupt')
  await downloaded(accept)
  await page.locator('#feedback.bad').waitFor()
  assert.deepEqual(await trace(),['download','reset'])
  assert.ok(await page.isHidden('#backups'))
  for(let i=0;i<2;i++){
    await open('',i===0)
    await page.evaluate(unplugged=>window.unplugged=unplugged,i===0)
    await downloaded(accept)
    if(!i){
      await page.locator('#flash-progress[open] #plug-steps').waitFor()
      assert.match(await page.innerText('#flash-progress'),/首次安装/)
      assert.doesNotMatch(await page.innerText('.hero'),/拔插|手动选择串口/)
      await page.evaluate(()=>window.unplugged=false)
    }
    if(!i){
      await page.locator('#walk-step').filter({hasText:'启动'}).waitFor()
      assert.equal(await page.locator('#feedback output').textContent(),'100%')
    }else await page.locator('#feedback output').getByText('100%').waitFor()
    assert.deepEqual(await trace(),['commit','download','write','reset'])
    assert.equal(await page.evaluate(()=>window.requests),1)
    assert.equal(await page.locator('.backup-row').count(),1)
  }
  await open('changed')
  await downloaded(accept,changed)
  await page.locator('#feedback output').getByText('100%').waitFor()
  assert.equal(await page.locator('.backup-row').count(),2)
  await page.reload({waitUntil:'networkidle'})
  await page.click('#panel-open')
  await downloaded('.backup-row:first-child button:first-of-type',changed)
  await page.click('.backup-row:first-child button:last-child')
  await confirmClear()
  await page.locator('#backup-count').getByText('1 份').waitFor()
  await page.reload({waitUntil:'networkidle'})
  await page.click('#panel-open')
  await page.waitForSelector('.backup-row')
  await page.click('.backup-row button:nth-of-type(2)')
  await acknowledge()
  await page.keyboard.press('Escape')
  await page.locator('#confirmation').waitFor({state:'hidden'})
  assert.equal(await page.evaluate(()=>window.requests),0)
  assert.deepEqual(await trace(),[])
  await page.evaluate(()=>window.info.mac='02:ab:cd:12:34:57')
  await page.click('.backup-row button:nth-of-type(2)')
  await acknowledge()
  await page.click(accept)
  await page.locator('#feedback.bad').waitFor()
  assert.match(await page.innerText('#feedback'),/另一块/)
  assert.deepEqual(await trace(),['reset'])
  for(const fault of ['short','badwrite','']){
    await page.reload({waitUntil:'networkidle'})
    await page.click('#panel-open')
    await page.evaluate(f=>window.fault=f,fault)
    if(fault)await page.click('.backup-row button:nth-of-type(2)')
    else await page.setInputFiles('#image-file',{name:'TamaPi3-flash-02abcd123456-2026-10-21T01-00-00Z-'+createHash('sha256').update(image).digest('hex')+'.bin',mimeType:'application/octet-stream',buffer:image})
    await acknowledge()
    await page.click(accept)
    if(fault==='short'){
      await page.locator('#feedback.bad').waitFor()
      assert.deepEqual(await trace(),['reset'])
    }else if(fault==='badwrite'){
      await page.locator('#feedback.bad').waitFor()
      assert.match(await page.innerText('#feedback'),/恢复未完成/)
      assert.deepEqual(await trace(),['commit','download','restore'])
    }else{
      await page.locator('#feedback output').getByText('100%').waitFor()
      assert.deepEqual(await trace(),['commit','download','restore','reset'])
    }
  }
  await page.reload({waitUntil:'networkidle'})
  await page.click('#panel-open')
  await page.waitForSelector('.backup-row')
  await page.locator('#backups').screenshot({path:folder+'/backups.png'})
  await page.setViewportSize({width:390,height:850})
  await page.locator('#backups').screenshot({path:folder+'/backups-mobile.png'})
  assert.ok(await page.isVisible('#backups .backup-reminder'))
  assert.match(await page.innerText('#backups .backup-reminder'),/清除浏览器的站点数据.*自动备份.*下载到电脑/)
  assert.ok(await page.evaluate(()=>document.body.scrollWidth<=innerWidth))
  await downloaded('.backup-row button:first-of-type')
  await page.click('.backup-row button:last-child')
  await page.click('dialog[open] button[value=cancel]')
  assert.equal(await page.locator('.backup-row').count(),1)
  await page.click('.backup-row button:last-child')
  await confirmClear()
  await page.locator('#backups').waitFor({state:'hidden'})
  await page.reload({waitUntil:'networkidle'})
  await page.click('#panel-open')
  assert.ok(await page.isHidden('#backups'))
  for(const section of ['start','compat','rescue','privacy','changes']){
    await page.locator('#tools [data-guide="'+section+'"]').first().click()
    await page.locator('#guide-'+section).waitFor()
    if(section==='privacy'){
      assert.equal(await page.textContent('#guide-privacy .flash-risk'),await page.textContent('#flash-disclaimer .flash-risk'))
      assert.ok(await page.isVisible('#guide-privacy .flash-risk'))
    }
    if(section==='compat')assert.equal(await page.locator('.compat-list li').count(),7)
    if(section==='rescue')await page.screenshot({path:folder+'/rescue-mobile.png'})
    assert.ok(await page.evaluate(()=>document.querySelector('.guide-body').scrollWidth<=document.querySelector('.guide-body').clientWidth))
    await page.click('#guide-close')
  }
  assert.deepEqual(errors,[])
  console.log('Verified fresh risk acknowledgement, cancel, unrelated actions, backup failures, download bytes, write order, deduplication, reload, re-download, clear and mobile layout')
}finally{
  await browser.close()
  await server.close()
}
