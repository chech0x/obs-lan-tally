#include "tally-unix.h"
#include <obs-frontend-api.h>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDialog>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QVBoxLayout>
#include <QTimer>
#include <array>

namespace {
constexpr auto tally_style = "QDialog { background:#151934; color:#f7f8ff; }"
    "QLabel,QCheckBox { color:#f7f8ff; }"
    "QPushButton { background:#2d3558; color:#f7f8ff; border:1px solid #576082; padding:7px; border-radius:5px; }"
    "QPushButton:disabled { color:#aab0c7; } QLineEdit { background:#232742; color:#f7f8ff; padding:6px; }";
class Panel final : public QDialog {
public:
    explicit Panel(QWidget *owner):QDialog(owner,Qt::Window|Qt::WindowStaysOnTopHint){
        setWindowTitle(QStringLiteral("OBS Tally LAN"));
        setStyleSheet(QLatin1String(tally_style));
        setMinimumWidth(445);
        auto *layout=new QVBoxLayout(this);layout->setContentsMargins(18,14,18,14);
        auto *heading=new QLabel(QStringLiteral("Panel de Tally local"),this);
        heading->setStyleSheet(QStringLiteral("font-size:22px;"));
        status=new QLabel(this);layout->addWidget(heading);layout->addWidget(status);
        qr=new QLabel(this);qr->setFixedSize(250,250);qr->setAlignment(Qt::AlignCenter);
        layout->addWidget(qr,0,Qt::AlignHCenter);
        layout->addWidget(new QLabel(QStringLiteral("Enlace mDNS (QR principal)"),this));mdns=new QLineEdit(this);mdns->setReadOnly(true);
        layout->addWidget(mdns);
        layout->addWidget(new QLabel(QStringLiteral("Enlace por IP (alternativo)"),this));ip=new QLineEdit(this);ip->setReadOnly(true);
        layout->addWidget(ip);
        copy=new QPushButton(QStringLiteral("Copiar enlace principal"),this);
        switchQr=new QPushButton(QStringLiteral("Mostrar QR por IP"),this);
        toggle=new QPushButton(this);
        layout->addWidget(toggle);layout->addWidget(copy);layout->addWidget(switchQr);
        auto *pin=new QCheckBox(QStringLiteral("Siempre encima"),this);pin->setChecked(true);layout->addWidget(pin);
        connect(toggle,&QPushButton::clicked,this,[this] {
            if(tally_unix_active()) { tally_unix_stop();fallback=false;refresh();return; }
            int result=tally_unix_start(false);
            if(result==-3){
                const auto reply=QMessageBox::question(this,QStringLiteral("Puerto ocupado"),
                    QStringLiteral("El puerto 8773 está ocupado. ¿Iniciar este Tally en otro puerto sin detener nada?"),
                    QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Cancel);
                if(reply!=QMessageBox::Yes)return;
                result=tally_unix_start(true);
            }
            fallback=false;
            refresh();
            if(result<0)status->setText(result==-1?QStringLiteral("No hay una dirección LAN disponible."):QStringLiteral("No se pudo abrir Tally."));
        });
        connect(copy,&QPushButton::clicked,this,[this]{
            QApplication::clipboard()->setText(mdns->text().isEmpty()?ip->text():mdns->text());
        });
        connect(switchQr,&QPushButton::clicked,this,[this]{fallback=!fallback;refresh();});
        connect(pin,&QCheckBox::toggled,this,[this](bool value){setWindowFlag(Qt::WindowStaysOnTopHint,value);show();});
        auto *health=new QTimer(this);health->setInterval(500);
        connect(health,&QTimer::timeout,this,[this]{if(online){const bool active=tally_unix_active();const int health=tally_health();if(!active||health!=lastHealth)refresh();}});
        health->start();refresh();
    }
    void refresh(){
        const bool on=tally_unix_active();online=on;lastHealth=tally_health();
        status->setText(on?(lastHealth==2?QStringLiteral("Recuperando la conexión sin cambiar el enlace…"):QStringLiteral("En línea. Escanea desde la misma Wi-Fi.")):tally_health()<0?QStringLiteral("Se detuvo el servicio. Pulsa Iniciar Tally."):QStringLiteral("Detenido"));
        status->setStyleSheet(on?QStringLiteral("color:#9cf1bf;"):QStringLiteral("color:#ffafae;"));
        toggle->setText(on?QStringLiteral("Detener Tally"):QStringLiteral("Iniciar Tally"));
        auto get=[on](bool alt) {std::array<uint8_t,256> out{};return on&&tally_url(alt,out.data(),out.size())?QString::fromUtf8(reinterpret_cast<char *>(out.data())):QString{};};
        mdns->setText(get(true));ip->setText(get(false));
        copy->setEnabled(on);
        switchQr->setEnabled(on&&!mdns->text().isEmpty());
        switchQr->setText(fallback?QStringLiteral("Mostrar QR mDNS"):QStringLiteral("Mostrar QR por IP"));
        qr->clear();if(!on)return;
        std::array<uint8_t,4096> pixels{};
        const auto side=tally_qr(!fallback&&!mdns->text().isEmpty(),pixels.data(),pixels.size());
        if(!side||side>64)return;
        const int length=static_cast<int>(side)+8;
        QImage image(length,length,QImage::Format_RGB32);
        image.fill(Qt::white);
        for(size_t y=0;y<side;y++)for(size_t x=0;x<side;x++)if(pixels[y*side+x])image.setPixelColor(static_cast<int>(x)+4,static_cast<int>(y)+4,Qt::black);
        const int scale=250/length;
        qr->setPixmap(QPixmap::fromImage(image.scaled(scale*length,scale*length,Qt::KeepAspectRatio,Qt::FastTransformation)));
    }
private:
    QLabel *status{},*qr{};
    QLineEdit *mdns{},*ip{};
    QPushButton *toggle{},*copy{},*switchQr{};
    bool fallback{},online{};
    int lastHealth{};
};
QPointer<Panel> panel;
}
extern "C" void tally_ui_show(void) {
    if(!panel)panel=new Panel(static_cast<QWidget *>(obs_frontend_get_main_window()));
    panel->refresh();panel->show();panel->raise();panel->activateWindow();
}
extern "C" void tally_ui_close(void) {
    if(panel){delete panel.data();panel=nullptr;}
}
