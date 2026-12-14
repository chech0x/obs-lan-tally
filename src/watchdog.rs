//! A single OBS-owned transport supervisor. The endpoint never changes:
//! replacements bind the exact same endpoint after their predecessor exits.
use crate::http_transport::{self, Project};
use std::{
    io::{Read, Write},
    net::{SocketAddr, TcpListener, TcpStream},
    sync::{atomic::{AtomicBool, AtomicUsize, Ordering}, mpsc, Arc},
    thread::{self, JoinHandle},
    time::{Duration, Instant},
};
use tokio::sync::{oneshot, watch};
const IO_TIMEOUT: Duration = Duration::from_millis(225);
const RETIRE_TIMEOUT: Duration = Duration::from_millis(800);
const PROBE_INTERVAL: Duration = if cfg!(test) { Duration::from_millis(30) } else { Duration::from_millis(600) };
const FAILURES: usize = 3;
const MAX_RETRIES: usize = 4;
const HEALTHY_RESET: usize = 16;

#[derive(Default)]
pub(crate) struct State {
    pub(crate) recoveries: Arc<AtomicUsize>,
    pub(crate) refresh: AtomicBool,
    pub(crate) degraded: AtomicBool,
    #[cfg(test)] pub(crate) fail_probe: Arc<AtomicBool>,
    #[cfg(test)] pub(crate) crash_worker: AtomicBool,
    #[cfg(test)] pub(crate) hold_worker_exit: AtomicBool,
}
struct Worker {
    stop: Option<oneshot::Sender<()>>,
    thread: JoinHandle<()>,
}
impl Worker {
    fn start(bound: TcpListener, mut project: Project, state: Arc<State>) -> std::io::Result<Self> {
        let (stop, stopped) = oneshot::channel();
        let (shutdown, stopping) = watch::channel(false);
        project.stopping = stopping;
        let thread = thread::Builder::new().name("tally-http".into()).spawn(move || {
            let Ok(runtime)=tokio::runtime::Builder::new_multi_thread().worker_threads(2).enable_all().build() else { return };
            runtime.block_on(async move {
                let Ok(listener)=tokio::net::TcpListener::from_std(bound) else { return };
                let transport=http_transport::serve(listener,project,stopped,shutdown);
                #[cfg(not(test))]
                {let _=state;transport.await;}
                #[cfg(test)]
                {
                    let failure=async{
                        while !state.crash_worker.swap(false,Ordering::AcqRel){tokio::time::sleep(Duration::from_millis(5)).await;}
                        panic!("synthetic owned Tally worker failure");
                    };
                    tokio::select!{_=transport=>{},_=failure=>{}}
                    while state.hold_worker_exit.load(Ordering::Acquire){tokio::time::sleep(Duration::from_millis(10)).await;}
                }
            });
        })?;
        Ok(Self{stop:Some(stop),thread})
    }
    fn request_stop(&mut self) {
        if let Some(stop)=self.stop.take(){let _=stop.send(());}
    }
}
fn wait_cancel(rx:&mpsc::Receiver<()>,timeout:Duration)->bool{
    !matches!(rx.recv_timeout(timeout), Err(mpsc::RecvTimeoutError::Timeout))
}
fn retire(mut worker:Worker, cancel:&mpsc::Receiver<()>)->Result<(),Worker> {
    worker.request_stop();
    let until=Instant::now()+RETIRE_TIMEOUT;
    while !worker.thread.is_finished() {
        if Instant::now()>=until||wait_cancel(cancel,Duration::from_millis(10)){return Err(worker);}
    }
    let _=worker.thread.join(); Ok(())
}
fn probe(address:SocketAddr, secret:&str)->std::io::Result<bool>{
    let mut tcp=TcpStream::connect_timeout(&address,IO_TIMEOUT)?;
    tcp.set_read_timeout(Some(IO_TIMEOUT))?;
    tcp.set_write_timeout(Some(IO_TIMEOUT))?;
    write!(tcp,"GET /_tally/health HTTP/1.1\r\nHost: {address}\r\nX-Tally-Probe: {secret}\r\nConnection: close\r\n\r\n")?;
    let mut status=[0u8;12];
    tcp.read_exact(&mut status)?;
    Ok(&status==b"HTTP/1.1 204")
}
pub(crate) fn supervise(listener:TcpListener, address:SocketAddr, project:Project, state:Arc<State>,
    cancel:mpsc::Receiver<()>, mut tick:impl FnMut(), mut recovered:impl FnMut(),
) {
    let start=|bound|Worker::start(bound,project.clone(),state.clone());
    let mut active=start(listener).ok();
    let mut failures=0;
    let mut attempts=0_usize;
    let mut good=0;
    loop {
        if wait_cancel(&cancel,PROBE_INTERVAL) { break; }
        tick();
        let dead=active.as_ref().is_some_and(|w|w.thread.is_finished());
        #[cfg(test)]
        let failure=state.fail_probe.load(Ordering::Acquire);
        #[cfg(not(test))]
        let failure=false;
        if !dead && active.is_some() && !failure && probe(address,&project.probe_key).unwrap_or(false) {
            failures=0;
            good+=1;
            if good>=HEALTHY_RESET { attempts=0;good=HEALTHY_RESET; }
            continue;
        }
        failures+=1;good=0;
        if !dead && failures<FAILURES {continue}
        state.degraded.store(true,Ordering::Release);
        let Some(next)=attempts.checked_add(1_usize) else { break };
        attempts=next;
        if let Some(current)=active.take(){
            if let Err(stuck)=retire(current,&cancel){
                // No second worker can claim the live listener until the old one exits.
                state.degraded.store(true,Ordering::Release);
                // Keep the endpoint metadata and never force-stop a thread.
                let mut stuck=Some(stuck);
                loop {
                    if wait_cancel(&cancel,PROBE_INTERVAL){return;}
                    if stuck.as_ref().is_some_and(|w| w.thread.is_finished()) {
                        let _=stuck.take().unwrap().thread.join();
                    }
                    if stuck.is_none(){break}
                }
            }
        }
        if attempts>MAX_RETRIES {break}
        let delay=Duration::from_millis(125*(1<<((attempts-1).min(3))));
        if wait_cancel(&cancel,delay){break}
        // A Windows socket cannot migrate between Tokio IOCP runtimes. A new socket
        // must claim the exact same address, never an alternate when recovering.
        active=TcpListener::bind(address).and_then(|bound|{
            bound.set_nonblocking(true)?;
            recovered();
            start(bound)
        }).ok();
        if active.is_some() {
            state.refresh.store(true,Ordering::Release);
            state.degraded.store(false,Ordering::Release);
            state.recoveries.fetch_add(1,Ordering::AcqRel);
        } else {state.degraded.store(true,Ordering::Release);}
        failures=0;
    }
    if let Some(mut worker)=active {
        worker.request_stop();
        let until=Instant::now()+RETIRE_TIMEOUT;
        while !worker.thread.is_finished()&&Instant::now()<until { thread::sleep(Duration::from_millis(10)); }
        if worker.thread.is_finished(){let _=worker.thread.join();}
    }
}
