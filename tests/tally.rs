use obs_tally_lan::{Snapshot, key_valid, allows_address};
use std::net::Ipv4Addr;
#[test]
fn hides_preview_without_studio_mode() {
    assert_eq!(Snapshot::new(Some("Escena"),Some("Antigua"),false).preview,None);
}
#[test]
fn holds_snapshot_both_fields_and_names() {
    let value=serde_json::to_value(Snapshot::new(Some("Cámara 1"),Some("Cámara 2 / «Sala»"),true)).unwrap();
    assert_eq!(value["program"],"Cámara 1"); assert_eq!(value["preview"],"Cámara 2 / «Sala»");
}
#[test]
fn accepts_only_exact_key_and_local_ip() {
    assert!(key_valid("key=00ff","00ff"));
    assert!(!key_valid("key=00ff&other=1","00ff"));
    assert!(!key_valid("key=00fe","00ff"));
    assert!(!allows_address(Ipv4Addr::UNSPECIFIED));assert!(!allows_address(Ipv4Addr::new(8,8,8,8)));
    assert!(allows_address(Ipv4Addr::LOCALHOST));assert!(allows_address(Ipv4Addr::new(192,168,1,10)));
}

use obs_tally_lan::Server;
use futures_util::{StreamExt,SinkExt};
use std::time::{Duration,Instant};
use tokio_tungstenite::{connect_async,tungstenite::{client::IntoClientRequest,Error,Message}};

#[tokio::test]
async fn native_socket_first_current_update_disconnection_and_restart(){
    let server=Server::start(Ipv4Addr::LOCALHOST,0,false).unwrap();
    let address=server.address;
    assert!(Server::start(Ipv4Addr::LOCALHOST,address.port(),false).is_err());
    let url=format!("ws://{address}/tally?key={}",server.key());
    let origin=format!("http://{address}");
    let mut bad=url.clone().into_client_request().unwrap();
    bad.headers_mut().insert("Origin","http://outside.invalid".parse().unwrap());
    let res=connect_async(bad).await;
    assert!(matches!(res,Err(Error::Http(resp)) if resp.status()==403));
    let mut missing=format!("ws://{address}/tally").into_client_request().unwrap();
    missing.headers_mut().insert("Origin",origin.parse().unwrap());
    assert!(matches!(connect_async(missing).await,Err(Error::Http(resp)) if resp.status()==403));
    let mut req=url.clone().into_client_request().unwrap();
    req.headers_mut().insert("Origin",origin.parse().unwrap());
    server.set(Snapshot::new(Some("Cámara 1"),Some("Cámara 2"),true));
    let(mut ws,_)=connect_async(req).await.unwrap();
    let json=ws.next().await.unwrap().unwrap().into_text().unwrap();
    assert_eq!(serde_json::from_str::<serde_json::Value>(&json).unwrap()["program"],"Cámara 1");
    let started=Instant::now();
    server.set(Snapshot::new(Some("En vivo"),Some("Antigua"),false));
    let json=tokio::time::timeout(Duration::from_millis(500),ws.next()).await.unwrap().unwrap().unwrap().into_text().unwrap();
    println!("Native local WebSocket update after {} ms",started.elapsed().as_millis());
    let snapshot=serde_json::from_str::<serde_json::Value>(&json).unwrap();
    assert_eq!(snapshot["program"],"En vivo");assert_eq!(snapshot["preview"],serde_json::Value::Null);
    ws.send(Message::Text("Write attempt".into())).await.unwrap();
    assert!(!matches!(tokio::time::timeout(Duration::from_secs(2),ws.next()).await.unwrap(),Some(Ok(Message::Text(_)))));
    let mut req=url.into_client_request().unwrap();
    req.headers_mut().insert("Origin",origin.parse().unwrap());
    let (mut ws,_)=connect_async(req).await.unwrap();
    assert!(ws.next().await.unwrap().unwrap().into_text().unwrap().contains("En vivo"));
    let stopping=Instant::now();
    drop(server);
    let close=tokio::time::timeout(Duration::from_secs(1),ws.next()).await.unwrap();
    assert!(matches!(close,Some(Ok(Message::Close(Some(frame)))) if frame.code==tokio_tungstenite::tungstenite::protocol::frame::coding::CloseCode::Away), "expected orderly server close");
    assert!(stopping.elapsed()<Duration::from_secs(1),"bounded even if the peer has not answered close");
    let restarted=Server::start(Ipv4Addr::LOCALHOST,address.port(),false).unwrap();
    assert!(restarted.address==address);
}

#[test]
fn revision_stale_capture_and_per_role_invalidation(){
    use obs_tally_lan::{Thumbnails,Role,Snapshot};
    let mut thumbs=Thumbnails::default();
    let (a,b)=thumbs.set(Snapshot::new(Some("Camara 1"),Some("Camara 2"),true));
    assert!(a>0&&b>0);
    assert!(thumbs.store(Role::Preview,b,vec![255,216,255,217]));
    let (c,d)=thumbs.set(Snapshot::new(Some("Camara 3"),Some("Camara 2"),true));
    assert!(c>a);assert_eq!(d,0);
    assert!(!thumbs.store(Role::Program,a,vec![3]));
    assert!(thumbs.store(Role::Program,c,vec![4]));
    assert_eq!(thumbs.bytes(Role::Program,c).unwrap().as_ref(), &[4]);
    assert!(thumbs.bytes(Role::Program,a).is_none());
    assert!(thumbs.bytes(Role::Preview,b).is_some());
    thumbs.set(Snapshot::new(Some("Camara 3"),Some("Camara 2"),false));
    assert!(thumbs.bytes(Role::Preview,b).is_none());
    assert!(!thumbs.store(Role::Preview,b,vec![6]));
}

#[test]
fn m_dns_url_preference_and_ip_fallback(){
    let mut srv=Server::start(Ipv4Addr::LOCALHOST,0,false).unwrap();
    assert_eq!(srv.link(true),srv.link(false),"unavailable mDNS keeps QR usable");
    srv.hostname=Some("obs-tally-test.local".to_string());
    assert!(srv.link(true).starts_with("http://obs-tally-test.local:"));
    assert!(srv.link(false).starts_with("http://127.0.0.1:"));
    assert!(srv.link(true).ends_with(srv.key().as_str()));
}
#[test]
fn switch_back_to_same_name_does_not_revive_old_image_path(){
    use obs_tally_lan::{Role,Thumbnails};
    let mut s=Thumbnails::default();
    let (old,p)=s.set(Snapshot::new(Some("A"),Some("B"),true));
    assert!(!s.store(Role::Preview,old,vec![5]));
    assert!(!s.store(Role::Program,p,vec![5]));
    s.set(Snapshot::new(Some("B"),Some("A"),true));
    let (fresh,_)=s.set(Snapshot::new(Some("A"),Some("B"),true));
    assert!(fresh!=old);
    assert!(!s.store(Role::Program,old,vec![42]));
    assert!(s.bytes(Role::Program,old).is_none());
}
#[test]
fn jpeg_is_bounded_rgba_and_valid_container(){
    use obs_tally_lan::encode_jpeg;
    let rgba=vec![200;64*36*4];
    let bytes=encode_jpeg(&rgba,64,36).unwrap();
    assert_eq!(bytes[..2],[0xff,0xd8]);assert_eq!(bytes[bytes.len()-2..],[0xff,0xd9]);
    assert!(encode_jpeg(&rgba,32,36).is_none());assert!(encode_jpeg(&rgba,321,36).is_none());
}

#[test]
#[ignore = "requires an authorized LAN multicast interface"]
fn native_mdns_peer_advertises_the_qr_host_not_service_name(){
    use mdns_sd::{ServiceDaemon,ServiceEvent};
    let ip=obs_tally_lan::preferred_ip().expect("private LAN required");
    let held=Server::start(ip,0,false).unwrap();
    let server=Server::start_policy(ip,held.address.port(),true,true).unwrap();
    assert_ne!(server.address.port(),held.address.port());
    let host=server.hostname.as_ref().expect("registration required");
    assert!(server.link(true).starts_with(&format!("http://{host}:")));
    let browse=ServiceDaemon::new().unwrap();
    let events=browse.browse("_http._tcp.local.").unwrap();
    let until=Instant::now()+Duration::from_secs(6);
    let mut found=None;
    while let Some(remaining)=until.checked_duration_since(Instant::now()) {
        let Ok(event)=events.recv_timeout(remaining) else{break};
        if let ServiceEvent::ServiceResolved(info)=event{
            if info.get_hostname().trim_end_matches('.')==host&&info.get_port()==server.address.port(){
                assert!(info.get_addresses_v4().contains(&ip));found=Some(info.get_fullname().to_owned());break;
            }
        }
    }
    let name=found.expect("DNS-SD peer did not see the intended hostname");
    drop(server);
    let until=Instant::now()+Duration::from_secs(5);
    let mut removed=false;
    while let Some(remaining)=until.checked_duration_since(Instant::now()) {
        let Ok(event)=events.recv_timeout(remaining) else{break};
        if matches!(event,ServiceEvent::ServiceRemoved(_,ref old) if *old==name){removed=true;break}
    }
    if let Ok(done)=browse.shutdown(){let _=done.recv_timeout(Duration::from_millis(300));}
    assert!(removed,"DNS-SD peer did not receive the published service goodbye");
    println!("mDNS peer saw the QR hostname, HTTP port, and withdrawal on stop");
}

#[test]
fn alternate_port_is_opt_in_and_does_not_close_current_tally(){
    use std::net::TcpStream;
    let existing=Server::start(Ipv4Addr::LOCALHOST,0,false).unwrap();
    let occupied=existing.address.port();
    let err=Server::start_policy(Ipv4Addr::LOCALHOST,occupied,false,false).err().unwrap();
    assert_eq!(err.kind(),std::io::ErrorKind::AddrInUse);
    let alternate=Server::start_policy(Ipv4Addr::LOCALHOST,occupied,false,true).unwrap();
    assert_ne!(alternate.address.port(),occupied);
    assert!(alternate.link(false).contains(&format!(":{}",alternate.address.port())));
    assert!(TcpStream::connect(existing.address).is_ok());
    assert!(TcpStream::connect(alternate.address).is_ok());
    drop(alternate);
    assert!(TcpStream::connect(existing.address).is_ok());
}
