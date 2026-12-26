// Exercise the production bundle with a simulated ATT link. No OS devices.
import assert from 'node:assert/strict'
import {readFileSync,mkdirSync} from 'node:fs'
import {chromium} from 'playwright-core'
import {preview} from 'vite'
import {deflateRawSync} from 'node:zlib'
import {crc32} from '../src/firmware.js'
import {mockSaves,slot,id} from './save-device.mjs'
import {unpackSave} from '../src/saves.js'
import {peerScript} from './ble-peer.mjs'
import {serviceId,streamId} from '../src/bluetooth.js'

const server=await preview({base:'/TamaPi3/',preview:{host:'127.0.0.1',port:5207}})
const browser=await chromium.launch({channel:'chrome',headless:true})
const dest='../build/bt-test'
mkdirSync(dest,{recursive:true})
try{
  const page=await browser.newPage({viewport:{width:1100,height:800},acceptDownloads:true})
  const errors=[],io=mockSaves()
  page.setDefaultTimeout(12000)
  page.on('pageerror',e=>errors.push(e.message))
  page.on('request',r=>{if(r.method()!=='GET'||!r.url().startsWith(server.resolvedUrls.local[0]))errors.push('external request')})
  // Optional local USB capture replays real compressed images over simulated
  // encrypted BLE. Keep the synthetic identities and all fixture data local.
  const capture=process.argv[2]&&JSON.parse(readFileSync(process.argv[2]))
  const previews=[]
  let pausePreview
  function pauseNext(){
    const started=Promise.withResolvers()
    pausePreview={...Promise.withResolvers(),started}
    return started.promise
  }
  function releaseFrame(){
    pausePreview.resolve()
    pausePreview=null
  }
  const others=Array.from('bcdef0',(key,i)=>({...io.game,index:i+1,identity:key.repeat(64),name:'游戏 '+(i+2)}))
  const catalog=[io.game,...others]
  const recorded=capture&&JSON.parse(capture.LIST.slice(5)).games
  if(capture)assert.equal(recorded.length,catalog.length)
  io.device.version='1.0.3'
  io.device.capabilities.push('preview-deflate-v1')
  io.device.capabilities.push('rename','remove','ble-manager-v1')
  const settings={light:77,volume:23,style:3,battery:75,local:45200000,zone:480,sync:false,wifi:0,networks:[]}
  let removed=false
  await page.exposeFunction('exchange',async data=>{
    const cmd=Buffer.from(data).toString().trim()
    if(cmd.startsWith('SETTINGS')){
      if(cmd==='SETTINGS SCAN'){
        settings.networks=[{id:3,name:'test <img>',secure:true,supported:true}]
        settings.wifi=2
      }else if(cmd.startsWith('SETTINGS {')){
        const req=JSON.parse(cmd.slice(9))
        if(req.op==='finish'){
          assert.equal(req.id,3)
          assert.equal(req.password,'test1234')
          settings.wifi=4;settings.ssid=settings.networks[0].name;settings.networks=[]
        }else Object.assign(settings,req)
      }
      return 'SETTINGS '+JSON.stringify(settings)+'\n'
    }
    if(cmd==='INSTALL BEGIN')return 'INSTALL READY\n'
    if(cmd==='INSTALL END')return 'INSTALLED '+(+!removed)+'\n'
    if(cmd.startsWith('RENAME '+id+' ')){
      io.game.name=Buffer.from(cmd.split(' ')[2],'hex').toString()
      return 'RENAMED '+id+'\n'
    }
    if(cmd==='REMOVE '+id){removed=true;return 'REMOVED '+id+'\n'}
    if(cmd==='LIST')return 'LIST '+JSON.stringify({games:removed?others:[io.game,...others]})+'\n'
    if(cmd.startsWith('PREVIEW')){
      assert.ok(cmd.startsWith('PREVIEWZ '))
      const identity=cmd.split(' ')[1]
      previews.push(identity)
      if(pausePreview){
        pausePreview.started.resolve()
        await pausePreview.promise
      }
      if(capture){
        const saved=recorded[catalog.findIndex(game=>game.identity===identity)]
        return capture['PREVIEWZ '+saved.identity].replace(saved.identity,identity)+'\n'
      }
      const pixels=Buffer.alloc(32768,identity.charCodeAt(0))
      const bytes=deflateRawSync(pixels)
      return [cmd+' save deflate '+bytes.length,...bytes.toString('base64').match(/.{1,512}/g),
        'END-PREVIEW '+crc32(pixels).toString(16).padStart(8,'0')].join('\n')+'\n'
    }
    return io.exchange(data)
  })
  await page.addInitScript({content:peerScript})
  await page.addInitScript(({serviceId,streamId})=>{
    const device=new EventTarget(),ch=new EventTarget()
    window.limit=20
    ch.properties={writeWithoutResponse:true}
    function init(){
      window.attachPeer(ch,async(frame,respond)=>{
        await respond(new TextEncoder().encode(await window.exchange([...frame])))
      },window.limit,(code,confirm)=>{
        window.code=code
        window.approve=confirm
      })
    }
    device.gatt={
      async connect(){init();this.connected=true;return this},
      async getPrimaryService(id){if(id!==serviceId)throw Error('wrong service');return this},
      async getCharacteristic(id){if(id!==streamId)throw Error('wrong characteristic');return ch},
      disconnect(){this.connected=false;device.dispatchEvent(new Event('gattserverdisconnected'))}
    }
    window.interrupt=()=>device.gatt.disconnect()
    Object.defineProperty(navigator,'serial',{value:{addEventListener(){},requestPort(){throw Error('unexpected USB')}}})
    Object.defineProperty(navigator,'bluetooth',{value:{requestDevice:async params=>{
      if(params.filters[0].services[0]!==serviceId)throw Error('incorrect filter')
      return device
    }}})
  },{serviceId,streamId})
  await page.goto(server.resolvedUrls.local[0])
  async function checkConnectors(layout){
    const usb=page.locator('#manage #reload'),ble=page.locator('#manage [data-ble]')
    await ble.waitFor()
    assert.equal(await usb.innerText(),'USB 连接')
    assert.equal(await ble.innerText(),'蓝牙连接')
    const a=await usb.boundingBox(),b=await ble.boundingBox()
    assert.ok(Math.abs(a.y-b.y)<2&&b.x>a.x+a.width&&b.x-a.x-a.width<=25)
    await page.locator('article.inventory').screenshot({path:dest+'/connect-'+layout+'.png'})
  }
  await page.click('[data-view=manage]')
  await checkConnectors('desktop')
  await page.click('[data-view=flash]')
  await page.click('.hero [data-ble]')
  await page.locator('#bt-pair').screenshot({path:dest+'/pair.png'})
  await page.click('#bt-choose')
  await page.locator('#bt-compare').waitFor()
  assert.equal((await page.innerText('#bt-number')).replace(' ',''),await page.evaluate(()=>window.code))
  assert.ok(await page.locator('#connection.online').count()===0)
  await page.evaluate(()=>window.approve())
  await page.locator('#connection.online:enabled').waitFor()
  assert.match(await page.innerText('#connect'),/切换到 USB/)
  await page.click('#connection')
  await page.locator('#bt-level-save:enabled').waitFor()
  assert.equal(await page.inputValue('#bt-light'),'77')
  await page.locator('#bt-panel').screenshot({path:dest+'/settings.png'})
  await page.selectOption('#bt-style',{index:4})
  await page.click('#bt-level-save')
  await page.locator('#bt-result').filter({hasText:'已保存'}).waitFor()
  assert.equal(settings.style,4)
  await page.click('[data-pane=clock]')
  await page.check('#bt-sync')
  await page.click('#bt-clock-save')
  await page.locator('#bt-clock-save:enabled').waitFor()
  assert.equal(settings.sync,true)
  await page.click('[data-pane=network]')
  await page.click('#bt-scan')
  await page.selectOption('#bt-ssid','3')
  await page.fill('#bt-pass','test1234')
  await page.click('#bt-join')
  await page.locator('#bt-leave').waitFor()
  assert.equal(await page.inputValue('#bt-pass'),'')
  await page.click('#bt-done')
  const receiving=pauseNext()
  await page.click('[data-view=manage]')
  const first=page.locator('.game-row').first()
  const canvases=()=>page.locator('#library canvas').count()
  await first.locator('small').filter({hasText:'读取中'}).waitFor()
  await receiving
  assert.equal(await page.locator('.game-row').count(),7)
  assert.equal(await page.locator('#library-connect').isVisible(),false)
  assert.equal(await page.locator('.refresh-one,.thumb.fetch,#stop-previews').count(),0)
  assert.deepEqual(previews,[id])
  // Keep the first frame pending while opening the dialog and requesting a
  // wrap. Foreground work must win the port as soon as this frame ends.
  await first.locator('.manage-save').click()
  await page.click('#save-wrap')
  assert.ok(await page.isVisible('#save-dialog'))
  assert.ok(!io.log.includes('SAVES WRAP'))
  releaseFrame()
  await page.locator('#save-result').filter({hasText:'已重新包装'}).waitFor()
  assert.equal(await canvases(),1)
  assert.deepEqual(previews,[id])
  assert.match(await first.innerText(),/已包装/)
  await page.click('#save-close')
  await page.locator('#library canvas').nth(6).waitFor()
  assert.deepEqual(previews,catalog.map(g=>g.identity))
  await page.click('[data-view=flash]')
  await page.click('[data-view=manage]')
  await page.locator('#connection.online:enabled').waitFor()
  assert.equal(await canvases(),7)
  assert.equal(previews.length,7)
  previews.length=0
  await first.locator('.manage-save').click()
  const downloaded=page.waitForEvent('download')
  await page.click('#save-download')
  const archive=readFileSync(await (await downloaded).path())
  assert.deepEqual(unpackSave(id,archive).slice(0,2),[slot(0),slot(1)])
  await page.locator('#save-close:enabled').waitFor()
  assert.deepEqual(previews,[])
  assert.equal(await canvases(),7)
  assert.match(await first.innerText(),/已包装/)
  await page.click('#save-reset')
  await page.click('#save-proceed')
  await page.locator('#save-result').filter({hasText:'游戏已包成礼盒'}).waitFor()
  assert.equal(await canvases(),6)
  assert.equal(await first.locator('button.thumb').count(),0)
  await page.setInputFiles('#save-file',{name:'game.zip',mimeType:'application/zip',buffer:archive})
  await page.click('#save-proceed')
  await page.locator('#save-result').filter({hasText:'已恢复备份'}).waitFor()
  assert.equal(await canvases(),6)
  assert.deepEqual(previews,[])
  assert.deepEqual(io.source(),[slot(0),slot(1)])
  await page.click('#save-close')
  await first.locator('canvas').waitFor()
  assert.deepEqual(previews,[id])
  previews.length=0
  await first.locator('.manage-save').click()
  await page.click('#rename-game')
  await page.fill('#game-name','周年版')
  await page.click('#save-proceed')
  await page.locator('#save-result').filter({hasText:'名称已更新'}).waitFor()
  assert.equal(io.game.name,'周年版')
  await page.click('#remove-game')
  await page.click('#save-back')
  assert.ok(!removed)
  await page.click('#remove-game')
  await page.click('#save-proceed')
  await page.locator('#save-dialog').waitFor({state:'hidden'})
  assert.ok(removed)
  assert.equal(await canvases(),6)
  assert.deepEqual(previews,[])
  await page.evaluate(()=>window.interrupt())
  await page.locator('#connection:not(.online)').waitFor()
  await page.setViewportSize({width:360,height:700})
  await checkConnectors('mobile')
  await page.click('#manage [data-ble]')
  await page.evaluate(()=>{window.limit=182})
  await page.click('#bt-choose')
  await page.locator('#bt-compare').waitFor()
  assert.equal((await page.innerText('#bt-number')).replace(' ',''),await page.evaluate(()=>window.code))
  assert.ok(await page.locator('#connection.online').count()===0)
  const reconnecting=pauseNext()
  await page.evaluate(()=>window.approve())
  await page.locator('#connection.online:enabled').waitFor()
  await first.locator('small').filter({hasText:'读取中'}).waitFor()
  await reconnecting
  assert.equal(await canvases(),0)
  assert.deepEqual(previews,[others[0].identity])
  assert.ok(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth))
  await page.click('#connection')
  await page.locator('#bt-panel').waitFor()
  releaseFrame()
  await page.locator('#bt-level-save:enabled').waitFor()
  assert.equal(await canvases(),1)
  assert.deepEqual(previews,[others[0].identity])
  assert.ok(await page.evaluate(()=>document.querySelector('#bt-panel').scrollWidth<=document.querySelector('#bt-panel').clientWidth))
  await page.locator('#bt-panel').screenshot({path:dest+'/mobile.png'})
  await page.click('#bt-done')
  await page.locator('#library canvas').nth(5).waitFor()
  assert.deepEqual(previews,others.map(g=>g.identity))
  await page.click('#connection')
  await page.locator('#bt-level-save:enabled').waitFor()
  await page.click('#bt-disconnect')
  await page.locator('#connection:not(.online)').waitFor()
  assert.deepEqual(errors,[])
  console.log('PASS USB/BLE layout, 7 automatic previews, foreground wrap and settings, resume, selective invalidation, backup, restore, rename, remove and reconnect at 20/182 bytes')
}finally{await browser.close();server.httpServer.close()}
