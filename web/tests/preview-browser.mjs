import {releaseVersion} from '../src/version.js'
// Replay an actual INFO / LIST / PREVIEW serial capture outside the web root.
// No device data, save file or thumbnail is part of the production build.
import {readFileSync,mkdirSync} from 'node:fs'
import {preview} from 'vite'
import {chromium} from 'playwright-core'
import assert from 'node:assert/strict'
import {readPreview} from '../src/previews.js'

const dest='../build/experiments/web-installer'
mkdirSync(dest,{recursive:true})
const payload=JSON.parse(readFileSync(process.argv[2]||dest+'/usb-preview-0.3.20.json'))
const {games}=JSON.parse(payload.LIST.slice(5))
const packed=JSON.parse(payload.INFO.slice(5)).capabilities?.includes('preview-deflate-v1')
const reference=process.argv[3]?JSON.parse(readFileSync(process.argv[3])):payload
const server=await preview({base:'/TamaPi3/',preview:{host:'127.0.0.1',port:5192}})
const browser=await chromium.launch({channel:'chrome',headless:true})
try{
 const page=await browser.newPage({viewport:{width:1200,height:1150}})
 const errors=[]
 page.on('pageerror',e=>errors.push(e.message))
 page.on('request',r=>{if(r.method()!=='GET'||!r.url().startsWith(server.resolvedUrls.local[0]))errors.push('Unexpected request')})
 await page.addInitScript(payload=>{
   let rx
   window.previewCommands=[]
   const info=JSON.parse(payload.INFO.slice(5))
   window.setInstalledVersion=version=>{payload.INFO='INFO '+JSON.stringify({...info,version})}
   const port={
     async open(){
       port.readable=new ReadableStream({start(c){rx=c}})
       port.writable=new WritableStream({write(bytes){
         const cmd=new TextDecoder().decode(bytes).trim()
         if(cmd.startsWith('PREVIEW'))window.previewCommands.push(cmd)
         if(!payload[cmd])throw Error('Unexpected command '+cmd)
         const response=new TextEncoder().encode(payload[cmd].replaceAll('\n','\r\n')+'\r\n')
         for(let i=0;i<response.length;i+=577)rx.enqueue(response.slice(i,i+577))
       }})
     },async setSignals(){},async close(){}
   }
   const serial=new EventTarget()
   serial.requestPort=async()=>port
   Object.defineProperty(navigator,'serial',{value:serial})
   window.disconnectBoard=()=>serial.dispatchEvent(Object.defineProperty(new Event('disconnect'),'target',{value:port}))
 },payload)
 await page.goto(server.resolvedUrls.local[0])
 const action=page.locator('#connect')
 async function checkAction(label,primary){
   assert.equal(await action.innerText(),label)
   assert.equal(await action.evaluate(el=>el.classList.contains('primary')),primary)
   assert.equal(await action.locator('svg:visible').count(),primary?2:1)
 }
 await checkAction('连接设备',true)
 await page.click('[data-view=manage]')
 await page.click('#reload')
 await page.locator('.thumb canvas').nth(games.length-1).waitFor()
 assert.equal(await page.locator('#reload').isVisible(),false)
 await page.locator('.game-row').first().waitFor()
 assert.equal(await page.locator('.game-row').count(),games.length)
 assert.equal(await page.locator('.thumb canvas').count(),games.length)
 for(const [i,g] of games.entries()){
   const original=reference['PREVIEW '+g.identity]
   const rows=(original||reference['PREVIEWZ '+g.identity]).split('\n')
   const expected=await readPreview({command:async()=>rows.shift(),line:async()=>rows.shift()},g,false,!original)
   const row=page.locator('.game-row').nth(i)
   assert.equal(await row.locator('strong').innerText(),g.name)
   const actual=await row.locator('canvas').evaluate(el=>Array.from(el.getContext('2d').getImageData(0,0,128,128).data))
   assert.equal(Buffer.compare(Buffer.from(actual),Buffer.from(expected.pixels)),0,g.name)
 }
 const prefix=packed?'PREVIEWZ ':'PREVIEW '
 const commands=()=>page.evaluate(()=>window.previewCommands)
 assert.equal((await commands()).length,games.length)
 await page.click('[data-view=flash]')
 await page.click('[data-view=manage]')
 await page.locator('#connection:enabled').waitFor()
 const count=games.length+games.filter(g=>g.active).length
 await page.waitForFunction(n=>window.previewCommands.length>=n,count)
 assert.equal((await commands()).length,count)
 assert.ok((await commands()).every(cmd=>cmd.startsWith(prefix)))
 assert.equal(await page.locator('.refresh-one,.thumb.fetch,#stop-previews').count(),0)
 await page.locator('article.inventory').screenshot({path:dest+'/usb-library.png'})
 await page.locator('.thumb').last().click()
 assert.equal(await page.locator('#preview-title').innerText(),games.at(-1).name)
 await page.locator('#game-preview').screenshot({path:dest+'/usb-preview-detail.png'})
 await page.keyboard.press('Escape')
 assert.equal(await page.locator('#game-preview').isVisible(),false)
 await page.setViewportSize({width:390,height:844})
 assert.ok(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth))
 await page.locator('article.inventory').screenshot({path:dest+'/usb-library-mobile.png'})
 assert.equal(await page.locator('.thumb canvas').count(),games.length)
 assert.equal((await commands()).length,count)
 await page.click('[data-view=flash]')
 const {version:target}=JSON.parse(readFileSync('dist/release/index.json'))
 const label=releaseVersion(target)
 assert.equal(await page.innerText('#version'),label)
 async function connectVersion(version){
   await page.evaluate(v=>window.setInstalledVersion(v),version)
   await page.click('#connection')
   await page.locator('#connection:enabled').waitFor()
 }
 async function cancelConfirmation(title){
   await action.click()
   const dialog=page.locator('dialog[open]')
   await dialog.waitFor({timeout:5000})
   assert.equal(await dialog.locator('h2').innerText(),title+' · '+label)
   const ack=dialog.locator('#flash-ack'),accept=dialog.locator('[value=yes]')
   assert.ok(await ack.isVisible()&&!await ack.isChecked()&&await accept.isDisabled())
   await ack.check()
   assert.ok(await accept.isEnabled())
   await dialog.locator('[value=cancel]').click()
   await page.locator('#connection:enabled').waitFor()
 }
 await connectVersion(target)
 await checkAction('重新刷写',false)
 await page.locator('.hero').screenshot({path:dest+'/firmware-equal-mobile.png'})
 await page.setViewportSize({width:1200,height:900})
 await page.locator('.hero').screenshot({path:dest+'/firmware-equal.png'})
 await cancelConfirmation('重新刷写')
 assert.equal(await page.innerText('#intro'),'已安装启动器 '+label+'。')
 await connectVersion('1.0.2')
 await checkAction('更新固件',true)
 assert.doesNotMatch(await page.innerText('#intro'),/1\.0\.\d/)
 await cancelConfirmation('更新固件')
 await connectVersion('0.0.1')
 await checkAction('更新固件',true)
 await page.locator('.hero').screenshot({path:dest+'/firmware-update.png'})
 await cancelConfirmation('更新固件')
 await connectVersion('99.0.0')
 await checkAction('重新刷写',false)
 assert.match(await page.innerText('#intro'),/降级/)
 await cancelConfirmation('降级固件')
 await connectVersion('unknown')
 await checkAction('重新刷写',false)
 await page.evaluate(()=>window.disconnectBoard())
 await checkAction('连接设备',true)
 // A connected board must not present an upgrade while version data is in flight.
 const manifest=server.resolvedUrls.local[0]+'release/index.json'
 const pending=Promise.withResolvers()
 await page.route(manifest,route=>pending.resolve(route),{times:1})
 await page.reload()
 await connectVersion(target)
 await checkAction('重新刷写',false)
 assert.ok(await action.isDisabled())
 // An alternate manifest advertises an update until a local bundle is selected.
 await (await pending.promise).fulfill({json:{version:'99.0.0',sha256:'f'.repeat(64)}})
 await action.filter({hasText:'更新固件'}).waitFor()
 await checkAction('更新固件',true)
 await page.click('#panel-open')
 await page.setInputFiles('#fw','dist/release/launcher.tpfw')
 await page.locator('#feedback').filter({hasText:'本地固件已载入'}).waitFor()
 assert.equal(await page.textContent('#origin'),'本地固件')
 await checkAction('重新刷写',false)
 await page.route(manifest,route=>route.fulfill({status:404}),{times:1})
 await page.reload()
 await connectVersion(target)
 await checkAction('重新刷写',false)
 assert.ok(await action.isDisabled())
 await page.click('#panel-open')
 await page.setInputFiles('#fw','dist/release/launcher.tpfw')
 await page.locator('#feedback').filter({hasText:'本地固件已载入'}).waitFor()
 assert.equal(await page.textContent('#origin'),'本地固件')
 assert.ok(await action.isEnabled())
 await checkAction('重新刷写',false)
 assert.deepEqual(errors,[])
 console.log('Verified firmware actions, confirmation, manual selection and missing release')
 console.log('Verified',games.length,'RGB565 images, zoom, refresh and mobile layout')
}finally{await browser.close();server.httpServer.close()}

