#include <Arduino.h>
#include <phone_link.h>


//pins and timing

static const uint8_t PIN_BUTTON_BOOT = 0; // boot held during reset = download mode
static const uint8_t PIN_BUTTON_KEY = 14; //key

static const uint32_t DEBOUNCE_MS = 25;

//how long setup() shoud wait for serial monitor before carrying on w/o it 
static const uint32_t SERIAL_WAIT_MS = 3000;

static const uint32_t NOW_PLAYING_SETTLE_MS = 800;
static const uint32_t HOLD_MS = 500;
static const uint32_t SKIM_REPEAT_MS = 400;

//lesson 1.5 step 4: the t command prints the live position this often 
static const uint32_t POSITION_TICK_MS = 1000;
static const int POSITION_BAR_CHARS = 20;
static bool positionTickerOn = false;

enum class ButtonEvent : uint8_t {
    None, 
    Pressed,
    Released,
};

struct Button {
    const char* name;
    uint8_t pin;
    bool isDown;
    uint32_t lastChangeMs;
    uint32_t pressedAtMs;
};

static Button bootButton = {"BOOT", PIN_BUTTON_BOOT, false, 0, 0};
static Button keyButton = {"KEY", PIN_BUTTON_KEY, false, 0, 0};


//gestures lesson 1.4: taps, holds and both buttons, built on updateButton()'s events
enum class GestureState : uint8_t{
    Idle, // both buttons not touched, waiting for press
    OneDown, // one button down for less than HOLD_MS
    Holding, //that 1 button has been down for HOLD_MS or longer
    WaitAllUp, // gesture is over, ignore everything
};

struct Gesture{
    GestureState state;
    const Button* first; // button that started the gesture 
    bool skimming;
    uint32_t lastSkimEndMs;
    uint16_t skimCount;
};

static Gesture gesture = {GestureState::Idle, nullptr, false, 0, 0};

//setup button 

void setupButton(Button& button){
    pinMode(button.pin, INPUT_PULLUP);
}


//reads button once and says whether it was pressed or released
ButtonEvent updateButton(Button& button, uint32_t nowMs){
    bool rawDown = (digitalRead(button.pin) == LOW);

    if(rawDown == button.isDown){
        return ButtonEvent::None;
    }

    if(nowMs - button.lastChangeMs < DEBOUNCE_MS){
        return ButtonEvent::None;
    }

    //real change 
    button.isDown = rawDown;
    button.lastChangeMs = nowMs;

    if(button.isDown){
        button.pressedAtMs = nowMs;
        return ButtonEvent::Pressed;
    }

    return ButtonEvent::Released;

}

//prints a line for a button event, prints nothing for none event 


void printButtonEvent(const Button& button, ButtonEvent event, uint32_t nowMs){

    if(event == ButtonEvent::Pressed){
        Serial.printf("%-4s down\n", button.name);
    } else if (event == ButtonEvent::Released){
        unsigned long heldMs = nowMs - button.pressedAtMs;
        Serial.printf("%-4s up (held %lu ms)\n", button.name, heldMs);
    }
}

//board info printed

void printBoardInfo() {
  uint16_t rev = ESP.getChipRevision();  // major * 100 + minor, so 2 means v0.2
  Serial.printf("Chip:   %s rev v%d.%d, %d cores at %lu MHz\n",
                ESP.getChipModel(), rev / 100, rev % 100,
                ESP.getChipCores(), (unsigned long)ESP.getCpuFreqMHz());
  Serial.printf("Flash:  %lu MB\n", (unsigned long)(ESP.getFlashChipSize() / (1024 * 1024)));
  Serial.printf("PSRAM:  %lu KB\n", (unsigned long)(ESP.getPsramSize() / 1024));
  Serial.printf("Free internal RAM: %lu KB\n", (unsigned long)(ESP.getFreeHeap() / 1024));
}


//lesson 1.5 step 4: prints where the song is now with a text bar 

void printLivePosition(const NowPlaying& np, uint32_t nowMs){
    float positionSec = currentPositionSec(np, nowMs);

    int filled = 0;
    
    if(np.durationSec > 0.0f){
        filled = static_cast<int>(positionSec / np.durationSec * POSITION_BAR_CHARS);
    }
    if(filled > POSITION_BAR_CHARS){
        filled = POSITION_BAR_CHARS;
    }

    char bar[POSITION_BAR_CHARS + 1];

    for(int i = 0; i < POSITION_BAR_CHARS; i++){
        bar[i] = (i < filled) ? '#' : '.';
    }
    bar[POSITION_BAR_CHARS] = '\0';
    Serial.printf("[%s] %.1f of %.1f s (%s)\n", bar, positionSec, np.durationSec, playbackStateName(np.state));

}




// Prints the song info as a small block.
//   np:    a copy from getNowPlaying()
//   nowMs: millis() now, to show how old the elapsed time is
void printNowPlaying(const NowPlaying& np, uint32_t nowMs) {
    Serial.printf("--- now playing (change #%lu) ---\n", (unsigned long)np.version);
    if (np.app[0] == '\0' && np.title[0] == '\0') {
        Serial.println("Nothing (no phone, or no music app yet)");
        return;
    }
    Serial.printf("App:    %s\n", np.app);
    Serial.printf("State:  %s (rate %.2f)\n", playbackStateName(np.state), np.rate);
    Serial.printf("Title:  %s\n", np.title);
    Serial.printf("Artist: %s\n", np.artist);
    Serial.printf("Album:  %s\n", np.album);
    Serial.printf("Time:   %.1f of %.1f s (elapsed sent %lu ms ago)\n",
                  np.elapsedSec, np.durationSec,
                  (unsigned long)(nowMs - np.elapsedReceivedMs));
    Serial.print("Now:    ");
    printLivePosition(np, nowMs);
}

// Prints the song info after it changed and then stayed the same for
// NOW_PLAYING_SETTLE_MS (one song change arrives as several separate updates).
void printNowPlayingIfChanged() {
    static uint32_t printedVersion = 0;     // static: keeps its value between calls

    NowPlaying np = getNowPlaying();
    uint32_t nowMs = millis();              // read after the copy, so it's never older than np's times
    if (np.version == printedVersion) {
        return;                             // nothing new
    }
    if (nowMs - np.lastChangeMs < NOW_PLAYING_SETTLE_MS) {
        return;                             // updates still arriving; wait for the rest
    }
    printedVersion = np.version;
    printNowPlaying(np, nowMs);
}


// lesson 1.5 part 4: prints 1 line per new Playback info
void printPlaybackInfoIfNew(){
    static uint32_t printedCount = 0;
    static uint32_t printedJumps = 0;

    NowPlaying np = getNowPlaying();
    if(np.playbackInfoCount == printedCount){
        return; 
    }

    uint32_t newUpdates = np.playbackInfoCount - printedCount;
    uint32_t newJumps = np.positionJumps - printedJumps;
    printedCount = np.playbackInfoCount;
    printedJumps = np.positionJumps;

    Serial.printf("PlaybackInfo #%lu: %s, rate %.2f, elapsed %.2f s",
                  (unsigned long)np.playbackInfoCount, playbackStateName(np.state),
                  np.rate, np.elapsedSec);

    if (np.hadPrediction) {
        Serial.printf(", predicted %.2f s (off by %+.2f s)", np.predictedSec,
                      np.elapsedSec - np.predictedSec);
    } else {
        Serial.print(", first one on this connection");
    }
    if (newJumps > 0) {
        Serial.printf("  << JUMP #%lu", (unsigned long)np.positionJumps);
    }
    if (newUpdates > 1) {
        Serial.printf(" [%lu updates since the last line]", (unsigned long)newUpdates);
    }
    Serial.println();
}

//lesson 1.5 step 4: while ticker is on print live position 
void updatePositionTicker() {
    static uint32_t lastTickMs = 0;
    if(!positionTickerOn || millis() - lastTickMs < POSITION_TICK_MS) {
        return;
    }

    NowPlaying np = getNowPlaying();
    uint32_t nowMs = millis();
    lastTickMs = nowMs;
    printLivePosition(np, nowMs);
}


//sends 1 remote command to iphone and prints what happened and how long it took 
CommandResult sendCommandAndPrint(const char* cause, RemoteCommand command){
    uint32_t startMs = millis();
    CommandResult result = sendRemoteCommand(command);
    uint32_t tookMs = millis() - startMs;
     Serial.printf("%s -> %s: %s (%lu ms)\n", cause, remoteCommandName(command),
                  commandResultName(result), (unsigned long)tookMs);
    return result;
}

//sends a tap's command: KEY = next track, BOOT = prev track
//button : button that was tapped 
void sendTap(const Button& button){
    if(&button == &keyButton){
        sendCommandAndPrint("KEY tap", RemoteCommand::NextTrack);
    } else {
        sendCommandAndPrint("BOOT tap", RemoteCommand::PreviousTrack);
    }
}

//sends 1 skip for the held button, if not sent this hold stops skimming, so reason prints once instead of every SKIM_REPEAT_MS
void sendSkim() {
    CommandResult result;
    if(gesture.first == &keyButton){
        result = sendCommandAndPrint("KEY hold", RemoteCommand::SkipForward);
    } else{
        result = sendCommandAndPrint("BOOT hold", RemoteCommand::SkipBackward);
    }
    gesture.lastSkimEndMs = millis();
    if(result == CommandResult::Sent){
        gesture.skimCount++;
    } else {
        gesture.skimming = false;
    }
}



//ends current gesture, if button is still down, waits for it to come up 

void finishGesture() {
    gesture.first = nullptr;
    if(bootButton.isDown || keyButton.isDown) {
        gesture.state = GestureState::WaitAllUp;
    } else {
        gesture.state = GestureState::Idle;
    }
}

//feeds 1 button event into gesture logic, call it for each button

void handleGestureEvent(const Button& button, ButtonEvent event, uint32_t nowMs){
    if(event == ButtonEvent::None){
        return;
    }

    switch (gesture.state){

        case GestureState::Idle:
            if(event == ButtonEvent::Pressed){
                gesture.first = &button;
                gesture.state = GestureState::OneDown;
            }
            break;
        case GestureState::OneDown:
            if(event == ButtonEvent::Pressed){
                sendCommandAndPrint("KEY + BOOT", RemoteCommand::TogglePlayPause);
                finishGesture();
            } else if (event == ButtonEvent::Released && &button == gesture.first){
                sendTap(button);
                finishGesture();
            }
            break;
        case GestureState::Holding:
            if(event == ButtonEvent::Released && &button == gesture.first){
                Serial.printf("%s hold ended after %lu ms, %u skips sent\n",
                            button.name, (unsigned long)(nowMs - button.pressedAtMs),
                            (unsigned)gesture.skimCount);
                finishGesture();
            }
            break;
        case GestureState::WaitAllUp:
            if(event == ButtonEvent::Released){
                finishGesture();
            }
            break;
    }
}

//1 down : at HOLD_MS the press becomes a hold
//holidng another skip every SKIM_REPEAT_MS unitl button is up again or skip isn't sent
//nowMs: millis() start of this loop()

void updateHold(uint32_t nowMs){
    if(gesture.state == GestureState::OneDown){
        if(nowMs - gesture.first -> pressedAtMs < HOLD_MS){
            return;
        }
        gesture.state = GestureState::Holding;
        gesture.skimming = true;
        gesture.skimCount = 0;
        sendSkim();
        return;
    }

    if(gesture.state == GestureState::Holding && gesture.skimming && nowMs - gesture.lastSkimEndMs >= SKIM_REPEAT_MS){
        sendSkim();
    }
}



//checks for command typed in the serial monitor call it from loop()
void handleSerialCommand() {
    if (Serial.available() == 0) {
        return;                 // nothing typed
    }
    int c = Serial.read();      // the next typed byte
    switch (c) {
        case 'C': clearPhonePairings(); break;
        case 's': printPhoneLinkStatus(); break;
        case 't':
            positionTickerOn = !positionTickerOn;
            Serial.printf("Position ticker %s\n", positionTickerOn ? "on (every 1 s)" : "off");
            break;
        case 'F': testAmsRetry(1); break;   // test: fail 1 attempt, then the retry works
        case 'A': testAmsRetry(3); break;   // test: fail all 3 attempts (watch it give up)
        case 'T': testTruncateTitle(); break;   // test: cut the title now, watch it get fetched
        case 'M': toggleSmallMtuTest(); break;  // test: MTU 23 from the next connection
        case 'p': sendCommandAndPrint("serial p", RemoteCommand::TogglePlayPause); break;
        case 'n': sendCommandAndPrint("serial n", RemoteCommand::NextTrack); break;
        case 'b': sendCommandAndPrint("serial b", RemoteCommand::PreviousTrack); break;
        case 'f': sendCommandAndPrint("serial f", RemoteCommand::SkipForward); break;
        case 'r': sendCommandAndPrint("serial r", RemoteCommand::SkipBackward); break;
        case 'i': {
            NowPlaying np = getNowPlaying();
            printNowPlaying(np, millis());      // millis() after the copy, never before
            break;
        }
        default: break;         // anything else (Enter, other keys): ignore
    }
}

//setup and loop 

void setup() {
    //start the serial port, the usb port
    Serial.begin(115200);

    //wait for serial monitor to connnect
    uint32_t startMs = millis();
    while (!Serial && millis() - startMs < SERIAL_WAIT_MS){
        delay(10);
    }

    Serial.println();
    Serial.println("Keychain buddy: music player== ");
    Serial.println("Lesson 1.5 step 5 long values!");
    printBoardInfo();

    setupButton(bootButton);
    setupButton(keyButton);

    //new bluetooth
    setupPhoneLink();
    Serial.printf("Free internal RAM with Bluetooth on: %lu KB\n", (unsigned long)(ESP.getFreeHeap() / 1024));
    Serial.println("Tap KEY = next, tap BOOT = previous, KEY + BOOT = play/pause, hold KEY/BOOT = skim fwd/back.");    
    Serial.println("Don't hold BOOT while the board resets (RST, USB plug-in, end of an upload).");
    Serial.println("Type p (play/pause), n (next), b (previous), f (skip fwd), r (skip back), i (song info), s (link status), t (position ticker).");    
    Serial.println("Tests: F = AMS retry once, A = AMS fails every attempt, T = cut the title and refetch, M = MTU 23 next connection.");
}

//runs over and over

void loop() {
    uint32_t nowMs = millis();

    ButtonEvent bootEvent = updateButton(bootButton, nowMs);
    printButtonEvent(bootButton, bootEvent, nowMs);

    ButtonEvent keyEvent = updateButton(keyButton, nowMs);
    printButtonEvent(keyButton, keyEvent, nowMs);

    //lesson 1.4 taps, hold and both buttons
    handleGestureEvent(bootButton, bootEvent, nowMs);
    handleGestureEvent(keyButton, keyEvent, nowMs);

    updateHold(nowMs);

    handleSerialCommand();
    updatePhoneLink();
    printNowPlayingIfChanged();
    printPlaybackInfoIfNew();
    updatePositionTicker();
    delay(1);
}