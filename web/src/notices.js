import {releaseVersion} from './version.js'
import './notices.css'

async function openLicense(item,root){
  if(!item.open)return
  item.querySelector('pre[data-failed]')?.remove()
  if(item.querySelector('pre'))return
  const text=document.createElement('pre')
  text.tabIndex=0
  text.lang=item.lang||'en'
  text.ariaLabel=item.querySelector('summary').textContent
  text.textContent='正在读取…'
  item.append(text)
  try{
    const response=await fetch(new URL(item.dataset.src,root))
    if(!response.ok||response.headers.get('content-type')?.includes('text/html'))throw Error()
    // Fetch decodes as UTF-8 even when a static host omits the charset.
    text.textContent=await response.text()
  }catch{
    text.lang='zh-CN'
    text.textContent='读取失败，请收起后重新展开。'
    text.dataset.failed=''
  }
}

export function initNotices(root){
  const page=document.querySelector('#notices')
  const tools=document.querySelector('#tools')
  const back=document.querySelector('#back-to-tools')
  const title=document.title
  const search=page.querySelector('input')
  const groups=page.querySelectorAll('article')
  for(const item of page.querySelectorAll('details')){
    item.addEventListener('toggle',()=>openLicense(item,root))
  }
  // Keep external project links separate from the active device connection.
  for(const link of page.querySelectorAll('a:not([download])')){
    link.target='_blank'
    link.rel='noopener noreferrer'
  }
  search.oninput=()=>{
    const query=search.value.trim().toLowerCase()
    for(const group of groups){
      const all=group.querySelector('h2').textContent.toLowerCase().includes(query)
      for(const item of group.querySelectorAll('details')){
        item.hidden=!all&&!item.querySelector('summary').textContent.toLowerCase().includes(query)
      }
      group.hidden=!group.querySelector('details:not([hidden])')
    }
    page.querySelector('#no-notices').hidden=!!page.querySelector('article:not([hidden])')
  }
  // Switch views without reloading the page or discarding ROM inputs and USB state.
  let fromTools=false,offset=0
  function route(){
    const active=location.hash==='#notices'
    if(active===(!page.hidden))return
    if(active)offset=window.scrollY
    for(const el of [tools,document.querySelector('header nav'),document.querySelector('#connection')])el.hidden=active
    page.hidden=back.hidden=!active
    document.title=active?'开源说明 · TamaPi³':title
    const focus=active?page.querySelector('h1'):tools.querySelector('footer a')
    focus.focus({preventScroll:true})
    window.scrollTo(0,active?0:offset)
  }
  window.addEventListener('hashchange',()=>{
    if(page.hidden&&location.hash==='#notices')fromTools=true
    route()
  })
  back.onclick=event=>{
    event.preventDefault()
    if(fromTools)history.back()
    else{
      history.replaceState(null,'',location.pathname+location.search)
      route()
    }
  }
  route()
  return release=>{
    const note=page.querySelector('#source-state')
    const box=page.querySelector('#source-files')
    if(!release?.sources){
      note.textContent=release?'此开发构建未附带源码包。':'暂时无法读取版本，请刷新页面重试。'
      return
    }
    const version=releaseVersion(release.version)
    for(const type of ['project','gnu']){
      const file=release.sources[type]
      if(!/^\d+\.\d+\.\d+$/.test(release.version)||file?.file!=='TamaPi3-'+version+'-'+type+'-source.zip'){
        note.textContent='源码包与当前版本不符，请刷新页面重试。'
        return
      }
      const link=box.querySelector('#source-'+type)
      link.href='https://github.com/MeetsLink/TamaPi3/releases/download/v'+version+'/'+file.file
      link.download=file.file
      link.title='SHA-256 '+file.sha256
      link.lastElementChild.textContent=(file.bytes/1048576).toFixed(1)+' MiB ↓'
    }
    page.querySelector('#source-version').textContent=version
    note.textContent='源码由 GitHub Releases 提供。修改网页或固件请下载项目源码，重建浏览器编译器还需 GNU 工具链源码。'
    box.hidden=false
  }
}
