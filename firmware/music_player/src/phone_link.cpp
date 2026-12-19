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
static NimBLEUUID AMS_REMOTE_COMMAND_UUID("9B3C81D8-57B1-4A8A-B8DF-0E56F7CA51C2");
static NimBLEUUID AMS_ENTITY_ATTRIBUTE_UUID("C6B2F38C-23AB-46D8-A6AB-A3A870BBD5D7");  // lesson 1.5 step 5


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

//lesson 1.5 step 5: 3rd byte of an update & it's flags bit 0 = phone cut the value 
static const uint8_t ENTITY_UPDATE_FLAG_TRUNCATED = 0x01;

//text values that can arrive cut short, values place in this table is it's bit in 
//truncatedfields 
struct TextField {
    uint8_t entity;
    uint8_t attribute;
    const char* name;
};

static const TextField TEXT_FIELDS[] = {
    {ENTITY_TRACK,  TRACK_TITLE,  "title"},
    {ENTITY_TRACK,  TRACK_ARTIST, "artist"},
    {ENTITY_TRACK,  TRACK_ALBUM,  "album"},
    {ENTITY_PLAYER, PLAYER_NAME,  "app name"},
};

static const uint8_t TEXT_FIELD_COUNT = sizeof(TEXT_FIELDS) / sizeof(TEXT_FIELDS[0]);
static const uint16_t FETCH_MIN_MTU = NOW_PLAYING_TEXT_SIZE + 1;


//advertisement each fied in the packet is length type data 
static const uint8_t ADV_FLAGS = 0x06;            // 0x02 discoverable + 0x04 BLE only (no classic Bluetooth)
static const uint8_t AD_TYPE_SOLICIT_128 = 0x15;


//volatile = read always never a copy kept in register
static volatile bool amsSetupNeeded = false;
static volatile uint16_t phoneConnHandle = BLE_HS_CONN_HANDLE_NONE;

//song info 

static NowPlaying nowPlaying;
static portMUX_TYPE nowPlayingLock = portMUX_INITIALIZER_UNLOCKED;

//lesson 1.5 step 5: text values that arrived cut short, waiting for loop() to fetch
static uint8_t truncatedFields = 0;
static NimBLERemoteCharacteristic* entityAttributeChar = nullptr;
static bool fetchWaitNoticePrinted = false;


//lesson 1.5 step 4: a playback infor whose elapsed is this far 

static const float POSITION_JUMP_SEC = 1.0f;
static void clearNowPlaying() {
    uint32_t nowMs = millis();
    portENTER_CRITICAL(&nowPlayingLock);
    uint32_t version = nowPlaying.version;
    uint32_t playbackInfoCount = nowPlaying.playbackInfoCount;
    uint32_t positionJumps = nowPlaying.positionJumps;
    nowPlaying = NowPlaying{};
    nowPlaying.version = version + 1;
    nowPlaying.playbackInfoCount = playbackInfoCount;
    nowPlaying.positionJumps = positionJumps;
    nowPlaying.lastChangeMs = nowMs;
    truncatedFields = 0;
    portEXIT_CRITICAL(&nowPlayingLock);
}

//remote commands 1.4 lesson

static uint32_t supportedCommandMask = 0;
static uint32_t supportedCommandsVersion = 0;
static portMUX_TYPE supportedCommandsLock = portMUX_INITIALIZER_UNLOCKED;

//the bit for 1 command ID in supportedCommandMask
static uint32_t commandBit(uint8_t id){
    return 1UL << id;
}

//copies the mask and it's version together, so they always match 
static void readSupportedCommands(uint32_t& mask, uint32_t& version){
    portENTER_CRITICAL(&supportedCommandsLock);
    mask = supportedCommandMask;
    version = supportedCommandsVersion;
    portEXIT_CRITICAL(&supportedCommandsLock);
}

//empties the list 
static void clearSupportedCommands() {
    portENTER_CRITICAL(&supportedCommandsLock);
    supportedCommandMask = 0;
    supportedCommandsVersion++;
    portEXIT_CRITICAL(&supportedCommandsLock);
}

//remote command characteristic 
static NimBLERemoteCharacteristic* remoteCommandChar = nullptr;

//set by ondisconnect
static volatile bool remoteCommandDropNeeded = false;


//lesson 1.5: reconnect timing
// millis() when advertising last started. Set in setupPhoneLink(), and in
// onDisconnect(), because NimBLE restarts advertising right after onDisconnect() returns.
// Written and read on both tasks, so volatile.
static volatile uint32_t advertisingSinceMs = 0;

// Returns a short explanation of a disconnect reason, for printing.
//   reason: onDisconnect()'s reason, 0x200 + the Bluetooth error code
static const char* disconnectReasonName(int reason) {
    switch (reason) {
        case 0x208: return "signal lost (supervision timeout)";
        case 0x213: return "the phone hung up";
        case 0x216: return "the board hung up";
        case 0x222: return "the phone stopped answering (link-layer timeout)";
        case 0x23E: return "the connection never got going";
    }
    return "other";
}

//lesson 1.5 step 2: lost pairing keys 

//phone that connects and leaves before link is encrypted
static const uint8_t LOST_KEYS_STREAK = 3;

//connections ina  row that end unencrypted
static uint8_t unencryptedStreak = 0;

//set by onDisconnect when the streak reaches LOST_KEYS_STREAK
static volatile bool lostKeysHelpNeeded = false;

//lesson 1.5 step 3: retry a failed AMS setup

// How many times setupAms() may run for one connection: the first try + up to 2 retries.
static const uint8_t AMS_SETUP_MAX_ATTEMPTS = 3;

// Pause between a failed attempt and the next one.
static const uint32_t AMS_RETRY_PAUSE_MS = 1000;

// One run of setup attempts for one connection. loop()'s task only, so no volatile.
struct AmsSetupRun {
    uint16_t connHandle;         // the connection these attempts are for
    uint8_t attemptsMade;        // attempts so far in this run
    bool retryPending;           // true = the next attempt waits for the pause to end
    uint32_t lastFailMs;         // millis() when the last attempt failed
    uint8_t forcedFailuresLeft;  // test only (F, A): attempts still to fail on purpose
};

static AmsSetupRun amsRun = {BLE_HS_CONN_HANDLE_NONE, 0, false, 0, 0};

// Set by onDisconnect: a retry still waiting was for that connection, so it must not run.
static volatile bool amsRetryCancelNeeded = false;

// The server's one NimBLEClient. getClient() makes it once and returns the same object
// every time after; only deleteClient() would free it, and we never call that.
// loop()'s task only.
static NimBLEClient* amsClient = nullptr;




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
        uint32_t waitedMs = millis() - advertisingSinceMs;
                Serial.printf("Connected to %s (identity %s), %lu ms after advertising started\n",
                      connInfo.getAddress().toString().c_str(),
                      connInfo.getIdAddress().toString().c_str(), (unsigned long)waitedMs);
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
            unencryptedStreak = 0;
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
        advertisingSinceMs = millis();      // NimBLE restarts advertising right after this returns
        amsSetupNeeded = false;
        phoneConnHandle = BLE_HS_CONN_HANDLE_NONE;
        clearNowPlaying();
        clearSupportedCommands();
        remoteCommandDropNeeded = true;
        amsRetryCancelNeeded = true;
        bool wasEncrypted = connInfo.isEncrypted();
        Serial.printf("Disconnected (reason 0x%03X: %s)%s. Advertising again.\n",
                      reason, disconnectReasonName(reason), wasEncrypted ? "" : ", never encrypted");
        if (!wasEncrypted) {
            if (unencryptedStreak < 255) {
                unencryptedStreak++;
            }
            if (unencryptedStreak == LOST_KEYS_STREAK) {
                lostKeysHelpNeeded = true;
            }
        }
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

//lesson 1.5 step 4: where the song is now, phone sends only elapsed only now and then so we move it forward ourselves
//position = elapsed + rate x (seconds since playbackinfo arrived)

float currentPositionSec(const NowPlaying& np, uint32_t nowMs){
    float rate = np.rate;
    if(np.state == PlaybackState::Paused){
        rate = 0.0f;
    }
    uint32_t ageMs = nowMs - np.elapsedReceivedMs;
    float positionSec = np.elapsedSec + rate * (static_cast<float>(ageMs) * 0.001f);

    if(positionSec < 0.0f){
        positionSec = 0.0f; // rewound past the start
    }

    if(np.durationSec > 0.0f && positionSec > np.durationSec){
        positionSec = np.durationSec;
    }

    return positionSec;
}




//only call while holding nowPlayingLock
static bool replaceText(char* field, const char* newText){
    if(strcmp(field, newText) == 0){
        return false;
    }

    strcpy(field, newText);
    return true;
}


//lesson 1.5 step 5: which TEXT_FIELDS entry an update is about 
//returns it's index or -1 if it isn't a text value 
static int findTextField(uint8_t entity, uint8_t attribute){
    for(uint8_t i = 0; i < TEXT_FIELD_COUNT; i++){
        if(TEXT_FIELDS[i].entity == entity && TEXT_FIELDS[i].attribute == attribute){
            return i;
        }
    }
    return -1;
}

//lesson 1.5 step 5: the nowPlaying buffer that holds TEXT_FIELDS[index]
static char* textFieldBuffer(NowPlaying& np, int index){
    uint8_t entity = TEXT_FIELDS[index].entity;
    uint8_t attribute = TEXT_FIELDS[index].attribute;
    if(entity == ENTITY_TRACK && attribute == TRACK_TITLE) return np.title;
    if(entity == ENTITY_TRACK && attribute == TRACK_ARTIST) return np.artist;
    if(entity == ENTITY_TRACK && attribute == TRACK_ALBUM) return np.album;
    return np.app;
}



//run of NimBLE's task each time the iphone sends a AMS update
static void onAmsUpdate(NimBLERemoteCharacteristic* characteristic, uint8_t* data, size_t length, bool isNotify){
    if(length < 3) {
        return;
    }

    uint32_t nowMs = millis();
    uint8_t entity = data[0];
    uint8_t attribute = data[1];
    bool truncated = (data[2] & ENTITY_UPDATE_FLAG_TRUNCATED) != 0;
    int textIndex = findTextField(entity, attribute);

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
        nowPlaying.playbackInfoCount++;
        nowPlaying.hadPrediction = (nowPlaying.state != PlaybackState::Unknown);
        if(nowPlaying.hadPrediction){
            nowPlaying.predictedSec = currentPositionSec(nowPlaying, nowMs);
            if(fabsf(elapsedSec - nowPlaying.predictedSec) >= POSITION_JUMP_SEC){
                nowPlaying.positionJumps++;
            }
        }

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

    //lesson 1.5 step 5:remember which text values are cut short right now 
    if(textIndex >= 0){
        uint8_t bit = static_cast<uint8_t>(1u << textIndex);
        if(truncated){
            truncatedFields |= bit;
        } else {
            truncatedFields &= static_cast<uint8_t>(~bit);
        }
    }
    if (changed) {
        nowPlaying.version++;
        nowPlaying.lastChangeMs = nowMs;
    }
    portEXIT_CRITICAL(&nowPlayingLock);
    
}



//runs on NimBLE's task each time the phone sends the list of commands 
//1 byte per command id 

static void onRemoteCommandList(NimBLERemoteCharacteristic* characteristic, uint8_t* data, size_t length, bool isNotify){
    uint32_t mask = 0;
    for(size_t i = 0; i < length; i++){
        if(data[i] < 32){
            mask |= commandBit(data[i]);
        }
    }
    portENTER_CRITICAL(&supportedCommandsLock);
    supportedCommandMask = mask;
    supportedCommandsVersion++;
    portEXIT_CRITICAL(&supportedCommandsLock);
}

//finds remote command, print which kind of wrtie the phone allows on it 

static bool setupRemoteCommand(NimBLERemoteService* ams){
    NimBLERemoteCharacteristic* remoteCommand = ams -> getCharacteristic(AMS_REMOTE_COMMAND_UUID);
    if(remoteCommand == nullptr){
        Serial.println("AMS: Remote command characteristic not found");
        return false;
    }
    Serial.printf("AMS: Remote Command: write=%s, write without response=%s, notify=%s\n",
                  remoteCommand->canWrite() ? "yes" : "no",
                  remoteCommand->canWriteNoResponse() ? "yes" : "no",
                  remoteCommand->canNotify() ? "yes" : "no");
    if(!remoteCommand -> subscribe(true, onRemoteCommandList)){
        Serial.println("AMS: couldn't subscribe to the command list");
        return false;
    }

    remoteCommandChar = remoteCommand;
    return true;
}

//setting up AMS 
//finds ams on the iphone, turns on it's update
//sends a request waits for phone's answer, 

static bool setupAms(uint16_t connHandle, bool newConnection, bool failOnPurpose){
    remoteCommandChar = nullptr;
    entityAttributeChar = nullptr; //lesson 1.5 step 5

    NimBLEClient* client = amsClient;
    if(newConnection){
        client = NimBLEDevice::getServer() -> getClient(connHandle);
        amsClient = client;
    }
    if( client == nullptr || client -> getConnHandle() != connHandle){
        Serial.println("AMS: no client for this connection");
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

        // Test (lesson 1.5 step 3): fail here, where a real "couldn't register" would.
    if (failOnPurpose) {
        Serial.println("AMS: TEST: failing this attempt on purpose (before registering).");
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

    //remote commands if this part fails song info still works 

    if(setupRemoteCommand(ams)){
        Serial.println("AMS: remote commands ready");
    } else {
        Serial.println("AMS: remote commands off on this connection");
    }

    //lesson 1.5 step 5: entity attribute, for values the phone cut short 
    NimBLERemoteCharacteristic* entityAttribute = ams -> getCharacteristic(AMS_ENTITY_ATTRIBUTE_UUID);
    if(entityAttribute != nullptr){
        Serial.printf("AMS: Entity Attribute: read=%s, write=%s\n",
                      entityAttribute->canRead() ? "yes" : "no",
                      entityAttribute->canWrite() ? "yes" : "no");        
        entityAttributeChar = entityAttribute;
    } else{
        Serial.println("AMS: entity attribute not found ");
    }

    uint32_t sinceMs = advertisingSinceMs;  // read the older time first, then millis()
    Serial.printf("AMS: subscribed, %lu ms after advertising started. Play something on the iPhone.\n",
                  (unsigned long)(millis() - sinceMs));
    return true;
}


//lesson 1.5 step 3: retry a failed AMS setup

// Runs one attempt of amsRun. If it fails while the phone is still connected and
// attempts are left, it schedules the next one AMS_RETRY_PAUSE_MS later.
// loop()'s task only.
//   newConnection: passed on to setupAms() (true only for a new connection's first try)
static void runAmsSetupAttempt(bool newConnection) {
    amsRun.attemptsMade++;
    bool failOnPurpose = (amsRun.forcedFailuresLeft > 0);
    if (failOnPurpose) {
        amsRun.forcedFailuresLeft--;
    }

    uint32_t startMs = millis();
    bool worked = setupAms(amsRun.connHandle, newConnection, failOnPurpose);
    uint32_t tookMs = millis() - startMs;

    if (worked) {
        if (amsRun.attemptsMade > 1) {
            Serial.printf("AMS: setup worked on attempt %u (%lu ms)\n",
                          (unsigned)amsRun.attemptsMade, (unsigned long)tookMs);
        }
        return;
    }
    if (amsRetryCancelNeeded) {
        // onDisconnect already ran: the link is gone, so another try can't help.
        Serial.println("AMS: setup failed and the phone disconnected; no retry.");
        return;
    }
    if (amsRun.attemptsMade >= AMS_SETUP_MAX_ATTEMPTS) {
        Serial.printf("AMS: gave up after %u attempts. Reconnect the phone, or type F to try again.\n",
                      (unsigned)amsRun.attemptsMade);
        return;
    }
    amsRun.retryPending = true;
    amsRun.lastFailMs = millis();
    Serial.printf("AMS: attempt %u of %u failed after %lu ms, trying again in %lu ms\n",
                  (unsigned)amsRun.attemptsMade, (unsigned)AMS_SETUP_MAX_ATTEMPTS,
                  (unsigned long)tookMs, (unsigned long)AMS_RETRY_PAUSE_MS);
}


// Starts a new run of attempts and runs the first one now. Replaces any retry still waiting.
//   connHandle:     the connection to set AMS up on
//   newConnection:  true = this connection's first setup (after onAuthenticationComplete)
//   forcedFailures: test only: how many attempts fail on purpose (0 normally)
static void startAmsSetup(uint16_t connHandle, bool newConnection, uint8_t forcedFailures) {
    amsRun.connHandle = connHandle;
    amsRun.attemptsMade = 0;
    amsRun.retryPending = false;
    amsRun.lastFailMs = 0;
    amsRun.forcedFailuresLeft = forcedFailures;
    runAmsSetupAttempt(newConnection);
}

// Runs the waiting retry once its pause is over. Called from updatePhoneLink().
static void updateAmsRetry() {
    if (!amsRun.retryPending) {
        return;
    }
    uint32_t nowMs = millis();
    if (nowMs - amsRun.lastFailMs < AMS_RETRY_PAUSE_MS) {
        return;     // still pausing; loop() keeps running meanwhile
    }
    amsRun.retryPending = false;
    Serial.printf("AMS: retry, attempt %u of %u, %lu ms after the last one failed\n",
                  (unsigned)(amsRun.attemptsMade + 1), (unsigned)AMS_SETUP_MAX_ATTEMPTS,
                  (unsigned long)(nowMs - amsRun.lastFailMs));
    runAmsSetupAttempt(false);
}

// Test (lesson 1.5 step 3, the F and A commands): sets AMS up again on the connected
// phone, and makes the first forcedFailures attempts fail on purpose. loop()'s task only.
void testAmsRetry(uint8_t forcedFailures) {
    uint16_t connHandle = phoneConnHandle;
    if (connHandle == BLE_HS_CONN_HANDLE_NONE) {
        Serial.println("AMS test: no paired phone is connected.");
        return;
    }
    Serial.printf("AMS test: setting AMS up again, %u attempt(s) will fail on purpose\n",
                  (unsigned)forcedFailures);
    startAmsSetup(connHandle, false, forcedFailures);
}

//lesson 1.5 step 5: fetches the full text of 1 value the phone cut short

static void fetchOneTruncatedValue() {
    if (entityAttributeChar == nullptr || remoteCommandDropNeeded) {
        return;     // no Entity Attribute on this connection, or the connection just ended
    }

    // 1) The first field waiting, and a copy of its cut text (to check later that it didn't change).
    int index = -1;
    char before[NOW_PLAYING_TEXT_SIZE];
    portENTER_CRITICAL(&nowPlayingLock);
    for (uint8_t i = 0; i < TEXT_FIELD_COUNT; i++) {
        if (truncatedFields & (1u << i)) {
            index = i;
            strcpy(before, textFieldBuffer(nowPlaying, i));
            break;
        }
    }
    portEXIT_CRITICAL(&nowPlayingLock);
    if (index < 0) {
        return;     // nothing cut short
    }


    // Fix: wait until one read can hold everything we keep (see FETCH_MIN_MTU). Then the 127 bytes
    // copyUtf8() keeps all come from the phone's first answer, before any repeats.
    uint16_t mtu = (amsClient != nullptr) ? amsClient->getMTU() : 0;   // this link's MTU now (0 = gone)
    if (mtu < FETCH_MIN_MTU) {
        if (!fetchWaitNoticePrinted) {
            fetchWaitNoticePrinted = true;
            Serial.printf("AMS: the %s arrived cut; fetching waits for an MTU of %u or more (now %u)\n",
                          TEXT_FIELDS[index].name, (unsigned)FETCH_MIN_MTU, (unsigned)mtu);
        }
        return;     // still marked: fetched once the MTU goes up
    }



    // 2) Ask the phone. Outside the lock: this waits for its answers.
    const TextField& field = TEXT_FIELDS[index];
    const uint8_t request[] = {field.entity, field.attribute};
    uint32_t startMs = millis();
    bool wrote = entityAttributeChar->writeValue(request, sizeof(request), true);
    NimBLEAttValue full;                    // empty unless the read works
    if (wrote) {
        full = entityAttributeChar->readValue();
    }
    uint32_t tookMs = millis() - startMs;
    bool fetched = (full.size() > 0);       // readValue() gives no error code: empty = it failed

    // 3) Cut it to fit, like every value (127 bytes, whole UTF-8 characters). Still outside the lock.
    char text[NOW_PLAYING_TEXT_SIZE] = "";
    if (fetched) {
        copyUtf8(text, sizeof(text), reinterpret_cast<const char*>(full.data()), full.size());
    }

    // 4) Store it only if the field still holds exactly what it held when we asked.
    uint32_t nowMs = millis();
    uint8_t bit = static_cast<uint8_t>(1u << index);
    bool unchanged = false;
    bool stored = false;
    portENTER_CRITICAL(&nowPlayingLock);
    char* buffer = textFieldBuffer(nowPlaying, index);
    unchanged = (truncatedFields & bit) != 0 && strcmp(buffer, before) == 0;
    if (unchanged) {
        truncatedFields &= static_cast<uint8_t>(~bit);      // done with it, fetched or not
        if (fetched && replaceText(buffer, text)) {
            nowPlaying.version++;
            nowPlaying.lastChangeMs = nowMs;
            stored = true;
        }
    }
    portEXIT_CRITICAL(&nowPlayingLock);

    // 5) Say what happened (outside the lock).
    if (!unchanged) {
        Serial.printf("AMS: the %s changed (or the phone left) while fetching it, %lu ms; fetched text dropped\n",
                      field.name, (unsigned long)tookMs);
    } else if (!fetched) {
        Serial.printf("AMS: couldn't fetch the full %s (%s, %lu ms); keeping the cut one\n",
                      field.name, wrote ? "read failed or empty" : "write failed", (unsigned long)tookMs);
    } else if (stored) {
        Serial.printf("AMS: full %s fetched in %lu ms (had %u bytes, now %u; the read returned %u): %s\n",
                field.name, (unsigned long)tookMs, (unsigned)strlen(before),
                (unsigned)strlen(text), (unsigned)full.size(), text);
    } else {
        Serial.printf("AMS: the fetched %s is the same as the one we had (%lu ms)\n",
                      field.name, (unsigned long)tookMs);
    }
}



// Test (lesson 1.5 step 5, the M command): switches the board's preferred MTU between 23 and its
// normal value. It counts from the NEXT connection (the MTU is agreed right after connecting).
// At MTU 23 every value longer than 17 bytes arrives cut. loop()'s task only.
void toggleSmallMtuTest() {
    static uint16_t normalMtu = 0;          // the preferred MTU before the first M
    if (normalMtu == 0) {
        normalMtu = NimBLEDevice::getMTU();
    }
    uint16_t newMtu = (NimBLEDevice::getMTU() == 23) ? normalMtu : 23;
    if (!NimBLEDevice::setMTU(newMtu)) {
        Serial.printf("MTU test: couldn't set the preferred MTU to %u\n", (unsigned)newMtu);
        return;
    }
    Serial.printf("MTU test: preferred MTU is now %u (normal %u), from the next connection.\n",
                  (unsigned)newMtu, (unsigned)normalMtu);
    Serial.println("MTU test: reconnect with iPhone Settings > Bluetooth off, then on.");
}

// Test (lesson 1.5 step 5, the T command): cuts the stored title to 17 bytes, as MTU 23 would,
// and marks it cut, so loop() fetches the full title on this connection. loop()'s task only.
void testTruncateTitle() {
    int titleIndex = findTextField(ENTITY_TRACK, TRACK_TITLE);
    uint8_t bit = static_cast<uint8_t>(1u << titleIndex);
    char cut[18];                           // 17 bytes, as at MTU 23, + '\0'
    bool hadTitle = false;
    uint32_t nowMs = millis();

    portENTER_CRITICAL(&nowPlayingLock);
    if (nowPlaying.title[0] != '\0') {
        hadTitle = true;
        copyUtf8(cut, sizeof(cut), nowPlaying.title, strlen(nowPlaying.title));
        if (replaceText(nowPlaying.title, cut)) {
            nowPlaying.version++;
            nowPlaying.lastChangeMs = nowMs;
        }
        truncatedFields |= bit;
    }
    portEXIT_CRITICAL(&nowPlayingLock);

    if (hadTitle) {
        Serial.printf("AMS test: title cut to \"%s\" and marked cut; loop() fetches the full one\n", cut);
    } else {
        Serial.println("AMS test: no title to cut (play something first)");
    }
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

    advertisingSinceMs = millis();
    if(startAdvertising(server)){
        Serial.printf("Advertising as \"%s\", address %s, %lu ms after power-on\n", DEVICE_NAME,
                      NimBLEDevice::getAddress().toString().c_str(), (unsigned long)advertisingSinceMs);
    } else {
        Serial.println("Could not start adversiting for some werid reason");
    }
    Serial.printf("Saved pairings: %d\n", NimBLEDevice::getNumBonds());
    Serial.println("Type C (capital) in the monitor to clear saved pairings.");


}


// Deletes every saved pairing (bond) and prints how many are left.
// NimBLE refuses to delete a phone's keys while advertising (ble_gap_unpair()
// returns BLE_HS_EBUSY when the phone shared its IRK, as iPhones do), so
// advertising pauses around the delete. A connected phone gets hung up on.
void clearPhonePairings() {
    NimBLEAdvertising* advertising = NimBLEDevice::getAdvertising();
    bool wasAdvertising = advertising->isAdvertising();
    if (wasAdvertising) {
        advertising->stop();
    }

    if (NimBLEDevice::deleteAllBonds()) {
        Serial.println("Cleared all saved pairings.");
    } else {
        Serial.println("Couldn't clear the saved pairings.");
    }

    if (wasAdvertising) {
        advertisingSinceMs = millis();  // before start(), as in setupPhoneLink()
        advertising->start();
    }
    Serial.printf("Saved pairings: %d\n", NimBLEDevice::getNumBonds());
    Serial.println("Now forget it on the iPhone too: Settings > Bluetooth > (i) > Forget This Device.");
}

//prints the bluetooth link state: saved pairings, advertising, and for each connected phone it's addresses
// Prints the Bluetooth link's state: saved pairings, advertising, and for each
// connected phone its addresses, security, MTU and connection timing.
// Runs on loop()'s task (the s command).
void printPhoneLinkStatus() {
    NimBLEServer* server = NimBLEDevice::getServer();
    if (server == nullptr) {
        Serial.println("Bluetooth isn't running (setupPhoneLink() failed?)");
        return;
    }

    uint32_t sinceMs = advertisingSinceMs;  // read the older time first, then millis()
    uint32_t nowMs = millis();
    Serial.printf("--- link status (%lu ms after power-on) ---\n", (unsigned long)nowMs);
    Serial.printf("Saved pairings: %d\n", NimBLEDevice::getNumBonds());

    if (server->getAdvertising()->isAdvertising()) {
        Serial.printf("Advertising: yes, for %lu ms\n", (unsigned long)(nowMs - sinceMs));
    } else {
        Serial.println("Advertising: no");
    }

    std::vector<uint16_t> handles = server->getPeerDevices();
    if (handles.empty()) {
        Serial.println("Connected: no");
        return;
    }

    for (uint16_t handle : handles) {
        NimBLEConnInfo info = server->getPeerInfoByHandle(handle);
        Serial.printf("Connected: handle %u, phone %s (identity %s)\n", (unsigned)handle,
                      info.getAddress().toString().c_str(), info.getIdAddress().toString().c_str());
        Serial.printf("Security: encrypted=%s bonded=%s, key %u bytes\n",
                      info.isEncrypted() ? "yes" : "no", info.isBonded() ? "yes" : "no",
                      (unsigned)info.getSecKeySize());
        Serial.printf("MTU: %u bytes\n", (unsigned)info.getMTU());
        Serial.printf("Timing: interval %.2f ms, latency %u, supervision timeout %u ms\n",
                      info.getConnInterval() * 1.25f, (unsigned)info.getConnLatency(),
                      (unsigned)info.getConnTimeout() * 10u);
    }
    bool commandsReady = (remoteCommandChar != nullptr && !remoteCommandDropNeeded);
    Serial.printf("Remote Command: %s\n", commandsReady ? "ready" : "not ready");
    bool entityAttributeReady = (entityAttributeChar != nullptr && !remoteCommandDropNeeded);
    Serial.printf("Entity Attribute: %s; preferred MTU for new connections: %u\n",
                  entityAttributeReady ? "ready" : "not ready", (unsigned)NimBLEDevice::getMTU());
}

//prints phone's command list after it changed, runs on loop()'s task 
static void printSupportedCommandsIfChanged(){
    static uint32_t printedVersion = 0;
    uint32_t mask = 0;
    uint32_t version = 0;
    readSupportedCommands(mask, version);
    if(version == printedVersion){
        return; // same list as last time
    }

    printedVersion = version;

    Serial.printf("AMS: commands the app supports now (list #%lu):", (unsigned long)version);
    if(mask == 0){
        Serial.println(" none");
        return;
    }

    for(uint8_t id = 0; id < 32; id++){
        if(mask & commandBit(id)){
            Serial.printf(" %u=%s", (unsigned)id, remoteCommandName(static_cast<RemoteCommand>(id)));
        }
    }
    Serial.println();
}


// Explains what to do when phones keep leaving before the link is encrypted.
// Runs on loop()'s task (from updatePhoneLink()).
static void printLostKeysHelp() {
    Serial.printf("*** %u connections in a row ended before the link was encrypted.\n",
                  (unsigned)LOST_KEYS_STREAK);
    Serial.printf("*** Saved pairings on the board: %d\n", NimBLEDevice::getNumBonds());
    Serial.println("*** If that's your iPhone and it was paired before, its keys no longer match the board's.");
    Serial.println("*** Fix: iPhone Settings > Bluetooth > (i) next to the board > Forget This Device,");
    Serial.println("***      then pair again from nRF Connect (as in lesson 1.2).");
    Serial.println("***      If saved pairings above isn't 0, type C first to start clean on both sides.");
}

// Does the Bluetooth work that waits on the iPhone. Called from loop().
void updatePhoneLink() {
    //last connection ended: it's remote command pointer is not valid 

    if(remoteCommandDropNeeded){
        remoteCommandDropNeeded = false;
        remoteCommandChar = nullptr;
        entityAttributeChar = nullptr; // lesson 1.5 step 5
        fetchWaitNoticePrinted = false;
    }

    //show command list when phone sent a new one
    printSupportedCommandsIfChanged();

    //lesson 1.5 step 2: phones kept leaving before encryption
    if (lostKeysHelpNeeded) {
        lostKeysHelpNeeded = false;
        printLostKeysHelp();
    }

        //lesson 1.5 step 3: the connection ended, so a retry still waiting for it is cancelled
    if (amsRetryCancelNeeded) {
        amsRetryCancelNeeded = false;
        if (amsRun.retryPending) {
            amsRun.retryPending = false;
            Serial.println("AMS: the phone disconnected, retry cancelled.");
        }
    }

    // A new encryption starts a new run (and replaces any retry still waiting).
    if (amsSetupNeeded) {
        amsSetupNeeded = false;
        uint16_t connHandle = phoneConnHandle;
        startAmsSetup(connHandle, true, 0);
        return;
    }

    updateAmsRetry();
    fetchOneTruncatedValue();
}


// Returns a copy of the song info, taken under the lock so it's never half-updated.
NowPlaying getNowPlaying() {
    portENTER_CRITICAL(&nowPlayingLock);
    NowPlaying copy = nowPlaying;
    portEXIT_CRITICAL(&nowPlayingLock);
    return copy;
}

//sends 1 command to iphone music app, if app supports it 
//runs on loop() task only 
//returns sent if the phone accepted it, else reason why not sent  or didn't work

CommandResult sendRemoteCommand(RemoteCommand command){
    if(remoteCommandChar == nullptr || remoteCommandDropNeeded){
        return CommandResult::NotReady;
    }

    uint8_t id = static_cast<uint8_t> (command);
    uint32_t mask = 0;
    uint32_t version = 0;
    readSupportedCommands(mask, version);
    if(id >= 32 || (mask & commandBit(id)) == 0){
        return CommandResult::NotSupported; // not in apps list 
    }

    if(!remoteCommandChar -> writeValue(&id, 1, true)){
        return CommandResult::Failed;
    }

    return CommandResult::Sent;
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


//return commands name from the AMS spec 

// Returns the command's name from the AMS spec (without "RemoteCommandID").
const char* remoteCommandName(RemoteCommand command) {
    switch (command) {
        case RemoteCommand::Play:               return "Play";
        case RemoteCommand::Pause:              return "Pause";
        case RemoteCommand::TogglePlayPause:    return "TogglePlayPause";
        case RemoteCommand::NextTrack:          return "NextTrack";
        case RemoteCommand::PreviousTrack:      return "PreviousTrack";
        case RemoteCommand::VolumeUp:           return "VolumeUp";
        case RemoteCommand::VolumeDown:         return "VolumeDown";
        case RemoteCommand::AdvanceRepeatMode:  return "AdvanceRepeatMode";
        case RemoteCommand::AdvanceShuffleMode: return "AdvanceShuffleMode";
        case RemoteCommand::SkipForward:        return "SkipForward";
        case RemoteCommand::SkipBackward:       return "SkipBackward";
        case RemoteCommand::LikeTrack:          return "LikeTrack";
        case RemoteCommand::DislikeTrack:       return "DislikeTrack";
        case RemoteCommand::BookmarkTrack:      return "BookmarkTrack";
    }
    return "reserved";      // an ID the spec doesn't define (14-255)
}

// Returns a short explanation of a send result, for printing.
const char* commandResultName(CommandResult result) {
    switch (result) {
        case CommandResult::Sent:         return "sent (the phone passed it to the app)";
        case CommandResult::NotSupported: return "not sent: the current app doesn't support it";
        case CommandResult::NotReady:     return "not sent: no phone, or AMS not set up yet";
        case CommandResult::Failed:       return "failed: the phone refused it or the link dropped";
    }
    return "?";
}