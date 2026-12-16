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




//bluetooth 
// NimBLE calls these methods when something happens on the Bluetooth link.
// They run on NimBLE's own task (on CPU core 0), not on loop()'s task (core 1),
// so they stay short: print a line and return.
class PhoneCallbacks : public NimBLEServerCallbacks {
public:
    // A phone just connected to us.
    //   server:   our NimBLE server (not needed here)
    //   connInfo: facts about this connection (the phone's address, ...)
    void onConnect(NimBLEServer* server, NimBLEConnInfo& connInfo) override {
        Serial.printf("Connected to %s\n", connInfo.getAddress().toString().c_str());
        NimBLEDevice::startSecurity(connInfo.getConnHandle());
    }
        // Runs after every encryption attempt: the first pairing, and every time a
    // bonded phone comes back and the link is encrypted with the saved keys.
    //   connInfo: this connection; now it also says whether it's encrypted and bonded
    void onAuthenticationComplete(NimBLEConnInfo& connInfo) override {
        if (connInfo.isEncrypted()) {
            Serial.printf("Paired! encrypted=yes bonded=%s, phone's identity address %s\n",
                          connInfo.isBonded() ? "yes" : "no",
                          connInfo.getIdAddress().toString().c_str());
        } else {
            Serial.println("Pairing failed.");
        }
    }


    // The connection ended.
    //   reason: why. NimBLE adds 0x200 to the Bluetooth error code:
    //           0x213 = the phone hung up on purpose, 0x208 = signal lost.
    void onDisconnect(NimBLEServer* server, NimBLEConnInfo& connInfo, int reason) override {
        Serial.printf("Disconnected (reason 0x%03X). Advertising again.\n", reason);
    }
};

// The one PhoneCallbacks object. It lives for the whole program, so NimBLE
// can safely keep a pointer to it.
static PhoneCallbacks phoneCallbacks;


//builds advertisement and starts sending it 

static bool startAdvertising(NimBLEServer* server){
    NimBLEAdvertising* advertising = server -> getAdvertising();

    //main packet 
    NimBLEAdvertisementData advData;
    advData.setFlags(ADV_FLAGS);

    uint8_t solicitField[18];
    solicitField[0] = 17;
    solicitField[1] = AD_TYPE_SOLICIT_128;
    memcpy(&solicitField[2], AMS_SERVICE_UUID.getValue(), 16);
    advData.addData(solicitField, sizeof(solicitField));

    //scan response: sent only when a scanning phone asks for more. 
    NimBLEAdvertisementData scanData;
    scanData.setName(DEVICE_NAME);


    //print the main packet's bytes 
    std::vector<uint8_t> payload = advData.getPayload();
    Serial.printf("Advertisement, %u of 31 bytes:", (unsigned)payload.size());

    for(uint8_t b : payload){
        Serial.printf(" %02X", b);
    }
    Serial.println();
    advertising->enableScanResponse(true);
    advertising->setAdvertisementData(advData);
    advertising->setScanResponseData(scanData);
    return advertising->start();
}

//start bluetooth and begin advertising 

void setupPhoneLink() { 
    if(!NimBLEDevice::init(DEVICE_NAME)){
        Serial.println("Bluetooth did not connect!");
        return;
    }

    // How we pair: bonding on (save the keys), no MITM protection (that needs a
    // passkey, so a screen or keypad), LE Secure Connections on.
    NimBLEDevice::setSecurityAuth(true, false, true);
    // We can't show or type a passkey (yet), so iOS will use "Just Works" pairing.
    NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);


    NimBLEServer* server = NimBLEDevice::createServer();
    server -> setCallbacks(&phoneCallbacks, false);
    server -> advertiseOnDisconnect(true);

    if(startAdvertising(server)){
        Serial.printf("Advertising as \"%s\", address %s\n", DEVICE_NAME, NimBLEDevice::getAddress().toString().c_str());
    } else {
        Serial.println("Could not start adversiting for some werid reason");
    }
    Serial.printf("Saved pairings: %d\n", NimBLEDevice::getNumBonds());
    Serial.println("Type C (capital) in the monitor to clear saved pairings.");


}


// Deletes every saved pairing (bond) and prints how many are left.
void clearPhonePairings() {
    if (NimBLEDevice::deleteAllBonds()) {
        Serial.println("Cleared all saved pairings.");
    } else {
        Serial.println("Couldn't clear the saved pairings.");
    }
    Serial.printf("Saved pairings: %d\n", NimBLEDevice::getNumBonds());
    Serial.println("Now forget it on the iPhone too: Settings > Bluetooth > (i) > Forget This Device.");
}