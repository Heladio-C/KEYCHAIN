// phone_link.h -- the keychain's Bluetooth link to the iPhone.
//

#pragma once

// Starts Bluetooth: pairing rules, the server, and advertising. Prints what it
// did, including how many phones are saved. Call once, from setup().
void setupPhoneLink();

// Deletes every saved pairing (bond) and prints how many are left (0).
// The iPhone keeps its copy, so forget the board on the iPhone too.
void clearPhonePairings();