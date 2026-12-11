use super::Snapshot;
use jpeg_encoder::{ColorType,Encoder};
use serde::Serialize;
use std::sync::{Arc,atomic::{AtomicU64,Ordering}};
static SEQUENCE:AtomicU64=AtomicU64::new(1);

#[derive(Clone,Copy)]
pub enum Role{Program,Preview}
impl Role{
    fn index(self)->usize{match self{Self::Program=>0,Self::Preview=>1}}
    pub fn parse(s:&str)->Option<Self>{match s{"program"=>Some(Self::Program),"preview"=>Some(Self::Preview),_=>None}}
}
#[derive(Default)]
pub struct Thumbnails{
    scene:Snapshot, revisions:[u64;2], images:[Option<Arc<[u8]>>;2], recapture:bool
}
#[derive(Clone,Default,Serialize)]
pub(crate) struct View{
    #[serde(flatten)] pub scene:Snapshot,
    pub program_image:Option<u64>, pub preview_image:Option<u64>
}
impl Thumbnails{
    pub fn set(&mut self,scene:Snapshot)->(u64,u64){
        let changed=[self.recapture||self.scene.program!=scene.program,self.recapture||self.scene.preview!=scene.preview||self.scene.studio!=scene.studio];
        self.recapture=false;
        let mut result=[0;2];
        for (i,changed) in changed.into_iter().enumerate(){if changed{
            let next=SEQUENCE.fetch_add(1,Ordering::Relaxed);
            self.revisions[i]=next;self.images[i]=None;result[i]=next;
        }}
        self.scene=scene;(result[0],result[1])
    }
    pub(crate) fn invalidate(&mut self){
        self.images=[None,None];
        self.revisions=[0,0];
        self.recapture=true;
    }
    pub fn accepts(&self,role:Role,revision:u64)->bool{
        let i=role.index();
        revision!=0&&self.revisions[i]==revision&& match role{
            Role::Program=>self.scene.program.is_some(),
            Role::Preview=>self.scene.studio&&self.scene.preview.is_some(),
        }
    }
    pub fn store(&mut self,role:Role,revision:u64,bytes:Vec<u8>)->bool{
        if !self.accepts(role,revision){return false}
        self.images[role.index()]=Some(Arc::from(bytes));true
    }
    pub fn bytes(&self,role:Role,revision:u64)->Option<Arc<[u8]>>{
        self.accepts(role,revision).then(||self.images[role.index()].clone()).flatten()
    }
    pub(crate) fn view(&self)->View{
        View{scene:self.scene.clone(),
             program_image:self.images[0].as_ref().map(|_|self.revisions[0]),
             preview_image:self.images[1].as_ref().map(|_|self.revisions[1])}
    }
}
pub fn encode_jpeg(rgba:&[u8],width:u16,height:u16)->Option<Vec<u8>>{
    if width==0||height==0||width>320||height>320||rgba.len()!=usize::from(width)*usize::from(height)*4{return None}
    let mut jpeg=vec![];
    Encoder::new(&mut jpeg,73).encode(rgba,width,height,ColorType::Rgba).ok()?;
    Some(jpeg)
}
