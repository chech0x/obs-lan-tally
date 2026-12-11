import assert from 'node:assert/strict';
import vm from 'node:vm';
import {readFileSync} from 'node:fs';
const nodes=new Map, loads=[];
class Node {
  constructor(id){this.id=id;this.dataset={};this.hidden=true;this.className='scene-thumb';}
  removeAttribute(k){delete this[k];}
  replaceWith(other){nodes.set(this.id,other);}
}
class FakeImage extends Node {
  set src(val){this.url=val;loads.push(this);}
}
for (const key of ['signal','program','preview','program-name','preview-name','program-image','preview-image'])nodes.set(key,new Node(key));
class FakeWS {
  constructor(url){this.url=url;this.events=new Map;FakeWS.current=this;}
  addEventListener(name,callback){this.events.set(name,callback);}
  fire(name,payload){this.events.get(name)?.(payload);}
}
const context=vm.createContext({
  location:{hash:'#0123456789abcdef0123456789abcdef',pathname:'/',search:'',host:'127.0.0.1'},
  history:{replaceState(){}},sessionStorage:{setItem(){}},setTimeout(){return 1;},clearTimeout(){},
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
