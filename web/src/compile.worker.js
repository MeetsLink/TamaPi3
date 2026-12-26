import {compileUnit,compilePartition,makeTools} from './gnu.js'
let tools,defaults,opts
onmessage=async({data})=>{
  try{
    if(data.init){
      tools=makeTools(data.root,data.digests)
      defaults=data.defaults
      opts=data.opts
      return
    }
    const result=data.job?
      await compileUnit(tools,data.source?{...defaults,[data.job.path]:data.source}:defaults,data.job,opts.asm):
      await compilePartition(tools,data.part,opts)
    postMessage({result},[result.buffer])
  }catch(e){postMessage({error:e.message||String(e)})}
}
