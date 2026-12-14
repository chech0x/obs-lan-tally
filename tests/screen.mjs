import assert from 'node:assert/strict';
import vm from 'node:vm';
import {readFileSync} from 'node:fs';
const nodes=new Map, loads=[], removed=[];
class Node {
  constructor(id){this.id=id;this.dataset={};this.hidden=true;this.className='scene-thumb';}
  removeAttribute(k){delete this[k];}
  replaceWith(other){nodes.set(this.id,other);}
}
class FakeImage extends Node {
  set src(val){this.url=val;loads.push(this);}
}
for (const key of ['signal','program','preview','program-name','preview-name','program-image','preview-image'])nodes.set(key,new Node(key));
const timers=new Map; let nextTimer=0;
class FakeWS {
  constructor(url){this.url=url;this.events=new Map;FakeWS.current=this;}
  addEventListener(name,callback){this.events.set(name,callback);}
  close(){this.closed=true;}
  fire(name,payload){this.events.get(name)?.(payload);}
}
const context=vm.createContext({
  location:{hash:'#0123456789abcdef0123456789abcdef',pathname:'/',search:'',host:'127.0.0.1'},
  history:{replaceState(){}},sessionStorage:{setItem(){},removeItem(k){removed.push(k);}},setTimeout(f,ms){const id=++nextTimer;timers.set(id,{f,ms});return id;},clearTimeout(id){timers.delete(id);},
  WebSocket:FakeWS,Image:FakeImage,document:{getElementById(id){return nodes.get(id);}},
});
vm.runInContext(readFileSync(new URL('../web/screen.js',import.meta.url),'utf8'),context);
const live=FakeWS.current;
function event(program,preview,studio,p=null,v=null){live.fire('message',{data:JSON.stringify({program,preview,studio,program_image:p,preview_image:v})});}
event('Cam A','Cam B',true,1,2);
assert.equal(nodes.get('program-name').textContent,'Cam A');
assert.equal(nodes.get('preview-name').textContent,'Cam B');
assert.equal(loads.length,2);
let old=loads[0];
assert.equal(nodes.get('program-image').hidden,true);
event('Cam B','Cam A',true,null,null);
assert.equal(nodes.get('program').dataset.active,'true','Tally text changes before a new thumbnail');
old.onload?.();
assert.equal(nodes.get('program-image').hidden,true);
event('Cam A','Cam B',true,3,4);
old.onload?.();
assert.equal(nodes.get('program-image').hidden,true);
loads[2].onload();
assert.equal(nodes.get('program-image').hidden,false);
event('Cam A','Cam B',false,3,4);
assert.equal(nodes.get('preview-name').textContent,'Modo estudio desactivado');
assert.equal(nodes.get('preview-image').hidden,true);
loads[3].onload?.();
assert.equal(nodes.get('preview-image').hidden,true);
live.fire('close');
assert.equal(nodes.get('program').dataset.active,'false');
assert.equal(nodes.get('program-image').hidden,true);
assert.equal(nodes.get('signal').textContent,'Sin señal');
console.log('Browser state: fast switch, role isolation, Studio off and offline clear passed.');

function runTimer(ms){
  const match=[...timers].find(([,v])=>v.ms===ms);
  assert.ok(match, 'expected timer '+ms);
  timers.delete(match[0]);match[1].f();
}
runTimer(700);
const reconnect=FakeWS.current;
assert.notEqual(reconnect,live);
assert.equal(reconnect.url,live.url);
reconnect.fire('message',{data:JSON.stringify({studio:true, program:'Old Cam',producer_ok:false})});
assert.equal(nodes.get('program').dataset.active,'false','A live WebSocket cannot mark an old OBS scene live');
reconnect.fire('message',{data:JSON.stringify({studio:false,program:'Current Cam',producer_ok:true})});
assert.equal(nodes.get('program-name').textContent,'Current Cam');
runTimer(3200);
assert.equal(reconnect.closed,true);
assert.equal(nodes.get('program').dataset.active,'false');
runTimer(700);
assert.notEqual(FakeWS.current,reconnect,'a stuck TCP close cannot prevent reconnect');
assert.equal(FakeWS.current.url,live.url,'reconnect needs no new QR');
FakeWS.current.fire('close',{code:1008,reason:'Tally access key changed'});
assert.equal(nodes.get('signal').textContent,'Cambió la clave. Escanea el nuevo QR de OBS');
assert.deepEqual(removed,['tally-key']);
assert.equal(timers.size,0,'A rotated key does not retry with old credentials');
console.log('Browser state: a revoked key clears the listener and asks for the new QR.');
