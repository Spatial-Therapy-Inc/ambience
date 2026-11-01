// Puts sound files on the card over the console (the USB serial), for a card that cannot be taken out of the round
// screen. tools/push_sounds.py sends each file in base64 pieces: sound_put <name> <offset> <base64>, then
// sound_put_end <name> <size>. Only the library's own file names are taken; the sync checks the hashes as usual.
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/** Registers sound_put and sound_put_end on the console (after the REPL is made). */
void push_register(void);

#ifdef __cplusplus
}
#endif
