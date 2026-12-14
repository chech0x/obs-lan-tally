"use strict";
const presented=location.hash.slice(1), signal=document.getElementById("signal"); let key=presented; try { if (presented) {sessionStorage.setItem("tally-key",presented);} else {key=sessionStorage.getItem("tally-key")||"";} } catch {}
if(key)history.replaceState(null,"",location.pathname+location.search);
let timer,retry,ws,delay=700;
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
function lost(current){
  if(ws!==current)return;
  ws=null;offline("Sin señal");clearTimeout(retry);
  try{current.close();}catch{}
  retry=setTimeout(connect,delay);delay=Math.min(delay*2,5000);
}
function heartbeat(current){
  clearTimeout(timer);timer=setTimeout(()=>lost(current),3200);
}
function connect(){
  if(!/^[a-f0-9]{32}$/.test(key)){offline("Abre el QR de OBS");return;}
  const current=new WebSocket("ws://"+location.host+"/tally?key="+key);
  ws=current;heartbeat(current);
  current.addEventListener("message",ev=>{
    if(ws!==current)return;
    let s;
    try{s=JSON.parse(ev.data);}catch{return;}
    if(!s||typeof s.studio!=="boolean")return;
    delay=700;
    if(s.producer_ok===false){offline("Sin señal de OBS");heartbeat(current);return;}
    heartbeat(current);
    signal.textContent=s.program?"Conectado":"Sin escena activa";
    card("program",s.program||"Sin escena activa",Boolean(s.program));
    card("preview",s.studio?(s.preview||"Sin escena en Preview"):"Modo estudio desactivado",Boolean(s.studio&&s.preview));
    thumbnail("program",s.program?s.program_image:null);
    thumbnail("preview",s.studio&&s.preview?s.preview_image:null);
  });
  current.addEventListener("close",ev=>{
    if(ws===current&&ev?.code===1008&&ev.reason==="Tally access key changed"){
      ws=null;key="";clearTimeout(retry);
      try { sessionStorage.removeItem("tally-key"); } catch {}
      offline("Cambió la clave. Escanea el nuevo QR de OBS");
      return;
    }
    lost(current);
  });
  current.addEventListener("error",()=>lost(current));
}
connect();
