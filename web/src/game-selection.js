import {identify} from './packages.js'

const $=selector=>document.querySelector(selector)
const drop=$('#drop'),chipRow=$('#chiprow'),chips=$('#chips')
const initialNote=$('#usb-note').textContent
export const games=[]

export function installStatus(percent,label,error=false){
  $('#usb-note').textContent=label
  $('#usb-note').classList.toggle('bad',error)
  $('#usb-progress').hidden=percent==null
  $('#usb-progress').value=percent||0
}
export function gameStatus(game,text,state=''){
  game.status.textContent=text
  game.status.dataset.state=state
}
export function lockSelection(active){
  $('#sd').disabled=$('#phone').disabled=active||!games.length
  $('#install-usb').disabled=active||!games.length||(!navigator.serial&&!navigator.bluetooth?.requestDevice)
  if(!active){
    const remaining=games.filter(g=>!g.installedOn).length
    const label=remaining&&remaining<games.length?'继续安装剩余 '+remaining+' 款':
      games.length>1?'安装 '+games.length+' 款游戏':'安装到设备'
    $('#install-usb span').textContent=label
  }
}
function remove(game){
  if(!game)games.length=0
  else games.splice(games.indexOf(game),1)
  render()
}
function row(game,i){
  const item=document.createElement('div')
  item.className='rom-row'
  item.setAttribute('role','listitem')
  const number=document.createElement('span'),meta=document.createElement('div')
  const name=document.createElement('strong'),file=document.createElement('small')
  number.className='rom-number'
  number.textContent=i+1
  name.textContent=game.name
  if(game.experimental){
    const badge=document.createElement('span')
    badge.className='rom-beta'
    badge.textContent='实验版'
    name.append(badge)
  }
  file.title=file.textContent=game.filename
  meta.append(name,file)
  const button=document.createElement('button')
  button.className='text'
  button.textContent='移除'
  button.setAttribute('aria-label','移除 '+game.name)
  button.onclick=()=>remove(game)
  item.append(number,meta,game.status,button)
  if(game===games.find(g=>g.profile==='tama-go'))item.append(chipRow)
  return item
}
let onSelectionChange
function render(){
  const count=games.length
  $('#feedback').hidden=$('#file-notice').hidden=true
  $('#selection').hidden=!count
  $('#experimental-note').hidden=!games.some(g=>g.experimental)
  $('#selection-title').textContent='已选 '+count+' 款游戏'
  drop.classList.toggle('compact',!!count)
  $('#drop strong').textContent=count?'继续添加游戏':'选择或拖入游戏文件'
  $('#phone-unzip').hidden=count<2
  const tama=games.find(g=>g.profile==='tama-go')
  chipRow.hidden=!tama
  if(!tama){
    $('#selection').after(chipRow)
    chips.value=''
  }
  $('#chip-count').textContent=chips.files.length?'已选 '+chips.files.length+' 个':'可选'
  $('#remove-chips').hidden=!chips.files.length
  $('#rom-list').replaceChildren(...games.map(row))
  installStatus(null,count?'将按列表顺序安装。设备会先保存并退出当前游戏。':initialNote)
  lockSelection(false)
  onSelectionChange?.()
}
async function addFiles(files){
  const invalid=[],duplicates=[]
  for(const file of files){
    try{
      if(![655360,4194304,8388608].includes(file.size))throw Error()
      const rom=new Uint8Array(await file.arrayBuffer())
      const model=identify(rom)
      if(games.some(game=>game.id===model.id)){
        duplicates.push(model.name)
        continue
      }
      const game={...model,rom,filename:file.name,status:document.createElement('span')}
      game.status.className='rom-status'
      gameStatus(game,'待安装')
      games.push(game)
    }catch{invalid.push(file.name)}
  }
  render()
  if(!games.length){
    installStatus(null,'无法识别游戏。请选择支持的原始游戏文件，压缩文件请先解压。',true)
    return
  }
  const skipped=[]
  if(invalid.length)skipped.push('无法识别 '+invalid.join('、'))
  if(duplicates.length)skipped.push('已忽略重复游戏 '+[...new Set(duplicates)].join('、'))
  $('#file-notice').textContent=skipped.join('。')
  $('#file-notice').hidden=!skipped.length
  return !skipped.length
}
export function initSelection(perform,onChange){
  onSelectionChange=onChange
  const add=files=>{
    // Snapshot FileList before clearing the input or leaving the drop event.
    const selected=Array.from(files)
    if(selected.length)perform(()=>addFiles(selected))
  }
  drop.onclick=()=>$('#rom').click()
  drop.ondragover=e=>{e.preventDefault();if(!drop.disabled)drop.classList.add('over')}
  drop.ondragleave=()=>drop.classList.remove('over')
  drop.ondrop=e=>{
    e.preventDefault()
    drop.classList.remove('over')
    if(!drop.disabled)add(e.dataTransfer.files)
  }
  $('#rom').onchange=e=>{add(e.target.files);e.target.value=''}
  $('#clear-roms').onclick=()=>remove()
  $('#pick-chips').onclick=()=>chips.click()
  $('#remove-chips').onclick=()=>{chips.value='';chips.onchange()}
  chips.onchange=()=>{
    for(const game of games.filter(g=>g.profile==='tama-go')){
      game.prepared=null
      game.installedOn=null
      gameStatus(game,'待安装')
    }
    render()
  }
}
