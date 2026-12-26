// The clean-device UI must install with one click, with no download or extra confirmation.
import assert from 'node:assert/strict'
import {readFileSync,mkdirSync,existsSync} from 'node:fs'
import {preview} from 'vite'
import {chromium} from 'playwright-core'
import {hash} from '../src/packages.js'
import {BOARD} from '../src/firmware.js'
import {mockDevice} from './mock-device.mjs'

const server=await preview({base:'/TamaPi3/',preview:{host:'127.0.0.1',port:5194}})
const browser=await chromium.launch({channel:'chrome',headless:true})
const output='../build/experiments/web-installer'
mkdirSync(output,{recursive:true})
try{
  const page=await browser.newPage({viewport:{width:1260,height:900}})
  const errors=[]
  page.on('pageerror',e=>errors.push(e.message))
  page.on('download',()=>errors.push('unexpected download'))
  await page.addInitScript(mockDevice,BOARD)
  await page.goto(server.resolvedUrls.local[0])
  await page.click('[data-view=build]')
  const intro=await page.innerText('#build')
  assert.match(intro,/SD 卡插入开发板/)
  assert.match(intro,/无需读卡器/)
  assert.doesNotMatch(intro,/取出 SD 卡|下载.*游戏包/)
  const dir='games/197d9aa7c5f0bea2/'
  const current='../build/experiments/web-installer/current'
  const games=process.env.TP_NATIVE||(existsSync(current+'/'+dir.slice(6))?current:'../sd/games')
  const read=file=>readFileSync(games+'/'+file.slice(6))
  await page.setInputFiles('#rom',{name:'Tama-Go.bin',buffer:read(dir+'rom.dat'),mimeType:'application/octet-stream'})
  await page.locator('#install-usb:enabled').waitFor()
  await page.locator('#build').screenshot({path:output+'/usb-selected.png'})
  assert.ok(await page.locator('#phone').isHidden())
  assert.doesNotMatch(await page.locator('body').innerText(),/编译|制作|转换|游戏包|SHA-256/)
  await page.click('#install-usb')
  await page.locator('#install-usb:enabled,dialog[open]').first().waitFor({timeout:180000})
  assert.match(await page.innerText('#usb-note'),/已安装/)
  assert.ok(await page.locator('#advanced').evaluate(el=>!el.open))
  const saved=await page.evaluate(()=>window.saved)
  assert.equal(Object.keys(saved).length,6)
  assert.match(saved[dir+'boot.rgb'],/^HASH 32868 [a-f0-9]{64}$/)
  for(const file of ['rom.dat','rom.dat.pages','game.app.elf','game.app.elf.pages']){
    const bytes=read(dir+file)
    assert.equal(saved[dir+file],'HASH '+bytes.length+' '+hash(bytes))
  }
  await page.locator('#build').screenshot({path:output+'/usb-installed.png'})
  await page.click('#install-usb')
  await page.locator('dialog[open]').waitFor()
  assert.match(await page.innerText('dialog[open] h2'),/重新安装/)
  await page.click('dialog[open] [value=cancel]')
  await page.locator('#install-usb:enabled').waitFor()
  assert.deepEqual(await page.evaluate(()=>window.saved),saved)
  await page.click('#advanced summary')
  assert.match(await page.innerText('#exports'),/取出 SD 卡，用读卡器连接电脑/)
  assert.ok(await page.isVisible('#sd')&&await page.isVisible('#phone'))
  await page.locator('#build').screenshot({path:output+'/usb-advanced.png'})
  assert.deepEqual(errors,[])
  console.log('USB install verified with simulated empty card, boot image, no download, repeat install cancelled')
}finally{await browser.close();server.httpServer.close()}
