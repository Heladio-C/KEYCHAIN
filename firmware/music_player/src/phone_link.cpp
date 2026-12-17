// phone_link.cpp -- the keychain's Bluetooth link to the iPhone.
// What other files may use is listed in phone_link.h.

#include "phone_link.h"

#include <Arduino.h>
#include <NimBLEDevice.h>

//bluetooth settings (only this file can see them, because of static)

static const char* DEVICE_NAME = "Keychain Buddy 2";


//ams (apple media servcie)
static NimBLEUUID AMS_SERVICE_UUID("89D3502B-0F36-433A-8EF4-C502AD55F8DC");


//ams characteristic we use 
static NimBLEUUID AMS_ENTITY_UPDATE_UUID("2F7CABCE-808D-411F-9A0C-BB92BA96C102");


//entity IDS which part of the phones music player an update is about
static const uint8_t ENTITY_PLAYER = 0;
static const uint8_t ENTITY_TRACK = 2;

//attribute IDs of the player entity
static const uint8_t PLAYER_NAME = 0; //app name
static const uint8_t PLAYER_PLAYBACK_INFO = 1; // state rate elapsed

//attributes IDs for the Track Entity
static const uint8_t TRACK_ARTIST = 0;
static const uint8_t TRACK_ALBUM = 1;
static const uint8_t TRACK_TITLE = 2;
static const uint8_t TRACK_DURATION = 3;


//advertisement each fied in the packet is length type data 
static const uint8_t ADV_FLAGS = 0x06;            // 0x02 discoverable + 0x04 BLE only (no classic Bluetooth)
static const uint8_t AD_TYPE_SOLICIT_128 = 0x15;


//volatile = read always never a copy kept in register
static volatile bool amsSetupNeeded = false;
static volatile uint16_t phoneConnHandle = BLE_HS_CONN_HANDLE_NONE;

//song info 

static NowPlaying nowPlaying;
static portMUX_TYPE nowPlayingLock = portMUX_INITIALIZER_UNLOCKED;

//empty the song infor 
static void clearNowPlaying() {
    uint32_t nowMs = millis();
    portENTER_CRITICAL(&nowPlayingLock);
    uint32_t version = nowPlaying.version;
    nowPlaying = NowPlaying{};
    nowPlaying.version = version + 1;
    nowPlaying.lastChangeMs = nowMs;
    portEXIT_CRITICAL(&nowPlayingLock);
}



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
        if (!connInfo.isEncrypted()) {
            NimBLEDevice::startSecurity(connInfo.getConnHandle());
        }
    }
        // Runs after every encryption attempt: the first pairing, and every time a
    // bonded phone comes back and the link is encrypted with the saved keys.
    //   connInfo: this connection; now it also says whether it's encrypted and bonded
    void onAuthenticationComplete(NimBLEConnInfo& connInfo) override {
        if (connInfo.isEncrypted()) {
            Serial.printf("Paired! encrypted=yes bonded=%s, phone's identity address %s\n",
                          connInfo.isBonded() ? "yes" : "no",
                          connInfo.getIdAddress().toString().c_str());
            phoneConnHandle = connInfo.getConnHandle();
            amsSetupNeeded = true;
        } else {
            Serial.println("Pairing failed.");
        }
    }

    //phone and board agree on new largest packet size

    void onMTUChange(uint16_t MTU, NimBLEConnInfo& connInfo) override {
        Serial.printf("MTU is now %u bytes\n", (unsigned)MTU);
    }


    // The connection ended.
    //   reason: why. NimBLE adds 0x200 to the Bluetooth error code:
    //           0x213 = the phone hung up on purpose, 0x208 = signal lost.
    void onDisconnect(NimBLEServer* server, NimBLEConnInfo& connInfo, int reason) override {
        amsSetupNeeded = false;
        phoneConnHandle = BLE_HS_CONN_HANDLE_NONE;
        clearNowPlaying();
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

//AMS (apple media service)

static void copyUtf8(char* dest, size_t destSize, const char* text, size_t length){
    if(length > destSize - 1){
        length = destSize - 1;

        while(length > 0 && (static_cast<uint8_t>(text[length]) & 0xC0) == 0x80){
            length--;
        }
    }
    memcpy(dest, text, length);
    dest[length] = '\0';
}

//splits playback infor 
static void parsePlaybackInfo(const char* text, PlaybackState& state, float& rate, float& elapsedSec){
    state = PlaybackState::Unknown;
    rate = 0.0f;
    elapsedSec = 0.0f;

    char* end = nullptr;
    long stateNumber = strtol(text, &end, 10);
    if(end == text || *end != ','){
        return;
    }
    float newRate = strtof(end + 1, &end);
    if(*end != ','){
        return;
    }
    float newElapsed = strtof(end + 1, &end);

    if(stateNumber >= 0 && stateNumber <= 3){
        state = static_cast<PlaybackState>(stateNumber);
    }

    rate = newRate;
    elapsedSec = newElapsed;
}

//only call while holding nowPlayingLock


static bool replaceText(char* field, const char* newText){
    if(strcmp(field, newText) == 0){
        return false;
    }

    strcpy(field, newText);
    return true;
}

//run of NimBLE's task each time the iphone sends a AMS update
static void onAmsUpdate(NimBLERemoteCharacteristic* characteristic, uint8_t* data, size_t length, bool isNotify){
    if(length < 3) {
        return;
    }

    uint32_t nowMs = millis();
    uint8_t entity = data[0];
    uint8_t attribute = data[1];

    //outside of lock, copy the text and turn numbers into numbers 
    char text[NOW_PLAYING_TEXT_SIZE];
    copyUtf8(text, sizeof(text), reinterpret_cast<const char*>(data + 3), length - 3);

    bool isPlaybackInfo = (entity == ENTITY_PLAYER && attribute == PLAYER_PLAYBACK_INFO);
    bool isDuration     = (entity == ENTITY_TRACK && attribute == TRACK_DURATION);
    PlaybackState state = PlaybackState::Unknown;
    float rate = 0.0f;
    float elapsedSec = 0.0f;
    float durationSec = 0.0f;
    if (isPlaybackInfo) {
        parsePlaybackInfo(text, state, rate, elapsedSec);
    } else if (isDuration) {
        durationSec = strtof(text, nullptr);
    }

    // 2) Inside the lock: compare with what we have, store it, count real changes.
    bool changed = false;
    portENTER_CRITICAL(&nowPlayingLock);
    if (isPlaybackInfo) {
        // Repeats while playing only move the elapsed time: store it, but that alone isn't a change.
        changed = (state != nowPlaying.state || rate != nowPlaying.rate);
        nowPlaying.state             = state;
        nowPlaying.rate              = rate;
        nowPlaying.elapsedSec        = elapsedSec;
        nowPlaying.elapsedReceivedMs = nowMs;
    } else if (isDuration) {
        changed = (durationSec != nowPlaying.durationSec);
        nowPlaying.durationSec = durationSec;
    } else if (entity == ENTITY_PLAYER && attribute == PLAYER_NAME) {
        changed = replaceText(nowPlaying.app, text);
    } else if (entity == ENTITY_TRACK && attribute == TRACK_TITLE) {
        changed = replaceText(nowPlaying.title, text);
    } else if (entity == ENTITY_TRACK && attribute == TRACK_ARTIST) {
        changed = replaceText(nowPlaying.artist, text);
    } else if (entity == ENTITY_TRACK && attribute == TRACK_ALBUM) {
        changed = replaceText(nowPlaying.album, text);
    }
    if (changed) {
        nowPlaying.version++;
        nowPlaying.lastChangeMs = nowMs;
    }
    portEXIT_CRITICAL(&nowPlayingLock);
    
}

//setting up AMS 
//finds ams on the iphone, turns on it's update
//sends a request waits for phone's answer, 

static bool setupAms(uint16_t connHandle){
    NimBLEServer* server = NimBLEDevice::getServer();
    NimBLEClient* client = server -> getClient(connHandle);
    if(client == nullptr){
        Serial.println("AMS: no client for connection");
        return false;
    }
    Serial.printf("AMS: looking for AMS (MTU %u)...\n", (unsigned)client -> getMTU());
    NimBLERemoteService* ams = client->getService(AMS_SERVICE_UUID);
    if (ams == nullptr) {
        Serial.println("AMS: service not found.");
        return false;
    }

    NimBLERemoteCharacteristic* entityUpdate = ams->getCharacteristic(AMS_ENTITY_UPDATE_UUID);
    if (entityUpdate == nullptr) {
        Serial.println("AMS: Entity Update characteristic not found.");
        return false;
    }

    // 1) Turn on notifications and name the function that handles them.
    if (!entityUpdate->subscribe(true, onAmsUpdate)) {
        Serial.println("AMS: couldn't subscribe.");
        return false;
    }

    // 2) Say what we want: one entity per write, [entity ID, attribute IDs...].
    const uint8_t playerRequest[] = {ENTITY_PLAYER, PLAYER_NAME, PLAYER_PLAYBACK_INFO};
    const uint8_t trackRequest[]  = {ENTITY_TRACK, TRACK_ARTIST, TRACK_ALBUM, TRACK_TITLE, TRACK_DURATION};
    if (!entityUpdate->writeValue(playerRequest, sizeof(playerRequest), true) ||
        !entityUpdate->writeValue(trackRequest, sizeof(trackRequest), true)) {
        Serial.println("AMS: couldn't register for updates.");
        return false;
    }

    Serial.println("AMS: subscribed. Play something on the iPhone.");
    return true;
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



// Does the Bluetooth work that waits on the iPhone. Called from loop().
void updatePhoneLink() {
    if (!amsSetupNeeded) {
        return;                 // nothing to do (almost every time round)
    }
    amsSetupNeeded = false;     // clear first: a new request during setup then isn't lost
    uint16_t connHandle = phoneConnHandle;    // read the volatile once, use the copy
    setupAms(connHandle);
}

// Returns a copy of the song info, taken under the lock so it's never half-updated.
NowPlaying getNowPlaying() {
    portENTER_CRITICAL(&nowPlayingLock);
    NowPlaying copy = nowPlaying;
    portEXIT_CRITICAL(&nowPlayingLock);
    return copy;
}

// Returns a short name for a playback state, for printing.
const char* playbackStateName(PlaybackState state) {
    switch (state) {
        case PlaybackState::Paused:         return "paused";
        case PlaybackState::Playing:        return "playing";
        case PlaybackState::Rewinding:      return "rewinding";
        case PlaybackState::FastForwarding: return "fast-forwarding";
        case PlaybackState::Unknown:        break;
    }
    return "unknown";
}
