#import <AppKit/AppKit.h>
#include <string.h>
#include "tally-unix.h"
#include "tally-ipc.h"
#include "tally-conflict.h"
extern uint32_t tally_preferred_ipv4(void);

@interface TallyPanel : NSObject
@property(strong) NSPanel *window;
@property(strong) NSTextField *status;
@property(strong) NSTextField *mdns;
@property(strong) NSTextField *ip;
@property(strong) NSImageView *qr;
@property(strong) NSButton *toggle;
@property(strong) NSButton *sendLinkButton;
@property(strong) NSButton *switchQR;
@property(strong) NSButton *rotateKey;
@property(assign) BOOL fallback;
@property(assign) BOOL online;
@property(assign) int lastHealth;
@property(strong) NSTimer *health;
@property(strong) NSTimer *rebind;
@end

@implementation TallyPanel
- (NSTextField *)label:(NSString *)text size:(CGFloat)size {
    NSTextField *label=[NSTextField labelWithString:text];
    label.font=[NSFont systemFontOfSize:size];
    label.textColor=[NSColor colorWithRed:247.0/255 green:248.0/255 blue:1 alpha:1];
    return label;
}
- (NSString *)url:(BOOL)mdns {
    uint8_t bytes[256]={0};
    if(!tally_url(mdns,bytes,sizeof bytes))return @"";
    return [NSString stringWithUTF8String:(const char *)bytes] ?: @"";
}
- (void)refresh {
    BOOL active=tally_unix_active();self.online=active;self.lastHealth=tally_health();
    self.status.stringValue=active?(self.lastHealth==2?@"Recuperando la conexión sin cambiar el enlace…":@"En línea. Escanea desde la misma Wi-Fi."):(tally_health()<0?@"Se detuvo el servicio. Pulsa Iniciar Tally.":@"Detenido");
    self.status.textColor=active?[NSColor colorWithRed:.61 green:.95 blue:.75 alpha:1]:
                                 [NSColor colorWithRed:1 green:.69 blue:.68 alpha:1];
    self.toggle.title=active?@"Detener Tally":@"Iniciar Tally";
    self.mdns.stringValue=active?[self url:YES]:@"";
    self.ip.stringValue=active?[self url:NO]:@"";
    self.sendLinkButton.enabled=active;
    self.rotateKey.enabled=active;
    self.switchQR.enabled=active&&self.mdns.stringValue.length>0;
    self.switchQR.title=self.fallback?@"Mostrar QR mDNS":@"Mostrar QR por IP";
    self.qr.image=nil;
    if(!active)return;
    uint8_t data[4096]={0};
    size_t side=tally_qr(!self.fallback&&self.mdns.stringValue.length>0,data,sizeof data);
    if(!side||side>64)return;
    const NSInteger scale=5, edge=(NSInteger)(side+8)*scale;
    NSBitmapImageRep *rep=[[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:edge pixelsHigh:edge
        bitsPerSample:8 samplesPerPixel:1 hasAlpha:NO isPlanar:NO
        colorSpaceName:NSDeviceWhiteColorSpace bytesPerRow:edge bitsPerPixel:8];
    if(!rep.bitmapData)return;
    memset(rep.bitmapData,255,(size_t)(rep.bytesPerRow*rep.pixelsHigh));
    for(size_t y=0;y<side;y++)for(size_t x=0;x<side;x++)if(data[y*side+x]){
        for(NSInteger j=0;j<scale;j++)memset(rep.bitmapData+((y+4)*scale+j)*rep.bytesPerRow+(x+4)*scale,0,scale);
    }
    NSImage *image=[[NSImage alloc] initWithSize:NSMakeSize(edge,edge)];
    [image addRepresentation:rep];
    self.qr.image=image;
}
- (void)finishStart:(int)result {
    self.fallback=NO;
    [self refresh];
    if(result<0)self.status.stringValue=result==-1?@"No hay una dirección LAN disponible.":
        result==-3?@"El puerto sigue ocupado. Reintenta o usa otro puerto.":@"No se pudo abrir Tally.";
}
- (void)waitForPort:(uint32_t)address {
    self.toggle.enabled=NO;
    self.status.stringValue=@"Esperando que el otro Tally libere el puerto…";
    __weak TallyPanel *weakSelf=self;
    __block unsigned retries=0;
    self.rebind=[NSTimer scheduledTimerWithTimeInterval:.1 repeats:YES block:^(NSTimer *timer){
        TallyPanel *owner=weakSelf;
        if(!owner){[timer invalidate];return;}
        int result=tally_preferred_ipv4()==address?tally_unix_start(false):-2;
        if(result==-3&&++retries<25)return;
        [timer invalidate];owner.rebind=nil;owner.toggle.enabled=YES;
        [owner finishStart:result];
    }];
}
- (void)toggle:(id)sender {
    (void)sender;
    if(self.rebind)return;
    if(tally_unix_active()){tally_unix_stop();self.fallback=NO;[self refresh];return;}
    int result=tally_unix_start(false);
    if(result==-3){
        struct tally_peer peer={0};
        uint32_t addr=tally_preferred_ipv4();
        bool verified=addr&&tally_ipc_probe(addr,8773,&peer);
        NSAlert *prompt=[NSAlert new];
        prompt.messageText=verified?@"Otro Tally está activo":@"Puerto ocupado";
        prompt.informativeText=verified?
            @"Otro OBS Tally LAN tuyo usa el puerto 8773. Puedes detener solo ese servicio y usar el mismo puerto, sin cerrar OBS, o dejarlo activo y usar otro puerto.":
            @"El puerto 8773 está ocupado. Puedes iniciar este Tally en otro puerto sin detener nada.";
        [prompt addButtonWithTitle:@"Cancelar"];
        [prompt addButtonWithTitle:@"Usar otro puerto"];
        if(verified)[prompt addButtonWithTitle:@"Detener ese Tally y usar 8773"];
        NSModalResponse choice=[prompt runModal];
        enum tally_conflict action=tally_conflict_decide(verified,choice==NSAlertSecondButtonReturn?TALLY_ALTERNATE:
            choice==NSAlertThirdButtonReturn?TALLY_REUSE:TALLY_CANCEL);
        if(action==TALLY_CANCEL)return;
        if(action==TALLY_REUSE){
            if(tally_preferred_ipv4()!=addr||!tally_ipc_request_stop(addr,8773,&peer)){
                [self refresh];
                self.status.stringValue=@"No pude confirmar la respuesta del otro Tally. Reintenta.";
                return;
            }
            [self waitForPort:addr];return;
        }
        result=tally_unix_start(true);
    }
    [self finishStart:result];
}
- (void)rotate:(id)sender {
    (void)sender;
    if(!tally_unix_active())return;
    NSAlert *prompt=[NSAlert new];
    prompt.messageText=@"¿Renovar la clave de acceso?";
    prompt.informativeText=@"El enlace y QR anteriores dejarán de funcionar. Quienes estén conectados tendrán que escanear el nuevo QR. Tally seguirá activo.";
    [prompt addButtonWithTitle:@"Cancelar"];
    [prompt addButtonWithTitle:@"Renovar clave"];
    if([prompt runModal]!=NSAlertSecondButtonReturn)return;
    if(!tally_rotate_key(true)){
        self.status.stringValue=@"No se guardó la nueva clave. Tu enlace no cambió.";
        return;
    }
    (void)tally_key_changed();
    [self refresh];
    self.status.stringValue=@"Clave renovada. Comparte el nuevo QR.";
}
- (void)handleCopy:(id)sender {
    (void)sender;
    NSString *link=self.mdns.stringValue.length?self.mdns.stringValue:self.ip.stringValue;
    if(link.length){ NSPasteboard *paste=[NSPasteboard generalPasteboard]; [paste clearContents];[paste setString:link forType:NSPasteboardTypeString]; }
}
- (void)alternate:(id)sender {(void)sender;self.fallback=!self.fallback;[self refresh];}
- (void)pin:(NSButton *)sender {self.window.level=sender.state==NSControlStateValueOn?NSFloatingWindowLevel:NSNormalWindowLevel;}
- (NSPanel *)makeWindow {
    NSPanel *panel=[[NSPanel alloc] initWithContentRect:NSMakeRect(0,0,478,535)
       styleMask:NSWindowStyleMaskTitled|NSWindowStyleMaskClosable|NSWindowStyleMaskUtilityWindow
       backing:NSBackingStoreBuffered defer:NO];
    panel.title=@"OBS Tally LAN";panel.releasedWhenClosed=NO;panel.level=NSFloatingWindowLevel;
    panel.hidesOnDeactivate=NO;
    panel.appearance=[NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    panel.backgroundColor=[NSColor colorWithRed:21.0/255 green:25.0/255 blue:52.0/255 alpha:1];
    NSStackView *stack=[NSStackView new];stack.orientation=NSUserInterfaceLayoutOrientationVertical;
    stack.alignment=NSLayoutAttributeLeading;stack.spacing=7;
    stack.translatesAutoresizingMaskIntoConstraints=NO;
    NSView *view=panel.contentView;
    [view addSubview:stack];
    [NSLayoutConstraint activateConstraints:@[[stack.leadingAnchor constraintEqualToAnchor:view.leadingAnchor constant:18],
        [stack.topAnchor constraintEqualToAnchor:view.topAnchor constant:14],
        [stack.trailingAnchor constraintEqualToAnchor:view.trailingAnchor constant:-18]]];
    [stack addArrangedSubview:[self label:@"Panel de Tally local" size:22]];
    self.status=[self label:@"Detenido" size:13];[stack addArrangedSubview:self.status];
    self.qr=[[NSImageView alloc] initWithFrame:NSZeroRect];self.qr.imageScaling=NSImageScaleNone;
    [stack addArrangedSubview:self.qr];
    [self.qr.widthAnchor constraintEqualToConstant:370].active=YES;
    [self.qr.heightAnchor constraintEqualToConstant:270].active=YES;
    [stack addArrangedSubview:[self label:@"Enlace mDNS (QR principal)" size:11]];
    self.mdns=[NSTextField new];self.mdns.editable=NO;self.mdns.selectable=YES;
    [stack addArrangedSubview:self.mdns];[self.mdns.widthAnchor constraintEqualToAnchor:stack.widthAnchor].active=YES;
    [stack addArrangedSubview:[self label:@"Enlace por IP (alternativo)" size:11]];
    self.ip=[NSTextField new];self.ip.editable=NO;self.ip.selectable=YES;
    [stack addArrangedSubview:self.ip];[self.ip.widthAnchor constraintEqualToAnchor:stack.widthAnchor].active=YES;
    self.toggle=[NSButton buttonWithTitle:@"Iniciar Tally" target:self action:@selector(toggle:)];
    self.sendLinkButton=[NSButton buttonWithTitle:@"Copiar enlace principal" target:self action:@selector(handleCopy:)];
    self.switchQR=[NSButton buttonWithTitle:@"Mostrar QR por IP" target:self action:@selector(alternate:)];
    NSStackView *buttons=[NSStackView stackViewWithViews:@[self.toggle,self.sendLinkButton,self.switchQR]];
    buttons.orientation=NSUserInterfaceLayoutOrientationHorizontal;[stack addArrangedSubview:buttons];
    NSButton *pin=[NSButton checkboxWithTitle:@"Siempre encima" target:self action:@selector(pin:)];
    self.rotateKey=[NSButton buttonWithTitle:@"Renovar clave" target:self action:@selector(rotate:)];
    self.rotateKey.controlSize=NSControlSizeSmall;
    pin.state=NSControlStateValueOn;
    NSStackView *settings=[NSStackView stackViewWithViews:@[pin,self.rotateKey]];
    settings.orientation=NSUserInterfaceLayoutOrientationHorizontal;
    [stack addArrangedSubview:settings];
    __weak TallyPanel *weakSelf=self;
    self.health=[NSTimer scheduledTimerWithTimeInterval:.5 repeats:YES block:^(__unused NSTimer *timer){
        TallyPanel *owner=weakSelf;
        if(owner.online){BOOL active=tally_unix_active();if(!active||tally_health()!=owner.lastHealth||tally_key_changed())[owner refresh];}
    }];
    [panel center];return panel;
}
@end

static TallyPanel *panel;
void tally_ui_show(void){
    @autoreleasepool {
        if(!panel){panel=[TallyPanel new];panel.window=[panel makeWindow];}
        [panel refresh];[panel.window makeKeyAndOrderFront:nil];
    }
}
void tally_ui_close(void){
    @autoreleasepool { if(panel){[panel.health invalidate];[panel.rebind invalidate];[panel.window orderOut:nil];[panel.window close];panel=nil;} }
}
