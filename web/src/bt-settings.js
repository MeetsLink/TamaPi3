import {serial} from './firmware.js'

const $=id=>document.querySelector('#bt-'+id)
const pad=n=>String(n).padStart(2,'0')
const time=n=>pad(Math.floor(n/60))+':'+pad(n%60)
const states=['已关闭','扫描中…','未连接','连接中…','已连接','连接失败']

export function initBluetoothSettings(getPort,disconnect,getPreviewRead){
  const dialog=$('panel')
  let status,poll,busy=false
  for(let offset=-720;offset<=840;offset+=15)
    $('zone').add(new Option('UTC'+(offset<0?'−':'+')+time(Math.abs(offset)),String(offset)))
  for(const input of ['light','volume'])
    $(input).oninput=()=>{$(input+'-value').textContent=$(input).value+'%'}
  $('mode').onchange=()=>{$('time').hidden=$('mode').value!=='manual'}
  const network=()=>status?.networks.find(n=>String(n.id)===$('ssid').value)
  $('ssid').onchange=()=>{
    $('pass').value=''
    $('pass').hidden=!network()?.secure
    $('join').disabled=!network()?.supported
  }
  function show(state,initial){
    status=state
    const {battery,charging,local,wifi,networks}=state
    $('status').textContent=['蓝牙已连接',battery>=0?'电量 '+battery+'%'+(charging?' · 充电中':''):'',local<0?'时钟未设置':time(Math.floor(local/60000))].filter(Boolean).join(' · ')
    if(initial){
      for(const input of ['light','volume']){
        $(input).value=state[input]
        $(input).oninput()
      }
      $('style').selectedIndex=state.style
      $('mode').value='keep'
      $('mode').onchange()
      $('time').value=local<0?'12:00':time(Math.floor(local/60000))
      $('zone').value=String(state.zone)
      $('sync').checked=state.sync
    }
    $('ntp').hidden=wifi!==4
    $('wifi-state').textContent=(states[wifi]||'未知')+([3,4].includes(wifi)?' · '+state.ssid:'')
    $('scan').hidden=[1,3,4].includes(wifi)
    $('scan').textContent=wifi?'重新扫描':'开启并扫描'
    $('off').hidden=wifi===0
    $('leave').hidden=![3,4].includes(wifi)
    $('network-list').hidden=$('join').hidden=!networks.length
    $('ssid').replaceChildren(new Option('请选择网络',''))
    for(const n of networks){
      const option=new Option(n.name+(!n.supported?'（不支持）':n.secure?'':'（开放）'),String(n.id))
      option.disabled=!n.supported
      $('ssid').add(option)
    }
    $('ssid').onchange()
  }
  async function request(body='',initial=false){
    if(busy||!dialog.open)return
    const port=getPort()
    if(!port?.bluetooth)return dialog.close()
    busy=true
    clearTimeout(poll)
    $('fields').disabled=true
    $('result').textContent=body?'正在应用…':'正在读取…'
    try{
      if(initial){
        await getPreviewRead()
        if(!dialog.open||port!==getPort())return
      }
      const text=typeof body==='string'?body:JSON.stringify(body)
      const result=await serial(port,io=>io.command('SETTINGS'+(text?' '+text:''),'SETTINGS ',15000))
      if(!dialog.open||port!==getPort())return
      const state=JSON.parse(result.slice(9))
      show(state,initial)
      $('result').textContent=state.wifi===2&&!state.networks.length?'未找到可用网络，可重新扫描。':
        body==='NTP'?'已请求联网校时':body&&['levels','clock'].includes(body.op)?'已保存':''
      if([1,3].includes(state.wifi))poll=setTimeout(()=>request(),1100)
    }catch(e){
      $('result').textContent=e.message.startsWith('ERROR')?'未能应用设置，请检查输入或重新扫描。':e.message
    }finally{
      $('fields').disabled=!status
      busy=false
    }
  }
  const tabs=[...dialog.querySelectorAll('[data-pane]')]
  for(const btn of tabs)btn.onclick=()=>{
    for(const tab of tabs){
      tab.setAttribute('aria-pressed',String(tab===btn))
      $(tab.dataset.pane).hidden=tab!==btn
    }
  }
  $('level-save').onclick=()=>request({op:'levels',light:+$('light').value,volume:+$('volume').value,style:$('style').selectedIndex})
  $('clock-save').onclick=()=>{
    if($('mode').value==='manual'&&!$('time').value){$('time').focus();return}
    request({op:'clock',zone:+$('zone').value,mode:$('mode').value,epoch:Date.now(),
      minute:$('time').valueAsNumber/60000,sync:$('sync').checked})
  }
  $('ntp').onclick=()=>request('NTP')
  $('scan').onclick=()=>request('SCAN')
  $('leave').onclick=()=>request('DISCONNECT')
  $('off').onclick=()=>request({op:'finish',wifi:'off'})
  $('join').onclick=()=>{
    const ap=network()
    if(!ap?.supported)return
    const password=ap.secure?$('pass').value:''
    const n=new TextEncoder().encode(password).length
    if(ap.secure&&(n<8||n>63)){$('result').textContent='WiFi 密码长度须为 8 至 63 字节。';return}
    $('pass').value=''
    request({op:'finish',wifi:'join',id:ap.id,password})
  }
  dialog.onclose=()=>{clearTimeout(poll);$('pass').value='';$('ssid').replaceChildren();status=null}
  $('disconnect').onclick=()=>{dialog.close();disconnect()}
  $('done').onclick=$('close').onclick=()=>{if(!busy)dialog.close()}
  dialog.oncancel=e=>{if(busy)e.preventDefault()}
  return ()=>{
    status=null
    tabs[0].click()
    $('status').textContent='蓝牙已连接'
    dialog.showModal()
    request('',true)
  }
}
