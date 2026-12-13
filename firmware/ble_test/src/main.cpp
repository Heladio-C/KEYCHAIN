#include <Arduino.h>
#include <NimBLEDevice.h>


//settings
static const char* DEVICE_NAME = "Keychain Buddy";

//apple media service (AMS) on the iphone. 
static NimBLEUUID AMS_SERVICE_UUID("89D3502B-0F36-433A-8EF4-C502AD55F8DC");

const int LED_PIN = LED_BUILTIN;

//shared state
volatile bool phoneConnected = false;
volatile bool phonePaired = false;

//reacting to bluetooth events

class ServerCallbacks : public NimBLEServerCallbacks {
  public:
    void onConnect(NimBLEServer* server, NimBLEConnInfo& connInfo){
      
    }
};