import {inspect,readDevice} from './firmware.js'
import {manageSave,preserveSave,historyFor,loadSave,forgetSave,unpackSave,zipLimit} from './saves.js'

export function initSaveManager({download,perform,displayDevice,getDevice,getPort}){
  const dialog=document.querySelector('#save-dialog')
  const $=selector=>dialog.querySelector(selector)
  const options=$('#save-options'),review=$('#save-review'),result=$('#save-result')
  const local=$('#save-local'),proceed=$('#save-proceed'),close=$('#save-close')
  let game,mac,busy=false
  function feedback(text,percent,error=false){
    result.hidden=!text
    result.classList.toggle('bad',error)
    result.querySelector('span').textContent=text
    const bar=result.querySelector('progress')
    bar.hidden=percent==null
    bar.value=percent||0
    if(text)result.scrollIntoView({block:'nearest'})
  }
  const fail=e=>feedback(e.message||'操作未完成，请重新连接开发板',null,true)
  function status(){
    const has=game.has_save||game.active
    const state=(game.active?'运行中':has?'有存档':'无存档')+(game.wrapped?' · 已包装':'')
    $('#save-status').textContent=state+(getDevice()?.active_identity?' · 操作时会先保存并退出当前游戏':'')
    const caps=getDevice()?.capabilities||[]
    $('#edit-game').hidden=!caps.includes('rename')&&!caps.includes('remove')
    $('#rename-game').hidden=!caps.includes('rename')
    $('#remove-game').hidden=!caps.includes('remove')
    $('#save-download').disabled=!has
    $('#save-reset').disabled=!has&&game.wrapped
    $('#save-wrap').disabled=game.wrapped
  }
  function menu(){
    options.hidden=false
    review.hidden=true
    proceed.onclick=null
    feedback('')
    status()
  }
  function confirm(title,text,button,run,danger=false,gift=false){
    feedback('')
    options.hidden=true
    review.hidden=false
    review.querySelector('h2').textContent=title
    review.querySelector('p').textContent=text
    $('#game-name').hidden=true
    $('#save-gift').hidden=!gift
    $('#save-gift input').checked=true
    proceed.textContent=button
    proceed.classList.toggle('danger',danger)
    proceed.onclick=run
    $('#save-back').focus()
  }
  async function entries(){
    const selected=game
    let list
    try{list=await historyFor(selected.identity)}
    catch{local.hidden=true;return}
    if(game!==selected)return
    const copies=$('#save-copies')
    copies.replaceChildren()
    local.hidden=!list.length
    local.querySelector('summary').textContent='此浏览器中的备份 · '+list.length+' 份'
    for(const entry of list){
      const row=document.createElement('div'),time=document.createElement('span')
      const date=new Date(entry.created).toLocaleString('zh-CN',{hour12:false})
      time.textContent=date+' · '+Math.ceil(entry.size/1024)+' KiB'
      time.title=entry.name
      row.append(time)
      function button(label,click){
        const b=document.createElement('button')
        b.className='text'
        b.textContent=label
        b.onclick=async()=>{try{await click()}catch(e){fail(e)}}
        row.append(b)
      }
      button('下载',async()=>download(entry.name,await loadSave(entry)))
      button('恢复',async()=>restore(await loadSave(entry),date))
      button('清除',()=>confirm('清除本机副本？',date+'\n只清除这份浏览器备份。开发板上的进度和下载的文件都会保留。','确认清除',
        async()=>{
          try{await forgetSave(entry.id);menu();await entries();feedback('已清除这份本机副本。')}
          catch(e){fail(e)}
        },true))
      copies.append(row)
    }
  }
  async function run(action,archive){
    if(busy)return
    busy=close.disabled=true
    options.hidden=review.hidden=true
    feedback('正在读取设备',0)
    const id=game.identity
    await perform(async()=>{
      try{
        await inspect(getPort(),async(current,io)=>{
          if(current.active_identity!==getDevice()?.active_identity)throw Error('正在运行的游戏已变化，请关闭此窗口，重新进入「管理游戏」。')
          const {after,copied}=await manageSave(io,current,{mac,id,action,archive},
            (g,m,b)=>preserveSave(g,m,b,download),feedback)
          game=after.games.find(g=>g.identity===id)
          displayDevice(after,{invalidate:['restore','reset','gift'].includes(action)?id:undefined})
          menu()
          const notices={
            backup:'已请求下载存档 ZIP，也可在下方重新下载。',
            wrap:'已重新包装，下次拆开后继续原进度。',
            reset:'进度已重置，下次打开将从头开始。',
            gift:'进度已重置，游戏已包成礼盒。',
            restore:'已恢复备份中的游戏进度。'
          }
          feedback(notices[action]+(copied&&action!=='backup'?' 原存档已备份。':''))
        })
      }catch(e){menu();fail(e);return false}
      finally{await entries();busy=close.disabled=false}
    },action)
  }
  const warning='如有现存进度，将先下载备份并在浏览器保留副本。备份失败会停止操作。'
  function restore(bytes,name){
    unpackSave(game.identity,bytes)
    confirm('恢复这份存档？',name+'\n\n将用这份备份替换当前进度。请只使用可信的备份。\n'+warning,'恢复存档',()=>run('restore',bytes))
  }
  async function editGame(remove){
    const id=game.identity,name=$('#game-name').value.trim()
    const bytes=new TextEncoder().encode(name)
    if(!remove&&(!bytes.length||bytes.length>95||/[\x00-\x1f\x7f]/.test(name))){
      feedback('请输入 1 至 95 字节的名称，不可包含控制字符。',null,true)
      return
    }
    if(busy||!/^[a-f0-9]{64}$/.test(id))return
    const hex=Array.from(bytes,b=>b.toString(16).padStart(2,'0')).join('')
    busy=close.disabled=true
    review.hidden=true
    feedback('正在更新游戏列表…')
    await perform(async()=>{
      try{
        await inspect(getPort(),async(current,io)=>{
          if(current.mac!==mac||current.active_identity!==getDevice()?.active_identity||
             !current.games.some(g=>g.identity===id&&g.name===game.name))
            throw Error('设备上的游戏已变化，请重新进入「管理游戏」。')
          await io.command('INSTALL BEGIN','INSTALL READY',30000)
          try{
            const reply=await io.command(remove?'REMOVE '+id:'RENAME '+id+' '+hex,remove?'REMOVED ':'RENAMED ',15000)
            if(reply.split(' ')[1]!==id)throw Error('设备返回的游戏标识不匹配')
          }finally{await io.command('INSTALL END','INSTALLED ',30000)}
          const after=await readDevice(io)
          const updated=after.games.find(g=>g.identity===id)
          displayDevice(after)
          if(after.mac!==mac||(remove?!!updated:updated?.name!==name))throw Error('未能确认操作结果，请重新进入「管理游戏」。')
          if(remove){
            options.hidden=false
            $('#edit-game').hidden=true
            dialog.close()
          }else{
            game=updated
            $('#save-name').textContent=name
            menu()
            feedback('名称已更新。')
          }
        })
      }catch(e){menu();fail(e)}
      finally{busy=close.disabled=false}
    })
  }
  $('#rename-game').onclick=()=>{
    confirm('重命名游戏','名称将显示在开发板和网页的游戏列表中。','保存名称',()=>editGame(false))
    const field=$('#game-name')
    field.value=game.name
    field.hidden=false
    field.select()
  }
  $('#remove-game').onclick=()=>confirm('卸载「'+game.name+'」？',
    '将移除开发板 SD 卡中的这款游戏和附带的公仔。保留存档，重新安装同一版本后可以继续。','确认卸载',()=>editGame(true),true)
  $('#save-load').onclick=()=>$('#save-file').click()
  $('#save-file').onchange=async e=>{
    const file=e.target.files[0]
    e.target.value=''
    if(!file)return
    try{
      if(file.size>zipLimit)throw Error('请选择 20 MiB 以内的存档 ZIP')
      restore(new Uint8Array(await file.arrayBuffer()),file.name)
    }catch(e){fail(e)}
  }
  $('#save-download').onclick=()=>run('backup')
  $('#save-wrap').onclick=()=>run('wrap')
  $('#save-reset').onclick=()=>confirm('重置这款游戏的进度？',
    '将清除此游戏在开发板上的存档。游戏本身和其他游戏不受影响。\n\n'+warning,
    '确认重置',()=>run($('#save-gift input').checked?'gift':'reset'),true,true)
  $('#save-back').onclick=menu
  close.onclick=()=>dialog.close()
  dialog.oncancel=e=>{if(busy)e.preventDefault()}
  dialog.onclose=()=>{proceed.onclick=null;busy=close.disabled=false}
  return selected=>{
    game=selected
    mac=getDevice().mac
    $('#save-name').textContent=game.name
    menu()
    local.hidden=true
    local.open=false
    dialog.showModal()
    entries()
  }
}
