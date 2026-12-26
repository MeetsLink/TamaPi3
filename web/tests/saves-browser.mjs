import assert from 'node:assert/strict'
import {readFileSync,mkdirSync} from 'node:fs'
import {chromium} from 'playwright-core'
import {preview} from 'vite'
import {mockSaves,slot,id} from './save-device.mjs'
import {unpackSave} from '../src/saves.js'

const dest='../build/experiments/web-installer'
mkdirSync(dest,{recursive:true})
const server=await preview({base:'/TamaPi3/',preview:{host:'127.0.0.1',port:5198}})
const browser=await chromium.launch({channel:'chrome',headless:true})
try{
 const page=await browser.newPage({viewport:{width:1160,height:860},acceptDownloads:true})
 page.setDefaultTimeout(9000)
 const errors=[],io=mockSaves()
 page.on('pageerror',e=>errors.push(e.message))
 page.on('request',r=>{if(r.method()!=='GET'||!r.url().startsWith(server.resolvedUrls.local[0]))errors.push('Unexpected request')})
 await page.exposeFunction('exchange',data=>io.exchange(data))
 await page.addInitScript(()=>{
   let rx
   const port={async open(){
     this.readable=new ReadableStream({start(c){rx=c}})
     this.writable=new WritableStream({async write(data){
       const bytes=new TextEncoder().encode(await window.exchange([...data]))
       for(let i=0;i<bytes.length;i+=311)rx.enqueue(bytes.slice(i,i+311))
     }})
   },async close(){},async setSignals(){}}
   Object.defineProperty(navigator,'serial',{value:{requestPort:async()=>port,addEventListener(){}}})
 })
 async function open(guided=false){
   await page.goto(server.resolvedUrls.local[0])
   if(guided){
     await page.click('footer [data-guide=start]')
     await page.click('[data-begin=saves]')
   }else await page.click('[data-view=manage]')
   await page.click('#reload')
   if(guided){
     await page.locator('.manage-save.walk-target').waitFor()
     assert.ok(await page.isHidden('#reload'))
   }else await page.locator('#connection.online:enabled').waitFor()
   await page.click('.manage-save')
 }
 async function notice(text){
   await page.locator('#save-result').filter({hasText:text}).waitFor()
   await page.locator('#save-close:enabled').waitFor()
 }
 await open(true)
 const previews=()=>io.log.filter(c=>c.startsWith('PREVIEW')).length
 const initial=previews()
 await page.locator('#save-dialog').screenshot({path:dest+'/save-dialog.png'})
 const download=page.waitForEvent('download')
 await page.click('#save-download')
 const backup=await download
 await notice('已请求下载')
 await page.locator('#walk-step').filter({hasText:'保管'}).waitFor()
 const bytes=readFileSync(await backup.path())
 assert.deepEqual(unpackSave(id,bytes).slice(0,2),[slot(0),slot(1)])
 await page.click('#save-reset')
 await page.click('#save-back')
 assert.ok(!io.log.some(c=>c.startsWith('SAVES RESET')))
 await page.click('#save-wrap')
 await notice('已重新包装')
 assert.equal(await page.isDisabled('#save-wrap'),true)
 await page.click('#save-reset')
 assert.ok(await page.isChecked('#save-gift input'))
 await page.click('#save-proceed')
 await notice('游戏已包成礼盒')
 assert.equal(await page.isDisabled('#save-download'),true)
 await page.setInputFiles('#save-file',{name:'bad.zip',mimeType:'application/zip',buffer:Buffer.from('bad')})
 await notice('ZIP')
 assert.equal(io.game.has_save,false)
 await page.setInputFiles('#save-file',{name:'save.zip',mimeType:'application/zip',buffer:bytes})
 await page.click('#save-proceed')
 await notice('已恢复备份')
 assert.deepEqual(io.source(),[slot(0),slot(1)])
 await page.click('#save-reset')
 await page.uncheck('#save-gift input')
 await page.click('#save-proceed')
 await notice('进度已重置')
 assert.equal(io.game.wrapped,false)
 assert.equal(previews(),initial,'Save management must not reread the gallery')
 await page.reload()
 await open()
 await page.click('#save-local summary')
 assert.ok(await page.isVisible('#save-local .backup-reminder'))
 assert.match(await page.innerText('#save-local .backup-reminder'),/清除浏览器的站点数据.*存档备份.*下载到电脑/)
 await page.locator('#save-copies button').filter({hasText:'恢复'}).first().click()
 await page.click('#save-proceed')
 await notice('已恢复备份')
 await page.setViewportSize({width:375,height:770})
 await page.locator('#save-dialog').screenshot({path:dest+'/save-mobile.png'})
 assert.ok(await page.evaluate(()=>{const d=document.querySelector('#save-dialog');return d.scrollWidth<=d.clientWidth&&document.documentElement.scrollWidth<=innerWidth}))
 await page.locator('#save-copies button').filter({hasText:'清除'}).first().click()
 await page.click('#save-proceed')
 await notice('已清除')
 assert.equal(io.game.has_save,true)
 await page.click('#save-close')
 await page.locator('.thumb canvas').waitFor()
 await page.locator('article.inventory').screenshot({path:dest+'/save-list-mobile.png'})
 assert.ok(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth))
 io.device.capabilities=['preview-rgb565']
 await page.click('[data-view=flash]')
 await page.click('[data-view=manage]')
 await page.locator('#connection.online:enabled').waitFor()
 assert.ok(await page.isVisible('#save-upgrade'))
 assert.equal(await page.locator('.manage-save').count(),0)
 assert.deepEqual(errors,[])
 console.log('Verified ZIP download and restore, on-site history after reload, rewrap, gift/plain reset, cancel, bad ZIP, cleanup, mobile layout and legacy firmware')
} catch(e){
 console.error('Browser test failed:',e.message.slice(0,650))
 for(const p of browser.contexts()[0].pages())console.error((await p.locator('body').innerText()).slice(-510))
 process.exitCode=1
}finally{await browser.close();server.httpServer.close()}
