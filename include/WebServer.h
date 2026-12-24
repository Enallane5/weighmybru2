#ifndef WEBSERVER_H
#define WEBSERVER_H

class Brew;
#include "Scale.h"
#include "FlowRate.h"
#include "BluetoothScale.h"
#include "Display.h"
#include "BatteryMonitor.h"
#include "SmbComms.h"
#include "PowerManager.h"

extern float calibrationFactor;

void setupWebServer(Scale &scale, FlowRate &flowRate, BluetoothScale &bluetoothScale, Display &display, BatteryMonitor &battery, SmbComms &smb, PowerManager &powerManager, Brew &brew);
void startWebServer();
void stopWebServer();

#endif
