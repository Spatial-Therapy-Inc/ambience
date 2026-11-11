// Where the sounds live and what the app keeps in NVS. Every file operation of the app goes through here, so the
// place the sounds are stored is one decision (AMB_DIR) and one function (store_ready).
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "library.h"

#ifdef __cplusplus
extern "C" {
#endif

// The TF card is mounted here by the app (the devkit does not mount it). The app keeps to its own folder on the card,
// named after its slug (review rule F-08); the sounds live in AMB_DIR inside it.
#define AMB_MOUNT "/sdcard"
#define AMB_HOME  AMB_MOUNT "/ambience"
#define AMB_DIR   AMB_HOME "/sounds"

/** Mounts the TF card if it is not mounted yet, makes AMB_DIR and moves the sounds of older versions into it. False when there is no usable card. A card that
 *  is not FAT is left alone (never formatted). Called again later when the card may have been put in since. */
bool store_mount(void);
/** The directory exists and can be written. */
bool store_ready(void);

/** "<AMB_DIR>/<name>" into `out`. False when it does not fit. */
bool store_path(const char *name, char *out, size_t size);
/** The file of one part of a sound ("<AMB_DIR>/<id>.opus" and so on), or its temporary copy (".part" added). */
bool store_sound_path(const char *id, lib_part_t part, bool partial, char *out, size_t size);

/** The verified library on the card (the copy of manifest.json the sync keeps). An empty library when there is none. */
void store_load_library(lib_t *out);
/** Writes the verified library, through a temporary file so a cut-off write never leaves half a manifest. */
bool store_save_library(const lib_t *lib);

/** The dial's step (AMB_DURATION_*) and the last sound played. */
int store_duration(void);
void store_save_duration(int index);
bool store_last_sound(char *id, size_t size);
void store_save_last_sound(const char *id);


#ifdef __cplusplus
}
#endif
