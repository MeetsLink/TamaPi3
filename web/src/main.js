import {versionLabel} from './version.js'
import {createIcons,Cpu,Bluetooth,Blocks,Library,CircuitBoard,Usb,ArrowRight,ChevronRight,PackageOpen,Download,HardDrive,Gift,RotateCcw,X,Unplug,Timer,
  MonitorSmartphone,FileUp,Play,MemoryStick,Wifi,RefreshCw,ShieldCheck,ArrowLeft,Search,Type,LifeBuoy,History,BookOpen,TriangleAlert} from 'lucide'
import {selectBluetooth} from './bluetooth.js'
import {initBluetoothSettings} from './bt-settings.js'
import {initGuide} from './guide.js'
import {importImage,validateImage} from './flash-restore.js'
import {initNotices} from './notices.js'
import {games,initSelection,installStatus,gameStatus,lockSelection} from './game-selection.js'
import {batchArchive} from './packages.js'
import {validateBundle,inspect,serial,flash,compareVersions,confirmBoot} from './firmware.js'
import {boardFilter,waitForBoot} from './reconnect.js'
import {listBackups,loadBackup,deleteBackup} from './flash-backup.js'
import {gameList} from './previews.js'
import {supportsSaves} from './saves.js'
import {initSaveManager} from './save-dialog.js'
import {checkDestination,installGame} from './usb-install.js'

createIcons({icons:{Cpu,Bluetooth,Blocks,Library,CircuitBoard,Usb,ArrowRight,ChevronRight,PackageOpen,Download,HardDrive,Gift,RotateCcw,X,Unplug,Timer,
  MonitorSmartphone,FileUp,Play,MemoryStick,Wifi,RefreshCw,ShieldCheck,ArrowLeft,Search,Type,LifeBuoy,History,BookOpen,TriangleAlert}})
const $=selector=>document.querySelector(selector)
const root=new URL('./release/',document.baseURI).href
const showSources=initNotices(root)
const tabs=[...document.querySelectorAll('nav button')]
let port,device,release,bundle,working=false
const guide=initGuide({show,state:()=>({device,games,bluetooth:!!port?.bluetooth,version:(bundle||release)?.version,update:compareVersions((bundle||release)?.version,device?.version)===1})})
const bytes=file=>file.arrayBuffer().then(b=>new Uint8Array(b))
function panel(active){
  $('.hero').hidden=active
  $('#flash-panel').hidden=!active
  $('#panel-open').hidden=active
  $('#feedback').hidden=true
}
$('#panel-open').onclick=()=>{
  panel(true)
  $('#panel-title').focus({preventScroll:true})
  window.scrollTo(0,0)
}
$('#panel-back').onclick=()=>{
  panel(false)
  $('#panel-open').focus({preventScroll:true})
  window.scrollTo(0,0)
}
function show(view,read=true){
  panel(false)
  for(const tab of tabs){
    const on=tab.dataset.view===view
    tab.setAttribute('aria-pressed',String(on))
    $('#'+tab.dataset.view).hidden=!on
  }
  if(view==='flash'){
    $('.hero').after($('#feedback'))
    refreshBackups()
  }else $('footer').before($('#feedback'))
  if(read&&view==='manage'&&device&&!working)perform(()=>connect(true))
  else if(view==='manage')resumePreviews()
}
for(const tab of tabs)tab.onclick=()=>{guide.exit();show(tab.dataset.view)}
function message(value,label,error=false){
  const box=$('#feedback')
  box.hidden=false
  box.classList.toggle('bad',error)
  $('#feedback span').textContent=label
  $('output').textContent=value==null?'':value+'%'
  $('#feedback progress').hidden=value==null
  $('#feedback progress').value=value||0
}
function fail(e){
  const msg=e.name==='NotFoundError'?'已取消选择设备':e.message||String(e)
  message(null,msg,true)
}
function lock(active){
  working=active
  for(const el of document.querySelectorAll('#tools button,header button,#tools input'))el.disabled=active
  $('#cancel').disabled=false
  lockSelection(active)
  if(!active)refreshFirmwareAction()
}
async function perform(action,step){
  if(working)return
  lock(true)
  let completed
  try{
    // Claim priority before waiting. The reader finishes only its current
    // response and releases the serial port before a foreground command.
    if(previewRead){
      const expected=port
      await previewRead
      if(expected!==port)return
    }
    if(await action()!==false)completed=step
  }catch(e){fail(e)}
  finally{lock(false);guide.refresh(completed);resumePreviews()}
}
function confirmFlash(first){
  const order=first?null:compareVersions(bundle.version,device.version)
  const action=first?'首次安装':order===1?'更新固件':order===-1?'降级固件':'重新刷写'
  $('#confirm-title').textContent=action+' · '+versionLabel(bundle.version)
  const scope=first?
    '仅适用于 Waveshare ESP32-S3-Touch-LCD-1.54。\n网页会先备份并校验 16 MiB 闪存，发起下载后再覆盖原系统。SD 卡不受影响。\n\n清除浏览器的站点数据会删除自动备份。安装后请确认 .bin 文件已下载到电脑。文件可能包含私人信息，请妥善保管。':
    (order===0?'将重新写入当前版本 '+versionLabel(bundle.version):order===-1?'将降级到较早的固件':'将写入所选固件')+
    '。仅写入启动器分区，保留 SD 卡上的游戏和存档。如有游戏正在运行，会先保存并备份当前进度。'
  $('#confirm-note').textContent=scope+'\n\n写入和校验时请勿断电、拔线或关闭网页。如需手动拔插 USB，请等页面提示后再拔线，3 秒后插回原接口。'
  return confirmation(first?'备份并安装':'确认写入',{writesFlash:true})
}

// The permanent help page and the write confirmation share one notice.
$('#guide-privacy h2').after($('#flash-disclaimer .flash-risk').cloneNode(true))
function confirmation(button,{secondary=false,cancel='取消',writesFlash=false}={}){
  const modal=$('#confirmation')
  const ack=$('#flash-ack')
  const accept=modal.querySelector('[value=yes]')
  modal.querySelector('[value=cancel]').textContent=cancel
  accept.textContent=button
  accept.classList.toggle('primary',!secondary)
  accept.classList.toggle('text',secondary)
  $('#flash-consent').hidden=!writesFlash
  ack.disabled=!writesFlash
  ack.checked=false
  accept.disabled=writesFlash
  ack.onchange=()=>{accept.disabled=writesFlash&&!ack.checked}
  modal.returnValue='cancel'
  const result=new Promise(resolve=>{
    modal.onclose=()=>{
      const confirmed=modal.returnValue==='yes'&&(!writesFlash||ack.checked)
      ack.checked=false
      ack.onchange=null
      resolve(confirmed)
    }
  })
  modal.showModal()
  modal.scrollTop=0
  return result
}
function download(name,data){
  const a=document.createElement('a')
  attach(a,name,data)
  a.click()
  setTimeout(()=>URL.revokeObjectURL(a.href),60000)
}
function attach(a,name,data){
  if(a.href?.startsWith('blob:'))URL.revokeObjectURL(a.href)
  a.href=URL.createObjectURL(new Blob([data],{type:'application/octet-stream'}))
  a.download=name
}
const backupNote=$('#backup-note').textContent
async function refreshBackups(){
  const panel=$('#backups'),list=$('#backup-list')
  let entries
  try{entries=await listBackups()}
  catch{
    panel.hidden=false
    $('#backup-note').textContent='无法访问备份。请允许此站点在浏览器中保存数据后重试首次安装。'
    $('#backup-count').hidden=true
    list.replaceChildren()
    return
  }
  panel.hidden=!entries.length
  $('#backup-note').textContent=backupNote
  $('#backup-count').hidden=false
  $('#backup-count').textContent=entries.length+' 份'
  list.replaceChildren()
  for(const entry of entries){
    const row=document.createElement('div'),meta=document.createElement('div')
    const title=document.createElement('strong'),date=document.createElement('small')
    const time=new Date(entry.created).toLocaleString('zh-CN',{hour12:false})
    row.className='backup-row'
    title.textContent='ESP32-S3 · '+entry.mac.toUpperCase()
    date.textContent=time+(entry.reason==='restore'?' · 恢复前':' · 首次安装')+' · 16 MiB'
    meta.append(title,date)
    const save=document.createElement('button'),remove=document.createElement('button')
    save.textContent='重新下载'
    remove.textContent='清除'
    save.className=remove.className='text'
    save.disabled=remove.disabled=working
    save.onclick=()=>perform(async()=>{
      download(entry.name,await loadBackup(entry))
      message(null,'已请求下载备份。请在浏览器下载记录中查看。')
    })
    remove.onclick=()=>perform(async()=>{
      $('#confirm-title').textContent='清除这份备份？'
      $('#confirm-note').textContent=title.textContent+'\n'+date.textContent+'\n\n此操作无法撤销。只会删除当前浏览器中的副本，不影响开发板或已下载的文件。'
      if(!await confirmation('确认清除',{secondary:true}))return
      await deleteBackup(entry.id)
      await refreshBackups()
      message(null,'已清除浏览器中的这份备份。')
    })
    const restore=document.createElement('button')
    restore.textContent='恢复系统'
    restore.className='text'
    restore.disabled=working
    restore.onclick=()=>perform(async()=>{
      const image=validateImage(await loadBackup(entry),entry)
      await restoreSystem(image)
    })
    row.append(meta,save,restore,remove)
    list.append(row)
  }
}
const defaultHeading=$('.hero h1').textContent
const defaultIntro=$('#intro').cloneNode(true)
function refreshFirmwareAction(){
  const target=bundle||release
  const order=compareVersions(target?.version,device?.version)
  const update=order===1
  const wireless=!!device&&port?.bluetooth
  const onlyBluetooth=!navigator.serial&&!!navigator.bluetooth?.requestDevice
  const reflash=!!device&&!update
  const button=$('#connect')
  button.classList.toggle('primary',!reflash)
  button.classList.toggle('reflash',reflash)
  button.disabled=working||!!device&&!target
  $('#connect span').textContent=!device?'连接设备':update?'更新固件':'重新刷写'
  $('#first').hidden=!!device||onlyBluetooth
  for(const el of document.querySelectorAll('[data-ble]'))
    el.hidden=!!device||!navigator.bluetooth?.requestDevice||onlyBluetooth&&!!el.closest('.hero')
  $('#library-connect').hidden=!!device?.games.length
  $('#reload').hidden=!device&&onlyBluetooth
  $('#bt-settings').hidden=!wireless
  $('#install-link').textContent=wireless?'蓝牙已连接，安装期间请保持设备靠近。':onlyBluetooth?'请在开发板上打开蓝牙管理。':'用 USB 数据线连接电脑。'
  $('#install-usb').classList.toggle('wireless',!!wireless||onlyBluetooth)
  if(wireless){
    $('.hero h1').textContent=update?'有新固件可用':'蓝牙已连接'
    $('#intro').textContent=update?'可更新至 '+versionLabel(target.version)+'，请连接 USB 数据线。':'启动器 '+versionLabel(device.version)+' · 可安装游戏、管理存档和调整设置。'
    $('#connect span').textContent=update?'连接 USB 更新':'切换到 USB'
    button.disabled=working||!navigator.serial
    if(!navigator.serial)$('#intro').textContent+=' 刷写固件请使用电脑连接 USB。'
    return
  }
  if(!device&&onlyBluetooth){
    $('.hero h1').textContent=defaultHeading
    $('#intro').textContent='在开发板上打开「设置 → 蓝牙管理」。'
    $('#connect span').textContent='蓝牙连接'
    return
  }
  if(!device){
    $('.hero h1').textContent=defaultHeading
    $('#intro').replaceChildren(...defaultIntro.cloneNode(true).childNodes)
    return
  }
  let title='已连接设备',intro='暂时无法比较固件版本。'
  if(update){
    title='有新固件可用'
    intro='可将启动器更新至 '+versionLabel(target.version)+'。'
  }else if(order===0){
    title='无需更新固件'
    intro='已安装启动器 '+versionLabel(device.version)+'。'
  }else if(order===-1){
    title='设备版本较新'
    intro='重新刷写将降级至较早的固件 '+versionLabel(target.version)+'。'
  }else if(!target){
    intro=release===undefined?'正在读取固件版本…':'未能载入网页固件，请选择本地固件。'
  }
  $('.hero h1').textContent=title
  $('#intro').textContent=intro
}
const frames=new Map()
let previewJobs=[],previewRead
function canReadPreviews(){
  return port&&device&&!working&&!$('#manage').hidden&&$('#walk').hidden&&
    !$('#save-dialog').open&&!$('#bt-panel').open
}
function resumePreviews(){
  if(previewRead||!previewJobs.length||!canReadPreviews())return
  const jobs=previewJobs
  previewRead=serial(port,async io=>{
    while(jobs===previewJobs&&jobs.length&&canReadPreviews()){
      await jobs.shift().read(io)
    }
  }).catch(()=>{
    if(jobs!==previewJobs)return
    jobs.length=0
    const hint=$('#preview-note')
    hint.textContent='部分画面读取失败，请重新进入「管理游戏」重试。'
    hint.hidden=false
  }).finally(()=>{
    previewRead=null
    resumePreviews()
  })
}
for(const id of ['#save-dialog','#bt-panel'])$(id).addEventListener('close',resumePreviews)
function displayDevice(current,{refreshActive=false,invalidate}={}){
  if(!current||!device||current.mac!==device.mac)frames.clear()
  for(const id of frames.keys()){
    const game=current.games.find(g=>g.identity===id)
    if(id===invalidate||!game||(!game.has_save&&!game.active)||
        game.active!==device.games.find(g=>g.identity===id)?.active)frames.delete(id)
  }
  device=current
  if(current)for(const game of games){
    if(game.installedOn&&(game.installedOn!==current.mac||!current.games.some(g=>g.identity===game.id))){
      game.installedOn=null
      gameStatus(game,'待安装')
    }
  }
  $('#connection').classList.toggle('online',!!current)
  $('#connection span').textContent=current?(port?.bluetooth?'蓝牙 · 设置':'已连接'):'未连接'
  refreshFirmwareAction()
  $('#summary').hidden=!current
  $('#summary').textContent=!current?'':current.sd_ready?
    current.games.length+' 款游戏 · SD 卡剩余 '+(current.sd_free_bytes/1048576).toFixed(0)+' MiB':'未检测到 SD 卡'
  $('#reload span').textContent=current?'读取游戏列表':'USB 连接'
  $('#reload svg').style.display=current?'none':''
  $('#save-upgrade').hidden=!current||supportsSaves(current)
  previewJobs=gameList($('#library'),current,game=>{if(!working)openSaves(game)},{frames,refreshActive})
}
$('#go-update').onclick=()=>{guide.exit();show('flash')}
const openSaves=initSaveManager({download,perform,displayDevice,getDevice:()=>device,getPort:()=>port})
function disconnectBluetooth(notice=true){
  if(!port?.bluetooth)return
  const previous=port
  port=null
  previous.disconnect()
  $('#bt-panel').close()
  $('#save-dialog').close()
  displayDevice(null)
  if(notice)message(null,'蓝牙已断开')
  guide.refresh()
}
const settingsDialog=initBluetoothSettings(()=>port,disconnectBluetooth,()=>previewRead)
$('#bt-settings').onclick=settingsDialog
const pair=$('#bt-pair')
const pairHint=$('#bt-tip').textContent
let installAfterPairing=false,pairAttempt
function resetComparison(){
  $('#bt-number').textContent=''
  $('#bt-compare').hidden=true
  $('#bt-choose').hidden=false
}
function chooseBluetooth(install=false){
  installAfterPairing=install===true
  resetComparison()
  $('#bt-tip').textContent=pairHint
  pair.showModal()
}
$('#bt-cancel').onclick=()=>{pairAttempt?.abort();pair.close()}
pair.oncancel=()=>pairAttempt?.abort()
$('#bt-choose').onclick=()=>perform(async()=>{
  $('#bt-choose').disabled=true
  pairAttempt=new AbortController()
  try{
    port=await selectBluetooth(lost=>{
      if(port===lost){
        disconnectBluetooth(false)
        message(null,'蓝牙已断开，请重新打开开发板上的「蓝牙管理」。',true)
      }
    },()=>{
      $('#bt-tip').textContent='正在连接开发板…'
      return pairAttempt.signal
    },number=>{
      $('#bt-choose').hidden=true
      $('#bt-number').textContent=number.slice(0,3)+' '+number.slice(3)
      $('#bt-compare').hidden=false
      $('#bt-tip').textContent='数字一致时，请点开发板上的「数字一致才确认」。如果不同，请取消连接。'
    })
    pair.close()
    await connect(true)
    if(installAfterPairing){
      installAfterPairing=false
      setTimeout(()=>{if(port?.bluetooth&&device&&!working)runInstall('usb')},0)
    }
  }catch(e){
    disconnectBluetooth(false)
    if(pairAttempt.signal.aborted)return false
    if(pair.open)$('#bt-tip').textContent=e.name==='NotFoundError'?'未选择设备。请先通过 USB 更新启动器，并在开发板上打开「蓝牙管理」。':e.message
    else throw e
    return false
  }finally{pairAttempt=null;resetComparison();$('#bt-choose').disabled=false}
},'connect')
$('#walk-ble').onclick=chooseBluetooth
for(const el of document.querySelectorAll('[data-ble]'))el.onclick=chooseBluetooth
window.addEventListener('pagehide',()=>{if(port?.bluetooth)disconnectBluetooth(false)})
async function selectPort(){
  if(!navigator.serial)throw Error('请用桌面版 Chrome 或 Edge 通过 HTTPS 或 localhost 打开网页')
  return navigator.serial.requestPort({filters:[boardFilter]})
}
async function connect(reuse=false){
  if(!reuse||!port)port=await selectPort()
  message(10,'正在读取设备信息')
  try{
    const selected=port
    const current=await inspect(selected)
    if(port!==selected)throw Error('设备已断开，请重新连接。')
    displayDevice(current,{refreshActive:true})
  }catch(e){disconnectBluetooth(false);displayDevice(null);throw e}
  if(!device)throw Error('设备已断开，请重新连接。')
  if(!$('#flash').hidden)$('#feedback').hidden=true
  else message(null,'已连接 · 启动器 '+versionLabel(device.version))
}
const flow=$('#flash-progress')
flow.oncancel=e=>e.preventDefault()
function startFlash(first,restoring=false){
  const title=$('#confirm-title').textContent
  $('#flash-meter').append($('#feedback'))
  $('#boot-actions').hidden=$('#plug-steps').hidden=true
  $('.flow-label span').textContent=title
  flow.showModal()
  let phase=-1
  function progress(value,label){
    const next=value>=95?2:value>=(first?56:19)?1:0
    if(next!==phase){
      phase=next
      for(const [i,el] of [...flow.querySelectorAll('.flow-steps span')].entries()){
        el.classList.toggle('reached',i<=phase)
        el.setAttribute('aria-current',i===phase?'step':'false')
      }
      $('#flash-stage').textContent=['正在准备备份',restoring?'正在恢复系统':'正在写入固件',restoring?'正在重启设备':'正在确认重启'][phase]
      $('#flash-note').textContent=phase===2?(restoring?'整片闪存已校验，请等待设备重启。':'固件已校验，正在尝试自动重连。请先保持 USB 连接。'):
        '请保持供电和 USB 连接。写入和校验期间请勿拔线。'
    }
    message(value,label)
  }
  progress(0,'正在准备设备')
  return progress
}

async function reconnect(target){
  let requested=false
  function nextChoice(){
    return new Promise(resolve=>{
      const choose=manual=>{
        requested=true
        $('#boot-select').disabled=$('#later').disabled=true
        // Ask for permission during the click, then wait for the current
        // automatic probe to close before opening the chosen port.
        resolve(manual?selectPort().catch(()=>null):false)
      }
      $('#boot-select').onclick=()=>choose(true)
      $('#later').onclick=()=>choose(false)
      $('#boot-select').disabled=$('#later').disabled=false
    })
  }
  function prompt(){
    $('#flash-stage').textContent='请拔插 USB 数据线'
    $('#flash-note').textContent='写入和校验已完成，现在可以拔线。插回后网页会自动重连。如果没有连上，请手动选择串口。'
    $('#boot-actions').hidden=$('#plug-steps').hidden=false
    message(98,'正在等待开发板重新连接…')
  }
  let choice=nextChoice()
  // The USB interface can disappear before the final signal is acknowledged.
  // Give the new application time to answer even if reset reported a port error.
  const timer=setTimeout(prompt,4000)
  let result
  try{
    result=await waitForBoot(target,navigator.serial,confirmBoot,()=>requested)
  }finally{clearTimeout(timer)}
  if(!requested&&result?.device)return result
  while(true){
    if(!requested){
      $('#boot-actions').hidden=$('#plug-steps').hidden=false
      $('#flash-stage').textContent='请确认启动器版本'
      $('#flash-note').textContent='固件已写入并校验。如果还未拔插，请按下方步骤操作，再选择原开发板。无需重新刷写。'
      const hint=result?.mismatch==='board'?'所选设备与刚才刷写的开发板不一致，请重新选择。':
        result?.mismatch==='version'?'设备运行的固件与本次写入的目标不一致，请重新连接并核对。':
        '手动选择串口只会读取设备信息，不会再次写入。'
      message(null,hint)
    }
    const chosen=await choice
    if(chosen===false)return null
    message(99,'正在确认设备和启动器版本')
    result=chosen&&await confirmBoot(chosen,target).catch(()=>null)
    if(result?.device)return result
    requested=false
    choice=nextChoice()
  }
}
async function install(first){
  if(port?.bluetooth)throw Error('刷写固件前请切换到 USB 连接。')
  if(first){
    port=await selectPort()
    message(0,'正在识别开发板')
  }
  if(!bundle){
    if(!release)throw Error('请先选择固件包')
    message(1,'正在校验固件')
    const downloaded=validateBundle(await bytes(await fetch(root+'launcher.tpfw')),release.sha256)
    if(downloaded.version!==release.version)throw Error('固件与网页标注的版本不一致，请刷新后重试')
    bundle=downloaded
  }
  if(first){
    message(2,'正在检查开发板是否已安装启动器')
    let existing
    try{existing=await inspect(port)}catch{}
    if(existing){
      displayDevice(existing)
      message(null,'已检测到启动器，将保留原有分区。')
      return
    }
    $('#feedback').hidden=true
  }
  if(!await confirmFlash(first)){message(null,'已取消写入');return false}
  try{
    const progress=startFlash(first)
    const target=await flash(port,bundle,first?null:device,progress,download)
    const result=await reconnect(target)
    port=result?.port||null
    displayDevice(result?.device||null)
    if(result)message(100,'启动器 '+versionLabel(device.version)+' 已启动并确认版本。'+(first?'请检查浏览器下载记录，也可以在「固件与备份」中重新下载。':''))
    else message(null,'固件已写入并校验。稍后连接开发板即可查看运行版本。')
  }catch(e){displayDevice(null);throw e}
  finally{
    $('#boot-select').onclick=$('#later').onclick=null
    flow.close()
    $('.hero').after($('#feedback'))
    if(first)await refreshBackups()
  }
}
async function restoreSystem(image){
  if(port?.bluetooth)throw Error('恢复整机备份前请先断开蓝牙，使用 USB 数据线连接开发板。')
  $('#confirm-title').textContent='恢复备份中的系统？'
  $('#confirm-note').textContent='仅可用于原开发板 '+image.mac.toUpperCase()+'。\n\n将先备份当前系统，再覆盖全部 16 MiB 板载闪存和设备设置。SD 卡不受影响。若原备份来自出厂时，将恢复出厂系统。\n\n仅使用本机的可信备份。写入和校验期间请保持供电，不要关闭页面或拔线。'
  if(!await confirmation('确认恢复',{writesFlash:true}))return
  const chosen=await selectPort()
  const warn=e=>{e.preventDefault();e.returnValue=''}
  window.addEventListener('beforeunload',warn)
  try{
    const progress=startFlash(true,true)
    progress(1,'正在识别原开发板')
    // A factory firmware or the ROM download mode cannot speak INFO.
    // Require the ROM-reported MAC in flash() even if this probe succeeds.
    const current=await inspect(chosen).catch(()=>null)
    const result=await flash(chosen,null,current,progress,download,image)
    message(100,'整片备份已恢复并校验。'+(result.resetFailed?'请断电重启设备。':'请查看设备画面，若未启动请断电重启。')+'恢复前的副本已保存在本浏览器。')
  }finally{
    window.removeEventListener('beforeunload',warn)
    flow.close()
    $('.hero').after($('#feedback'))
    port=null
    displayDevice(null)
    await refreshBackups()
    $('#feedback').scrollIntoView({block:'nearest'})
  }
}
$('#restore-file').onclick=()=>$('#image-file').click()
$('#image-file').onchange=()=>perform(async()=>{
  const input=$('#image-file'),file=input.files[0]
  input.value=''
  if(file)await restoreSystem(await importImage(file,await listBackups()))
})
function connectDefault(){
  if(!device&&!navigator.serial&&navigator.bluetooth?.requestDevice)return chooseBluetooth()
  return perform(()=>connect(!!device),'connect')
}
$('#connect').onclick=()=>{
  if(port?.bluetooth)return perform(async()=>{
    const expected=device.mac
    const selected=await selectPort()
    disconnectBluetooth(false)
    port=selected
    await connect(true)
    if(device.mac!==expected){
      port=null
      displayDevice(null)
      throw Error('USB 连接的开发板与蓝牙设备不同，请重新选择。')
    }
  },'connect')
  return device?perform(()=>install(false),'update'):connectDefault()
}
$('#first').onclick=()=>perform(()=>install(true),'first')
$('#connection').onclick=()=>port?.bluetooth?settingsDialog():connectDefault()
$('#reload').onclick=()=>connectDefault()
$('#choose').onclick=()=>$('#fw').click()
$('#fw').onchange=()=>perform(async()=>{
  const file=$('#fw').files[0]
  $('#fw').value=''
  if(!file)return
  if(file.size>6000000)throw Error('固件包过大')
  const raw=await bytes(file)
  bundle=validateBundle(raw)
  panel(false)
  $('#version').textContent=versionLabel(bundle.version)
  $('#origin').textContent='本地固件'
  attach($('#download'),file.name,raw)
  message(null,'本地固件已载入。请只刷写可信来源的固件。')
})
navigator.serial?.addEventListener('disconnect',e=>{
  if((!working||previewRead)&&e.target===port){$('#save-dialog').close();port=null;displayDevice(null);message(null,'USB 已断开');guide.refresh()}
})
if(!navigator.serial&&!navigator.bluetooth?.requestDevice){
  $('#warning').hidden=false
  $('#warning').textContent='USB 连接需要在电脑上使用 Chrome 或 Edge。也可展开「高级选项」，通过 SD 卡或手机安装。'
}
initSelection(action=>perform(action,'files'),()=>{if(!working)guide.refresh()})

function confirmGame(game,{existing,same,partial},batch){
  if(!existing&&!partial){
    if(!game.experimental)return true
    $('#confirm-title').textContent='安装实验版 · '+game.name
    $('#confirm-note').textContent='已通过网页启动检查。设备打开游戏时还会检查运行结果，其他场景仍可能出现问题。当前游戏将先保存并退出。'
    return confirmation('安装实验版',{cancel:batch?'跳过这款':'取消'})
  }
  const action=same?'重新安装':existing?'更新游戏':'继续安装'
  $('#confirm-title').textContent=action+' · '+game.name
  const description=same?'设备上已有相同版本，无需更新。是否仍要重新安装？':
    existing?'设备上已有此游戏，是否更新为所选版本？':'检测到未完成的安装，是否继续并替换不完整的文件？'
  const figures=existing&&!same&&game.profile==='tama-go'?
    ($('#chips').files.length?'更新后将使用本次选择的芯片。':'此次没有选择芯片，更新后将不再显示原有芯片。'):''
  $('#confirm-note').textContent=(game.experimental?'实验版尚未验证全部场景。':'')+description+figures+'\n\n当前游戏会先保存并退出，已有存档会保留。'
  return confirmation(action,{secondary:same,cancel:batch?'跳过这款':'取消'})
}
function cancelAction(label,action){
  $('#cancel').hidden=!action
  $('#cancel').textContent=label
  $('#cancel').onclick=action
  $('#install-usb').hidden=!!action
}

// One worker at a time. Keep each verified result for transfer retries and
// the advanced download options until its row is removed or its chips change.
async function prepareGame(game,report){
  if(game.prepared)return game.prepared
  const selected=game.profile==='tama-go'?[...$('#chips').files]:[]
  if(selected.length>24||selected.some(f=>f.size>524288))throw Error('芯片数量或大小超过限制')
  const chips=await Promise.all(selected.map(async f=>({name:f.name,data:await bytes(f)})))
  const worker=new Worker(new URL('./build.worker.js',import.meta.url),{type:'module'})
  try{
    const result=await new Promise((resolve,reject)=>{
      cancelAction('取消',()=>reject(new DOMException('已取消','AbortError')))
      worker.onerror=()=>reject(Error('读取游戏失败，请重新选择文件后重试。'))
      worker.onmessage=({data})=>{
        if(data.error){
          const reason=data.error.includes('芯片')||data.error.startsWith('实验版')?data.error:
            game.experimental?'实验版未通过兼容性检查，未传输此游戏。':'无法验证游戏文件，请检查文件后重试。'
          reject(Error(reason))
        }else if(data.result)resolve(data.result)
        else report(data.value)
      }
      worker.postMessage({root,rom:game.rom,chips})
    })
    game.prepared={id:game.id,...result}
    return game.prepared
  }finally{
    worker.terminate()
    cancelAction('',null)
  }
}

function progress(game,index,total,stage,value){
  const part=total>1?(index+1)+' / '+total+' · ':''
  gameStatus(game,stage+' '+value+'%','active')
  installStatus(Math.floor((index*100+value)/total),part+game.name+' · '+stage+' '+value+'%')
}

async function directInstall(){
  if(!device||!port)port=await selectPort()
  installStatus(0,'正在连接设备…')
  const selected=await inspect(port)
  if(device&&selected.mac!==device.mac)throw Error('设备已更换，请重新连接。')
  displayDevice(selected)
  // A retry skips games confirmed on this device. If everything is already
  // installed, an explicit repeat still goes through the normal confirmation.
  const pending=games.filter(g=>!g.installedOn)
  const queue=pending.length?pending:games
  const total=queue.length
  let installed=0,skipped=0,failed=0,stop=false
  for(const [i,game] of queue.entries()){
    const report=(stage,value)=>progress(game,i,total,stage,value)
    const start=game.prepared?0:60
    try{
      checkDestination(device,game.id)
      report('正在准备',0)
      await prepareGame(game,p=>report('正在准备',Math.floor(p*start/100)))
    }catch(e){
      if(e.name==='AbortError'){gameStatus(game,'已取消');throw e}
      gameStatus(game,e.message,'error')
      if(total===1)throw e
      failed++
      continue
    }
    // Never interrupt the board in the middle of a binary upload.
    if(i+1<total)cancelAction('完成本款后停止',()=>{
      stop=true
      $('#cancel').disabled=true
      $('#cancel').textContent='本款完成后停止'
    })
    try{
      report('正在检查设备',start)
      if(!port)throw Error('设备已断开，请重新连接后继续安装。')
      await inspect(port,async(current,io)=>{
        if(current.mac!==selected.mac)throw Error('设备已更换，请重新连接。')
        displayDevice(current)
        const after=await installGame(io,current,game.prepared,
          choice=>confirmGame(game,choice,total>1),
          p=>report(p<15?'正在检查设备':p<97?'正在传输':'正在确认安装',start+Math.floor((100-start)*p/100)))
        if(!after){
          skipped++
          gameStatus(game,total>1?'已跳过':'已取消')
          return
        }
        displayDevice(after,{invalidate:game.id})
        game.installedOn=after.mac
        gameStatus(game,'已安装','done')
        installed++
      })
    }catch(e){
      gameStatus(game,'安装失败','error')
      throw Error(game.name+' · '+e.message)
    }finally{cancelAction('',null)}
    if(stop)break
  }
  if(total===1){
    if(skipped)installStatus(null,'已取消安装，设备上的游戏未更改。')
    else installStatus(100,queue[0].name+' 已安装，可在设备的游戏列表中打开。')
    return !skipped
  }
  const result=['已安装 '+installed+' 款']
  if(skipped)result.push('跳过 '+skipped+' 款')
  if(failed)result.push('失败 '+failed+' 款')
  if(stop)result.push('已停止后续安装')
  installStatus(stop||failed?null:100,result.join('，')+'。',!!failed)
  return installed===total
}

async function exportGames(destination){
  const sd=destination==='sd',multiple=games.length>1
  const results=[]
  for(const [i,game] of games.entries()){
    const report=p=>progress(game,i,games.length,'正在准备下载',p)
    report(0)
    try{
      results.push(await prepareGame(game,report))
      gameStatus(game,game.installedOn?'已安装':'已就绪','done')
    }catch(e){
      gameStatus(game,e.name==='AbortError'?'已取消':e.message,'error')
      throw e
    }
  }
  if(multiple)download(sd?'TamaPi3-SD.zip':'TamaPi3-phone.zip',batchArchive(results,destination))
  else download(results[0].name+(sd?'.zip':'.tpgame'),results[0][destination])
  installStatus(null,sd?'下载已开始。请解压到 SD 卡根目录。':
    multiple?'下载已开始。解压后请在手机设置网页逐个安装。':'下载已开始。请在手机上打开设备设置，选择「游戏」安装。')
}
function runInstall(destination){
  if(!games.length)return
  return perform(async()=>{
    $('#feedback').hidden=true
    try{
      if(destination==='usb')return await directInstall()
      else await exportGames(destination)
    }catch(e){
      if(e.name==='AbortError'||e.name==='NotFoundError'){
        installStatus(null,e.name==='NotFoundError'?'已取消选择设备。':'已取消。')
        return false
      }
      if(destination==='usb'){
        disconnectBluetooth(false)
        port=null
        displayDevice(null)
      }
      installStatus(null,e.message||'操作失败，请重试。',true)
      return false
    }
  },destination)
}
$('#install-usb').onclick=()=>!device&&!navigator.serial&&navigator.bluetooth?.requestDevice?chooseBluetooth(true):runInstall('usb')
$('#sd').onclick=()=>runInstall('sd')
$('#phone').onclick=()=>runInstall('phone')
lock(false)
window.onbeforeunload=e=>{if(working){e.preventDefault();e.returnValue=true}}
show('flash')
fetch(root+'index.json').then(r=>r.ok?r.json():null).then(data=>{
  if(!data?.version||!data.sha256)throw Error('固件信息不完整')
  release=data
  if(!bundle)$('#version').textContent=versionLabel(data.version)
}).catch(()=>{
  release=null
  if(!bundle)$('#version').textContent='未载入'
}).finally(()=>{refreshFirmwareAction();showSources(release);if(!working)guide.refresh()})
