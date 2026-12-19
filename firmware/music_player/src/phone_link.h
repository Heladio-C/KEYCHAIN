// phone_link.h -- the keychain's Bluetooth link to the iPhone.
//

#pragma once
#include <stddef.h>
#include <stdint.h> 


// Starts Bluetooth: pairing rules, the server, and advertising. Prints what it
// did, including how many phones are saved. Call once, from setup().
void setupPhoneLink();


//setting up AMS after pairing, call it from loop() every time
void updatePhoneLink();

// Deletes every saved pairing (bond) and prints how many are left (0).
// The iPhone keeps its copy, so forget the board on the iPhone too.
void clearPhonePairings();
void printPhoneLinkStatus();

//test lesson 1.5
void testAmsRetry(uint8_t forcedFailures);
void toggleSmallMtuTest();  // lesson 1.5 step 5, M: preferred MTU 23 <-> normal, from the next connection
void testTruncateTitle();   // lesson 1.5 step 5, T: cut the title to 17 bytes and watch it get fetched

static const size_t NOW_PLAYING_TEXT_SIZE = 128;

enum class PlaybackState : uint8_t {
    Paused         = 0,
    Playing        = 1,
    Rewinding      = 2,
    FastForwarding = 3,
    Unknown        = 255,   // nothing received yet, or no music app
};

//what playing on the iphone as AMS reports it 

struct NowPlaying{
    char app[NOW_PLAYING_TEXT_SIZE] = "";   // e.g. "Spotify"
    char title[NOW_PLAYING_TEXT_SIZE] = "";
    char artist[NOW_PLAYING_TEXT_SIZE] = "";
    char album[NOW_PLAYING_TEXT_SIZE] = "";

    PlaybackState state = PlaybackState::Unknown;

    float rate = 0.0f;
    float durationSec = 0.0f;
    float elapsedSec = 0.0f;
    uint32_t elapsedReceivedMs = 0;
    uint32_t version = 0;
    uint32_t lastChangeMs = 0;

    //lesson 1.5 step 4: live position + jumps 
    uint32_t playbackInfoCount = 0;
    uint32_t positionJumps = 0;
    bool hadPrediction = false;
    float predictedSec = 0.0f;

};

//return copy of lastest song info
NowPlaying getNowPlaying();

//return a short name for a playback state 
const char* playbackStateName(PlaybackState state);

//lesson 1.5 step 4: where the song is right now, worked out from the last PlaybackInfo
//elapsed + rate x seconsd since it arrived 

float currentPositionSec(const NowPlaying& np, uint32_t nowMs);



//remote commands lesson 1.4

//ams remote commnd IDs 

enum class RemoteCommand : uint8_t {
    Play = 0,
    Pause = 1, 
    TogglePlayPause = 2,
    NextTrack = 3, 
    PreviousTrack = 4,
    VolumeUp = 5,
    VolumeDown = 6,
    AdvanceRepeatMode = 7,
    AdvanceShuffleMode = 8,
    SkipForward = 9,
    SkipBackward = 10,
    LikeTrack = 11,
    DislikeTrack = 12,
    BookmarkTrack = 13,
};


//what happend when we tried to send a command

enum class CommandResult : uint8_t {
    Sent,
    NotSupported,
    NotReady,
    Failed,
};

//sends 1 command to iphone music app, if app supports it 
//call from loop() only 

CommandResult sendRemoteCommand(RemoteCommand command);

//short names, for printing
const char* remoteCommandName(RemoteCommand command);
const char* commandResultName(CommandResult result);