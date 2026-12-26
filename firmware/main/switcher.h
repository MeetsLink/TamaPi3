#pragma once
#include "tamago_figures.h"
extern "C" {
#include "module_loader.h"
#include "session.h"
}
namespace switcher {
void begin(TamagoFigures &figures);
bool serviceBluetooth();
char *remoteSettings(const char *json);
void serviceSettings(TpSession *session);
void catalog(const TpPackage *packages, int count, int selected);
void show(int index, TpSession *session, bool animate);
void status(const char *message);
void receiving(bool active, bool saves=false, bool upgrade=false);
bool upgradeVisible();
void receiveProgress(int percent);
void hide(TpSession *game,int opened=-1);
bool controlsTakeKeys(uint8_t raw);
bool allowStandby();
void standby(bool enabled);
void figureCatalog(const TamagoFigures &figures);
bool takeFigure(unsigned &id);
void figureResult(unsigned inserted, unsigned pending, bool ok);
void figureState(unsigned inserted, unsigned pending);
bool figuresOpen();
bool controlsOpen();
bool gameFrameDue(int64_t now,int64_t last);
void presentGame(TpSession *session,bool force);
bool wantsMenu();
bool claim(int &index, unsigned &ticket);
void loaded(int index, unsigned ticket, TpSession *session, const char *error, const uint16_t *boot);
bool takeGame(int &index);
void invalidate(const char *identity);
void diagnostic(const char *command, bool allowInput);
void batteryReport(bool history);
}
