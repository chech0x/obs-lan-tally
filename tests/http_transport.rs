use obs_tally_lan::Server;
use tokio::io::{AsyncReadExt, AsyncWriteExt};
use std::{net::{Ipv4Addr,SocketAddrV4}, time::Duration};

#[test]
fn lock_has_no_apache_only_http_wrapper() {
    assert!(!include_str!("../Cargo.lock").contains("name = \"sync_wrapper\""));
}

async fn raw(address:SocketAddrV4, request:String)->String{
    let mut connection=tokio::net::TcpStream::connect(address).await.unwrap();
    connection.write_all(request.as_bytes()).await.unwrap();
    let mut header=Vec::new();
    tokio::time::timeout(Duration::from_secs(2),async {
        while !header.ends_with(b"\r\n\r\n"){
            let b=connection.read_u8().await.unwrap();
            header.push(b);
            assert!(header.len()<8192);
        }
    }).await.unwrap();
    String::from_utf8(header).unwrap()
}

#[tokio::test]
async fn upgrade_rejects_ambiguous_headers_bad_keys_and_wrong_http_method(){
    let server=Server::start(Ipv4Addr::LOCALHOST,0,false).unwrap();
    let address=server.address;
    let upgrade=|fields:&str,key:&str|format!(
        "GET /tally?key={} HTTP/1.1\r\nHost: {}\r\nOrigin: http://{}\r\nConnection: upGrade\r\nUpgrade: websocket\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: {}\r\n{}\r\n",
        server.key(),address,address,key,fields);
    let valid="dGhlIHNhbXBsZSBub25jZQ==";
    assert!(raw(address,upgrade("",valid)).await.starts_with("HTTP/1.1 101"));
    assert!(raw(address,upgrade("Host: other.invalid\r\n",valid)).await.starts_with("HTTP/1.1 403"));
    assert!(raw(address,upgrade("Origin: http://other.invalid\r\n",valid)).await.starts_with("HTTP/1.1 403"));
    assert!(raw(address,upgrade("Sec-WebSocket-Key: abc\r\n",valid)).await.starts_with("HTTP/1.1 400"));
    assert!(raw(address,upgrade("Content-Length: 1\r\n",valid)).await.starts_with("HTTP/1.1 400"));
    assert!(raw(address,upgrade("","invalid")).await.starts_with("HTTP/1.1 400"));
    assert!(raw(address,upgrade("",valid).replace("GET ","POST ")).await.starts_with("HTTP/1.1 405"));
}
