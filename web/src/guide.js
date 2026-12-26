import {versionLabel} from './version.js'
import references from './references.json' with {type:'json'}
import './guide.css'

const $=selector=>document.querySelector(selector)
const photos={
  model:['back','背面标签上的设备型号和闪存容量'],
  sd:['ports','背面朝上，右侧的细长开口是 microSD 卡槽'],
  usb:['ports','底边的椭圆形接口是 USB-C'],
  boot:['front','屏幕朝向自己，按住顶部最左边的 BOOT 键'],
  release:['front','接好 USB 后，松开顶部最左边的 BOOT 键']
}
function photo(el,key){
  if(el.dataset.photo===key&&el.firstChild)return
  const [file,alt]=photos[key]
  const image=new Image()
  image.alt=alt
  image.loading='lazy'
  image.src='./guide/'+file+'.png'
  el.dataset.photo=key
  el.replaceChildren(image)
  if(el.matches('button')){
    el.setAttribute('aria-label','放大图片，'+alt)
    el.setAttribute('aria-haspopup','dialog')
    el.title='点击放大'
    el.onclick=()=>{
      $('#zoom-title').textContent=alt
      photo($('#zoom-image'),key)
      $('#guide-zoom').showModal()
    }
  }
}

const routes={
  new:['插卡','接线','首次安装','启动','选游戏','安装','游玩'],
  games:['选游戏','安装','游玩'],
  update:['连接','更新','重启'],
  saves:['读取','备份','保管']
}
const serial='在浏览器弹窗里选中开发板的 USB 串口，再点「连接」。'
const usb='操作设备需要电脑上的 Chrome 或 Edge 浏览器。你可以在这里预览步骤。'
const unplug='看到拔插提示后，拔下 USB，等 3 秒再插回原接口。'
const trouble={help:'rescue',link:'找不到串口？'}
const select={help:'compat',link:'支持哪些游戏？'}
const views={选游戏:'build',安装:'build',游玩:'build',读取:'manage',备份:'manage',保管:'manage'}

function instruction(step,{bluetooth,device,games,update,version:build}){
  const version=versionLabel(build)
  const missing=device&&!device.sd_ready
  const count=games.length
  const completed=count>0&&games.every(game=>game.installedOn)
  const files={control:'#game-files',target:'#drop',...select}
  const needsCard='请关机，把 microSD 卡插入开发板，再开机连接。'
  const choose={
    ...files,title:'选择游戏文件',
    task:bluetooth?'已通过蓝牙连接。把 SD 卡留在开发板里，选择游戏文件。':'把 SD 卡留在开发板里，用 USB 数据线连接电脑或选用蓝牙。',
    note:missing?needsCard:''
  }
  switch(step){
    case '插卡':return {
      title:'把 microSD 卡插入开发板',photo:'sd',
      task:'先关机。把背面标签朝向自己，卡槽在右侧。',
      more:['SD 卡怎么选？','建议使用 FAT32 格式的 microSD 卡。格式化前请先备份卡里的文件。卡插入开发板后无需取出，电脑也不需要读卡器。'],next:'已插好卡'}
    case '接线':return {
      title:'用 USB 数据线连接电脑',photo:'usb',
      task:'将 USB-C 端插入开发板底部，另一端接到电脑。',
      more:['怎么判断线能不能用？','请使用能传输文件的数据线。只能充电的线也会让屏幕亮起，但电脑找不到串口。'],next:'已接好线'}
    case '首次安装':return device?{
      title:'已装好 TamaPi³',task:'启动器版本为 '+versionLabel(device.version)+'，可以跳过首次安装。',next:'检查设备'
    }:{
      title:'备份原系统并安装 TamaPi³',target:'#first',...trouble,
      task:serial+'核对型号，阅读并勾选刷机风险声明，再点「备份并安装」。',
      note:'备份成功后会覆盖原系统。操作期间请勿拔线。'}
    case '启动':return device?missing?{
      title:'没有检测到 SD 卡',task:needsCard,target:'#reload',...trouble
    }:{
      title:'开发板已就绪',task:'已连接 TamaPi³ '+versionLabel(device.version)+'，SD 卡可用。',next:'去选游戏',
      note:$('#backups').hidden?'':'清除浏览器的站点数据会删除自动备份。请确认 .bin 文件已下载到电脑并妥善保存。',
      more:['在哪里找原系统备份？','首次安装时，浏览器会下载 .bin 文件。请保留原文件名。也可以退出教程，在「刷固件」页面底部打开「固件与备份」重新下载。']
    }:{title:'确认开发板已重启',task:unplug+'若未自动重连，请重新选择串口。',target:'#connect',...trouble}
    case '选游戏':return count?{
      ...files,title:'核对已选的游戏',task:'可以继续添加文件，也可以前往安装。',next:'下一步'
    }:choose
    case '安装':return !count?choose:completed?{
      title:'已安装所选游戏',task:'可以在开发板上打开游戏了。',next:'开始游玩'
    }:{
      title:'安装到开发板',control:'#game-files',target:'#install-usb',...trouble,
      task:bluetooth?'确认游戏列表，安装期间请保持蓝牙连接。':'确认游戏列表，安装完成前请保持 USB 连接。',
      note:missing?needsCard:games.some(g=>g.profile==='tama-go')?'Tama-Go 可选配公仔，点击「添加 Tama-Go 芯片」即可。':''}
    case '游玩':return {
      title:'在开发板上拆开礼盒',task:'安装完成后，左右滑动选择游戏，轻点礼盒打开。',
      more:['怎样打开菜单？','在游戏中从屏幕顶部下拉打开菜单。Tama-Go 可以从屏幕底部上划切换公仔。'],
      link:'学习备份存档',route:'saves'}
    case '连接':return device?{
      title:'已连接开发板',task:'当前启动器版本为 '+versionLabel(device.version)+'。',next:'检查更新'
    }:{title:'连接开发板',target:'#connect',...trouble,task:'用 USB 数据线连接电脑。'+serial}
    case '更新':return bluetooth&&update?{title:'切换到 USB',target:'#connect',task:'升级需要 USB 数据线。连接同一块开发板，选择串口后再继续。'}:!device?{
      title:'连接后检查版本',target:'#connect',task:serial,...trouble
    }:update?{
      title:'更新到 '+version,target:'#connect',task:'当前版本为 '+versionLabel(device.version)+'。更新会保留 SD 卡中的游戏和存档。',
      note:'阅读并勾选刷机风险声明后确认写入。写入和校验期间请勿拔线。'
    }:{
      title:version?'无需更新固件':'暂时无法比较版本',
      task:'设备版本为 '+versionLabel(device.version)+'。'+(version?'所选固件版本为 '+version+'。':'请退出教程后检查固件是否已载入。'),finish:true}
    case '重启':return device?{
      title:'确认启动器版本',task:device.version===build?'已确认启动器 '+version+' 正常运行。':'设备与目标固件不一致，请重新连接并检查更新。'
    }:{title:'重新连接开发板',target:'#connect',task:unplug+'连接后核对版本号。',...trouble}
    case '读取':return {
      title:'读取游戏列表',target:'#reload',...trouble,
      task:device?'确认装有游戏的 SD 卡已插在开发板中。':'可用蓝牙连接，也可用 USB 数据线连接电脑。'+serial}
    case '备份':return $('.manage-save')?{
      title:'选择要备份的游戏',control:'#library',target:'.manage-save',
      task:'点游戏旁的管理按钮，再点「备份存档」。'
    }:{
      title:!device?'先读取游戏列表':missing?'没有检测到 SD 卡':!$('#save-upgrade').hidden?'需要更新启动器':'没有找到游戏',
      task:!device?'连接开发板，读取游戏后选择要备份的存档。':missing?needsCard:!$('#save-upgrade').hidden?'请退出教程，先更新固件。':'请确认开发板内的 SD 卡已安装游戏。',
      target:'#reload',...trouble}
    case '保管':return {
      title:'保留下载的 ZIP 文件',task:'清除浏览器的站点数据会删除存档备份。请确认 ZIP 文件已下载到电脑，无需解压。',
      more:['如何恢复存档？','在「管理游戏」里找到对应游戏，点管理按钮，再点「恢复存档」，选择备份 ZIP 并核对后确认。']}
  }
}

// Mount the real control so its user gesture, listeners and disabled state stay
// intact. The marker preserves its exact place in the normal tool view.
function walkthrough({show,state},open){
  const walk=$('#walk'),slot=$('#walk-controls')
  const home=document.createComment('walkthrough control')
  let route,index,target,origin
  const step=()=>routes[route]?.[index]
  function mount(control){
    if(control===slot.firstElementChild)return
    if(home.parentNode)home.replaceWith(slot.firstElementChild)
    if(control){
      control.before(home)
      slot.append(control)
    }
  }
  function exit(){
    if(!route)return
    route=null
    target?.classList.remove('walk-target')
    mount(null)
    walk.hidden=true
    show(origin,false)
    $('nav [aria-pressed=true]').focus({preventScroll:true})
    window.scrollTo(0,0)
  }
  function move(next){
    index=next
    const view=views[step()]||'flash'
    if($('#'+view).hidden)show(view,false)
    $('#feedback').hidden=true
    $('#walk-more').open=false
    refresh()
    $('#walk-title').focus({preventScroll:true})
    window.scrollTo(0,0)
  }
  function begin(name){
    $('#guide').close()
    if(!route)origin=$('nav [aria-pressed=true]').dataset.view
    route=name
    walk.hidden=false
    $('#walk-track').replaceChildren(...routes[route].map(()=>document.createElement('span')))
    move(0)
  }
  function refresh(event){
    if(!route)return
    const current=state()
    const {device,games}=current
    const key=step()
    if((key==='首次安装'&&event==='first')||
       (['连接','读取'].includes(key)&&event==='connect'&&device)||
       (key==='更新'&&event==='update')||
       (key==='选游戏'&&event==='files'&&games.length)||
       (key==='安装'&&event==='usb'&&games.length&&games.every(g=>g.installedOn))||
       (key==='备份'&&event==='backup')){
      return move(index+1)
    }
    const item=instruction(key,current)
    const last=item.finish||index===routes[route].length-1
    const image=$('#walk-photo')
    image.hidden=!item.photo
    if(item.photo)photo(image,item.photo)
    $('#walk-title').textContent=item.title
    $('#walk-task').textContent=item.task
    const canPair=!device&&!!navigator.bluetooth?.requestDevice&&['games','saves'].includes(route)&&['选游戏','安装','读取','备份'].includes(key)
    $('#walk-ble').hidden=!canPair
    const note=$('#walk-note')
    note.textContent=!navigator.serial&&!current.bluetooth&&!canPair&&item.target&&item.target!=='#drop'?usb:item.note||''
    note.hidden=!note.textContent
    const more=$('#walk-more')
    more.hidden=!item.more
    if(item.more){
      more.querySelector('summary').textContent=item.more[0]
      more.querySelector('p').textContent=item.more[1]
    }
    $('#walk-step').textContent='第 '+(index+1)+' / '+routes[route].length+' 步 · '+key
    for(const [i,segment] of [...$('#walk-track').children].entries())segment.classList.toggle('reached',i<=index)
    $('#walk-back span').textContent=index?'上一步':'返回'
    target?.classList.remove('walk-target')
    target=item.target?$(item.target):null
    mount(item.control?$(item.control):target)
    target?.classList.add('walk-target')
    if($('#feedback').parentNode!==$('#walk-status'))$('#walk-status').append($('#feedback'))
    const next=$('#walk-next')
    const preview=!item.next&&!!target
    next.classList.toggle('primary',!preview)
    next.querySelector('span').textContent=last?'结束教程':item.next||(preview?'预览下一步':'下一步')
    next.onclick=()=>last?exit():move(index+1)
    const help=$('#walk-help')
    help.hidden=!item.link
    help.textContent=item.link||''
    help.onclick=()=>item.route?begin(item.route):open(item.help)
  }
  $('#walk-back').onclick=()=>index?move(index-1):open('start')
  $('#walk-exit').onclick=exit
  for(const option of document.querySelectorAll('[data-begin]'))option.onclick=()=>begin(option.dataset.begin)
  return {exit,refresh}
}

export function initGuide(context){
  const modal=$('#guide')
  const body=modal.querySelector('.guide-body')
  for(const el of modal.querySelectorAll('[data-photo]'))photo(el,el.dataset.photo)
  for(const {name} of Object.values(references)){
    const row=document.createElement('li')
    row.textContent=name.replace(/^Tamagotchi |^TamaTown /,'')
    const status=document.createElement('small')
    status.textContent='已验证'
    row.append(status)
    $('.compat-list').append(row)
  }
  function open(id){
    for(const pane of body.querySelectorAll('section'))pane.hidden=pane.id!=='guide-'+id
    for(const item of modal.querySelectorAll('[data-guide]'))item.setAttribute('aria-pressed',String(item.dataset.guide===id))
    if(!modal.open)modal.showModal()
    body.scrollTop=0
  }
  for(const button of document.querySelectorAll('[data-guide]'))button.onclick=()=>open(button.dataset.guide)
  $('#guide-close').onclick=()=>modal.close()
  function openLink(){
    if(location.hash!=='#tutorial'&&location.hash!=='#rescue')return
    const id=location.hash==='#tutorial'?'start':'rescue'
    history.replaceState(history.state,'',location.pathname+location.search)
    if(!$('#connection').disabled&&!document.querySelector('dialog[open]:not(#guide)'))open(id)
  }
  window.addEventListener('hashchange',openLink)
  openLink()
  return walkthrough(context,open)
}
