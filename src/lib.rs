use serde::Serialize;
use std::{ffi::{CStr,c_char},net::{Ipv4Addr,SocketAddrV4,TcpListener,UdpSocket},sync::{Arc,Mutex},thread,time::Duration};
use tokio::sync::watch;
mod thumbs;
mod http_transport;
mod watchdog;
mod identity;
use identity::{Identity,Store};
use http_transport::{Project,CLIENT_LIMIT};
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
    exact_token(val,key)
}
pub(crate) fn exact_token(val:&str,key:&str)->bool{
    val.len()==key.len() && val.bytes().zip(key.bytes()).fold(0,|acc,(a,b)|acc|(a^b))==0
}
pub fn allows_address(ip:Ipv4Addr)->bool{ip.is_private()||ip.is_loopback()||ip.is_link_local()}
fn random_key()->std::io::Result<String>{
    let mut bytes=[0;16];
    getrandom::fill(&mut bytes).map_err(std::io::Error::other)?;
    Ok(bytes.iter().map(|b|format!("{b:02x}")).collect())
}
struct Pixels { role:Role,revision:u64,rgba:Vec<u8>,width:u16,height:u16 }
pub struct Server {
    pub address:SocketAddrV4,pub hostname:Option<String>,
    key:watch::Sender<Arc<str>>, store:Option<Store>, key_changed:Arc<std::sync::atomic::AtomicBool>,
    tx:watch::Sender<View>, images:Arc<Mutex<Thumbnails>>, pixels:Option<std::sync::mpsc::SyncSender<Pixels>>, encoder:Option<thread::JoinHandle<()>>, stop:Option<std::sync::mpsc::Sender<()>>, thread:Option<thread::JoinHandle<()>>,
    mdns:Option<(mdns_sd::ServiceDaemon,String)>,
    watchdog:Arc<watchdog::State>,
    #[cfg(test)] recoveries:Arc<std::sync::atomic::AtomicUsize>,
    #[cfg(test)] fail_probe:Arc<std::sync::atomic::AtomicBool>,
}
impl Server {
    pub fn start(ip:Ipv4Addr,port:u16,advertise:bool)->std::io::Result<Self>{
        Self::start_policy(ip,port,advertise,false)
    }
    pub fn start_policy(ip:Ipv4Addr,prefer:u16,advertise:bool,allow_alternate:bool)->std::io::Result<Self>{
        Self::start_native(ip,prefer,advertise,allow_alternate,false,None)
    }
    fn start_native(ip:Ipv4Addr,prefer:u16,advertise:bool,allow_alternate:bool,use_producer:bool,store:Option<Store>)->std::io::Result<Self>{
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
        let id=match &store{Some(store)=>store.initialize()?,None=>Identity::fresh()?};
        let (key,keys)=watch::channel(Arc::<str>::from(id.key));
        let key_changed=Arc::new(std::sync::atomic::AtomicBool::new(false));
        let mut hostname=None;
        let mut mdns=None;
        if advertise&&!ip.is_loopback(){
            let label=if address.port()==prefer{format!("obs-tally-{}",id.label)}
                else{format!("obs-tally-{}-{}",id.label,address.port())};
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
        let (stop,stopped)=std::sync::mpsc::channel();
        let (_,stopping)=watch::channel(false);
        let clients=Arc::new(tokio::sync::Semaphore::new(CLIENT_LIMIT as usize));
        let route=Project{
            key:keys,host:address.to_string().into(),alt:hostname.as_ref().map(|h|format!("{h}:{}",address.port())).unwrap_or_default().into(), snapshots,
            clients,stopping,images:images.clone(),probe_key:random_key()?.into(),
            local_address:std::net::IpAddr::V4(ip), use_producer,
        };
        let watchdog=Arc::new(watchdog::State::default());
        let supervisor=watchdog.clone();
        let (refresh_images,refresh_tx)=(images.clone(),tx.clone());
        let (worker_store,worker_key,worker_changed)=(store.clone(),key.clone(),key_changed.clone());
        let worker=thread::Builder::new().name("tally-watchdog".into()).spawn(move||
            watchdog::supervise(listener,address.into(),route,supervisor,stopped,move||{
                if let Some(store)=&worker_store {
                    store.poll(|id|update_key(&worker_key,&worker_changed,id.key));
                }
            },move||{
                if let Ok(mut thumbs)=refresh_images.lock(){
                    thumbs.invalidate();
                    refresh_tx.send_replace(thumbs.view());
                }
            })
        )?;
        #[cfg(test)] let (recoveries,fail_probe)=(watchdog.recoveries.clone(),watchdog.fail_probe.clone());
        Ok(Self{address,key,store,key_changed,hostname,tx,images,pixels:Some(pixels),encoder:Some(encoder),stop:Some(stop),thread:Some(worker),mdns,watchdog,
            #[cfg(test)] recoveries, #[cfg(test)] fail_probe})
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
    pub fn key(&self)->String{self.key.borrow().to_string()}
    fn rotate_key(&self)->std::io::Result<()>{
        let store=self.store.as_ref().ok_or_else(||std::io::Error::other("Tally persistent identity unavailable"))?;
        store.rotate(|id|update_key(&self.key,&self.key_changed,id.key))
    }
    pub fn link(&self,mdns:bool)->String{
       let host=if mdns{self.hostname.as_ref().map(|h|format!("{h}:{}",self.address.port())).unwrap_or_else(||self.address.to_string())}else{self.address.to_string()};
       format!("http://{host}/#{}",self.key.borrow().as_ref())
    }
}
fn update_key(key:&watch::Sender<Arc<str>>,changed:&std::sync::atomic::AtomicBool,new:String){
    if key.send_if_modified(|current|{
        if current.as_ref()==new{return false}
        *current=Arc::from(new);true
    }) { changed.store(true,std::sync::atomic::Ordering::Release); }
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
static HEARTBEAT_CLOCK:std::sync::OnceLock<std::time::Instant>=std::sync::OnceLock::new();
static OBS_PULSE:std::sync::atomic::AtomicU64=std::sync::atomic::AtomicU64::new(0);
fn age_clock()->u64{HEARTBEAT_CLOCK.get_or_init(std::time::Instant::now).elapsed().as_millis() as u64+1}
fn tally_producer_pulse(){
    OBS_PULSE.store(age_clock(),std::sync::atomic::Ordering::Relaxed);
}
pub(crate) fn producer_is_fresh()->bool{
    let pulse=OBS_PULSE.load(std::sync::atomic::Ordering::Relaxed);
    pulse!=0&&age_clock().saturating_sub(pulse)<3000
}
#[no_mangle]
pub extern "C" fn tally_recovery_pending()->bool{
    PANEL.lock().ok().and_then(|slot|slot.as_ref().map(|server|
        server.watchdog.refresh.swap(false,std::sync::atomic::Ordering::AcqRel)
    )).unwrap_or(false)
}
#[no_mangle]
pub extern "C" fn tally_start()->i32{start_panel(false)}
#[no_mangle]
pub extern "C" fn tally_start_alternate()->i32{start_panel(true)}
fn start_panel(alternate:bool)->i32{
    let test=std::env::var_os("OBS_TALLY_LOOPBACK_TEST").is_some();
    let Some(ip)=(if test{Some(Ipv4Addr::LOCALHOST)}else{preferred_ip()}) else{return -1};
    let store=if test {None}else{match Store::for_user(){Ok(store)=>store,Err(_)=>return -2}};
    start_panel_at(ip,8773,!test,alternate,store)
}
fn start_panel_at(ip:Ipv4Addr,port:u16,advertise:bool,alternate:bool,store:Option<Store>)->i32{
    let Ok(mut live)=PANEL.lock() else{return -2};
    if live.as_ref().is_some_and(Server::is_running){return 1}
    let server=match Server::start_native(ip,port,advertise,alternate,true,store){
        Ok(server)=>server,
        Err(error) if error.kind()==std::io::ErrorKind::AddrInUse=>return -3,
        Err(_)=>return -2,
    };
    *live=Some(server);0
}
/// Only the panel calls this after explicit confirmation; no LAN route rotates keys.
#[no_mangle]
pub extern "C" fn tally_rotate_key(confirmed:bool)->bool{
    confirmed&&PANEL.lock().ok().and_then(|slot|slot.as_ref().filter(|s|s.is_running()).map(|s|s.rotate_key().is_ok())).unwrap_or(false)
}
#[no_mangle]
pub extern "C" fn tally_key_changed()->bool{
    PANEL.lock().ok().and_then(|slot|slot.as_ref().map(|s|s.key_changed.swap(false,std::sync::atomic::Ordering::AcqRel))).unwrap_or(false)
}
#[no_mangle]
pub extern "C" fn tally_stop(){if let Ok(mut s)=PANEL.lock(){drop(s.take());}}
/// 1 listening worker, 2 same-session recovery, 0 explicitly stopped, -1 failure.
#[no_mangle]
pub extern "C" fn tally_health()->i32{
    match PANEL.lock(){
        Ok(slot)=>match slot.as_ref(){None=>0,Some(server) if server.is_running()=>if server.watchdog.degraded.load(std::sync::atomic::Ordering::Acquire){2}else{1},Some(_)=>-1},
        Err(_)=>-1,
    }
}
/// # Safety
/// Pointers are null or readable nul-terminated C strings, valid for this call.
#[no_mangle]
pub unsafe extern "C" fn tally_publish(program:*const c_char,preview:*const c_char,studio:bool,revisions:*mut u64){
    tally_producer_pulse();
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
    fn dead_panel_worker_stays_failed_and_explicit_restart_keeps_the_persisted_key() {
        let ip=Ipv4Addr::LOCALHOST;
        let path=std::env::temp_dir().join(format!("tally-panel-test-{}",random_key().unwrap()));
        let store=Store::fixture(path.clone());
        assert_eq!(start_panel_at(ip,0,false,false,Some(store.clone())),0);
        assert_eq!(tally_health(),1);
        let old_key={
            let mut slot=PANEL.lock().unwrap();
            let server=slot.as_mut().unwrap();
            server.stop.take().unwrap().send(()).unwrap();
            server.key()
        };
        let deadline=std::time::Instant::now()+Duration::from_secs(2);
        while tally_health()==1 && std::time::Instant::now()<deadline { thread::yield_now(); }
        assert!(tally_health()<0);
        assert!(tally_health()<0);
        assert_eq!(tally_bound_port(),0);
        let mut bytes=[0u8;256];
        assert_eq!(unsafe{tally_url(false,bytes.as_mut_ptr(),bytes.len())},0);
        assert_eq!(unsafe{tally_qr(false,bytes.as_mut_ptr(),bytes.len())},0);
        assert_eq!(start_panel_at(ip,0,false,false,Some(store.clone())),0);
        assert_eq!(tally_health(),1);
        assert_eq!(PANEL.lock().unwrap().as_ref().unwrap().key(),old_key);
        assert!(!tally_rotate_key(false)); // Cancelling is a no-op.
        assert_eq!(PANEL.lock().unwrap().as_ref().unwrap().key(),old_key);
        assert!(tally_rotate_key(true));
        let rotated=PANEL.lock().unwrap().as_ref().unwrap().key();
        assert_ne!(rotated,old_key);
        assert_eq!(store.initialize().unwrap().key,rotated);
        assert_eq!(tally_health(),1);
        assert!(tally_key_changed());
        let moved=path.with_extension("backup");
        std::fs::rename(&path,&moved).unwrap();
        std::fs::write(&path,b"fixture").unwrap();
        assert!(!tally_rotate_key(true));
        assert_eq!(PANEL.lock().unwrap().as_ref().unwrap().key(),rotated);
        assert_eq!(tally_health(),1);
        std::fs::remove_file(&path).unwrap();
        std::fs::rename(&moved,&path).unwrap();
        tally_stop();
        assert_eq!(tally_health(),0);

        let existing=Server::start(ip,0,false).unwrap();
        let busy=existing.address.port();
        assert_eq!(start_panel_at(ip,busy,false,false,None),-3);
        assert_eq!(tally_health(),0);
        assert_eq!(start_panel_at(ip,busy,false,true,None),0);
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
        std::fs::remove_dir_all(path).unwrap();
    }
}
#[cfg(test)]
mod watchdog_tests {
    use super::*;
    use tokio_tungstenite::{connect_async, tungstenite::client::IntoClientRequest};

    #[tokio::test]
    async fn owned_worker_recovers_with_same_link_and_unstale_current_snapshot() {
        let path=std::env::temp_dir().join(format!("tally-watchdog-test-{}",random_key().unwrap()));
        let store=Store::fixture(path.clone());
        let server=Server::start_native(Ipv4Addr::LOCALHOST,0,false,false,false,Some(store.clone())).unwrap();
        let persisted_key=server.key();
        let link=server.link(false);
        let port=server.address.port();
        let (old,_)=server.set(Snapshot::new(Some("Camera"),None,false));
        assert!(server.images.lock().unwrap().store(Role::Program,old,vec![1]));
        let until=std::time::Instant::now()+Duration::from_secs(4);
        while server.recoveries.load(std::sync::atomic::Ordering::Acquire)==0 && std::time::Instant::now()<until{
            server.fail_probe.store(true,std::sync::atomic::Ordering::Release);
            tokio::time::sleep(Duration::from_millis(5)).await;
        }
        server.fail_probe.store(false,std::sync::atomic::Ordering::Release);
        assert_eq!(server.recoveries.load(std::sync::atomic::Ordering::Acquire),1);
        assert_eq!(server.link(false),link);
        assert_eq!(server.address.port(),port);
        assert_eq!(store.initialize().unwrap().key,persisted_key);
        assert!(!server.images.lock().unwrap().accepts(Role::Program,old));
        assert!(server.set(Snapshot::new(Some("Camera"),None,false)).0>old);
        use futures_util::StreamExt;
        let addr=server.address;
        let mut req=format!("ws://{addr}/tally?key={}",server.key()).into_client_request().unwrap();
        req.headers_mut().insert("Origin",format!("http://{addr}").parse().unwrap());
        let (mut peer,_)=tokio::time::timeout(Duration::from_secs(2),connect_async(req)).await.unwrap().unwrap();
        let reply=tokio::time::timeout(Duration::from_secs(2),peer.next()).await.unwrap().unwrap().unwrap().into_text().unwrap();
        assert!(reply.contains("\"program\":\"Camera\""));
        drop(server);
        assert!(std::net::TcpListener::bind(addr).is_ok());
        std::fs::remove_dir_all(path).unwrap();
    }
    #[tokio::test]
    async fn rotation_disconnects_previous_key_and_preserves_listening_address_and_watchdog() {
        use futures_util::StreamExt;
        use tokio_tungstenite::tungstenite::{Error, Message, protocol::frame::coding::CloseCode};
        let path=std::env::temp_dir().join(format!("tally-rotate-test-{}",random_key().unwrap()));
        let store=Store::fixture(path.clone());
        let server=Server::start_native(Ipv4Addr::LOCALHOST,0,false,false,false,Some(store.clone())).unwrap();
        let address=server.address;
        fn request(address:SocketAddrV4,key:&str)->tokio_tungstenite::tungstenite::handshake::client::Request{
            let mut req=format!("ws://{address}/tally?key={key}").into_client_request().unwrap();
            req.headers_mut().insert("Origin",format!("http://{address}").parse().unwrap());req
        }
        let old_key=server.key();
        let (mut old,_)=connect_async(request(address,&old_key)).await.unwrap();
        assert!(matches!(old.next().await,Some(Ok(Message::Text(_)))));
        server.rotate_key().unwrap();
        assert_eq!(server.address,address);
        let new_key=server.key();
        assert_ne!(new_key,old_key);
        assert_eq!(new_key,store.initialize().unwrap().key);
        let next=tokio::time::timeout(Duration::from_secs(1),old.next()).await.unwrap().unwrap().unwrap();
        assert!(matches!(next,Message::Close(Some(f)) if f.code==CloseCode::Policy));
        assert!(matches!(connect_async(request(address,&old_key)).await,Err(Error::Http(r)) if r.status()==403));
        let (mut new,_)=connect_async(request(address,&new_key)).await.unwrap();
        assert!(matches!(new.next().await,Some(Ok(Message::Text(_)))));
        // A second OBS using the same per-user store gets the new key without a rebind.
        store.rotate(|_|{}).unwrap();
        let external=store.initialize().unwrap().key;
        let until=tokio::time::Instant::now()+Duration::from_secs(2);
        while server.key()!=external&&tokio::time::Instant::now()<until {
            tokio::time::sleep(Duration::from_millis(5)).await;
        }
        assert_eq!(server.key(),external);
        assert!(matches!(connect_async(request(address,&new_key)).await,Err(Error::Http(r)) if r.status()==403));
        let next=tokio::time::timeout(Duration::from_secs(2),async {
            while let Some(frame)=new.next().await{
                if let Ok(Message::Close(Some(frame)))=frame {return Some(frame.code)}
            }
            None
        }).await.unwrap();
        assert_eq!(next,Some(CloseCode::Policy));
        assert_eq!(server.watchdog.recoveries.load(std::sync::atomic::Ordering::Acquire),0);
        drop(new);drop(old);drop(server);
        let server=Server::start_native(Ipv4Addr::LOCALHOST,address.port(),false,false,false,Some(store)).unwrap();
        assert_eq!(server.address,address);
        assert_eq!(server.key(),external);
        assert!(matches!(connect_async(request(address,&old_key)).await,Err(Error::Http(r)) if r.status()==403));
        drop(server);
        std::fs::remove_dir_all(path).unwrap();
    }
    #[test]
    fn idle_does_not_restart_worker_panic_does_and_manual_stop_cancels(){
        let server=Server::start(Ipv4Addr::LOCALHOST,0,false).unwrap();
        let state=server.watchdog.clone();
        let link=server.link(true);
        let addr=server.address;
        std::thread::sleep(Duration::from_millis(140));
        assert_eq!(state.recoveries.load(std::sync::atomic::Ordering::Acquire),0);
        state.crash_worker.store(true,std::sync::atomic::Ordering::Release);
        let until=std::time::Instant::now()+Duration::from_secs(3);
        while state.recoveries.load(std::sync::atomic::Ordering::Acquire)==0 && std::time::Instant::now()<until{
            std::thread::sleep(Duration::from_millis(10));
        }
        assert_eq!(state.recoveries.load(std::sync::atomic::Ordering::Acquire),1);
        assert_eq!(server.link(true),link);
        drop(server);
        std::thread::sleep(Duration::from_millis(105));
        assert_eq!(state.recoveries.load(std::sync::atomic::Ordering::Acquire),1);
        assert!(std::net::TcpListener::bind(addr).is_ok());
    }

    #[test]
    fn watchdog_waits_instead_of_running_two_transports_when_worker_cannot_retire(){
        let server=Server::start(Ipv4Addr::LOCALHOST,0,false).unwrap();
        let state=server.watchdog.clone();
        let link=server.link(true);
        state.hold_worker_exit.store(true,std::sync::atomic::Ordering::Release);
        state.fail_probe.store(true,std::sync::atomic::Ordering::Release);
        let until=std::time::Instant::now()+Duration::from_secs(3);
        while !state.degraded.load(std::sync::atomic::Ordering::Acquire) && std::time::Instant::now()<until {
            std::thread::sleep(Duration::from_millis(10));
        }
        std::thread::sleep(Duration::from_millis(900));
        let was_degraded=state.degraded.load(std::sync::atomic::Ordering::Acquire);
        let no_replacement=state.recoveries.load(std::sync::atomic::Ordering::Acquire)==0;
        state.fail_probe.store(false,std::sync::atomic::Ordering::Release);
        state.hold_worker_exit.store(false,std::sync::atomic::Ordering::Release);
        assert!(was_degraded);
        assert!(no_replacement);
        let until=std::time::Instant::now()+Duration::from_secs(3);
        while state.recoveries.load(std::sync::atomic::Ordering::Acquire)==0 && std::time::Instant::now()<until{
            std::thread::sleep(Duration::from_millis(10));
        }
        assert_eq!(state.recoveries.load(std::sync::atomic::Ordering::Acquire),1);
        assert_eq!(server.link(true),link);
        assert!(!state.degraded.load(std::sync::atomic::Ordering::Acquire));
    }
    #[test]
    fn watchdog_does_not_displace_a_new_unrelated_listener_or_choose_another_port(){
        let server=Server::start(Ipv4Addr::LOCALHOST,0,false).unwrap();
        let state=server.watchdog.clone();
        let address=server.address;
        let url=server.link(false);
        state.fail_probe.store(true,std::sync::atomic::Ordering::Release);
        let until=std::time::Instant::now()+Duration::from_secs(2);
        let unrelated=loop{
            if state.degraded.load(std::sync::atomic::Ordering::Acquire) {
                if let Ok(listener)=std::net::TcpListener::bind(address){break listener}
            }
            assert!(std::time::Instant::now()<until,"did not observe handoff");
            std::thread::sleep(Duration::from_millis(2));
        };
        std::thread::sleep(Duration::from_millis(260));
        assert!(state.degraded.load(std::sync::atomic::Ordering::Acquire));
        assert_eq!(state.recoveries.load(std::sync::atomic::Ordering::Acquire),0);
        assert_eq!(server.link(false),url);
        assert_eq!(unrelated.local_addr().unwrap(),std::net::SocketAddr::from(address));
        drop(unrelated);
        state.fail_probe.store(false,std::sync::atomic::Ordering::Release);
        let until=std::time::Instant::now()+Duration::from_secs(3);
        while state.recoveries.load(std::sync::atomic::Ordering::Acquire)==0 && std::time::Instant::now()<until{
            std::thread::sleep(Duration::from_millis(10));
        }
        assert_eq!(state.recoveries.load(std::sync::atomic::Ordering::Acquire),1);
        assert_eq!(server.link(false),url);
    }
    #[test]
    #[ignore="requires an authorized LAN multicast interface"]
    fn watchdog_keeps_the_real_mdns_full_link_hash_port_and_alias(){
        let ip=preferred_ip().expect("private LAN required");
        let server=Server::start(ip,0,true).unwrap();
        let state=server.watchdog.clone();
        let alias=server.hostname.clone().expect("mDNS advertisement");
        let local=server.link(true);
        let original_ip=server.link(false);
        assert!(local.starts_with(&format!("http://{alias}:")));
        state.fail_probe.store(true,std::sync::atomic::Ordering::Release);
        let until=std::time::Instant::now()+Duration::from_secs(3);
        while state.recoveries.load(std::sync::atomic::Ordering::Acquire)==0 && std::time::Instant::now()<until{
            std::thread::sleep(Duration::from_millis(10));
        }
        state.fail_probe.store(false,std::sync::atomic::Ordering::Release);
        assert_eq!(state.recoveries.load(std::sync::atomic::Ordering::Acquire),1);
        assert!(server.link(true)==local);
        assert!(server.link(false)==original_ip);
    }
}
