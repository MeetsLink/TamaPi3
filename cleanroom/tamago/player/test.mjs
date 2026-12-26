// Usage: node test.mjs PATH-TO-HTML PATH-TO-ROM [PATH-TO-FIGURE]
import fs from 'node:fs';
import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
const [html, rom, figure] = process.argv.slice(2);
const source = fs.readFileSync(html, 'utf8');
const bytes = Buffer.from(source.match(/atob\('([A-Za-z0-9+/=]+)'\)/)[1], 'base64');
const module = new WebAssembly.Module(bytes);
assert.deepEqual(WebAssembly.Module.imports(module), []);
const m = new WebAssembly.Instance(module).exports;
const input = fs.readFileSync(rom);
assert.equal(createHash('sha256').update(input).digest('hex'),
  '197d9aa7c5f0bea21b2f6f8d1ce53de5fee09cfba708731b5380c68dee255444');
const mem = (p,n) => new Uint8Array(m.memory.buffer,p,n);
mem(m.rom_address(),input.length).set(input);
assert.equal(m.boot(),0);
const lcd = () => mem(m.display_address(),512);
const audio = n => mem(m.audio_address(),96*n);
const snapshot = () => {
  assert.equal(m.capture(),0);
  return mem(m.save_address(),m.save_length()).slice();
};
const restore = data => {
  mem(m.save_address(),m.save_length()).set(data);
  return m.restore();
};
let previous = lcd().slice(), changes = 0, pcm = 2166136261;
const started = performance.now();
for(let i=0;i<10000;i++) {
  assert.equal(m.step(1,0),0);
  for(const b of audio(1)) pcm = Math.imul(pcm^b,16777619)>>>0;
  if(!Buffer.from(lcd()).equals(previous)) {changes++;previous=lcd().slice()}
}
assert.equal(m.position(),0xcf81);
assert.equal(changes,13);
assert.equal(pcm,3222212006);
console.log('WASM 10s boot matched PC, display changes and PCM in '+Math.round(performance.now()-started)+' ms');
assert.equal(m.step(65,0),1);
if(figure) {
  const chip=fs.readFileSync(figure);
  assert(chip.length<=524288);
  mem(m.chip_address(),chip.length).set(chip);
  assert.equal(m.connect_chip(chip.length),0);
}
assert.equal(m.step(37,2),0);
const fork=snapshot();
function run(){
  const hash=createHash('sha256');
  for(let i=0;i<1000;i++){
    assert.equal(m.step(17,[0,2,0,1,0,4,0,5][(i>>4)%8]),0);
    hash.update(audio(17)).update(lcd());
  }
  return hash.update(snapshot()).digest('hex');
}
const first=run();
assert.equal(restore(fork),0);
assert.equal(first,run());
const before=snapshot(),bad=before.slice();
bad[bad.length-1]^=0x80;
assert.notEqual(restore(bad),0);
assert.deepEqual(snapshot(),before);
assert.equal(m.connect_chip(0),0);
console.log('WASM 17s deterministic continuation and rejection of a corrupt save passed');
