"use strict";
const presented=location.hash.slice(1), signal=document.getElementById("signal"); let key=presented; try { if (presented) {sessionStorage.setItem("tally-key",presented);} else {key=sessionStorage.getItem("tally-key")||"";} } catch {}
if(key)history.replaceState(null,"",location.pathname+location.search);
let timer,retry,ws;
function card(name,label,active){document.getElementById(name).dataset.active=String(active);document.getElementById(name+"-name").textContent=label;}
const imageState=new Map();
function thumbnail(role,revision){
  const node=document.getElementById(role+"-image");
  const id=Number.isSafeInteger(revision)&&revision>0?revision:null;
  if(imageState.get(role)===id)return;
  imageState.set(role,id);
  node.hidden=true;
  node.onload=null;node.onerror=null;
  node.removeAttribute("src");
  if(id===null)return;
  const target="/thumb/"+role+"/"+id+"?key="+key;
  // A late decode from a previous request may not reveal a different scene.
  const pending=new Image();
  pending.id=node.id;pending.className=node.className;pending.alt="";pending.hidden=true;
  pending.onload=()=>{
    if(imageState.get(role)===id&&document.getElementById(node.id)===pending)pending.hidden=false;
  };
  pending.onerror=()=>{pending.hidden=true;};
  node.replaceWith(pending);
  pending.src=target;
}

function offline(text){clearTimeout(timer);signal.textContent=text;card("program","Sin señal",false);card("preview","Sin señal",false);thumbnail("program",null);thumbnail("preview",null);}
function connect(){
  if(!/^[a-f0-9]{32}$/.test(key)){offline("Abre el QR de OBS");return;}
  const current=new WebSocket("ws://"+location.host+"/tally?key="+key);
  ws=current;
  current.addEventListener("message",ev=>{
    if(ws!==current)return;
    let s;
    try{s=JSON.parse(ev.data);}catch{return;}
    if(!s||typeof s.studio!=="boolean")return;
    clearTimeout(timer);timer=setTimeout(()=>{if(ws===current){offline("Sin señal");current.close();}},3200);
    signal.textContent=s.program?"Conectado":"Sin escena activa";
    card("program",s.program||"Sin escena activa",Boolean(s.program));
    card("preview",s.studio?(s.preview||"Sin escena en Preview"):"Modo estudio desactivado",Boolean(s.studio&&s.preview));
    thumbnail("program",s.program?s.program_image:null);
    thumbnail("preview",s.studio&&s.preview?s.preview_image:null);
  });
  current.addEventListener("close",()=>{if(ws!==current)return;offline("Sin señal");clearTimeout(retry);retry=setTimeout(connect,700);});
  current.addEventListener("error",()=>{if(ws===current)offline("Sin señal");});
}
connect();
