// phone_link.cpp -- the keychain's Bluetooth link to the iPhone.
// What other files may use is listed in phone_link.h.

#include "phone_link.h"

#include <Arduino.h>
#include <NimBLEDevice.h>

//bluetooth settings (only this file can see them, because of static)

static const char* DEVICE_NAME = "Keychain Buddy 2";


//ams (apple media servcie)
static NimBLEUUID AMS_SERVICE_UUID("89D3502B-0F36-433A-8EF4-C502AD55F8DC");

//advertisement each fied in the packet is length type data 
static const uint8_t ADV_FLAGS = 0x06;            // 0x02 discoverable + 0x04 BLE only (no classic Bluetooth)
static const uint8_t AD_TYPE_SOLICIT_128 = 0x15;