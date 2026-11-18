// AudioServerPlugIn: visible input "Clearly Microphone" + hidden output "Clearly Feed"
// sharing one host-time clock and one ring buffer. See docs/DRIVER.md.

#include <CoreAudio/AudioServerPlugIn.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <string.h>

#include "../shared/clearly_ids.h"

enum {
    kObjPlugIn = kAudioObjectPlugInObject,
    kObjMic = 2,
    kObjMicStream = 3,
    kObjFeed = 4,
    kObjFeedStream = 5,
};

#define kChannels 1
#define kRingFrames 16384
#define kClockDomain 0x434C524Cu

static AudioServerPlugInHostRef gHost = NULL;
static pthread_mutex_t gStateMutex = PTHREAD_MUTEX_INITIALIZER;
static _Atomic UInt32 gRefCount = 0;
static Float64 gTicksPerFrame = 0;
static _Atomic UInt64 gAnchor = 0;
static _Atomic UInt64 gSeed = 1;
static UInt32 gMicIO = 0;
static UInt32 gFeedIO = 0;
static float gRing[kRingFrames * kChannels];

static HRESULT Clearly_QueryInterface(void*, REFIID, LPVOID*);
static ULONG Clearly_AddRef(void*);
static ULONG Clearly_Release(void*);
static OSStatus Clearly_Initialize(AudioServerPlugInDriverRef, AudioServerPlugInHostRef);
static OSStatus Clearly_CreateDevice(AudioServerPlugInDriverRef, CFDictionaryRef, const AudioServerPlugInClientInfo*, AudioObjectID*);
static OSStatus Clearly_DestroyDevice(AudioServerPlugInDriverRef, AudioObjectID);
static OSStatus Clearly_AddDeviceClient(AudioServerPlugInDriverRef, AudioObjectID, const AudioServerPlugInClientInfo*);
static OSStatus Clearly_RemoveDeviceClient(AudioServerPlugInDriverRef, AudioObjectID, const AudioServerPlugInClientInfo*);
static OSStatus Clearly_PerformConfigChange(AudioServerPlugInDriverRef, AudioObjectID, UInt64, void*);
static OSStatus Clearly_AbortConfigChange(AudioServerPlugInDriverRef, AudioObjectID, UInt64, void*);
static Boolean Clearly_HasProperty(AudioServerPlugInDriverRef, AudioObjectID, pid_t, const AudioObjectPropertyAddress*);
static OSStatus Clearly_IsPropertySettable(AudioServerPlugInDriverRef, AudioObjectID, pid_t, const AudioObjectPropertyAddress*, Boolean*);
static OSStatus Clearly_GetPropertyDataSize(AudioServerPlugInDriverRef, AudioObjectID, pid_t, const AudioObjectPropertyAddress*, UInt32, const void*, UInt32*);
static OSStatus Clearly_GetPropertyData(AudioServerPlugInDriverRef, AudioObjectID, pid_t, const AudioObjectPropertyAddress*, UInt32, const void*, UInt32, UInt32*, void*);
static OSStatus Clearly_SetPropertyData(AudioServerPlugInDriverRef, AudioObjectID, pid_t, const AudioObjectPropertyAddress*, UInt32, const void*, UInt32, const void*);
static OSStatus Clearly_StartIO(AudioServerPlugInDriverRef, AudioObjectID, UInt32);
static OSStatus Clearly_StopIO(AudioServerPlugInDriverRef, AudioObjectID, UInt32);
static OSStatus Clearly_GetZeroTimeStamp(AudioServerPlugInDriverRef, AudioObjectID, UInt32, Float64*, UInt64*, UInt64*);
static OSStatus Clearly_WillDoIOOperation(AudioServerPlugInDriverRef, AudioObjectID, UInt32, UInt32, Boolean*, Boolean*);
static OSStatus Clearly_BeginIOOperation(AudioServerPlugInDriverRef, AudioObjectID, UInt32, UInt32, UInt32, const AudioServerPlugInIOCycleInfo*);
static OSStatus Clearly_DoIOOperation(AudioServerPlugInDriverRef, AudioObjectID, AudioObjectID, UInt32, UInt32, UInt32, const AudioServerPlugInIOCycleInfo*, void*, void*);
static OSStatus Clearly_EndIOOperation(AudioServerPlugInDriverRef, AudioObjectID, UInt32, UInt32, UInt32, const AudioServerPlugInIOCycleInfo*);

static AudioServerPlugInDriverInterface gInterface = {
    NULL,
    Clearly_QueryInterface,
    Clearly_AddRef,
    Clearly_Release,
    Clearly_Initialize,
    Clearly_CreateDevice,
    Clearly_DestroyDevice,
    Clearly_AddDeviceClient,
    Clearly_RemoveDeviceClient,
    Clearly_PerformConfigChange,
    Clearly_AbortConfigChange,
    Clearly_HasProperty,
    Clearly_IsPropertySettable,
    Clearly_GetPropertyDataSize,
    Clearly_GetPropertyData,
    Clearly_SetPropertyData,
    Clearly_StartIO,
    Clearly_StopIO,
    Clearly_GetZeroTimeStamp,
    Clearly_WillDoIOOperation,
    Clearly_BeginIOOperation,
    Clearly_DoIOOperation,
    Clearly_EndIOOperation,
};
static AudioServerPlugInDriverInterface* gInterfacePtr = &gInterface;
static AudioServerPlugInDriverRef gDriverRef = &gInterfacePtr;

void* Clearly_Create(CFAllocatorRef allocator, CFUUIDRef requestedTypeUUID);
void* Clearly_Create(CFAllocatorRef allocator, CFUUIDRef requestedTypeUUID) {
    (void)allocator;
    if (CFEqual(requestedTypeUUID, kAudioServerPlugInTypeUUID)) return gDriverRef;
    return NULL;
}

static HRESULT Clearly_QueryInterface(void* inDriver, REFIID inUUID, LPVOID* outInterface) {
    if (inDriver != gDriverRef || outInterface == NULL) return kAudioHardwareBadObjectError;
    CFUUIDRef requested = CFUUIDCreateFromUUIDBytes(NULL, inUUID);
    if (requested == NULL) return kAudioHardwareIllegalOperationError;
    HRESULT result = E_NOINTERFACE;
    if (CFEqual(requested, IUnknownUUID) || CFEqual(requested, kAudioServerPlugInDriverInterfaceUUID)) {
        atomic_fetch_add(&gRefCount, 1);
        *outInterface = gDriverRef;
        result = S_OK;
    }
    CFRelease(requested);
    return result;
}

static ULONG Clearly_AddRef(void* inDriver) {
    if (inDriver != gDriverRef) return 0;
    return atomic_fetch_add(&gRefCount, 1) + 1;
}

static ULONG Clearly_Release(void* inDriver) {
    if (inDriver != gDriverRef) return 0;
    UInt32 cur = atomic_load(&gRefCount);
    while (cur > 0 && !atomic_compare_exchange_weak(&gRefCount, &cur, cur - 1)) {
    }
    return cur > 0 ? cur - 1 : 0;
}

static OSStatus Clearly_Initialize(AudioServerPlugInDriverRef inDriver, AudioServerPlugInHostRef inHost) {
    if (inDriver != gDriverRef) return kAudioHardwareBadObjectError;
    gHost = inHost;
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    Float64 ticksPerSecond = 1.0e9 * (Float64)tb.denom / (Float64)tb.numer;
    gTicksPerFrame = ticksPerSecond / CLEARLY_SAMPLE_RATE;
    return 0;
}

static OSStatus Clearly_CreateDevice(AudioServerPlugInDriverRef d, CFDictionaryRef desc, const AudioServerPlugInClientInfo* ci, AudioObjectID* out) {
    (void)d; (void)desc; (void)ci; (void)out;
    return kAudioHardwareUnsupportedOperationError;
}

static OSStatus Clearly_DestroyDevice(AudioServerPlugInDriverRef d, AudioObjectID id) {
    (void)d; (void)id;
    return kAudioHardwareUnsupportedOperationError;
}

static int IsDevice(AudioObjectID id) { return id == kObjMic || id == kObjFeed; }
static int IsStream(AudioObjectID id) { return id == kObjMicStream || id == kObjFeedStream; }

static OSStatus Clearly_AddDeviceClient(AudioServerPlugInDriverRef d, AudioObjectID dev, const AudioServerPlugInClientInfo* ci) {
    (void)ci;
    if (d != gDriverRef) return kAudioHardwareBadObjectError;
    return IsDevice(dev) ? 0 : kAudioHardwareBadObjectError;
}

static OSStatus Clearly_RemoveDeviceClient(AudioServerPlugInDriverRef d, AudioObjectID dev, const AudioServerPlugInClientInfo* ci) {
    (void)ci;
    if (d != gDriverRef) return kAudioHardwareBadObjectError;
    return IsDevice(dev) ? 0 : kAudioHardwareBadObjectError;
}

static OSStatus Clearly_PerformConfigChange(AudioServerPlugInDriverRef d, AudioObjectID dev, UInt64 a, void* i) {
    (void)d; (void)dev; (void)a; (void)i;
    return 0;
}

static OSStatus Clearly_AbortConfigChange(AudioServerPlugInDriverRef d, AudioObjectID dev, UInt64 a, void* i) {
    (void)d; (void)dev; (void)a; (void)i;
    return 0;
}

static AudioStreamBasicDescription StreamFormat(void) {
    AudioStreamBasicDescription f;
    memset(&f, 0, sizeof(f));
    f.mSampleRate = CLEARLY_SAMPLE_RATE;
    f.mFormatID = kAudioFormatLinearPCM;
    f.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagsNativeEndian | kAudioFormatFlagIsPacked;
    f.mBytesPerPacket = 4 * kChannels;
    f.mFramesPerPacket = 1;
    f.mBytesPerFrame = 4 * kChannels;
    f.mChannelsPerFrame = kChannels;
    f.mBitsPerChannel = 32;
    return f;
}

static Boolean PlugInHas(AudioObjectPropertySelector s) {
    switch (s) {
    case kAudioObjectPropertyBaseClass:
    case kAudioObjectPropertyClass:
    case kAudioObjectPropertyOwner:
    case kAudioObjectPropertyManufacturer:
    case kAudioObjectPropertyOwnedObjects:
    case kAudioPlugInPropertyDeviceList:
    case kAudioPlugInPropertyTranslateUIDToDevice:
    case kAudioPlugInPropertyResourceBundle:
        return true;
    }
    return false;
}

static Boolean DeviceHas(AudioObjectPropertySelector s) {
    switch (s) {
    case kAudioObjectPropertyBaseClass:
    case kAudioObjectPropertyClass:
    case kAudioObjectPropertyOwner:
    case kAudioObjectPropertyName:
    case kAudioObjectPropertyManufacturer:
    case kAudioObjectPropertyOwnedObjects:
    case kAudioObjectPropertyControlList:
    case kAudioDevicePropertyDeviceUID:
    case kAudioDevicePropertyModelUID:
    case kAudioDevicePropertyTransportType:
    case kAudioDevicePropertyRelatedDevices:
    case kAudioDevicePropertyClockDomain:
    case kAudioDevicePropertyDeviceIsAlive:
    case kAudioDevicePropertyDeviceIsRunning:
    case kAudioDevicePropertyDeviceCanBeDefaultDevice:
    case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
    case kAudioDevicePropertyLatency:
    case kAudioDevicePropertyStreams:
    case kAudioDevicePropertySafetyOffset:
    case kAudioDevicePropertyNominalSampleRate:
    case kAudioDevicePropertyAvailableNominalSampleRates:
    case kAudioDevicePropertyIsHidden:
    case kAudioDevicePropertyPreferredChannelsForStereo:
    case kAudioDevicePropertyPreferredChannelLayout:
    case kAudioDevicePropertyZeroTimeStampPeriod:
        return true;
    }
    return false;
}

static Boolean StreamHas(AudioObjectPropertySelector s) {
    switch (s) {
    case kAudioObjectPropertyBaseClass:
    case kAudioObjectPropertyClass:
    case kAudioObjectPropertyOwner:
    case kAudioObjectPropertyOwnedObjects:
    case kAudioObjectPropertyName:
    case kAudioStreamPropertyIsActive:
    case kAudioStreamPropertyDirection:
    case kAudioStreamPropertyTerminalType:
    case kAudioStreamPropertyStartingChannel:
    case kAudioStreamPropertyLatency:
    case kAudioStreamPropertyVirtualFormat:
    case kAudioStreamPropertyPhysicalFormat:
    case kAudioStreamPropertyAvailableVirtualFormats:
    case kAudioStreamPropertyAvailablePhysicalFormats:
        return true;
    }
    return false;
}

static Boolean Clearly_HasProperty(AudioServerPlugInDriverRef d, AudioObjectID obj, pid_t pid, const AudioObjectPropertyAddress* a) {
    (void)pid;
    if (d != gDriverRef || a == NULL) return false;
    if (obj == kObjPlugIn) return PlugInHas(a->mSelector);
    if (IsDevice(obj)) return DeviceHas(a->mSelector);
    if (IsStream(obj)) return StreamHas(a->mSelector);
    return false;
}

static OSStatus Clearly_IsPropertySettable(AudioServerPlugInDriverRef d, AudioObjectID obj, pid_t pid, const AudioObjectPropertyAddress* a, Boolean* out) {
    if (d != gDriverRef || a == NULL || out == NULL) return kAudioHardwareIllegalOperationError;
    if (!Clearly_HasProperty(d, obj, pid, a)) return kAudioHardwareUnknownPropertyError;
    *out = false;
    return 0;
}

// Devices own exactly one stream; scope filters which one is visible.
static UInt32 DeviceStreams(AudioObjectID dev, AudioObjectPropertyScope scope, AudioObjectID* out) {
    AudioObjectID stream = dev == kObjMic ? kObjMicStream : kObjFeedStream;
    AudioObjectPropertyScope streamScope = dev == kObjMic ? kAudioObjectPropertyScopeInput : kAudioObjectPropertyScopeOutput;
    if (scope == kAudioObjectPropertyScopeGlobal || scope == streamScope) {
        if (out) out[0] = stream;
        return 1;
    }
    return 0;
}

static UInt32 ChannelLayoutSize(void) {
    return (UInt32)(offsetof(AudioChannelLayout, mChannelDescriptions) + kChannels * sizeof(AudioChannelDescription));
}

static OSStatus Clearly_GetPropertyDataSize(AudioServerPlugInDriverRef d, AudioObjectID obj, pid_t pid, const AudioObjectPropertyAddress* a, UInt32 qs, const void* q, UInt32* out) {
    (void)qs; (void)q;
    if (d != gDriverRef || a == NULL || out == NULL) return kAudioHardwareIllegalOperationError;
    if (!Clearly_HasProperty(d, obj, pid, a)) return kAudioHardwareUnknownPropertyError;
    AudioObjectPropertySelector s = a->mSelector;
    switch (s) {
    case kAudioObjectPropertyBaseClass:
    case kAudioObjectPropertyClass:
    case kAudioObjectPropertyOwner:
        *out = sizeof(AudioClassID);
        return 0;
    case kAudioObjectPropertyName:
    case kAudioObjectPropertyManufacturer:
    case kAudioDevicePropertyDeviceUID:
    case kAudioDevicePropertyModelUID:
    case kAudioPlugInPropertyResourceBundle:
        *out = sizeof(CFStringRef);
        return 0;
    case kAudioPlugInPropertyTranslateUIDToDevice:
        *out = sizeof(AudioObjectID);
        return 0;
    }
    if (obj == kObjPlugIn) {
        if (s == kAudioObjectPropertyOwnedObjects || s == kAudioPlugInPropertyDeviceList) {
            *out = 2 * sizeof(AudioObjectID);
            return 0;
        }
        return kAudioHardwareUnknownPropertyError;
    }
    if (IsDevice(obj)) {
        switch (s) {
        case kAudioObjectPropertyOwnedObjects:
        case kAudioDevicePropertyStreams:
            *out = DeviceStreams(obj, a->mScope, NULL) * sizeof(AudioObjectID);
            return 0;
        case kAudioObjectPropertyControlList:
            *out = 0;
            return 0;
        case kAudioDevicePropertyRelatedDevices:
            *out = sizeof(AudioObjectID);
            return 0;
        case kAudioDevicePropertyNominalSampleRate:
            *out = sizeof(Float64);
            return 0;
        case kAudioDevicePropertyAvailableNominalSampleRates:
            *out = sizeof(AudioValueRange);
            return 0;
        case kAudioDevicePropertyPreferredChannelsForStereo:
            *out = 2 * sizeof(UInt32);
            return 0;
        case kAudioDevicePropertyPreferredChannelLayout:
            *out = ChannelLayoutSize();
            return 0;
        default:
            *out = sizeof(UInt32);
            return 0;
        }
    }
    switch (s) {
    case kAudioObjectPropertyOwnedObjects:
        *out = 0;
        return 0;
    case kAudioStreamPropertyVirtualFormat:
    case kAudioStreamPropertyPhysicalFormat:
        *out = sizeof(AudioStreamBasicDescription);
        return 0;
    case kAudioStreamPropertyAvailableVirtualFormats:
    case kAudioStreamPropertyAvailablePhysicalFormats:
        *out = sizeof(AudioStreamRangedDescription);
        return 0;
    default:
        *out = sizeof(UInt32);
        return 0;
    }
}

#define NEED(sz) do { if (inSize < (UInt32)(sz)) return kAudioHardwareBadPropertySizeError; *outSize = (UInt32)(sz); } while (0)
#define PUT(type, value) do { NEED(sizeof(type)); *(type*)outData = (value); return 0; } while (0)

static OSStatus GetPlugInProperty(const AudioObjectPropertyAddress* a, UInt32 qs, const void* q, UInt32 inSize, UInt32* outSize, void* outData) {
    switch (a->mSelector) {
    case kAudioObjectPropertyBaseClass: PUT(AudioClassID, kAudioObjectClassID);
    case kAudioObjectPropertyClass: PUT(AudioClassID, kAudioPlugInClassID);
    case kAudioObjectPropertyOwner: PUT(AudioObjectID, kAudioObjectUnknown);
    case kAudioObjectPropertyManufacturer: PUT(CFStringRef, CFSTR(CLEARLY_MANUFACTURER));
    case kAudioPlugInPropertyResourceBundle: PUT(CFStringRef, CFSTR(""));
    case kAudioObjectPropertyOwnedObjects:
    case kAudioPlugInPropertyDeviceList: {
        AudioObjectID ids[2] = {kObjMic, kObjFeed};
        UInt32 n = inSize / sizeof(AudioObjectID);
        if (n > 2) n = 2;
        memcpy(outData, ids, n * sizeof(AudioObjectID));
        *outSize = n * sizeof(AudioObjectID);
        return 0;
    }
    case kAudioPlugInPropertyTranslateUIDToDevice: {
        if (qs < sizeof(CFStringRef) || q == NULL) return kAudioHardwareBadPropertySizeError;
        CFStringRef uid = *(const CFStringRef*)q;
        AudioObjectID found = kAudioObjectUnknown;
        if (uid && CFStringCompare(uid, CFSTR(CLEARLY_MIC_UID), 0) == kCFCompareEqualTo) found = kObjMic;
        if (uid && CFStringCompare(uid, CFSTR(CLEARLY_FEED_UID), 0) == kCFCompareEqualTo) found = kObjFeed;
        PUT(AudioObjectID, found);
    }
    }
    return kAudioHardwareUnknownPropertyError;
}

static OSStatus GetDeviceProperty(AudioObjectID dev, const AudioObjectPropertyAddress* a, UInt32 inSize, UInt32* outSize, void* outData) {
    Boolean isMic = dev == kObjMic;
    switch (a->mSelector) {
    case kAudioObjectPropertyBaseClass: PUT(AudioClassID, kAudioObjectClassID);
    case kAudioObjectPropertyClass: PUT(AudioClassID, kAudioDeviceClassID);
    case kAudioObjectPropertyOwner: PUT(AudioObjectID, kObjPlugIn);
    case kAudioObjectPropertyName: PUT(CFStringRef, isMic ? CFSTR(CLEARLY_MIC_NAME) : CFSTR(CLEARLY_FEED_NAME));
    case kAudioObjectPropertyManufacturer: PUT(CFStringRef, CFSTR(CLEARLY_MANUFACTURER));
    case kAudioDevicePropertyDeviceUID: PUT(CFStringRef, isMic ? CFSTR(CLEARLY_MIC_UID) : CFSTR(CLEARLY_FEED_UID));
    case kAudioDevicePropertyModelUID: PUT(CFStringRef, CFSTR(CLEARLY_MODEL_UID));
    case kAudioDevicePropertyTransportType: PUT(UInt32, kAudioDeviceTransportTypeVirtual);
    case kAudioDevicePropertyRelatedDevices: PUT(AudioObjectID, dev);
    case kAudioDevicePropertyClockDomain: PUT(UInt32, kClockDomain);
    case kAudioDevicePropertyDeviceIsAlive: PUT(UInt32, 1);
    case kAudioDevicePropertyDeviceIsRunning: {
        pthread_mutex_lock(&gStateMutex);
        UInt32 running = (isMic ? gMicIO : gFeedIO) > 0;
        pthread_mutex_unlock(&gStateMutex);
        PUT(UInt32, running);
    }
    case kAudioDevicePropertyDeviceCanBeDefaultDevice:
        PUT(UInt32, isMic && a->mScope == kAudioObjectPropertyScopeInput ? 1 : 0);
    case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice: PUT(UInt32, 0);
    case kAudioDevicePropertyLatency: PUT(UInt32, 0);
    case kAudioDevicePropertySafetyOffset: PUT(UInt32, 0);
    case kAudioDevicePropertyZeroTimeStampPeriod: PUT(UInt32, kRingFrames);
    case kAudioDevicePropertyIsHidden: PUT(UInt32, isMic ? 0 : 1);
    case kAudioDevicePropertyNominalSampleRate: PUT(Float64, CLEARLY_SAMPLE_RATE);
    case kAudioDevicePropertyAvailableNominalSampleRates: {
        AudioValueRange r = {CLEARLY_SAMPLE_RATE, CLEARLY_SAMPLE_RATE};
        if (inSize < sizeof(r)) { *outSize = 0; return 0; }
        PUT(AudioValueRange, r);
    }
    case kAudioObjectPropertyControlList:
        *outSize = 0;
        return 0;
    case kAudioObjectPropertyOwnedObjects:
    case kAudioDevicePropertyStreams: {
        AudioObjectID ids[1];
        UInt32 n = DeviceStreams(dev, a->mScope, ids);
        if (inSize / sizeof(AudioObjectID) < n) n = inSize / sizeof(AudioObjectID);
        memcpy(outData, ids, n * sizeof(AudioObjectID));
        *outSize = n * sizeof(AudioObjectID);
        return 0;
    }
    case kAudioDevicePropertyPreferredChannelsForStereo: {
        NEED(2 * sizeof(UInt32));
        ((UInt32*)outData)[0] = 1;
        ((UInt32*)outData)[1] = 1;
        return 0;
    }
    case kAudioDevicePropertyPreferredChannelLayout: {
        NEED(ChannelLayoutSize());
        AudioChannelLayout* l = (AudioChannelLayout*)outData;
        memset(l, 0, ChannelLayoutSize());
        l->mChannelLayoutTag = kAudioChannelLayoutTag_UseChannelDescriptions;
        l->mNumberChannelDescriptions = kChannels;
        l->mChannelDescriptions[0].mChannelLabel = kAudioChannelLabel_Mono;
        return 0;
    }
    }
    return kAudioHardwareUnknownPropertyError;
}

static OSStatus GetStreamProperty(AudioObjectID stream, const AudioObjectPropertyAddress* a, UInt32 inSize, UInt32* outSize, void* outData) {
    Boolean isMic = stream == kObjMicStream;
    switch (a->mSelector) {
    case kAudioObjectPropertyBaseClass: PUT(AudioClassID, kAudioObjectClassID);
    case kAudioObjectPropertyClass: PUT(AudioClassID, kAudioStreamClassID);
    case kAudioObjectPropertyOwner: PUT(AudioObjectID, isMic ? kObjMic : kObjFeed);
    case kAudioObjectPropertyName: PUT(CFStringRef, isMic ? CFSTR(CLEARLY_MIC_NAME) : CFSTR(CLEARLY_FEED_NAME));
    case kAudioObjectPropertyOwnedObjects:
        *outSize = 0;
        return 0;
    case kAudioStreamPropertyIsActive: PUT(UInt32, 1);
    case kAudioStreamPropertyDirection: PUT(UInt32, isMic ? 1 : 0);
    case kAudioStreamPropertyTerminalType:
        PUT(UInt32, isMic ? kAudioStreamTerminalTypeMicrophone : kAudioStreamTerminalTypeSpeaker);
    case kAudioStreamPropertyStartingChannel: PUT(UInt32, 1);
    case kAudioStreamPropertyLatency: PUT(UInt32, 0);
    case kAudioStreamPropertyVirtualFormat:
    case kAudioStreamPropertyPhysicalFormat:
        PUT(AudioStreamBasicDescription, StreamFormat());
    case kAudioStreamPropertyAvailableVirtualFormats:
    case kAudioStreamPropertyAvailablePhysicalFormats: {
        if (inSize < sizeof(AudioStreamRangedDescription)) { *outSize = 0; return 0; }
        AudioStreamRangedDescription r;
        r.mFormat = StreamFormat();
        r.mSampleRateRange.mMinimum = CLEARLY_SAMPLE_RATE;
        r.mSampleRateRange.mMaximum = CLEARLY_SAMPLE_RATE;
        PUT(AudioStreamRangedDescription, r);
    }
    }
    return kAudioHardwareUnknownPropertyError;
}

static OSStatus Clearly_GetPropertyData(AudioServerPlugInDriverRef d, AudioObjectID obj, pid_t pid, const AudioObjectPropertyAddress* a, UInt32 qs, const void* q, UInt32 inSize, UInt32* outSize, void* outData) {
    (void)pid;
    if (d != gDriverRef || a == NULL || outSize == NULL || outData == NULL) return kAudioHardwareIllegalOperationError;
    if (obj == kObjPlugIn) return GetPlugInProperty(a, qs, q, inSize, outSize, outData);
    if (IsDevice(obj)) return GetDeviceProperty(obj, a, inSize, outSize, outData);
    if (IsStream(obj)) return GetStreamProperty(obj, a, inSize, outSize, outData);
    return kAudioHardwareBadObjectError;
}

static OSStatus Clearly_SetPropertyData(AudioServerPlugInDriverRef d, AudioObjectID obj, pid_t pid, const AudioObjectPropertyAddress* a, UInt32 qs, const void* q, UInt32 inSize, const void* inData) {
    (void)qs; (void)q;
    if (d != gDriverRef || a == NULL) return kAudioHardwareIllegalOperationError;
    if (!Clearly_HasProperty(d, obj, pid, a)) return kAudioHardwareUnknownPropertyError;
    if (a->mSelector == kAudioDevicePropertyNominalSampleRate && inSize >= sizeof(Float64) && inData &&
        *(const Float64*)inData == CLEARLY_SAMPLE_RATE)
        return 0;
    if ((a->mSelector == kAudioStreamPropertyVirtualFormat || a->mSelector == kAudioStreamPropertyPhysicalFormat) &&
        inSize >= sizeof(AudioStreamBasicDescription) && inData) {
        AudioStreamBasicDescription want = StreamFormat();
        const AudioStreamBasicDescription* got = (const AudioStreamBasicDescription*)inData;
        if (got->mSampleRate == want.mSampleRate && got->mChannelsPerFrame == want.mChannelsPerFrame &&
            got->mFormatID == want.mFormatID && got->mBitsPerChannel == want.mBitsPerChannel)
            return 0;
        return kAudioDeviceUnsupportedFormatError;
    }
    return kAudioHardwareUnsupportedOperationError;
}

static OSStatus Clearly_StartIO(AudioServerPlugInDriverRef d, AudioObjectID dev, UInt32 client) {
    (void)client;
    if (d != gDriverRef || !IsDevice(dev)) return kAudioHardwareBadObjectError;
    pthread_mutex_lock(&gStateMutex);
    if (gMicIO + gFeedIO == 0) {
        memset(gRing, 0, sizeof(gRing));
        atomic_store(&gAnchor, mach_absolute_time());
        atomic_fetch_add(&gSeed, 1);
    }
    if (dev == kObjMic) gMicIO++;
    else gFeedIO++;
    pthread_mutex_unlock(&gStateMutex);
    return 0;
}

static OSStatus Clearly_StopIO(AudioServerPlugInDriverRef d, AudioObjectID dev, UInt32 client) {
    (void)client;
    if (d != gDriverRef || !IsDevice(dev)) return kAudioHardwareBadObjectError;
    pthread_mutex_lock(&gStateMutex);
    if (dev == kObjMic && gMicIO > 0) gMicIO--;
    if (dev == kObjFeed && gFeedIO > 0) {
        gFeedIO--;
        if (gFeedIO == 0) memset(gRing, 0, sizeof(gRing));
    }
    pthread_mutex_unlock(&gStateMutex);
    return 0;
}

// Both devices derive time from the same anchor, so sample time N means the same instant on each.
static OSStatus Clearly_GetZeroTimeStamp(AudioServerPlugInDriverRef d, AudioObjectID dev, UInt32 client, Float64* outSampleTime, UInt64* outHostTime, UInt64* outSeed) {
    (void)client;
    if (d != gDriverRef || !IsDevice(dev)) return kAudioHardwareBadObjectError;
    UInt64 anchor = atomic_load(&gAnchor);
    UInt64 now = mach_absolute_time();
    Float64 ticksPerPeriod = gTicksPerFrame * kRingFrames;
    UInt64 periods = now > anchor ? (UInt64)((Float64)(now - anchor) / ticksPerPeriod) : 0;
    *outSampleTime = (Float64)(periods * kRingFrames);
    *outHostTime = anchor + (UInt64)((Float64)periods * ticksPerPeriod);
    *outSeed = atomic_load(&gSeed);
    return 0;
}

static OSStatus Clearly_WillDoIOOperation(AudioServerPlugInDriverRef d, AudioObjectID dev, UInt32 client, UInt32 op, Boolean* outWillDo, Boolean* outInPlace) {
    (void)client;
    if (d != gDriverRef || !IsDevice(dev)) return kAudioHardwareBadObjectError;
    Boolean will = (dev == kObjMic && op == kAudioServerPlugInIOOperationReadInput) ||
                   (dev == kObjFeed && op == kAudioServerPlugInIOOperationWriteMix);
    if (outWillDo) *outWillDo = will;
    if (outInPlace) *outInPlace = true;
    return 0;
}

static OSStatus Clearly_BeginIOOperation(AudioServerPlugInDriverRef d, AudioObjectID dev, UInt32 c, UInt32 op, UInt32 n, const AudioServerPlugInIOCycleInfo* info) {
    (void)c; (void)op; (void)n; (void)info;
    return d == gDriverRef && IsDevice(dev) ? 0 : kAudioHardwareBadObjectError;
}

static OSStatus Clearly_EndIOOperation(AudioServerPlugInDriverRef d, AudioObjectID dev, UInt32 c, UInt32 op, UInt32 n, const AudioServerPlugInIOCycleInfo* info) {
    (void)c; (void)op; (void)n; (void)info;
    return d == gDriverRef && IsDevice(dev) ? 0 : kAudioHardwareBadObjectError;
}

// Mic reads consume (zero) the ring so it falls silent when the feed stops writing.
static OSStatus Clearly_DoIOOperation(AudioServerPlugInDriverRef d, AudioObjectID dev, AudioObjectID stream, UInt32 client, UInt32 op, UInt32 frames, const AudioServerPlugInIOCycleInfo* info, void* main, void* secondary) {
    (void)client; (void)secondary;
    if (d != gDriverRef || !IsDevice(dev)) return kAudioHardwareBadObjectError;
    if (main == NULL || info == NULL) return 0;
    float* buf = (float*)main;
    if (op == kAudioServerPlugInIOOperationReadInput && stream == kObjMicStream) {
        UInt64 start = (UInt64)info->mInputTime.mSampleTime;
        for (UInt32 i = 0; i < frames; i++) {
            UInt64 idx = ((start + i) % kRingFrames) * kChannels;
            for (UInt32 ch = 0; ch < kChannels; ch++) {
                buf[i * kChannels + ch] = gRing[idx + ch];
                gRing[idx + ch] = 0.0f;
            }
        }
    } else if (op == kAudioServerPlugInIOOperationWriteMix && stream == kObjFeedStream) {
        UInt64 start = (UInt64)info->mOutputTime.mSampleTime;
        for (UInt32 i = 0; i < frames; i++) {
            UInt64 idx = ((start + i) % kRingFrames) * kChannels;
            for (UInt32 ch = 0; ch < kChannels; ch++) gRing[idx + ch] = buf[i * kChannels + ch];
        }
    }
    return 0;
}
