#ifndef CLEARLY_DEVICES_H
#define CLEARLY_DEVICES_H

#include <CoreAudio/CoreAudio.h>

typedef struct {
    AudioObjectID id;
    char name[256];
    char uid[256];
    int in_ch;
    int out_ch;
    double rate;
    int is_clearly;
} dev_info_t;

int devices_list(dev_info_t* out, int max);
int devices_info(AudioObjectID id, dev_info_t* out);
AudioObjectID devices_default_input(void);
AudioObjectID devices_by_uid(const char* uid);
// Accepts an AudioObjectID, a UID, or a case-insensitive name fragment of a physical input.
AudioObjectID devices_resolve_input(const char* sel, char* err, int errlen);
int devices_check_input_format(AudioObjectID id, char* err, int errlen);
UInt32 devices_buffer_frames(AudioObjectID id, AudioObjectPropertyScope scope);

#endif
