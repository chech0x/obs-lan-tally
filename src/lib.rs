use axum::{extract::{State,Path,ws::{WebSocketUpgrade,WebSocket,Message,CloseFrame,close_code}},http::{header,HeaderMap,StatusCode,Uri},response::{IntoResponse,Response},routing::get,Router};
use serde::Serialize;
use std::{ffi::{CStr,c_char},net::{Ipv4Addr,SocketAddrV4,TcpListener,UdpSocket},sync::{Arc,Mutex},thread,time::Duration};
use tokio::sync::{oneshot,watch};
mod thumbs;
pub use thumbs::{Role,Thumbnails,encode_jpeg};
use thumbs::View;

#[derive(Clone,Default,Serialize,PartialEq,Debug)]
pub struct Snapshot { pub program:Option<String>, pub preview:Option<String>, pub studio:bool }
impl Snapshot {
    pub fn new(program:Option<&str>,preview:Option<&str>,studio:bool)->Self{
        fn name(s:Option<&str>)->Option<String>{s.filter(|v|!v.trim().is_empty()).map(|v|v.chars().take(512).collect())}
        Self {program:name(program),preview:if studio{name(preview)}else{None},studio}
    }
}
pub fn key_valid(query:&str,key:&str)->bool{
    let Some(val)=query.strip_prefix("key=") else{return false};
    val.len()==key.len() && val.bytes().zip(key.bytes()).fold(0,|acc,(a,b)|acc|(a^b))==0
}
pub fn allows_address(ip:Ipv4Addr)->bool{ip.is_private()||ip.is_loopback()||ip.is_link_local()}
fn random_key()->std::io::Result<String>{
    let mut bytes=[0;16];
    getrandom::fill(&mut bytes).map_err(std::io::Error::other)?;
    Ok(bytes.iter().map(|b|format!("{b:02x}")).collect())
}
#[derive(Clone)]
struct Project {
    key:Arc<str>,host:Arc<str>,alt:Arc<str>, snapshots:watch::Receiver<View>, images:Arc<Mutex<Thumbnails>>,
    clients:Arc<tokio::sync::Semaphore>, stopping:watch::Receiver<bool>,
}
fn asset(headers:HeaderMap, st:Project, ty:&'static str, body:&'static str)->Response {
    if !host_ok(&headers,&st){return StatusCode::FORBIDDEN.into_response()}
    ([
        (header::CONTENT_TYPE,ty),(header::CACHE_CONTROL,"no-store"),
        (header::REFERRER_POLICY,"no-referrer"),(header::X_CONTENT_TYPE_OPTIONS,"nosniff"),
        (header::CONTENT_SECURITY_POLICY,"default-src 'none'; style-src 'self'; script-src 'self'; img-src 'self'; connect-src ws:; frame-ancestors 'none'"),
    ],body).into_response()
}
fn host_ok(headers:&HeaderMap,st:&Project)->bool{
    let h=headers.get(header::HOST).and_then(|v|v.to_str().ok());
    !*st.stopping.borrow()&&(h==Some(&st.host)||(!st.alt.is_empty()&&h==Some(&st.alt)))
}
async fn ws(st:State<Project>,headers:HeaderMap,uri:Uri,upgrade:WebSocketUpgrade)->Response{
    let st=st.0;
    let host=headers.get(header::HOST).and_then(|v|v.to_str().ok()).unwrap_or_default();
    if !host_ok(&headers,&st) || !key_valid(uri.query().unwrap_or_default(),&st.key)
        || headers.get(header::ORIGIN).and_then(|v|v.to_str().ok())!=Some(format!("http://{host}").as_str()){
        return StatusCode::FORBIDDEN.into_response();
    }
    let Ok(lease)=st.clients.clone().try_acquire_owned() else{return StatusCode::SERVICE_UNAVAILABLE.into_response()};
    upgrade.max_message_size(1024).max_frame_size(1024).on_upgrade(move |socket|async move{
        let _lease=lease; serve_socket(socket,st.snapshots,st.stopping).await
    })
}
async fn serve_socket(mut socket:WebSocket,mut snapshots:watch::Receiver<View>,mut stopping:watch::Receiver<bool>){
    let cadence=Duration::from_secs(1);
    if *stopping.borrow(){close_for_exit(&mut socket).await;return}
    if !send_snapshot(&mut socket,&mut snapshots).await{return}
    let mut heartbeat=tokio::time::interval_at(tokio::time::Instant::now()+cadence,cadence);
    heartbeat.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Skip);
    loop{
        tokio::select!{
            biased;
            _=wait_until_stopping(&mut stopping)=>{close_for_exit(&mut socket).await;break},
            _=heartbeat.tick()=>{},
            changed=snapshots.changed()=>{if changed.is_err(){break}},
            incoming=socket.recv()=>{match incoming{
                Some(Ok(Message::Ping(_)|Message::Pong(_)))=>continue,
                _=>break, // Read-only: reject all app messages and close.
            }},
        }
        if !send_snapshot(&mut socket,&mut snapshots).await{break}
    }
}
const CLIENT_LIMIT:u32=32;
async fn wait_until_stopping(stopping:&mut watch::Receiver<bool>){
    let _=stopping.wait_for(|value|*value).await;
}
async fn close_for_exit(socket:&mut WebSocket){
    let _=tokio::time::timeout(Duration::from_millis(150),socket.send(Message::Close(Some(CloseFrame{
        code:close_code::AWAY,reason:"OBS Tally stopped".into(),
    })))).await;
}
async fn send_snapshot(socket:&mut WebSocket,snapshots:&mut watch::Receiver<View>)->bool{
    let payload={serde_json::to_string(&*snapshots.borrow_and_update()).unwrap_or_default()};
    matches!(tokio::time::timeout(Duration::from_secs(1),socket.send(Message::Text(payload.into()))).await,Ok(Ok(())))
}
struct Pixels { role:Role,revision:u64,rgba:Vec<u8>,width:u16,height:u16 }
async fn thumbnail(State(st):State<Project>,Path((name,revision)):Path<(String,u64)>,h:HeaderMap,uri:Uri)->Response{
    if !host_ok(&h,&st)||!key_valid(uri.query().unwrap_or_default(),&st.key){return StatusCode::FORBIDDEN.into_response()}
    let Some(role)=Role::parse(&name) else{return StatusCode::NOT_FOUND.into_response()};
    let Some(bytes)=st.images.lock().ok().and_then(|s|s.bytes(role,revision)) else{return StatusCode::NOT_FOUND.into_response()};
    ([(header::CONTENT_TYPE,"image/jpeg"),(header::CACHE_CONTROL,"private, no-store"),
       (header::X_CONTENT_TYPE_OPTIONS,"nosniff"),(header::HeaderName::from_static("cross-origin-resource-policy"),"same-origin")],bytes.as_ref().to_vec()).into_response()
}
pub struct Server {
    pub address:SocketAddrV4,pub key:String,pub hostname:Option<String>,
    tx:watch::Sender<View>, images:Arc<Mutex<Thumbnails>>, pixels:Option<std::sync::mpsc::SyncSender<Pixels>>, encoder:Option<thread::JoinHandle<()>>, stop:Option<oneshot::Sender<()>>, thread:Option<thread::JoinHandle<()>>,
    mdns:Option<(mdns_sd::ServiceDaemon,String)>,
}
impl Server {
    pub fn start(ip:Ipv4Addr,port:u16,advertise:bool)->std::io::Result<Self>{
        Self::start_policy(ip,port,advertise,false)
    }
    pub fn start_policy(ip:Ipv4Addr,prefer:u16,advertise:bool,allow_alternate:bool)->std::io::Result<Self>{
        if !allows_address(ip){return Err(std::io::Error::other("Select a LAN interface"))}
        let listener=match TcpListener::bind(SocketAddrV4::new(ip,prefer)){
            Ok(listener)=>listener,
            Err(error) if allow_alternate&&error.kind()==std::io::ErrorKind::AddrInUse=>{
                TcpListener::bind(SocketAddrV4::new(ip,0))?
            }
            Err(error)=>return Err(error),
        };
        listener.set_nonblocking(true)?;
        let std::net::SocketAddr::V4(address)=listener.local_addr()? else{unreachable!()};
        let key=random_key()?;
        let mut hostname=None;
        let mut mdns=None;
        if advertise&&!ip.is_loopback(){
            let label=format!("obs-tally-{}",&random_key()?[..8]);
            let host=format!("{label}.local.");
            let kind="_http._tcp.local.";
            if let Ok(daemon)=mdns_sd::ServiceDaemon::new(){
                if let Ok(service)=mdns_sd::ServiceInfo::new(kind,&label,&host,ip.to_string(),address.port(), &[("path","/")][..]){
                    let fullname=service.get_fullname().to_owned();
                    if daemon.register(service).is_ok(){hostname=Some(host.trim_end_matches('.').into());mdns=Some((daemon.clone(),fullname));}
                }
                if mdns.is_none(){let _=daemon.shutdown();}
            }
        }
        let images=Arc::new(Mutex::new(Thumbnails::default()));
        let (tx,snapshots)=watch::channel(View::default());
        let (pixels, queued)=std::sync::mpsc::sync_channel::<Pixels>(2);
        let (capture, updates)=(images.clone(),tx.clone());
        let encoder=thread::Builder::new().name("tally-jpeg".into()).spawn(move||while let Ok(job)=queued.recv(){
            if !capture.lock().is_ok_and(|s|s.accepts(job.role,job.revision)){continue}
            let Some(bytes)=encode_jpeg(&job.rgba,job.width,job.height) else{continue};
            if let Ok(mut state)=capture.lock(){
                if state.store(job.role,job.revision,bytes){updates.send_replace(state.view());}
            }
        })?;
        let (stop,stopped)=oneshot::channel();
        let (stop_clients,stopping)=watch::channel(false);
        let clients=Arc::new(tokio::sync::Semaphore::new(CLIENT_LIMIT as usize));
        let route=Project{
            key:key.clone().into(),host:address.to_string().into(),alt:hostname.as_ref().map(|h|format!("{h}:{}",address.port())).unwrap_or_default().into(), snapshots,
            clients:clients.clone(),stopping:stopping.clone(),images:images.clone()
        };
        let runtime=tokio::runtime::Builder::new_multi_thread().worker_threads(2).enable_all().build()?;
        let worker=thread::Builder::new().name("obs-tally-lan".into()).spawn(move||runtime.block_on(async move{
            let Ok(listener)=tokio::net::TcpListener::from_std(listener) else{return};
            let router=Router::new()
                .route("/",get(|State(s):State<Project>,h:HeaderMap|async{asset(h,s,"text/html; charset=utf-8",include_str!("../web/index.html"))}))
                .route("/screen.css",get(|State(s):State<Project>,h:HeaderMap|async{asset(h,s,"text/css; charset=utf-8",include_str!("../web/screen.css"))}))
                .route("/screen.js",get(|State(s):State<Project>,h:HeaderMap|async{asset(h,s,"text/javascript; charset=utf-8",include_str!("../web/screen.js"))}))
                .route("/tally",get(ws)).route("/thumb/{role}/{revision}",get(thumbnail)).with_state(route);
            let mut http_stopping=stopping;
            let service=std::future::IntoFuture::into_future(axum::serve(listener,router).with_graceful_shutdown(async move{
                let _=http_stopping.wait_for(|value|*value).await;
            }));
            tokio::pin!(service);
            tokio::select!{
                _=&mut service=>{},
                _=stopped=>{
                    stop_clients.send_replace(true);
                    let _=tokio::time::timeout(Duration::from_millis(600),async{
                        let _=service.await;
                        // Upgrades release their leases only after sending Close/1001.
                        let _=clients.acquire_many(CLIENT_LIMIT).await;
                    }).await;
                }
            }
        }))?;
        Ok(Self{address,key,hostname,tx,images,pixels:Some(pixels),encoder:Some(encoder),stop:Some(stop),thread:Some(worker),mdns})
    }
    fn is_running(&self)->bool{self.thread.as_ref().is_some_and(|worker|!worker.is_finished())}
    pub fn set(&self,s:Snapshot)->(u64,u64){
        let Ok(mut state)=self.images.lock() else{return (0,0)};
        let changed=state.set(s);
        if changed!=(0,0){self.tx.send_replace(state.view());}
        changed
    }
    pub fn submit(&self,role:Role,revision:u64,rgba:Vec<u8>,width:u16,height:u16)->bool{
        if !self.images.lock().is_ok_and(|s|s.accepts(role,revision)){return false}
        self.pixels.as_ref().is_some_and(|q|q.try_send(Pixels{role,revision,rgba,width,height}).is_ok())
    }
    pub fn link(&self,mdns:bool)->String{
       let host=if mdns{self.hostname.as_ref().map(|h|format!("{h}:{}",self.address.port())).unwrap_or_else(||self.address.to_string())}else{self.address.to_string()};
       format!("http://{host}/#{}",self.key)
    }
}
impl Drop for Server{
    fn drop(&mut self){
        if let Some(stop)=self.stop.take(){let _=stop.send(());}
        let mdns_unregister=self.mdns.as_ref().and_then(|(daemon,name)|daemon.unregister(name).ok());
        if let Some(worker)=self.thread.take(){let _=worker.join();}
        self.pixels.take();
        if let Some(encoder)=self.encoder.take(){let _=encoder.join();}
        if let Some((daemon,_))=self.mdns.take(){
            if let Some(result)=mdns_unregister{let _=result.recv_timeout(Duration::from_millis(120));}
            if let Ok(result)=daemon.shutdown(){let _=result.recv_timeout(Duration::from_millis(250));}
        }
    }
}
pub fn preferred_ip()->Option<Ipv4Addr>{
    let sock=UdpSocket::bind("0.0.0.0:0").ok()?;
    // A UDP connect selects the local route without sending any packet.
    sock.connect("192.0.2.1:9").ok()?;
    match sock.local_addr().ok()?.ip(){std::net::IpAddr::V4(ip) if allows_address(ip)&&!ip.is_loopback()=>Some(ip),_=>None}
}
static PANEL:Mutex<Option<Server>>=Mutex::new(None);
#[no_mangle]
pub extern "C" fn tally_start()->i32{start_panel(false)}
#[no_mangle]
pub extern "C" fn tally_start_alternate()->i32{start_panel(true)}
fn start_panel(alternate:bool)->i32{
    let test=std::env::var_os("OBS_TALLY_LOOPBACK_TEST").is_some();
    let Some(ip)=(if test{Some(Ipv4Addr::LOCALHOST)}else{preferred_ip()}) else{return -1};
    start_panel_at(ip,8773,!test,alternate)
}
fn start_panel_at(ip:Ipv4Addr,port:u16,advertise:bool,alternate:bool)->i32{
    let Ok(mut live)=PANEL.lock() else{return -2};
    if live.as_ref().is_some_and(Server::is_running){return 1}
    let server=match Server::start_policy(ip,port,advertise,alternate){
        Ok(server)=>server,
        Err(error) if error.kind()==std::io::ErrorKind::AddrInUse=>return -3,
        Err(_)=>return -2,
    };
    *live=Some(server);0
}
#[no_mangle]
pub extern "C" fn tally_stop(){if let Ok(mut s)=PANEL.lock(){drop(s.take());}}
/// 1 listening worker, 0 explicitly stopped, -1 unexpected worker exit.
#[no_mangle]
pub extern "C" fn tally_health()->i32{
    match PANEL.lock(){
        Ok(slot)=>match slot.as_ref(){None=>0,Some(server) if server.is_running()=>1,Some(_)=>-1},
        Err(_)=>-1,
    }
}
/// # Safety
/// Pointers are null or readable nul-terminated C strings, valid for this call.
#[no_mangle]
pub unsafe extern "C" fn tally_publish(program:*const c_char,preview:*const c_char,studio:bool,revisions:*mut u64){
    unsafe fn str_from<'a>(p:*const c_char)->Option<std::borrow::Cow<'a,str>>{if p.is_null(){None}else{Some(unsafe{CStr::from_ptr(p)}.to_string_lossy())}}
    let a=unsafe{str_from(program)};let b=unsafe{str_from(preview)};
    let (p,v)=PANEL.lock().ok().and_then(|live|live.as_ref().map(|s|s.set(Snapshot::new(a.as_deref(),b.as_deref(),studio)))).unwrap_or((0,0));
    if !revisions.is_null(){unsafe{revisions.write(p);revisions.add(1).write(v);}}
}
/// # Safety
/// The read-only pixel buffer must contain height rows with stride bytes per row.
#[no_mangle]
pub unsafe extern "C" fn tally_pixels(role:u8,revision:u64,data:*const u8,stride:usize,w:u16,h:u16){
    let role=match role{0=>Role::Program,1=>Role::Preview,_=>return};
    let bytes=usize::from(w)*4;
    if data.is_null()||w==0||h==0||w>320||h>320||stride<bytes||stride>4*65536{return}
    let Ok(live)=PANEL.try_lock() else{return};
    let Some(s)=live.as_ref() else{return};
    let mut rgba=Vec::with_capacity(bytes*usize::from(h));
    for i in 0..usize::from(h){rgba.extend_from_slice(unsafe{std::slice::from_raw_parts(data.add(i*stride),bytes)});}
    s.submit(role,revision,rgba,w,h);
}
/// # Safety
/// Pointer addresses writable memory with at least capacity bytes.
#[no_mangle]
pub unsafe extern "C" fn tally_url(mdns:bool,out:*mut u8,capacity:usize)->usize{
    if out.is_null(){return 0}
    let Ok(live)=PANEL.lock() else{return 0};
    let Some(s)=live.as_ref().filter(|s|s.is_running()) else{return 0};
    if mdns&&s.hostname.is_none(){return 0}
    let link=s.link(mdns);
    if link.len()>=capacity{return 0}
    unsafe{std::ptr::copy_nonoverlapping(link.as_ptr(),out,link.len());out.add(link.len()).write(0);}
    link.len()
}
/// # Safety
/// Pointer addresses writable memory with at least capacity bytes.
#[no_mangle]
pub unsafe extern "C" fn tally_qr(mdns:bool,out:*mut u8,capacity:usize)->usize{
    if out.is_null(){return 0}
    let Ok(live)=PANEL.lock() else{return 0};
    let Some(s)=live.as_ref().filter(|s|s.is_running()) else{return 0};
    let Ok(code)=qrcode::QrCode::new(s.link(mdns)) else{return 0};
    let width=code.width();
    if width*width>capacity{return 0}
    for y in 0..width{for x in 0..width{unsafe{out.add(y*width+x).write(u8::from(code[(x,y)]==qrcode::Color::Dark));}}}
    width
}

#[no_mangle]
pub extern "C" fn tally_preferred_ipv4() -> u32 {
    if std::env::var_os("OBS_TALLY_LOOPBACK_TEST").is_some() {
        return u32::from(Ipv4Addr::LOCALHOST);
    }
    preferred_ip().map(u32::from).unwrap_or_default()
}
#[no_mangle]
pub extern "C" fn tally_bound_port() -> u16 {
    PANEL.lock().ok().and_then(|s|s.as_ref().filter(|s|s.is_running()).map(|s|s.address.port())).unwrap_or_default()
}

#[cfg(test)]
mod worker_health_tests {
    use super::*;
    #[test]
    fn dead_panel_worker_stays_failed_until_explicit_restart_and_rotates_key() {
        let ip=Ipv4Addr::LOCALHOST;
        assert_eq!(start_panel_at(ip,0,false,false),0);
        assert_eq!(tally_health(),1);
        let old_key={
            let mut slot=PANEL.lock().unwrap();
            let server=slot.as_mut().unwrap();
            server.stop.take().unwrap().send(()).unwrap();
            server.key.clone()
        };
        let deadline=std::time::Instant::now()+Duration::from_secs(2);
        while tally_health()==1 && std::time::Instant::now()<deadline { thread::yield_now(); }
        assert!(tally_health()<0);
        assert!(tally_health()<0);
        assert_eq!(tally_bound_port(),0);
        let mut bytes=[0u8;256];
        assert_eq!(unsafe{tally_url(false,bytes.as_mut_ptr(),bytes.len())},0);
        assert_eq!(unsafe{tally_qr(false,bytes.as_mut_ptr(),bytes.len())},0);
        assert_eq!(start_panel_at(ip,0,false,false),0);
        assert_eq!(tally_health(),1);
        assert_ne!(PANEL.lock().unwrap().as_ref().unwrap().key,old_key);
        tally_stop();
        assert_eq!(tally_health(),0);

        let existing=Server::start(ip,0,false).unwrap();
        let busy=existing.address.port();
        assert_eq!(start_panel_at(ip,busy,false,false),-3);
        assert_eq!(tally_health(),0);
        assert_eq!(start_panel_at(ip,busy,false,true),0);
        let alternate=tally_bound_port();
        assert_ne!(alternate,busy);
        let size=unsafe{tally_url(false,bytes.as_mut_ptr(),bytes.len())};
        let link=std::str::from_utf8(&bytes[..size]).unwrap();
        assert!(link.starts_with(&format!("http://127.0.0.1:{alternate}/#")));
        let expected=qrcode::QrCode::new(link).unwrap();
        let mut qr=[0u8;4096];
        let side=unsafe{tally_qr(false,qr.as_mut_ptr(),qr.len())};
        assert_eq!(side,expected.width());
        for y in 0..side{for x in 0..side{assert_eq!(qr[y*side+x],u8::from(expected[(x,y)]==qrcode::Color::Dark));}}
        assert!(std::net::TcpStream::connect(existing.address).is_ok());
        tally_stop();
        assert!(std::net::TcpStream::connect(existing.address).is_ok());
    }
}