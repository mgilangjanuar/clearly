#include "devices.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "../shared/clearly_ids.h"

static void cfstr(CFStringRef s, char* out, size_t len) {
    out[0] = 0;
    if (s) CFStringGetCString(s, out, (CFIndex)len, kCFStringEncodingUTF8);
}

static int get_string(AudioObjectID id, AudioObjectPropertySelector sel, char* out, size_t len) {
    AudioObjectPropertyAddress a = {sel, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    CFStringRef s = NULL;
    UInt32 size = sizeof(s);
    out[0] = 0;
    if (AudioObjectGetPropertyData(id, &a, 0, NULL, &size, &s) != noErr || !s) return -1;
    cfstr(s, out, len);
    CFRelease(s);
    return 0;
}

static int channel_count(AudioObjectID id, AudioObjectPropertyScope scope) {
    AudioObjectPropertyAddress a = {kAudioDevicePropertyStreamConfiguration, scope, kAudioObjectPropertyElementMain};
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(id, &a, 0, NULL, &size) != noErr || size == 0) return 0;
    AudioBufferList* bl = malloc(size);
    int ch = 0;
    if (AudioObjectGetPropertyData(id, &a, 0, NULL, &size, bl) == noErr)
        for (UInt32 i = 0; i < bl->mNumberBuffers; i++) ch += (int)bl->mBuffers[i].mNumberChannels;
    free(bl);
    return ch;
}

int devices_info(AudioObjectID id, dev_info_t* d) {
    memset(d, 0, sizeof(*d));
    d->id = id;
    get_string(id, kAudioObjectPropertyName, d->name, sizeof(d->name));
    get_string(id, kAudioDevicePropertyDeviceUID, d->uid, sizeof(d->uid));
    d->in_ch = channel_count(id, kAudioObjectPropertyScopeInput);
    d->out_ch = channel_count(id, kAudioObjectPropertyScopeOutput);
    AudioObjectPropertyAddress a = {kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    UInt32 size = sizeof(d->rate);
    AudioObjectGetPropertyData(id, &a, 0, NULL, &size, &d->rate);
    d->is_clearly = strcmp(d->uid, CLEARLY_MIC_UID) == 0 || strcmp(d->uid, CLEARLY_FEED_UID) == 0;
    return 0;
}

int devices_list(dev_info_t* out, int max) {
    AudioObjectPropertyAddress a = {kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &a, 0, NULL, &size) != noErr) return 0;
    int n = (int)(size / sizeof(AudioObjectID));
    AudioObjectID* ids = malloc(size);
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, NULL, &size, ids) != noErr) n = 0;
    int k = 0;
    for (int i = 0; i < n && k < max; i++) devices_info(ids[i], &out[k++]);
    free(ids);
    return k;
}

AudioObjectID devices_default_input(void) {
    AudioObjectPropertyAddress a = {kAudioHardwarePropertyDefaultInputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    AudioObjectID id = kAudioObjectUnknown;
    UInt32 size = sizeof(id);
    AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, NULL, &size, &id);
    return id;
}

AudioObjectID devices_by_uid(const char* uid) {
    CFStringRef s = CFStringCreateWithCString(NULL, uid, kCFStringEncodingUTF8);
    AudioObjectPropertyAddress a = {kAudioHardwarePropertyTranslateUIDToDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    AudioObjectID id = kAudioObjectUnknown;
    UInt32 size = sizeof(id);
    OSStatus st = AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, sizeof(s), &s, &size, &id);
    CFRelease(s);
    return st == noErr ? id : kAudioObjectUnknown;
}

static int contains_ci(const char* hay, const char* needle) {
    size_t n = strlen(needle);
    for (const char* p = hay; *p; p++)
        if (strncasecmp(p, needle, n) == 0) return 1;
    return 0;
}

AudioObjectID devices_resolve_input(const char* sel, char* err, int errlen) {
    dev_info_t list[128];
    int n = devices_list(list, 128);
    char* end = NULL;
    long num = strtol(sel, &end, 10);
    int numeric = end && *end == 0 && end != sel;
    AudioObjectID match = kAudioObjectUnknown;
    int hits = 0;
    for (int i = 0; i < n; i++) {
        if (list[i].in_ch == 0 || list[i].is_clearly) continue;
        if ((numeric && (long)list[i].id == num) || strcmp(list[i].uid, sel) == 0 || strcasecmp(list[i].name, sel) == 0)
            return list[i].id;
    }
    for (int i = 0; i < n; i++) {
        if (list[i].in_ch == 0 || list[i].is_clearly) continue;
        if (contains_ci(list[i].name, sel)) {
            match = list[i].id;
            hits++;
        }
    }
    if (hits == 1) return match;
    snprintf(err, (size_t)errlen, hits ? "\"%s\" matches %d inputs; use the id or uid from `clearly devices`"
                                       : "no physical input matches \"%s\"",
             sel, hits);
    return kAudioObjectUnknown;
}

int devices_check_input_format(AudioObjectID id, char* err, int errlen) {
    AudioObjectPropertyAddress a = {kAudioDevicePropertyStreams, kAudioObjectPropertyScopeInput, kAudioObjectPropertyElementMain};
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(id, &a, 0, NULL, &size) != noErr || size == 0) {
        snprintf(err, (size_t)errlen, "device has no input streams");
        return -1;
    }
    AudioObjectID streams[32];
    if (size > sizeof(streams)) size = sizeof(streams);
    AudioObjectGetPropertyData(id, &a, 0, NULL, &size, streams);
    for (UInt32 i = 0; i < size / sizeof(AudioObjectID); i++) {
        AudioObjectPropertyAddress fa = {kAudioStreamPropertyVirtualFormat, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
        AudioStreamBasicDescription f;
        UInt32 fs = sizeof(f);
        if (AudioObjectGetPropertyData(streams[i], &fa, 0, NULL, &fs, &f) != noErr) continue;
        if (f.mFormatID != kAudioFormatLinearPCM || !(f.mFormatFlags & kAudioFormatFlagIsFloat) || f.mBitsPerChannel != 32) {
            snprintf(err, (size_t)errlen, "input stream is not float32 PCM");
            return -1;
        }
        if (f.mFormatFlags & kAudioFormatFlagIsNonInterleaved) {
            snprintf(err, (size_t)errlen, "non-interleaved input streams are not supported yet");
            return -1;
        }
    }
    return 0;
}

UInt32 devices_buffer_frames(AudioObjectID id, AudioObjectPropertyScope scope) {
    AudioObjectPropertyAddress a = {kAudioDevicePropertyBufferFrameSize, scope, kAudioObjectPropertyElementMain};
    UInt32 frames = 512, size = sizeof(frames);
    AudioObjectGetPropertyData(id, &a, 0, NULL, &size, &frames);
    return frames;
}
